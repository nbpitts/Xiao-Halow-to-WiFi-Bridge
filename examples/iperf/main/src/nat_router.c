#include <string.h>
#include "esp_err.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "sdkconfig.h"
#include "settings.h"
#include "web_config.h"
#include "nat_router.h"
#include "lwip/inet.h"
#include "lwip/def.h"
#include "lwip/netif.h"
#include "lwip/ip4_addr.h"
#include "lwip/tcpip.h"
#include "lwip/err.h"
#include "mmipal.h"
#include "mm_app_common.h"
#include "dns_forwarder.h"

/* NAPT is required so 192.168.4.x clients can reach the HaLow network. */
#if !defined(CONFIG_LWIP_IPV4_NAPT) || !CONFIG_LWIP_IPV4_NAPT
#error "NAPT required for bridge. Delete sdkconfig, then run: idf.py fullclean && idf.py build"
#endif

/** Fallback upstream DNS server when HaLow DHCP did not provide one and none is configured. */
#define FALLBACK_DNS       "8.8.8.8"

static const char *TAG = "NAT_BRIDGE";

static esp_netif_t *s_ap_netif = NULL;
static TimerHandle_t s_route_fix_timer = NULL;

/** Returns the lwIP netif of the 2.4 GHz AP, or NULL. */
static struct netif *ap_lwip_netif(void)
{
    return s_ap_netif ? (struct netif *)esp_netif_get_netif_impl(s_ap_netif) : NULL;
}

/** Returns the HaLow lwIP netif: the up, non-loopback netif that is not the AP. Tcpip thread only. */
static struct netif *find_halow_netif(void)
{
    struct netif *ap = ap_lwip_netif();
    for (struct netif *netif = netif_list; netif != NULL; netif = netif->next) {
        if (netif == ap || !netif_is_up(netif)) {
            continue;
        }
        if (netif->name[0] == 'l' && netif->name[1] == 'o') {
            continue;
        }
        return netif;
    }
    return NULL;
}

/** Runs on LwIP tcpip thread: make HaLow the default netif (so NAPT and DNS use it), and give it
 *  a default gateway if it has none (e.g. static IP without gateway). */
static void fix_halow_routing_cb(void *arg)
{
    (void)arg;
    struct netif *halow = find_halow_netif();
    if (halow == NULL) {
        ESP_LOGW(TAG, "HaLow netif not up yet; default route unchanged.");
        return;
    }
    if (netif_default != halow) {
        netif_set_default(halow);
        ESP_LOGI(TAG, "Default netif set to HaLow so NAPT and DNS use it for internet.");
    }

    const ip4_addr_t *ip = netif_ip4_addr(halow);
    const ip4_addr_t *mask = netif_ip4_netmask(halow);
    if (ip4_addr_isany(ip) || ip4_addr_get_u32(netif_ip4_gw(halow)) != 0) {
        return;   /* no address yet, or gateway already set (e.g. from DHCP) */
    }
    /* Assume the gateway is the first host of the HaLow subnet */
    ip4_addr_t gw;
    ip4_addr_set_u32(&gw, (ip4_addr_get_u32(ip) & ip4_addr_get_u32(mask)) | PP_HTONL(1));
    netif_set_gw(halow, &gw);
    ESP_LOGW(TAG, "HaLow had no default gateway; assuming %s.", ip4addr_ntoa(&gw));
}

static void schedule_routing_fix(void)
{
    if (tcpip_callback(fix_halow_routing_cb, NULL) != ERR_OK) {
        ESP_LOGW(TAG, "Could not schedule default-route fix.");
    }
}

/** Pick the upstream DNS server: configured one, else HaLow DHCP's, else a public fallback. */
static void update_dns_upstream(void)
{
    bridge_settings_t s;
    settings_load(&s);

    mmipal_ip_addr_t dns = { 0 };
    const char *upstream = FALLBACK_DNS;
    if (s.dns_upstream[0]) {
        upstream = s.dns_upstream;
    } else if (mmipal_get_dns_server(0, dns) == MMIPAL_SUCCESS && dns[0] &&
               strcmp(dns, "0.0.0.0") != 0) {
        upstream = dns;
    }
    dns_forwarder_set_upstream(upstream);
}

static void delayed_route_fix_timer_cb(TimerHandle_t t)
{
    (void)t;
    schedule_routing_fix();
}

void nat_router_on_halow_link_up(void)
{
    if (s_ap_netif == NULL) {
        return;
    }
    schedule_routing_fix();
    update_dns_upstream();
}

static void wifi_ap_start_handler(void *arg, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
{
    if (event_id != WIFI_EVENT_AP_START || s_ap_netif == NULL) {
        return;
    }
    esp_err_t ret = esp_netif_napt_enable(s_ap_netif);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "NAPT enabled on AP (client traffic uses the HaLow IP as source).");
    } else if (ret == ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "NAPT not supported: enable CONFIG_LWIP_IPV4_NAPT in menuconfig, then fullclean and rebuild.");
    } else {
        ESP_LOGW(TAG, "NAPT enable failed: %s", esp_err_to_name(ret));
    }

    /* Clients get 192.168.4.1 as DNS (default); forwarder handles it so DNS does not go through NAPT */
    dns_forwarder_start();
    update_dns_upstream();

    /* HaLow may already be up; routing is also re-checked on every HaLow link-up */
    schedule_routing_fix();
    if (s_route_fix_timer != NULL) {
        xTimerStart(s_route_fix_timer, 0);
    }
}

/** Fill an AP config from settings. */
static void make_ap_config(const bridge_settings_t *s, wifi_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    strncpy((char *)cfg->ap.ssid, s->ap_ssid, sizeof(cfg->ap.ssid));
    cfg->ap.ssid_len = strnlen(s->ap_ssid, sizeof(cfg->ap.ssid));
    strncpy((char *)cfg->ap.password, s->ap_pass, sizeof(cfg->ap.password) - 1);
    cfg->ap.channel = s->ap_channel;
    cfg->ap.max_connection = s->ap_max_conn;
    cfg->ap.pmf_cfg.capable = true;
    if (s->ap_security == AP_SEC_WPA2_WPA3) {
        cfg->ap.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
        cfg->ap.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    } else {
        cfg->ap.authmode = WIFI_AUTH_WPA2_PSK;
    }
}

void start_2ghz_ap(void) {
    ESP_LOGI(TAG, "Starting 2.4GHz AP...");

    esp_err_t ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(ret);
    }

    /* esp_netif IPC semaphores are required by esp_netif_create_default_wifi_ap().
     * LwIP was already inited by mmipal; this only creates api_lock_sem/api_sync_sem
     * (and skips tcpip_init if tcpip thread already exists). */
    ret = esp_netif_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(ret));
        return;
    }

    /* Create default AP netif (192.168.4.1) and start DHCP server so clients get an IP */
    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (s_ap_netif == NULL) {
        ESP_LOGE(TAG, "Failed to create AP netif");
        return;
    }
    /* Enable NAPT when AP starts (so netif is up); required for 192.168.4.x -> HaLow gateway */
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_AP_START,
                                                        &wifi_ap_start_handler, NULL, NULL));

    s_route_fix_timer = xTimerCreate("route_fix", pdMS_TO_TICKS(3000), pdFALSE, NULL, delayed_route_fix_timer_cb);
    if (s_route_fix_timer == NULL) {
        ESP_LOGW(TAG, "Could not create route-fix timer.");
    }

    wifi_init_config_t wifi_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));

    bridge_settings_t s;
    settings_load(&s);
    wifi_config_t ap_config;
    make_ap_config(&s, &ap_config);
    ret = esp_wifi_set_config(WIFI_IF_AP, &ap_config);
    if (ret != ESP_OK) {
        /* Never let a bad setting take the AP (and so the web UI) down: fall back to defaults */
        ESP_LOGE(TAG, "AP config rejected (%s); starting with default AP settings.", esp_err_to_name(ret));
        bridge_settings_t def;
        settings_get_defaults(&def);
        make_ap_config(&def, &ap_config);
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_config));
    }
    ret = esp_wifi_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(ret));
        return;
    }

    /* NAPT is enabled in wifi_ap_start_handler when WIFI_EVENT_AP_START fires */

    ESP_LOGI(TAG, "2.4GHz Wi-Fi '%s' active on channel %u.", (const char *)ap_config.ap.ssid,
             (unsigned)ap_config.ap.channel);

    (void)start_web_config_server();
}

int nat_router_client_count(void)
{
    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK) {
        return -1;
    }
    return list.num;
}

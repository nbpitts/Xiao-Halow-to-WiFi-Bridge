/*
 * Copyright 2023 Morse Micro
 * SPDX-License-Identifier: Apache-2.0
 */

#include "settings.h"
#include "mm_app_loadconfig.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/inet.h"
#include <string.h>

/* Optional, git-ignored file to override the DEFAULT_* values below with your own network
 * credentials, so they never end up in the repository. See bridge_secrets.h.example. */
#if __has_include("bridge_secrets.h")
#include "bridge_secrets.h"
#endif

static const char *TAG = "settings";

#define NVS_KEY_HALOW_SSID   "h_ssid"
#define NVS_KEY_HALOW_PASS   "h_pass"
#define NVS_KEY_AP_SSID      "ap_ssid"
#define NVS_KEY_AP_PASS      "ap_pass"
#define NVS_KEY_COUNTRY      "country"
#define NVS_KEY_DNS          "dns"
#define NVS_KEY_ADMIN_PASS   "admin_pass"
#define NVS_KEY_AP_CHANNEL   "ap_chan"
#define NVS_KEY_AP_MAX_CONN  "ap_maxconn"
#define NVS_KEY_AP_SECURITY  "ap_sec"
#define NVS_KEY_LANG         "lang"

#ifndef DEFAULT_HALOW_SSID
#define DEFAULT_HALOW_SSID   "Halow1"
#endif
#ifndef DEFAULT_HALOW_PASS
#define DEFAULT_HALOW_PASS   "letmein111"
#endif
#ifndef DEFAULT_AP_SSID
#define DEFAULT_AP_SSID      "XIAO_S3_HALOW"
#endif
#ifndef DEFAULT_AP_PASS
#define DEFAULT_AP_PASS      "letmein111"
#endif
#ifndef DEFAULT_COUNTRY
#ifdef COUNTRY_CODE
#define DEFAULT_COUNTRY      COUNTRY_CODE
#else
#define DEFAULT_COUNTRY      "US"
#endif
#endif
#ifndef DEFAULT_DNS
#define DEFAULT_DNS          ""      /* use DNS server from HaLow DHCP */
#endif
#ifndef DEFAULT_ADMIN_PASS
#define DEFAULT_ADMIN_PASS   ""
#endif
#ifndef DEFAULT_AP_CHANNEL
#define DEFAULT_AP_CHANNEL   6
#endif
#ifndef DEFAULT_AP_MAX_CONN
#define DEFAULT_AP_MAX_CONN  4
#endif
#ifndef DEFAULT_AP_SECURITY
#define DEFAULT_AP_SECURITY  AP_SEC_WPA2
#endif
#ifndef DEFAULT_LANG
#define DEFAULT_LANG         LANG_EN
#endif

static bridge_settings_t s_current;
static bool s_loaded = false;
static SemaphoreHandle_t s_lock = NULL;

static void copy_str(char *dst, const char *src, size_t n)
{
    strncpy(dst, src, n - 1);
    dst[n - 1] = '\0';
}

static bool str_len_between(const char *s, size_t min, size_t max)
{
    size_t len = strlen(s);
    return len >= min && len <= max;
}

static bool is_ipv4(const char *s)
{
    struct in_addr a;
    return inet_aton(s, &a) != 0;
}

void settings_get_defaults(bridge_settings_t *out)
{
    memset(out, 0, sizeof(*out));
    copy_str(out->halow_ssid, DEFAULT_HALOW_SSID, sizeof(out->halow_ssid));
    copy_str(out->halow_pass, DEFAULT_HALOW_PASS, sizeof(out->halow_pass));
    copy_str(out->ap_ssid, DEFAULT_AP_SSID, sizeof(out->ap_ssid));
    copy_str(out->ap_pass, DEFAULT_AP_PASS, sizeof(out->ap_pass));
    copy_str(out->country, DEFAULT_COUNTRY, sizeof(out->country));
    copy_str(out->dns_upstream, DEFAULT_DNS, sizeof(out->dns_upstream));
    copy_str(out->admin_pass, DEFAULT_ADMIN_PASS, sizeof(out->admin_pass));
    out->ap_channel = DEFAULT_AP_CHANNEL;
    out->ap_max_conn = DEFAULT_AP_MAX_CONN;
    out->ap_security = DEFAULT_AP_SECURITY;
    out->lang = DEFAULT_LANG;
}

static bool valid_field(const bridge_settings_t *s, setting_field_t f)
{
    switch (f) {
    case SETTING_HALOW_SSID:  return str_len_between(s->halow_ssid, 1, 32);
    case SETTING_HALOW_PASS:  return str_len_between(s->halow_pass, 1, 63);
    case SETTING_AP_SSID:     return str_len_between(s->ap_ssid, 1, 32);
    /* WPA2-PSK passphrases must be 8-63 characters, otherwise the AP refuses to start */
    case SETTING_AP_PASS:     return str_len_between(s->ap_pass, 8, 63);
    case SETTING_COUNTRY:     return country_code_is_valid(s->country);
    case SETTING_DNS:         return s->dns_upstream[0] == '\0' || is_ipv4(s->dns_upstream);
    case SETTING_ADMIN_PASS:  return str_len_between(s->admin_pass, 0, 63);
    case SETTING_AP_CHANNEL:  return s->ap_channel >= AP_CHANNEL_MIN && s->ap_channel <= AP_CHANNEL_MAX;
    case SETTING_AP_MAX_CONN: return s->ap_max_conn >= AP_MAX_CONN_MIN && s->ap_max_conn <= AP_MAX_CONN_MAX;
    case SETTING_AP_SECURITY: return s->ap_security <= AP_SEC_WPA2_WPA3;
    case SETTING_LANG:        return s->lang <= LANG_ZH;
    default:                  return true;
    }
}

setting_field_t settings_validate(const bridge_settings_t *s)
{
    for (setting_field_t f = SETTING_HALOW_SSID; f <= SETTING_LANG; f++) {
        if (!valid_field(s, f)) {
            return f;
        }
    }
    return SETTING_OK;
}

/* Read a string key; only overwrite dst if the stored value fits. */
static void nvs_read_str(nvs_handle_t h, const char *key, char *dst, size_t dst_len)
{
    char tmp[SETTINGS_MAX_PASS];
    size_t len = sizeof(tmp);
    if (dst_len <= sizeof(tmp) && nvs_get_str(h, key, tmp, &len) == ESP_OK && len <= dst_len) {
        memcpy(dst, tmp, len);
    }
}

static void nvs_read_u8(nvs_handle_t h, const char *key, uint8_t *dst)
{
    uint8_t v;
    if (nvs_get_u8(h, key, &v) == ESP_OK) {
        *dst = v;
    }
}

/* Load from NVS over defaults, then replace any invalid field with its default. */
static void load_from_nvs(bridge_settings_t *out)
{
    bridge_settings_t def;
    settings_get_defaults(&def);
    *out = def;

    nvs_handle_t h;
    if (nvs_open(SETTINGS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_read_str(h, NVS_KEY_HALOW_SSID, out->halow_ssid, sizeof(out->halow_ssid));
        nvs_read_str(h, NVS_KEY_HALOW_PASS, out->halow_pass, sizeof(out->halow_pass));
        nvs_read_str(h, NVS_KEY_AP_SSID, out->ap_ssid, sizeof(out->ap_ssid));
        nvs_read_str(h, NVS_KEY_AP_PASS, out->ap_pass, sizeof(out->ap_pass));
        nvs_read_str(h, NVS_KEY_COUNTRY, out->country, sizeof(out->country));
        nvs_read_str(h, NVS_KEY_DNS, out->dns_upstream, sizeof(out->dns_upstream));
        nvs_read_str(h, NVS_KEY_ADMIN_PASS, out->admin_pass, sizeof(out->admin_pass));
        nvs_read_u8(h, NVS_KEY_AP_CHANNEL, &out->ap_channel);
        nvs_read_u8(h, NVS_KEY_AP_MAX_CONN, &out->ap_max_conn);
        nvs_read_u8(h, NVS_KEY_AP_SECURITY, &out->ap_security);
        nvs_read_u8(h, NVS_KEY_LANG, &out->lang);
        nvs_close(h);
    }

    /* Field-by-field fallback so one bad value cannot stop the device from booting */
#define FIX(field, f)                                                          \
    if (!valid_field(out, f)) {                                                \
        ESP_LOGW(TAG, "Stored " #field " invalid, using default");             \
        memcpy(&out->field, &def.field, sizeof(out->field));                   \
    }
    FIX(halow_ssid, SETTING_HALOW_SSID);
    FIX(halow_pass, SETTING_HALOW_PASS);
    FIX(ap_ssid, SETTING_AP_SSID);
    FIX(ap_pass, SETTING_AP_PASS);
    FIX(country, SETTING_COUNTRY);
    FIX(dns_upstream, SETTING_DNS);
    FIX(admin_pass, SETTING_ADMIN_PASS);
    FIX(ap_channel, SETTING_AP_CHANNEL);
    FIX(ap_max_conn, SETTING_AP_MAX_CONN);
    FIX(ap_security, SETTING_AP_SECURITY);
    FIX(lang, SETTING_LANG);
#undef FIX
}

void settings_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
    }
    load_from_nvs(&s_current);
    s_loaded = true;
}

void settings_load(bridge_settings_t *out)
{
    if (!s_loaded) {
        settings_get_defaults(out);
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_current;
    xSemaphoreGive(s_lock);
}

int settings_save(const bridge_settings_t *s)
{
    setting_field_t bad = settings_validate(s);
    if (bad != SETTING_OK) {
        return bad;
    }

    nvs_handle_t h;
    if (nvs_open(SETTINGS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return -1;
    }
    esp_err_t err = ESP_OK;
#define SET(call) if (err == ESP_OK) { err = (call); }
    SET(nvs_set_str(h, NVS_KEY_HALOW_SSID, s->halow_ssid));
    SET(nvs_set_str(h, NVS_KEY_HALOW_PASS, s->halow_pass));
    SET(nvs_set_str(h, NVS_KEY_AP_SSID, s->ap_ssid));
    SET(nvs_set_str(h, NVS_KEY_AP_PASS, s->ap_pass));
    SET(nvs_set_str(h, NVS_KEY_COUNTRY, s->country));
    SET(nvs_set_str(h, NVS_KEY_DNS, s->dns_upstream));
    SET(nvs_set_str(h, NVS_KEY_ADMIN_PASS, s->admin_pass));
    SET(nvs_set_u8(h, NVS_KEY_AP_CHANNEL, s->ap_channel));
    SET(nvs_set_u8(h, NVS_KEY_AP_MAX_CONN, s->ap_max_conn));
    SET(nvs_set_u8(h, NVS_KEY_AP_SECURITY, s->ap_security));
    SET(nvs_set_u8(h, NVS_KEY_LANG, s->lang));
    SET(nvs_commit(h));
#undef SET
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Saving settings failed: %s", esp_err_to_name(err));
        return -1;
    }

    if (s_loaded) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_current = *s;
        xSemaphoreGive(s_lock);
    }
    return SETTING_OK;
}

void settings_factory_reset(void)
{
    nvs_handle_t h;
    if (nvs_open(SETTINGS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGW(TAG, "Settings erased (factory reset)");
}

/*
 * Copyright 2023 Morse Micro
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdint.h>
#include "mmosal.h"
#include "mmhal.h"
#include "mmwlan.h"
#include "mmipal.h"
#include "mm_app_common.h"
#include "mm_app_loadconfig.h"
#include "settings.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "driver/gpio.h"
#include "esp_system.h"

/** Maximum number of DNS servers to attempt to retrieve from config store. */
#ifndef DNS_MAX_SERVERS
#define DNS_MAX_SERVERS                 2
#endif

/** XIAO ESP32-S3 user LED (yellow, active low): status once every 10 s
 *  (1 blink = connected, 3 blinks = disconnected, solid = factory reset). */
#define USER_LED_GPIO                   21
#define LED_STATUS_INTERVAL_MS          10000
#define LED_BLINK_STEP_MS               200

/** XIAO ESP32-S3 BOOT button (active low). Hold while running to factory reset. */
#define RESET_BUTTON_GPIO               0
#define RESET_BUTTON_HOLD_MS            5000
#define RESET_BUTTON_POLL_MS            100

/** Time allowed for the first HaLow connection before restarting the attempt (SAE can be slow). */
#define HALOW_FIRST_CONNECT_TIMEOUT_MS  60000
/** Delay before the first reconnection attempt after the link goes down. */
#define HALOW_RECONNECT_DELAY_MS        15000
/** Later attempts back off (doubling) to at least this... */
#define HALOW_RETRY_MIN_MS              60000
/** ...and at most this. */
#define HALOW_RETRY_MAX_MS              300000

/** Interval for sampling and printing HaLow RSSI (ms). */
#define RSSI_INTERVAL_MS                15000

#define SUPERVISOR_STACK_SIZE           4096
#define SUPERVISOR_PRIORITY             4

/** Last sampled HaLow RSSI (dBm), or INT32_MIN if unknown. Updated every RSSI_INTERVAL_MS. */
static volatile int32_t last_rssi = (int32_t)INT32_MIN;

/** Binary semaphore given each time the link comes up (used by app_wlan_wait_link). */
static struct mmosal_semb *link_established = NULL;

/** True while the HaLow link is up. */
static volatile bool link_up = false;
/** Set by the link callback; the supervisor task runs the link-up hook when it sees it. */
static volatile bool link_up_event = false;
/** Time (ms) the link went down, or the last connection attempt started. */
static volatile uint32_t link_down_since_ms = 0;

/** True while we are in the process of reconnecting (sta_disable + sta_enable). */
static volatile bool reconnecting = false;

static void (*link_up_hook)(void) = NULL;
static TaskHandle_t supervisor_task = NULL;

/** 10 s repeating timer: triggers one status burst (1 or 3 blinks). */
static TimerHandle_t led_status_timer = NULL;
/** One-shot step timer for each on/off half-cycle of a blink. */
static TimerHandle_t led_step_timer = NULL;
/** Current step in burst (0..led_step_total-1). Even = LED on, odd = LED off. */
static int led_step = 0;
/** Total steps this burst: 2 = 1 blink, 6 = 3 blinks. */
static int led_step_total = 0;

static void led_step_timer_cb(TimerHandle_t t)
{
    (void)t;
    gpio_set_level(USER_LED_GPIO, (led_step & 1) ? 1 : 0);
    led_step++;
    if (led_step < led_step_total && led_step_timer != NULL) {
        xTimerChangePeriod(led_step_timer, pdMS_TO_TICKS(LED_BLINK_STEP_MS), 0);
        xTimerStart(led_step_timer, 0);
    }
}

static void led_status_timer_cb(TimerHandle_t t)
{
    (void)t;
    led_step = 0;
    led_step_total = link_up ? 2 : 6;   /* 1 blink or 3 blinks */
    if (led_step_timer != NULL) {
        xTimerChangePeriod(led_step_timer, pdMS_TO_TICKS(LED_BLINK_STEP_MS), 0);
        xTimerStart(led_step_timer, 0);
    }
}

int32_t get_halow_rssi(void)
{
    return (int32_t)last_rssi;
}

bool halow_link_is_up(void)
{
    return link_up;
}

void app_wlan_set_link_up_hook(void (*hook)(void))
{
    link_up_hook = hook;
}

/**
 * WLAN station status callback, invoked when WLAN STA state changes.
 *
 * @param sta_state  The new STA state.
 */
static void sta_status_callback(enum mmwlan_sta_state sta_state)
{
    switch (sta_state)
    {
    case MMWLAN_STA_DISABLED:
        printf("WLAN STA disabled\n");
        break;

    case MMWLAN_STA_CONNECTING:
        printf("WLAN STA connecting\n");
        break;

    case MMWLAN_STA_CONNECTED:
        printf("WLAN STA connected\n");
        break;
    }
}

/**
 * Scan result callback used while connecting: logs every HaLow network heard, which makes it
 * easy to tell "AP not in range / wrong channel" apart from "AP found but join failed".
 */
static void sta_scan_rx_callback(const struct mmwlan_scan_result *result, void *arg)
{
    (void)arg;
    char ssid[33];
    uint8_t len = result->ssid_len < 32 ? result->ssid_len : 32;
    memcpy(ssid, result->ssid, len);
    ssid[len] = '\0';
    printf("HaLow scan: '%s' %02x:%02x:%02x:%02x:%02x:%02x RSSI %d dBm, %lu.%01lu MHz, %u MHz wide\n",
           ssid, result->bssid[0], result->bssid[1], result->bssid[2], result->bssid[3],
           result->bssid[4], result->bssid[5], result->rssi,
           (unsigned long)(result->channel_freq_hz / 1000000),
           (unsigned long)(result->channel_freq_hz % 1000000 / 100000), result->op_bw_mhz);
}

/**
 * Attempt HaLow reconnection: disable STA then re-enable with current config.
 * Runs in the supervisor task, never in a callback or the timer service task, because the
 * mmwlan calls block.
 */
static void do_halow_reconnect(void)
{
    enum mmwlan_status status;
    struct mmwlan_sta_args sta_args = MMWLAN_STA_ARGS_INIT;

    reconnecting = true;

    status = mmwlan_sta_disable();
    if (status != MMWLAN_SUCCESS)
    {
        printf("HaLow reconnect: sta_disable failed (%d), will retry later\n", (int)status);
        reconnecting = false;
        return;
    }

    load_mmwlan_sta_args(&sta_args);
    load_mmwlan_settings();
    sta_args.scan_rx_cb = sta_scan_rx_callback;

    printf("HaLow reconnect: attempting to reconnect to %s ...\n", sta_args.ssid);
    status = mmwlan_sta_enable(&sta_args, sta_status_callback);
    if (status != MMWLAN_SUCCESS)
    {
        printf("HaLow reconnect: sta_enable failed (%d), will retry later\n", (int)status);
        reconnecting = false;
    }
}

/**
 * Link status callback
 *
 * @param link_status   Current link status info.
 */
static void link_status_callback(const struct mmipal_link_status *link_status)
{
    uint32_t time_ms = mmosal_get_time_ms();
    if (link_status->link_state == MMIPAL_LINK_UP)
    {
        if (reconnecting)
        {
            printf("HaLow reconnected. Time: %lu ms, ", time_ms);
            reconnecting = false;
        }
        else
        {
            printf("Link is up. Time: %lu ms, ", time_ms);
        }
        printf("IP: %s, ", link_status->ip_addr);
        printf("Netmask: %s, ", link_status->netmask);
        printf("Gateway: %s\n", link_status->gateway);

        link_up = true;
        link_up_event = true;
        mmosal_semb_give(link_established);
    }
    else
    {
        if (link_up)
        {
            link_down_since_ms = time_ms;
        }
        link_up = false;
        printf("HaLow link down. Time: %lu ms\n", time_ms);
    }

    if (supervisor_task != NULL)
    {
        xTaskNotifyGive(supervisor_task);
    }
}

/**
 * Supervisor task: reconnects HaLow with backoff while the link is down, samples RSSI and runs
 * the link-up hook. Wakes once a second, or immediately on a link change.
 */
static void halow_supervisor(void *arg)
{
    (void)arg;
    uint32_t retry_delay_ms = HALOW_FIRST_CONNECT_TIMEOUT_MS;
    uint32_t last_rssi_ms = 0;
    bool was_up = false;

    for (;;)
    {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        uint32_t now = mmosal_get_time_ms();

        if (link_up_event)
        {
            link_up_event = false;
            if (link_up_hook != NULL)
            {
                link_up_hook();
            }
        }

        if (link_up)
        {
            was_up = true;
        }
        else
        {
            if (was_up)
            {
                /* Link just dropped: first retry quickly, then back off */
                was_up = false;
                retry_delay_ms = HALOW_RECONNECT_DELAY_MS;
                printf("HaLow reconnect in %u s\n", (unsigned)(retry_delay_ms / 1000));
            }
            if (now - link_down_since_ms >= retry_delay_ms)
            {
                do_halow_reconnect();
                link_down_since_ms = mmosal_get_time_ms();
                retry_delay_ms *= 2;
                if (retry_delay_ms < HALOW_RETRY_MIN_MS)
                {
                    retry_delay_ms = HALOW_RETRY_MIN_MS;
                }
                if (retry_delay_ms > HALOW_RETRY_MAX_MS)
                {
                    retry_delay_ms = HALOW_RETRY_MAX_MS;
                }
            }
        }

        if (now - last_rssi_ms >= RSSI_INTERVAL_MS)
        {
            last_rssi_ms = now;
            int32_t r = link_up ? mmwlan_get_rssi() : (int32_t)INT32_MIN;
            last_rssi = r;
            if (r == (int32_t)INT32_MIN)
            {
                printf("HaLow RSSI: (no link)\n");
            }
            else
            {
                printf("HaLow RSSI: %ld dBm\n", (long)r);
            }
        }
    }
}

/** Factory reset: hold the BOOT button for RESET_BUTTON_HOLD_MS while the device is running.
 *  (Holding it during power-up enters the ROM bootloader instead.) */
static void reset_button_task(void *arg)
{
    (void)arg;
    uint32_t held_ms = 0;

    for (;;)
    {
        vTaskDelay(pdMS_TO_TICKS(RESET_BUTTON_POLL_MS));
        if (gpio_get_level(RESET_BUTTON_GPIO) != 0)
        {
            held_ms = 0;
            continue;
        }
        held_ms += RESET_BUTTON_POLL_MS;
        if (held_ms == 1000)
        {
            printf("BOOT button held: keep holding for factory reset...\n");
        }
        if (held_ms >= RESET_BUTTON_HOLD_MS)
        {
            printf("Factory reset: erasing settings and rebooting\n");
            if (led_status_timer != NULL)
            {
                xTimerStop(led_status_timer, 0);
            }
            if (led_step_timer != NULL)
            {
                xTimerStop(led_step_timer, 0);
            }
            gpio_set_level(USER_LED_GPIO, 0);   /* solid on */
            settings_factory_reset();
            vTaskDelay(pdMS_TO_TICKS(1000));
            esp_restart();
        }
    }
}

void app_wlan_init(void)
{
    enum mmwlan_status status;
    struct mmwlan_version version;

    /* Ensure we don't call twice */
    MMOSAL_ASSERT(link_established == NULL);
    link_established = mmosal_semb_create("link_established");

    /* Initialize Morse subsystems, note that they must be called in this order. */
    mmhal_init();
    mmwlan_init();

    mmwlan_set_channel_list(load_channel_list());

    /* Load IP stack settings from config store, or use defaults if no entry found in
     * config store. */
    struct mmipal_init_args mmipal_init_args = MMIPAL_INIT_ARGS_DEFAULT;
    load_mmipal_init_args(&mmipal_init_args);

    /* Initialize IP stack. */
    if (mmipal_init(&mmipal_init_args) != MMIPAL_SUCCESS)
    {
        printf("Error initializing network interface.\n");
        MMOSAL_ASSERT(false);
    }

    mmipal_set_link_status_callback(link_status_callback);

    /* User LED: status once every 10 s — 1 blink = connected, 3 blinks = disconnected */
    gpio_reset_pin(USER_LED_GPIO);
    gpio_set_direction(USER_LED_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(USER_LED_GPIO, 1);
    led_status_timer = xTimerCreate("led_status", pdMS_TO_TICKS(LED_STATUS_INTERVAL_MS),
                                    pdTRUE, NULL, led_status_timer_cb);
    led_step_timer = xTimerCreate("led_step", pdMS_TO_TICKS(LED_BLINK_STEP_MS),
                                 pdFALSE, NULL, led_step_timer_cb);
    if (led_status_timer != NULL) {
        xTimerStart(led_status_timer, 0);
    }

    /* Factory-reset button */
    gpio_reset_pin(RESET_BUTTON_GPIO);
    gpio_set_direction(RESET_BUTTON_GPIO, GPIO_MODE_INPUT);
    gpio_set_pull_mode(RESET_BUTTON_GPIO, GPIO_PULLUP_ONLY);
    if (xTaskCreate(reset_button_task, "reset_btn", 3072, NULL, 2, NULL) != pdPASS)
    {
        printf("Warning: could not create factory-reset button task\n");
    }

    status = mmwlan_get_version(&version);
    MMOSAL_ASSERT(status == MMWLAN_SUCCESS);
    printf("Morse firmware version %s, morselib version %s, Morse chip ID 0x%lx\n\n",
           version.morse_fw_version, version.morselib_version, version.morse_chip_id);
}

void app_wlan_start(void)
{
    enum mmwlan_status status;

    /* Load Wi-Fi settings from config store */
    struct mmwlan_sta_args sta_args = MMWLAN_STA_ARGS_INIT;
    load_mmwlan_sta_args(&sta_args);
    load_mmwlan_settings();
    sta_args.scan_rx_cb = sta_scan_rx_callback;

    printf("Attempting to connect to %s\n", sta_args.ssid);
    printf("This may take some time (~30 seconds)\n");

    link_down_since_ms = mmosal_get_time_ms();
    status = mmwlan_sta_enable(&sta_args, sta_status_callback);
    if (status != MMWLAN_SUCCESS)
    {
        /* Not fatal: the supervisor retries, and the AP / web UI stay available */
        printf("mmwlan_sta_enable failed (%d), will retry\n", (int)status);
    }

    if (supervisor_task == NULL &&
        xTaskCreate(halow_supervisor, "halow_sup", SUPERVISOR_STACK_SIZE, NULL,
                    SUPERVISOR_PRIORITY, &supervisor_task) != pdPASS)
    {
        printf("Warning: could not create HaLow supervisor task (no auto-reconnect)\n");
        supervisor_task = NULL;
    }
}

bool app_wlan_wait_link(uint32_t timeout_ms)
{
    if (link_up)
    {
        return true;
    }
    return mmosal_semb_wait(link_established, timeout_ms) || link_up;
}

void app_wlan_stop(void)
{
    /* Shutdown wlan interface */
    mmwlan_shutdown();
}

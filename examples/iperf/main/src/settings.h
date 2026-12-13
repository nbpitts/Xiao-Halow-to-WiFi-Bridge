/*
 * Copyright 2023 Morse Micro
 * SPDX-License-Identifier: Apache-2.0
 *
 * NVS-backed settings for HaLow STA and 2.4GHz AP. Used by loadconfig, nat_router, and web UI.
 *
 * Settings are loaded once at boot into an in-RAM copy. settings_load() returns a copy of it and
 * settings_save() validates, writes NVS and updates it. Every value read from NVS is validated, so
 * a bad stored value falls back to its default instead of crashing the device at boot.
 */

#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdbool.h>
#include <stdint.h>

#define SETTINGS_NS           "bridge"
#define SETTINGS_MAX_SSID     33    /* 32 chars + NUL */
#define SETTINGS_MAX_PASS     64    /* 63 chars + NUL */
#define SETTINGS_MAX_COUNTRY  3     /* 2 chars + NUL */
#define SETTINGS_MAX_IP       16    /* "255.255.255.255" + NUL */

/** Web UI language: 0=English, 1=Spanish, 2=Chinese. */
#define LANG_EN              0
#define LANG_ES              1
#define LANG_ZH              2

/** 2.4 GHz AP security mode. */
#define AP_SEC_WPA2          0
#define AP_SEC_WPA2_WPA3     1

/** Valid ranges for the 2.4 GHz AP. Channels 12-13 are not allowed everywhere, so stay at 1-11. */
#define AP_CHANNEL_MIN       1
#define AP_CHANNEL_MAX       11
#define AP_MAX_CONN_MIN      1
#define AP_MAX_CONN_MAX      8

typedef struct {
    char halow_ssid[SETTINGS_MAX_SSID];
    char halow_pass[SETTINGS_MAX_PASS];
    char ap_ssid[SETTINGS_MAX_SSID];
    char ap_pass[SETTINGS_MAX_PASS];
    char country[SETTINGS_MAX_COUNTRY];
    char dns_upstream[SETTINGS_MAX_IP];   /* empty = use DNS server from HaLow DHCP */
    char admin_pass[SETTINGS_MAX_PASS];   /* empty = web UI has no password */
    uint8_t ap_channel;
    uint8_t ap_max_conn;
    uint8_t ap_security;     /* AP_SEC_* */
    uint8_t lang;            /* LANG_* */
} bridge_settings_t;

/** Settings fields, used to report which field failed validation. */
typedef enum {
    SETTING_OK = 0,
    SETTING_HALOW_SSID,
    SETTING_HALOW_PASS,
    SETTING_AP_SSID,
    SETTING_AP_PASS,
    SETTING_COUNTRY,
    SETTING_DNS,
    SETTING_ADMIN_PASS,
    SETTING_AP_CHANNEL,
    SETTING_AP_MAX_CONN,
    SETTING_AP_SECURITY,
    SETTING_LANG,
} setting_field_t;

/**
 * Initialize NVS and load settings into RAM (call once at boot before any load/save).
 */
void settings_init(void);

/**
 * Copy the current settings into @p out. Always returns valid values (defaults where NVS has
 * nothing or something invalid).
 */
void settings_load(bridge_settings_t *out);

/** Fill @p out with the built-in defaults (from bridge_secrets.h if present). */
void settings_get_defaults(bridge_settings_t *out);

/**
 * Check every field of @p s. Returns SETTING_OK, or the first field that is invalid.
 */
setting_field_t settings_validate(const bridge_settings_t *s);

/**
 * Validate and save settings to NVS. Returns SETTING_OK on success, the invalid field if
 * validation failed, or -1 if writing NVS failed.
 */
int settings_save(const bridge_settings_t *s);

/** Erase all saved settings (factory reset). Defaults apply after reboot. */
void settings_factory_reset(void);

#endif /* SETTINGS_H */

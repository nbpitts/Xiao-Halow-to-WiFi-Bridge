/*
 * Copyright 2021-2023 Morse Micro
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Morse Micro load configuration helper
 *
 * This file contains helper routines to load commonly used configuration settings
 * such as SSID, password, IP address settings and country code from the config store.
 * If a particular setting is not found, defaults are used.  It is safe to call these
 * functions if none of the settings are available in config store.
 */

#include "mmwlan.h"
#include "mmipal.h"
#include "mmosal.h"
#include "mm_app_loadconfig.h"
#include "mmwlan_regdb.def"
#include "settings.h"
#include <string.h>


/* The country code now comes from settings (web UI / NVS); see settings.c for its default. */

/* Default security type  */
#ifndef SECURITY_TYPE
/** Security type (@see mmwlan_security_type). */
#define SECURITY_TYPE                   MMWLAN_SAE
#endif

/* Configure the STA to use DHCP, this overrides any static configuration.
 * If the @c ip.dhcp_enabled is set in the config store that will take priority */
#define ENABLE_DHCP                     (1)

/* Static Network configuration */
#ifndef STATIC_LOCAL_IP
/** Statically configured IP address (if ENABLE_DHCP is not set). */
#define STATIC_LOCAL_IP                 "192.168.1.2"
#endif
#ifndef STATIC_GATEWAY
/** Statically configured gateway address (if ENABLE_DHCP is not set). */
#define STATIC_GATEWAY                  "192.168.1.1"
#endif
#ifndef STATIC_NETMASK
/** Statically configured netmask (if ENABLE_DHCP is not set). */
#define STATIC_NETMASK                  "255.255.255.0"
#endif

/* Static Network configuration */
#ifndef STATIC_LOCAL_IP6
/** Statically configured IP address (if ENABLE_AUTOCONFIG is not set). */
#define STATIC_LOCAL_IP6                 "FE80::2"
#endif



void load_mmipal_init_args(struct mmipal_init_args *args)
{
    /* Load default static IP in case we don't find the key */
    (void)mmosal_safer_strcpy(args->ip_addr, STATIC_LOCAL_IP, sizeof(args->ip_addr));

    /* Load default netmask in case we don't find the key */
    (void)mmosal_safer_strcpy(args->netmask, STATIC_NETMASK, sizeof(args->netmask));

    /* Load default gateway in case we don't find the key */
    (void)mmosal_safer_strcpy(args->gateway_addr, STATIC_GATEWAY, sizeof(args->gateway_addr));

#ifdef ENABLE_DHCP
    args->mode = MMIPAL_DHCP;
#else
    args->mode = MMIPAL_STATIC;
#endif

    if (args->mode == MMIPAL_DHCP)
    {
        printf("Initialize IPv4 using DHCP...\n");
    }
    else if (args->mode == MMIPAL_DHCP_OFFLOAD)
    {
        printf("Initialize IPv4 using DHCP offload...\n");
    }
    else
    {
        printf("Initialize IPv4 with static IP: %s...\n", args->ip_addr);
    }

    /* Load default static IPv6 in case we don't find the key */
    (void)mmosal_safer_strcpy(args->ip6_addr, STATIC_LOCAL_IP6, sizeof(args->ip6_addr));

    /* We set this as the by default IPv6 is set to disabled in @ref MMIPAL_INIT_ARGS_DEFAULT */
    args->ip6_mode = MMIPAL_IP6_AUTOCONFIG;

    if (args->ip6_mode == MMIPAL_IP6_AUTOCONFIG)
    {
        printf("Initialize IPv6 using Autoconfig...\n");
    }
    else
    {
        printf("Initialize IPv6 with static IP %s\n", args->ip6_addr);
    }
}

bool country_code_is_valid(const char *country_code)
{
    if (country_code == NULL || strlen(country_code) != 2)
    {
        return false;
    }
    return mmwlan_lookup_regulatory_domain(get_regulatory_db(), country_code) != NULL;
}

const struct mmwlan_s1g_channel_list* load_channel_list(void)
{
    const struct mmwlan_s1g_channel_list *channel_list;
    bridge_settings_t s;
    settings_load(&s);

    /* settings_load() only returns country codes that exist in the regulatory database */
    channel_list = mmwlan_lookup_regulatory_domain(get_regulatory_db(), s.country);
    if (channel_list == NULL)
    {
        printf("Regulatory domain %s not found, falling back to US\n", s.country);
        channel_list = mmwlan_lookup_regulatory_domain(get_regulatory_db(), "US");
    }
    MMOSAL_ASSERT(channel_list != NULL);
    return channel_list;
}

void load_mmwlan_sta_args(struct mmwlan_sta_args *sta_config)
{
    bridge_settings_t s;
    settings_load(&s);

    (void)mmosal_safer_strcpy((char *)sta_config->ssid, s.halow_ssid, sizeof(sta_config->ssid));
    sta_config->ssid_len = strlen((char *)sta_config->ssid);

    (void)mmosal_safer_strcpy(sta_config->passphrase, s.halow_pass, sizeof(sta_config->passphrase));
    sta_config->passphrase_len = strlen(sta_config->passphrase);

    sta_config->security_type = SECURITY_TYPE;
}

void load_mmwlan_settings(void)
{
    /* A bridge is always powered and forwards traffic for other devices: never doze. With power
     * save on, frames the AP sends while the STA sleeps (ARP, replies to clients) can be lost. */
    enum mmwlan_status status = mmwlan_set_power_save_mode(MMWLAN_PS_DISABLED);
    if (status != MMWLAN_SUCCESS)
    {
        printf("Could not disable HaLow power save (%d)\n", (int)status);
    }
}

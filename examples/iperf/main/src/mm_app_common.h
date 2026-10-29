/*
 * Copyright 2023 Morse Micro
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/**
 * @file
 * Morse Micro application helper routines for initializing/de-initializing the Wireless LAN
 * interface and IP configuration.
 *
 * @section APP_COMMON_API Application helper routines for Wireless LAN interface
 *
 * This file contains routines for loading the required WLAN and IP parameters (e.g., SSID,
 * password, and IP address) from the @ref MMCONFIG, initializing the WLAN
 * interface and network stack.
 *
 * Parameters of interest are listed in the table below. These can be set in the `config.hjson`
 * file for your project and then programmed to the config store either using the Platform IO
 * UI or through the command line. See the config.hjson for advanced parameters.
 *
 * | Parameter Name      | Description                                                           |
 * | ------------------- | --------------------------------------------------------------------- |
 * | `wlan.country_code` | 2 character country code specifying the regulatory domain to use      |
 * | `wlan.ssid`         | The SSID of the network                                               |
 * | `wlan.security`     | Security type of the network (`sae`, `owe`, or `open`)                |
 * | `wlan.password`     | The password of your network if security type is `sae`                |
 * | `ip.dhcp_enabled`   | For static IPv4 addresses set to `false`, for IPv4 DHCP set to `true` |
 * | `ip.ip_addr`        | IPv4 address to use if `ip.dhcp_enabled` is false                     |
 * | `ip.netmask`        | IPv4 Netmask to use if `ip.dhcp_enabled` is false                     |
 * | `ip.gateway`        | IP address of gateway to use if `ip.dhcp_enabled` is false            |
 * | `ip6.ip_addr`       | IPv6 address to use if `ip6.autoconfig` is false                      |
 * | `ip6.autoconfig`    | For IPv6 static address set to false, for IPv6 autoconfig set to true |
 *
 * To set the parameters in config store from the command line, follow the
 * @ref MMCONFIG_PROGRAMMING instructions.
 */

/**
 * Returns the last sampled HaLow RSSI (dBm), or INT32_MIN if unknown.
 * Updated every 15 seconds by the HaLow supervisor task.
 */
int32_t get_halow_rssi(void);

/** Returns true while the HaLow link is up (associated and has an IP address). */
bool halow_link_is_up(void);

/**
 * Register a function called from the HaLow supervisor task (not from a callback context) each
 * time the HaLow link comes up. Used to fix routing and update the DNS upstream.
 */
void app_wlan_set_link_up_hook(void (*hook)(void));

/**
 * Initializes the WLAN interface and IP stack, the status LED and the factory-reset button.
 *
 * @warning This must be called only once.
 */
void app_wlan_init(void);

/**
 * Starts connecting to the HaLow AP and returns immediately. A supervisor task keeps retrying
 * (with backoff) whenever the link is down, so this never blocks the 2.4 GHz AP or web UI.
 */
void app_wlan_start(void);

/**
 * Waits for the HaLow link to come up.
 *
 * @param timeout_ms  Maximum time to wait, or UINT32_MAX to wait forever.
 * @return true if the link is up.
 */
bool app_wlan_wait_link(uint32_t timeout_ms);

/**
 * Disconnects from Wi-Fi and de-initializes the WLAN interface.
 */
void app_wlan_stop(void);

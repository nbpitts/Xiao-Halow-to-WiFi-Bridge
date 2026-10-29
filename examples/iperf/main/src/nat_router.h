/*
 * Copyright 2023 Morse Micro
 * SPDX-License-Identifier: Apache-2.0
 *
 * 2.4 GHz AP with NAPT to the HaLow network.
 */

#pragma once

/** Start the 2.4 GHz AP, NAPT, DNS forwarder and web config server. Call after app_wlan_init(). */
void start_2ghz_ap(void);

/** Re-check routing and DNS upstream after the HaLow link comes up. */
void nat_router_on_halow_link_up(void);

/** Number of clients connected to the 2.4 GHz AP, or -1 if unknown. */
int nat_router_client_count(void);

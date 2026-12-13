/*
 * Copyright 2023 Morse Micro
 * SPDX-License-Identifier: Apache-2.0
 *
 * DNS forwarder: listen on UDP 53, forward to upstream. Clients use 192.168.4.1
 * as DNS (no NAPT needed for DNS). Call once after AP is up.
 */

#ifndef DNS_FORWARDER_H
#define DNS_FORWARDER_H

/** Start the DNS forwarder (0.0.0.0:53 -> upstream). Safe to call more than once. */
void dns_forwarder_start(void);

/**
 * Set (or change) the upstream DNS server, e.g. "8.8.8.8" or the HaLow router's address.
 * May be called at any time from any task; queries are dropped until an upstream is set.
 */
void dns_forwarder_set_upstream(const char *upstream_ip);

#endif /* DNS_FORWARDER_H */

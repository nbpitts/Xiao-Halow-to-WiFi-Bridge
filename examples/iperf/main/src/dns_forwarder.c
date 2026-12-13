/*
 * Copyright 2023 Morse Micro
 * SPDX-License-Identifier: Apache-2.0
 *
 * DNS forwarder: listen on UDP 53, forward queries to upstream, return replies to client.
 * Clients use 192.168.4.1 as DNS so traffic stays local; only Xiao->upstream uses HaLow.
 * Positive answers are cached (honouring their TTL) to reduce repeat lookups over the slow
 * HaLow link.
 *
 * Queries go upstream from a separate, connected socket with a fresh random transaction ID, so
 * only the upstream server can answer, clients with clashing IDs do not get each other's answers,
 * and a reply is only accepted if its question matches the one that was asked.
 */

#include <string.h>
#include <ctype.h>
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "dns_forwarder.h"

static const char *TAG = "DNS_FWD";

#define DNS_PORT             53
#define DNS_HDR_LEN          12
#define DNS_RX_MAX           1500    /* EDNS replies can exceed 512 bytes */
#define DNS_MAX_QUESTION     (255 + 4)
#define CACHE_MAX_PAYLOAD    512
#define PENDING_MAX          16
#define PENDING_TIMEOUT_MS   5000
#define CACHE_ENTRIES        16
#define CACHE_MIN_TTL_SEC    10
#define CACHE_MAX_TTL_SEC    300

#define DNS_FLAG_QR          0x8000
#define DNS_FLAG_TC          0x0200
#define DNS_RCODE_MASK       0x000F

typedef struct {
    bool     used;
    uint16_t client_txid;
    uint16_t upstream_txid;
    struct sockaddr_in client;
    int64_t  sent_ms;
    uint16_t qlen;
    uint8_t  question[DNS_MAX_QUESTION];
} pending_t;

typedef struct {
    int64_t  expire_ms;
    uint16_t len;           /* 0 = empty */
    uint16_t qlen;          /* question starts at payload + DNS_HDR_LEN */
    uint8_t  payload[CACHE_MAX_PAYLOAD];
} cache_entry_t;

static pending_t s_pending[PENDING_MAX];
static cache_entry_t s_cache[CACHE_ENTRIES];
static uint8_t s_buf[DNS_RX_MAX];
static TaskHandle_t s_task = NULL;

/** Upstream server (network byte order), set from any task; 0 = none yet. */
static volatile uint32_t s_upstream_addr = 0;
static volatile bool s_upstream_changed = false;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void wr32(uint8_t *p, uint32_t v)
{
    wr16(p, (uint16_t)(v >> 16));
    wr16(p + 2, (uint16_t)v);
}

/** Length of the single question section (name + type + class), or 0 if malformed/unsupported. */
static int question_len(const uint8_t *buf, int len)
{
    if (len < DNS_HDR_LEN + 5 || rd16(buf + 4) != 1) {
        return 0;
    }
    int i = DNS_HDR_LEN;
    for (;;) {
        if (i >= len) {
            return 0;
        }
        uint8_t l = buf[i++];
        if (l == 0) {
            break;
        }
        if (l > 63) {
            return 0;   /* compression is not valid in a query's question */
        }
        i += l;
    }
    i += 4;
    if (i > len || i - DNS_HDR_LEN > DNS_MAX_QUESTION) {
        return 0;
    }
    return i - DNS_HDR_LEN;
}

/** Compare two questions; the name is compared case-insensitively, type and class exactly. */
static bool question_equal(const uint8_t *a, int alen, const uint8_t *b, int blen)
{
    if (alen != blen) {
        return false;
    }
    for (int i = 0; i < alen - 4; i++) {
        if (tolower(a[i]) != tolower(b[i])) {
            return false;
        }
    }
    return memcmp(a + alen - 4, b + blen - 4, 4) == 0;
}

/** Return offset just past a (possibly compressed) name at @p i, or -1. */
static int skip_name(const uint8_t *buf, int len, int i)
{
    while (i < len) {
        uint8_t l = buf[i];
        if (l == 0) {
            return i + 1;
        }
        if ((l & 0xC0) == 0xC0) {
            return (i + 2 <= len) ? i + 2 : -1;
        }
        if (l & 0xC0) {
            return -1;
        }
        i += 1 + l;
    }
    return -1;
}

/**
 * Walk the answer section of a response. Returns the smallest TTL (seconds), or -1 if the
 * response should not be cached (error, truncated, no answers, malformed). If @p set_ttl is
 * non-zero, every answer TTL is overwritten with it (used when serving from cache).
 */
static int answers_ttl(uint8_t *buf, int len, int qlen, uint32_t set_ttl)
{
    uint16_t flags = rd16(buf + 2);
    uint16_t ancount = rd16(buf + 6);
    if ((flags & DNS_FLAG_TC) || (flags & DNS_RCODE_MASK) != 0 || ancount == 0) {
        return -1;
    }
    int i = DNS_HDR_LEN + qlen;
    uint32_t min_ttl = UINT32_MAX;
    for (uint16_t n = 0; n < ancount; n++) {
        i = skip_name(buf, len, i);
        if (i < 0 || i + 10 > len) {
            return -1;
        }
        uint32_t ttl = rd32(buf + i + 4);
        if (set_ttl) {
            wr32(buf + i + 4, set_ttl);
        }
        if (ttl < min_ttl) {
            min_ttl = ttl;
        }
        i += 10 + rd16(buf + i + 8);
        if (i > len) {
            return -1;
        }
    }
    if (min_ttl < CACHE_MIN_TTL_SEC) {
        min_ttl = CACHE_MIN_TTL_SEC;
    }
    if (min_ttl > CACHE_MAX_TTL_SEC) {
        min_ttl = CACHE_MAX_TTL_SEC;
    }
    return (int)min_ttl;
}

static cache_entry_t *cache_lookup(const uint8_t *question, int qlen, int64_t now)
{
    for (int i = 0; i < CACHE_ENTRIES; i++) {
        cache_entry_t *ce = &s_cache[i];
        if (ce->len > 0 && ce->expire_ms > now &&
            question_equal(ce->payload + DNS_HDR_LEN, ce->qlen, question, qlen)) {
            return ce;
        }
    }
    return NULL;
}

static void cache_store(const uint8_t *payload, int len, int qlen, int ttl_sec, int64_t now)
{
    if (len > CACHE_MAX_PAYLOAD) {
        return;
    }
    /* Replace an existing entry for this question, else the one expiring soonest */
    int slot = 0;
    for (int i = 0; i < CACHE_ENTRIES; i++) {
        cache_entry_t *ce = &s_cache[i];
        if (ce->len > 0 &&
            question_equal(ce->payload + DNS_HDR_LEN, ce->qlen, payload + DNS_HDR_LEN, qlen)) {
            slot = i;
            break;
        }
        if (ce->len == 0 || ce->expire_ms < s_cache[slot].expire_ms) {
            slot = i;
        }
    }
    cache_entry_t *ce = &s_cache[slot];
    ce->expire_ms = now + (int64_t)ttl_sec * 1000;
    ce->len = (uint16_t)len;
    ce->qlen = (uint16_t)qlen;
    memcpy(ce->payload, payload, len);
}

/** Get a free pending slot: an unused one, else the oldest (its client will retry). */
static pending_t *pending_alloc(void)
{
    pending_t *oldest = &s_pending[0];
    for (int i = 0; i < PENDING_MAX; i++) {
        if (!s_pending[i].used) {
            return &s_pending[i];
        }
        if (s_pending[i].sent_ms < oldest->sent_ms) {
            oldest = &s_pending[i];
        }
    }
    return oldest;
}

static bool upstream_txid_in_use(uint16_t txid)
{
    for (int i = 0; i < PENDING_MAX; i++) {
        if (s_pending[i].used && s_pending[i].upstream_txid == txid) {
            return true;
        }
    }
    return false;
}

static void pending_expire(int64_t now)
{
    for (int i = 0; i < PENDING_MAX; i++) {
        if (s_pending[i].used && now - s_pending[i].sent_ms > PENDING_TIMEOUT_MS) {
            s_pending[i].used = false;
        }
    }
}

static int open_udp_socket(uint32_t bind_addr, uint16_t port)
{
    int sock = lwip_socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        return -1;
    }
    int opt = 1;
    lwip_setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr = { 0 };
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = bind_addr;
    if (lwip_bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        lwip_close(sock);
        return -1;
    }
    return sock;
}

/** Connect the upstream socket to the current upstream server (filters replies by source). */
static bool connect_upstream(int sock)
{
    uint32_t addr = s_upstream_addr;
    s_upstream_changed = false;
    memset(s_pending, 0, sizeof(s_pending));
    if (addr == 0) {
        return false;
    }
    struct sockaddr_in up = { 0 };
    up.sin_family = AF_INET;
    up.sin_port = htons(DNS_PORT);
    up.sin_addr.s_addr = addr;
    if (lwip_connect(sock, (struct sockaddr *)&up, sizeof(up)) != 0) {
        ESP_LOGW(TAG, "connect to upstream failed");
        return false;
    }
    ESP_LOGI(TAG, "Upstream DNS server: %s", inet_ntoa(up.sin_addr));
    return true;
}

/** Handle a query from an AP client. */
static void handle_client_query(int client_sock, int upstream_sock, bool upstream_ok,
                                int n, const struct sockaddr_in *from, int64_t now)
{
    if ((rd16(s_buf + 2) & DNS_FLAG_QR) != 0) {
        return;   /* not a query */
    }
    int qlen = question_len(s_buf, n);
    if (qlen <= 0) {
        return;
    }
    uint16_t client_txid = rd16(s_buf);

    cache_entry_t *ce = cache_lookup(s_buf + DNS_HDR_LEN, qlen, now);
    if (ce != NULL) {
        /* Serve from cache with the client's txid and the remaining TTL */
        uint32_t remaining = (uint32_t)((ce->expire_ms - now + 999) / 1000);
        memcpy(s_buf, ce->payload, ce->len);
        wr16(s_buf, client_txid);
        answers_ttl(s_buf, ce->len, ce->qlen, remaining ? remaining : 1);
        lwip_sendto(client_sock, s_buf, ce->len, 0, (const struct sockaddr *)from, sizeof(*from));
        return;
    }

    if (!upstream_ok) {
        return;   /* no upstream yet; client will retry */
    }

    pending_t *p = pending_alloc();
    uint16_t txid;
    do {
        txid = (uint16_t)esp_random();
    } while (upstream_txid_in_use(txid));
    p->used = true;
    p->client_txid = client_txid;
    p->upstream_txid = txid;
    p->client = *from;
    p->sent_ms = now;
    p->qlen = (uint16_t)qlen;
    memcpy(p->question, s_buf + DNS_HDR_LEN, qlen);

    wr16(s_buf, txid);
    if (lwip_send(upstream_sock, s_buf, n, 0) < 0) {
        p->used = false;
    }
}

/** Handle a reply from the upstream server. */
static void handle_upstream_reply(int client_sock, int n, int64_t now)
{
    if (n < DNS_HDR_LEN || (rd16(s_buf + 2) & DNS_FLAG_QR) == 0) {
        return;
    }
    uint16_t txid = rd16(s_buf);
    int qlen = question_len(s_buf, n);
    for (int i = 0; i < PENDING_MAX; i++) {
        pending_t *p = &s_pending[i];
        if (!p->used || p->upstream_txid != txid) {
            continue;
        }
        if (qlen <= 0 || !question_equal(p->question, p->qlen, s_buf + DNS_HDR_LEN, qlen)) {
            return;   /* question mismatch: ignore (keep waiting for the real reply) */
        }
        p->used = false;
        int ttl = answers_ttl(s_buf, n, qlen, 0);
        if (ttl > 0) {
            cache_store(s_buf, n, qlen, ttl, now);
        }
        wr16(s_buf, p->client_txid);
        lwip_sendto(client_sock, s_buf, n, 0, (struct sockaddr *)&p->client, sizeof(p->client));
        return;
    }
}

static void dns_forwarder_task(void *pvParameters)
{
    (void)pvParameters;
    int client_sock, upstream_sock;

    /* Retry until the sockets can be opened (e.g. port briefly in use) */
    for (;;) {
        client_sock = open_udp_socket(INADDR_ANY, DNS_PORT);
        upstream_sock = open_udp_socket(INADDR_ANY, 0);
        if (client_sock >= 0 && upstream_sock >= 0) {
            break;
        }
        ESP_LOGE(TAG, "Could not open DNS sockets, retrying in 5 s");
        if (client_sock >= 0) {
            lwip_close(client_sock);
        }
        if (upstream_sock >= 0) {
            lwip_close(upstream_sock);
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }

    ESP_LOGI(TAG, "DNS forwarder on 0.0.0.0:53 (cache %d entries, TTL %d-%ds)",
             CACHE_ENTRIES, CACHE_MIN_TTL_SEC, CACHE_MAX_TTL_SEC);

    bool upstream_ok = false;
    int maxfd = (client_sock > upstream_sock ? client_sock : upstream_sock) + 1;

    for (;;) {
        if (s_upstream_changed) {
            upstream_ok = connect_upstream(upstream_sock);
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(client_sock, &rfds);
        FD_SET(upstream_sock, &rfds);
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        int ready = lwip_select(maxfd, &rfds, NULL, NULL, &tv);
        int64_t now = now_ms();
        pending_expire(now);
        if (ready <= 0) {
            continue;
        }

        if (FD_ISSET(upstream_sock, &rfds)) {
            int n = lwip_recv(upstream_sock, s_buf, sizeof(s_buf), 0);
            if (n > 0) {
                handle_upstream_reply(client_sock, n, now);
            }
        }
        if (FD_ISSET(client_sock, &rfds)) {
            struct sockaddr_in from;
            socklen_t fromlen = sizeof(from);
            int n = lwip_recvfrom(client_sock, s_buf, sizeof(s_buf), 0,
                                  (struct sockaddr *)&from, &fromlen);
            if (n > 0) {
                handle_client_query(client_sock, upstream_sock, upstream_ok, n, &from, now);
            }
        }
    }
}

void dns_forwarder_set_upstream(const char *upstream_ip)
{
    struct in_addr a;
    if (upstream_ip == NULL || inet_aton(upstream_ip, &a) == 0) {
        ESP_LOGW(TAG, "Invalid upstream DNS address");
        return;
    }
    if (a.s_addr != s_upstream_addr) {
        s_upstream_addr = a.s_addr;
        s_upstream_changed = true;
    }
}

void dns_forwarder_start(void)
{
    if (s_task != NULL) {
        return;
    }
    memset(s_pending, 0, sizeof(s_pending));
    memset(s_cache, 0, sizeof(s_cache));
    if (xTaskCreate(dns_forwarder_task, "dns_fwd", 4096, NULL, 5, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "Could not create DNS forwarder task");
        s_task = NULL;
    }
}

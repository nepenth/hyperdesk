#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_MDNS_SERVICE_TYPE "_hyperdesk._tcp.local"
#define TR_MDNS_MAX_PEERS    32

typedef struct {
    char id[128];
    char name[128];
    char host[256];        /* Preferred connect host (public_host if advertised, else IPv4) */
    char ipv4[64];
    char public_host[256];
    char platform[32];
    char device_type[32];
    uint16_t port;
    bool tls;
} tr_mdns_peer_t;

typedef struct {
    char instance_name[128];
    char host_label[128];   /* Hostname label before .local */
    char id[128];
    char device_type[32];   /* "desktop" or "laptop" */
    char public_host[256];  /* Optional custom hostname (e.g. wildcard TLS domain) */
    char ipv4[64];          /* Primary LAN IPv4 to advertise */
    uint16_t port;
    bool tls;
} tr_mdns_service_t;

typedef struct tr_mdns_advertiser tr_mdns_advertiser_t;

/* Start background mDNS advertiser thread for _hyperdesk._tcp.local. */
tr_mdns_advertiser_t *tr_mdns_advertiser_start(const tr_mdns_service_t *svc);

/* Update advertised service metadata (port, tls, public_host, ipv4) and re-announce. */
void tr_mdns_advertiser_update(tr_mdns_advertiser_t *adv, const tr_mdns_service_t *svc);

/* Send goodbye (TTL=0) and stop background advertiser thread. */
void tr_mdns_advertiser_stop(tr_mdns_advertiser_t *adv);

/* Discover _hyperdesk._tcp.local. peers on LAN for up to timeout_ms (e.g. 600ms).
 * Excludes self_id / self_ipv4 if provided. Returns number of peers written to out. */
size_t tr_mdns_discover(int timeout_ms, const char *self_id, const char *self_ipv4,
                        tr_mdns_peer_t *out, size_t max_out);

/* Low-level packet helpers (exposed for unit testing). */
size_t tr_mdns_build_announce_packet(const tr_mdns_service_t *svc, uint32_t ttl,
                                     uint8_t *buf, size_t cap);
size_t tr_mdns_build_query_packet(uint8_t *buf, size_t cap);
bool tr_mdns_parse_packet(const uint8_t *pkt, size_t pkt_len, const char *src_ip,
                          tr_mdns_peer_t *peers, size_t *peer_count, size_t max_peers);

#ifdef __cplusplus
}
#endif

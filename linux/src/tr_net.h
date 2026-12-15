#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char name[32];
    char address[64];
    char label[96];
    int rank;
} tr_net_iface_t;

/* Enumerate active non-loopback, non-link-local IPv4 interfaces sorted LAN-first, then VPN. */
size_t tr_net_interfaces(tr_net_iface_t *out, size_t max_out);

/* Collect sorted IPv4 address strings. Returns count written. */
size_t tr_net_local_ipv4s(char out[][64], size_t max_out);

/* Strip trailing :port from an HTTP Host authority (handles IPv4, hostname, and [IPv6]:port). */
void tr_net_strip_port(const char *authority, char *out, size_t cap);

/* Resolve best local host IPv4 matching HTTP Host header, client subnet (/24 -> /16), or primary LAN. */
bool tr_net_resolve_host_ip(const char *host_header, const char *client_ip,
                            char *out, size_t cap);

/* Parse RFC 3339 UTC/offset timestamp into Unix epoch seconds (0 on error). */
int64_t tr_parse_rfc3339_utc(const char *s);

#ifdef __cplusplus
}
#endif

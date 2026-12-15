#include "tr_net.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static bool is_excluded_ipv4(uint32_t ip_host) {
    uint8_t a = (uint8_t)((ip_host >> 24) & 0xFFu);
    uint8_t b = (uint8_t)((ip_host >> 16) & 0xFFu);
    if (a == 0 || a == 127) return true;
    if (a == 169 && b == 254) return true;
    if (a == 198 && (b == 18 || b == 19)) return true;
    return false;
}

static bool is_vpn_iface(const char *name) {
    if (!name) return false;
    return strncmp(name, "wg", 2) == 0 ||
           strncmp(name, "tun", 3) == 0 ||
           strncmp(name, "utun", 4) == 0 ||
           strncmp(name, "zt", 2) == 0 ||
           strncmp(name, "tap", 3) == 0 ||
           strncmp(name, "ipsec", 5) == 0 ||
           strncmp(name, "ppp", 3) == 0;
}

static bool is_virtual_bridge(const char *name) {
    if (!name) return false;
    return strncmp(name, "docker", 6) == 0 ||
           strncmp(name, "br-", 3) == 0 ||
           strncmp(name, "veth", 4) == 0 ||
           strncmp(name, "virbr", 5) == 0 ||
           strncmp(name, "cni", 3) == 0 ||
           strncmp(name, "podman", 6) == 0 ||
           strncmp(name, "flannel", 7) == 0;
}

static bool is_physical_lan_iface(const char *name) {
    if (!name) return false;
    return strncmp(name, "en", 2) == 0 ||
           strncmp(name, "eth", 3) == 0 ||
           strncmp(name, "wl", 2) == 0;
}

static void classify_iface(uint32_t ip_host, const char *name, const char **kind_out, int *rank_out) {
    uint8_t a = (uint8_t)((ip_host >> 24) & 0xFFu);
    uint8_t b = (uint8_t)((ip_host >> 16) & 0xFFu);

    if (is_vpn_iface(name)) {
        *kind_out = "VPN";
        *rank_out = 2;
        return;
    }
    if (is_virtual_bridge(name)) {
        *kind_out = name;
        *rank_out = 5;
        return;
    }
    if (a == 192 && b == 168) {
        *kind_out = "LAN";
        *rank_out = is_physical_lan_iface(name) ? 0 : 1;
        return;
    }
    if (a == 10 || (a == 172 && b >= 16 && b <= 31)) {
        if (is_physical_lan_iface(name)) {
            *kind_out = "LAN";
            *rank_out = 0;
        } else {
            *kind_out = "Private";
            *rank_out = 3;
        }
        return;
    }
    *kind_out = name && name[0] ? name : "Net";
    *rank_out = 4;
}

static int compare_ifaces(const void *va, const void *vb) {
    const tr_net_iface_t *a = (const tr_net_iface_t *)va;
    const tr_net_iface_t *b = (const tr_net_iface_t *)vb;
    if (a->rank != b->rank) return (a->rank < b->rank) ? -1 : 1;
    int nc = strcmp(a->name, b->name);
    if (nc != 0) return nc;
    return strcmp(a->address, b->address);
}

size_t tr_net_interfaces(tr_net_iface_t *out, size_t max_out) {
    if (!out || max_out == 0) return 0;
    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) != 0 || !ifaddr) return 0;

    tr_net_iface_t tmp[32];
    size_t count = 0;
    for (struct ifaddrs *ifa = ifaddr; ifa && count < 32; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        unsigned int flags = ifa->ifa_flags;
        if ((flags & IFF_UP) == 0 || (flags & IFF_LOOPBACK) != 0) continue;
        const struct sockaddr_in *sin = (const struct sockaddr_in *)ifa->ifa_addr;
        uint32_t ip_host = ntohl(sin->sin_addr.s_addr);
        if (is_excluded_ipv4(ip_host)) continue;

        char ip[64];
        if (!inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip))) continue;

        bool dup = false;
        for (size_t j = 0; j < count; ++j) {
            if (strcmp(tmp[j].address, ip) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        tr_net_iface_t *dst = &tmp[count++];
        memset(dst, 0, sizeof(*dst));
        const char *ifname = ifa->ifa_name ? ifa->ifa_name : "";
        snprintf(dst->name, sizeof(dst->name), "%s", ifname);
        snprintf(dst->address, sizeof(dst->address), "%s", ip);
        const char *kind = "LAN";
        classify_iface(ip_host, ifname, &kind, &dst->rank);
        snprintf(dst->label, sizeof(dst->label), "%s · %s", kind, ip);
    }
    freeifaddrs(ifaddr);

    if (count > 1) {
        qsort(tmp, count, sizeof(tr_net_iface_t), compare_ifaces);
    }
    size_t emit = count < max_out ? count : max_out;
    for (size_t i = 0; i < emit; ++i) {
        out[i] = tmp[i];
    }
    return emit;
}

size_t tr_net_local_ipv4s(char out[][64], size_t max_out) {
    if (!out || max_out == 0) return 0;
    tr_net_iface_t ifaces[32];
    size_t n = tr_net_interfaces(ifaces, max_out < 32 ? max_out : 32);
    for (size_t i = 0; i < n; ++i) {
        snprintf(out[i], 64, "%s", ifaces[i].address);
    }
    return n;
}

void tr_net_strip_port(const char *authority, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!authority || !authority[0]) return;
    if (authority[0] == '[') {
        const char *end = strchr(authority, ']');
        if (end && end > authority + 1) {
            size_t len = (size_t)(end - (authority + 1));
            if (len >= cap) len = cap - 1;
            memcpy(out, authority + 1, len);
            out[len] = '\0';
            return;
        }
        snprintf(out, cap, "%s", authority);
        return;
    }
    const char *colon = strrchr(authority, ':');
    if (colon) {
        size_t len = (size_t)(colon - authority);
        if (len >= cap) len = cap - 1;
        memcpy(out, authority, len);
        out[len] = '\0';
        return;
    }
    snprintf(out, cap, "%s", authority);
}

static bool ipv4_prefix_match(const char *a, const char *b, int octets) {
    struct in_addr ia, ib;
    if (inet_pton(AF_INET, a, &ia) != 1 || inet_pton(AF_INET, b, &ib) != 1) return false;
    uint32_t mask = (octets == 3) ? 0xFFFFFF00u : 0xFFFF0000u;
    return (ntohl(ia.s_addr) & mask) == (ntohl(ib.s_addr) & mask);
}

bool tr_net_resolve_host_ip(const char *host_header, const char *client_ip,
                            char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';

    tr_net_iface_t ifaces[32];
    size_t n = tr_net_interfaces(ifaces, 32);
    if (n == 0) return false;

    if (host_header && host_header[0]) {
        char host_only[128];
        tr_net_strip_port(host_header, host_only, sizeof(host_only));
        for (size_t i = 0; i < n; ++i) {
            if (strcmp(ifaces[i].address, host_only) == 0) {
                snprintf(out, cap, "%s", ifaces[i].address);
                return true;
            }
        }
    }

    if (client_ip && client_ip[0]) {
        for (size_t i = 0; i < n; ++i) {
            if (ipv4_prefix_match(ifaces[i].address, client_ip, 3)) {
                snprintf(out, cap, "%s", ifaces[i].address);
                return true;
            }
        }
        for (size_t i = 0; i < n; ++i) {
            if (ipv4_prefix_match(ifaces[i].address, client_ip, 2)) {
                snprintf(out, cap, "%s", ifaces[i].address);
                return true;
            }
        }
    }

    snprintf(out, cap, "%s", ifaces[0].address);
    return true;
}

static bool parse_digits(const char *s, size_t n, int *out) {
    int v = 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return true;
}

int64_t tr_parse_rfc3339_utc(const char *s) {
    if (!s || !s[0]) return 0;
    size_t len = strlen(s);
    if (len < 20 || s[4] != '-' || s[7] != '-' ||
        (s[10] != 'T' && s[10] != 't' && s[10] != ' ') ||
        s[13] != ':' || s[16] != ':') {
        return 0;
    }
    int year = 0, mon = 0, day = 0, hour = 0, min = 0, sec = 0;
    if (!parse_digits(s + 0, 4, &year) || year < 2000 ||
        !parse_digits(s + 5, 2, &mon) || mon < 1 || mon > 12 ||
        !parse_digits(s + 8, 2, &day) || day < 1 || day > 31 ||
        !parse_digits(s + 11, 2, &hour) || hour < 0 || hour > 23 ||
        !parse_digits(s + 14, 2, &min) || min < 0 || min > 59 ||
        !parse_digits(s + 17, 2, &sec) || sec < 0 || sec > 60) {
        return 0;
    }
    size_t idx = 19;
    if (idx < len && s[idx] == '.') {
        ++idx;
        while (idx < len && s[idx] >= '0' && s[idx] <= '9') ++idx;
    }
    int64_t tz_offset = 0;
    if (idx >= len) return 0;
    if (s[idx] == 'Z' || s[idx] == 'z') {
        ++idx;
    } else if (s[idx] == '+' || s[idx] == '-') {
        int sign = (s[idx] == '+') ? 1 : -1;
        int tzh = 0, tzm = 0;
        if (idx + 6 > len || s[idx + 3] != ':' ||
            !parse_digits(s + idx + 1, 2, &tzh) ||
            !parse_digits(s + idx + 4, 2, &tzm)) {
            return 0;
        }
        tz_offset = (int64_t)sign * ((int64_t)tzh * 3600 + (int64_t)tzm * 60);
        idx += 6;
    } else {
        return 0;
    }
    if (idx != len) return 0;
    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_year = year - 1900;
    t.tm_mon = mon - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = min;
    t.tm_sec = sec > 59 ? 59 : sec;
    time_t epoch = timegm(&t);
    if (epoch <= 0) return 0;
    return (int64_t)epoch - tz_offset;
}

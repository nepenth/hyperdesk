#include "tr_mdns.h"
#include "tr_net.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MDNS_ADDR        "224.0.0.251"
#define MDNS_PORT        5353
#define MDNS_TYPE_A      1
#define MDNS_TYPE_PTR    12
#define MDNS_TYPE_TXT    16
#define MDNS_TYPE_SRV    33
#define MDNS_TYPE_ANY    255
#define MDNS_CLASS_IN    1
#define MDNS_CACHE_FLUSH 0x8000u

static int64_t mdns_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t get_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void sanitize_label(const char *src, char *dst, size_t cap, bool hostname_mode) {
    if (!dst || cap == 0) return;
    size_t out = 0;
    if (src) {
        for (const char *p = src; *p && out + 1 < cap && out < 63; ++p) {
            unsigned char c = (unsigned char)*p;
            if (hostname_mode) {
                if (isalnum(c) || c == '-') {
                    dst[out++] = (char)tolower(c);
                } else if (c == '.' || c == '_' || c == ' ') {
                    if (out > 0 && dst[out - 1] != '-') dst[out++] = '-';
                }
            } else {
                if (c >= 0x20 && c < 0x7F && c != '.') {
                    dst[out++] = (char)c;
                }
            }
        }
    }
    while (hostname_mode && out > 0 && dst[out - 1] == '-') out--;
    if (out == 0) {
        snprintf(dst, cap, "hyperdesk");
    } else {
        dst[out] = '\0';
    }
}

/* Write a single DNS label + length prefix. */
static bool write_label(uint8_t *buf, size_t cap, size_t *pos, const char *label) {
    size_t len = strlen(label);
    if (len == 0 || len > 63) return false;
    if (*pos + 1 + len > cap) return false;
    buf[(*pos)++] = (uint8_t)len;
    memcpy(buf + *pos, label, len);
    *pos += len;
    return true;
}

/* Write dotted DNS name (no trailing dot needed) terminated by 0x00. */
static bool write_name(uint8_t *buf, size_t cap, size_t *pos, const char *dotted) {
    const char *p = dotted;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t len = dot ? (size_t)(dot - p) : strlen(p);
        if (len == 0) {
            if (!dot) break;
            p = dot + 1;
            continue;
        }
        if (len > 63 || *pos + 1 + len > cap) return false;
        buf[(*pos)++] = (uint8_t)len;
        memcpy(buf + *pos, p, len);
        *pos += len;
        if (!dot) break;
        p = dot + 1;
    }
    if (*pos + 1 > cap) return false;
    buf[(*pos)++] = 0;
    return true;
}

/* Decode DNS name with RFC 1035 compression pointer support. Returns next offset after name, or 0 on error. */
static size_t decode_name(const uint8_t *pkt, size_t pkt_len, size_t offset, char *out, size_t out_cap) {
    if (!pkt || offset >= pkt_len || !out || out_cap == 0) return 0;
    size_t cur = offset;
    size_t end_offset = 0;
    size_t out_len = 0;
    int jumps = 0;

    out[0] = '\0';
    for (;;) {
        if (cur >= pkt_len) return 0;
        uint8_t len = pkt[cur];
        if (len == 0) {
            cur++;
            if (end_offset == 0) end_offset = cur;
            break;
        }
        if ((len & 0xC0u) == 0xC0u) {
            if (cur + 1 >= pkt_len) return 0;
            uint16_t ptr = (uint16_t)(((uint16_t)(len & 0x3Fu) << 8) | pkt[cur + 1]);
            if (ptr >= pkt_len) return 0;
            if (end_offset == 0) end_offset = cur + 2;
            cur = ptr;
            if (++jumps > 16) return 0;
            continue;
        }
        if ((len & 0xC0u) != 0) return 0;
        cur++;
        if (cur + len > pkt_len) return 0;
        if (out_len > 0 && out_len + 1 < out_cap) {
            out[out_len++] = '.';
        }
        for (size_t i = 0; i < len && out_len + 1 < out_cap; ++i) {
            uint8_t ch = pkt[cur + i];
            out[out_len++] = (ch >= 0x20 && ch < 0x7F) ? (char)ch : '?';
        }
        cur += len;
    }
    out[out_len] = '\0';
    return end_offset;
}

static bool write_txt_entry(uint8_t *buf, size_t cap, size_t *pos, const char *kv) {
    size_t len = strlen(kv);
    if (len == 0 || len > 255 || *pos + 1 + len > cap) return false;
    buf[(*pos)++] = (uint8_t)len;
    memcpy(buf + *pos, kv, len);
    *pos += len;
    return true;
}

size_t tr_mdns_build_query_packet(uint8_t *buf, size_t cap) {
    if (!buf || cap < 64) return 0;
    memset(buf, 0, 12);
    put_u16(buf + 4, 1); /* QDCOUNT = 1 */
    size_t pos = 12;
    if (!write_name(buf, cap, &pos, TR_MDNS_SERVICE_TYPE)) return 0;
    if (pos + 4 > cap) return 0;
    put_u16(buf + pos, MDNS_TYPE_PTR);
    put_u16(buf + pos + 2, MDNS_CLASS_IN);
    pos += 4;
    return pos;
}

size_t tr_mdns_build_announce_packet(const tr_mdns_service_t *svc, uint32_t ttl,
                                     uint8_t *buf, size_t cap) {
    if (!svc || !buf || cap < 512 || svc->port == 0) return 0;

    char inst_label[64];
    char host_label[64];
    sanitize_label(svc->instance_name[0] ? svc->instance_name : svc->host_label,
                   inst_label, sizeof(inst_label), false);
    sanitize_label(svc->host_label[0] ? svc->host_label : svc->instance_name,
                   host_label, sizeof(host_label), true);

    char target_fqdn[128];
    snprintf(target_fqdn, sizeof(target_fqdn), "%s.local", host_label);

    struct in_addr ip4;
    bool has_ip4 = (svc->ipv4[0] && inet_pton(AF_INET, svc->ipv4, &ip4) == 1);
    uint16_t ancount = has_ip4 ? 4u : 3u;

    memset(buf, 0, 12);
    put_u16(buf + 2, 0x8400u); /* QR=1, AA=1 */
    put_u16(buf + 6, ancount); /* ANCOUNT */
    size_t pos = 12;

    /* 1. PTR: _hyperdesk._tcp.local -> <inst>._hyperdesk._tcp.local */
    if (!write_name(buf, cap, &pos, TR_MDNS_SERVICE_TYPE)) return 0;
    if (pos + 10 > cap) return 0;
    put_u16(buf + pos, MDNS_TYPE_PTR);
    put_u16(buf + pos + 2, MDNS_CLASS_IN);
    put_u32(buf + pos + 4, ttl);
    size_t rdlen_pos = pos + 8;
    pos += 10;
    size_t rdata_start = pos;
    if (!write_label(buf, cap, &pos, inst_label)) return 0;
    if (!write_name(buf, cap, &pos, TR_MDNS_SERVICE_TYPE)) return 0;
    put_u16(buf + rdlen_pos, (uint16_t)(pos - rdata_start));

    /* 2. SRV: <inst>._hyperdesk._tcp.local -> <host>.local:<port> */
    if (!write_label(buf, cap, &pos, inst_label)) return 0;
    if (!write_name(buf, cap, &pos, TR_MDNS_SERVICE_TYPE)) return 0;
    if (pos + 10 > cap) return 0;
    put_u16(buf + pos, MDNS_TYPE_SRV);
    put_u16(buf + pos + 2, MDNS_CLASS_IN | MDNS_CACHE_FLUSH);
    put_u32(buf + pos + 4, ttl);
    rdlen_pos = pos + 8;
    pos += 10;
    rdata_start = pos;
    if (pos + 6 > cap) return 0;
    put_u16(buf + pos, 0);         /* priority */
    put_u16(buf + pos + 2, 0);     /* weight */
    put_u16(buf + pos + 4, svc->port);
    pos += 6;
    if (!write_name(buf, cap, &pos, target_fqdn)) return 0;
    put_u16(buf + rdlen_pos, (uint16_t)(pos - rdata_start));

    /* 3. TXT: <inst>._hyperdesk._tcp.local */
    if (!write_label(buf, cap, &pos, inst_label)) return 0;
    if (!write_name(buf, cap, &pos, TR_MDNS_SERVICE_TYPE)) return 0;
    if (pos + 10 > cap) return 0;
    put_u16(buf + pos, MDNS_TYPE_TXT);
    put_u16(buf + pos + 2, MDNS_CLASS_IN | MDNS_CACHE_FLUSH);
    put_u32(buf + pos + 4, ttl);
    rdlen_pos = pos + 8;
    pos += 10;
    rdata_start = pos;

    char kv[300];
    if (!write_txt_entry(buf, cap, &pos, "v=1")) return 0;
    if (!write_txt_entry(buf, cap, &pos, "platform=linux")) return 0;
    snprintf(kv, sizeof(kv), "device=%s", svc->device_type[0] ? svc->device_type : "desktop");
    if (!write_txt_entry(buf, cap, &pos, kv)) return 0;
    snprintf(kv, sizeof(kv), "tls=%d", svc->tls ? 1 : 0);
    if (!write_txt_entry(buf, cap, &pos, kv)) return 0;
    if (svc->id[0]) {
        snprintf(kv, sizeof(kv), "id=%s", svc->id);
        if (!write_txt_entry(buf, cap, &pos, kv)) return 0;
    }
    if (svc->public_host[0]) {
        snprintf(kv, sizeof(kv), "host=%s", svc->public_host);
        if (!write_txt_entry(buf, cap, &pos, kv)) return 0;
    }
    put_u16(buf + rdlen_pos, (uint16_t)(pos - rdata_start));

    /* 4. A: <host>.local -> ipv4 */
    if (has_ip4) {
        if (!write_name(buf, cap, &pos, target_fqdn)) return 0;
        if (pos + 14 > cap) return 0;
        put_u16(buf + pos, MDNS_TYPE_A);
        put_u16(buf + pos + 2, MDNS_CLASS_IN | MDNS_CACHE_FLUSH);
        put_u32(buf + pos + 4, ttl);
        put_u16(buf + pos + 8, 4);
        memcpy(buf + pos + 10, &ip4.s_addr, 4);
        pos += 14;
    }

    return pos;
}

typedef struct {
    char instance_fqdn[256];
    char display_name[128];
    char target_fqdn[256];
    char ipv4[64];
    char public_host[256];
    char id[128];
    char platform[32];
    char device_type[32];
    uint16_t port;
    bool tls;
    bool has_srv;
    bool goodbye;
} mdns_rec_t;

typedef struct {
    char fqdn[256];
    char ipv4[64];
} mdns_a_rec_t;

static mdns_rec_t *find_or_add_rec(mdns_rec_t *recs, size_t *count, size_t max_recs,
                                   const char *instance_fqdn) {
    for (size_t i = 0; i < *count; ++i) {
        if (strcasecmp(recs[i].instance_fqdn, instance_fqdn) == 0) {
            return &recs[i];
        }
    }
    if (*count >= max_recs) return NULL;
    mdns_rec_t *r = &recs[(*count)++];
    memset(r, 0, sizeof(*r));
    snprintf(r->instance_fqdn, sizeof(r->instance_fqdn), "%s", instance_fqdn);
    const char *suffix = strstr(instance_fqdn, "." TR_MDNS_SERVICE_TYPE);
    if (suffix && suffix > instance_fqdn) {
        size_t n = (size_t)(suffix - instance_fqdn);
        if (n >= sizeof(r->display_name)) n = sizeof(r->display_name) - 1;
        memcpy(r->display_name, instance_fqdn, n);
        r->display_name[n] = '\0';
    } else {
        snprintf(r->display_name, sizeof(r->display_name), "%s", instance_fqdn);
    }
    return r;
}

static bool ends_with_ci(const char *str, const char *suffix) {
    size_t sl = strlen(str);
    size_t su = strlen(suffix);
    if (sl < su) return false;
    return strcasecmp(str + sl - su, suffix) == 0;
}

bool tr_mdns_parse_packet(const uint8_t *pkt, size_t pkt_len, const char *src_ip,
                          tr_mdns_peer_t *peers, size_t *peer_count, size_t max_peers) {
    if (!pkt || pkt_len < 12 || !peers || !peer_count || max_peers == 0) return false;
    uint16_t flags = get_u16(pkt + 2);
    if ((flags & 0x8000u) == 0) return false; /* Must be response (QR=1) */

    uint16_t qdcount = get_u16(pkt + 4);
    uint16_t ancount = get_u16(pkt + 6);
    uint16_t nscount = get_u16(pkt + 8);
    uint16_t arcount = get_u16(pkt + 10);

    size_t pos = 12;
    char name[256];
    for (uint16_t i = 0; i < qdcount; ++i) {
        pos = decode_name(pkt, pkt_len, pos, name, sizeof(name));
        if (pos == 0 || pos + 4 > pkt_len) return false;
        pos += 4;
    }

    mdns_rec_t recs[16];
    size_t rec_count = 0;
    mdns_a_rec_t a_recs[32];
    size_t a_count = 0;

    uint32_t total_rr = (uint32_t)ancount + (uint32_t)nscount + (uint32_t)arcount;
    for (uint32_t i = 0; i < total_rr; ++i) {
        pos = decode_name(pkt, pkt_len, pos, name, sizeof(name));
        if (pos == 0 || pos + 10 > pkt_len) break;
        uint16_t rtype = get_u16(pkt + pos);
        uint32_t ttl = get_u32(pkt + pos + 4);
        uint16_t rdlen = get_u16(pkt + pos + 8);
        pos += 10;
        if (pos + rdlen > pkt_len) break;
        size_t rdata = pos;
        pos += rdlen;

        if (rtype == MDNS_TYPE_PTR && strcasecmp(name, TR_MDNS_SERVICE_TYPE) == 0) {
            char inst[256];
            if (decode_name(pkt, pkt_len, rdata, inst, sizeof(inst)) != 0 &&
                ends_with_ci(inst, "." TR_MDNS_SERVICE_TYPE)) {
                mdns_rec_t *r = find_or_add_rec(recs, &rec_count, 16, inst);
                if (r && ttl == 0) r->goodbye = true;
            }
        } else if (rtype == MDNS_TYPE_SRV && ends_with_ci(name, "." TR_MDNS_SERVICE_TYPE)) {
            if (rdlen >= 6) {
                uint16_t port = get_u16(pkt + rdata + 4);
                char target[256];
                if (decode_name(pkt, pkt_len, rdata + 6, target, sizeof(target)) != 0) {
                    mdns_rec_t *r = find_or_add_rec(recs, &rec_count, 16, name);
                    if (r) {
                        if (ttl == 0) {
                            r->goodbye = true;
                        } else {
                            r->port = port;
                            r->has_srv = true;
                            snprintf(r->target_fqdn, sizeof(r->target_fqdn), "%s", target);
                        }
                    }
                }
            }
        } else if (rtype == MDNS_TYPE_TXT && ends_with_ci(name, "." TR_MDNS_SERVICE_TYPE)) {
            mdns_rec_t *r = find_or_add_rec(recs, &rec_count, 16, name);
            if (r && ttl > 0) {
                size_t tp = rdata;
                size_t tend = rdata + rdlen;
                while (tp < tend) {
                    uint8_t elen = pkt[tp++];
                    if (tp + elen > tend) break;
                    char kv[256];
                    size_t cp = elen < sizeof(kv) - 1 ? elen : sizeof(kv) - 1;
                    memcpy(kv, pkt + tp, cp);
                    kv[cp] = '\0';
                    tp += elen;
                    if (strncmp(kv, "tls=", 4) == 0) {
                        r->tls = (kv[4] == '1' || strcasecmp(kv + 4, "true") == 0);
                    } else if (strncmp(kv, "host=", 5) == 0) {
                        snprintf(r->public_host, sizeof(r->public_host), "%s", kv + 5);
                    } else if (strncmp(kv, "id=", 3) == 0) {
                        snprintf(r->id, sizeof(r->id), "%s", kv + 3);
                    } else if (strncmp(kv, "platform=", 9) == 0) {
                        snprintf(r->platform, sizeof(r->platform), "%s", kv + 9);
                    } else if (strncmp(kv, "device=", 7) == 0) {
                        snprintf(r->device_type, sizeof(r->device_type), "%s", kv + 7);
                    }
                }
            }
        } else if (rtype == MDNS_TYPE_A && rdlen == 4 && ttl > 0 && a_count < 32) {
            char ipbuf[64];
            if (inet_ntop(AF_INET, pkt + rdata, ipbuf, sizeof(ipbuf))) {
                snprintf(a_recs[a_count].fqdn, sizeof(a_recs[a_count].fqdn), "%s", name);
                snprintf(a_recs[a_count].ipv4, sizeof(a_recs[a_count].ipv4), "%s", ipbuf);
                a_count++;
            }
        }
    }

    bool added_any = false;
    for (size_t i = 0; i < rec_count; ++i) {
        mdns_rec_t *r = &recs[i];
        if (r->goodbye || !r->has_srv || r->port == 0) continue;
        for (size_t a = 0; a < a_count; ++a) {
            if (r->target_fqdn[0] && strcasecmp(a_recs[a].fqdn, r->target_fqdn) == 0) {
                snprintf(r->ipv4, sizeof(r->ipv4), "%s", a_recs[a].ipv4);
                break;
            }
        }
        if (!r->ipv4[0] && src_ip && src_ip[0]) {
            snprintf(r->ipv4, sizeof(r->ipv4), "%s", src_ip);
        }
        if (!r->ipv4[0] && !r->public_host[0]) continue;

        const char *connect_host = r->public_host[0] ? r->public_host : r->ipv4;
        const char *peer_id = r->id[0] ? r->id : r->display_name;

        tr_mdns_peer_t *dst = NULL;
        for (size_t k = 0; k < *peer_count; ++k) {
            if ((peer_id[0] && strcasecmp(peers[k].id, peer_id) == 0) ||
                (r->ipv4[0] && strcmp(peers[k].ipv4, r->ipv4) == 0 && peers[k].port == r->port)) {
                dst = &peers[k];
                break;
            }
        }
        if (!dst) {
            if (*peer_count >= max_peers) continue;
            dst = &peers[(*peer_count)++];
            memset(dst, 0, sizeof(*dst));
        }
        snprintf(dst->id, sizeof(dst->id), "%s", peer_id);
        snprintf(dst->name, sizeof(dst->name), "%s", r->display_name);
        snprintf(dst->host, sizeof(dst->host), "%s", connect_host);
        snprintf(dst->ipv4, sizeof(dst->ipv4), "%s", r->ipv4);
        snprintf(dst->public_host, sizeof(dst->public_host), "%s", r->public_host);
        snprintf(dst->platform, sizeof(dst->platform), "%s", r->platform);
        snprintf(dst->device_type, sizeof(dst->device_type), "%s",
                 r->device_type[0] ? r->device_type : "desktop");
        dst->port = r->port;
        dst->tls = r->tls;
        added_any = true;
    }
    return added_any;
}

static bool packet_queries_service(const uint8_t *pkt, size_t pkt_len, const char *host_fqdn) {
    if (!pkt || pkt_len < 12) return false;
    uint16_t flags = get_u16(pkt + 2);
    if ((flags & 0x8000u) != 0) return false; /* Ignore responses */
    uint16_t qdcount = get_u16(pkt + 4);
    size_t pos = 12;
    char qname[256];
    for (uint16_t i = 0; i < qdcount; ++i) {
        pos = decode_name(pkt, pkt_len, pos, qname, sizeof(qname));
        if (pos == 0 || pos + 4 > pkt_len) return false;
        uint16_t qtype = get_u16(pkt + pos);
        pos += 4;
        if (strcasecmp(qname, TR_MDNS_SERVICE_TYPE) == 0 &&
            (qtype == MDNS_TYPE_PTR || qtype == MDNS_TYPE_ANY)) {
            return true;
        }
        if (ends_with_ci(qname, "." TR_MDNS_SERVICE_TYPE) &&
            (qtype == MDNS_TYPE_SRV || qtype == MDNS_TYPE_TXT || qtype == MDNS_TYPE_ANY)) {
            return true;
        }
        if (host_fqdn && host_fqdn[0] && strcasecmp(qname, host_fqdn) == 0 &&
            (qtype == MDNS_TYPE_A || qtype == MDNS_TYPE_ANY)) {
            return true;
        }
    }
    return false;
}

static int open_mdns_socket(bool bind_5353) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
    unsigned char ttl = 255;
    (void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    unsigned char loop = 1;
    (void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

    if (bind_5353) {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(MDNS_PORT);
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            close(fd);
            return -1;
        }
        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));
        inet_pton(AF_INET, MDNS_ADDR, &mreq.imr_multiaddr);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        (void)setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
    }
    return fd;
}

static void send_mdns_multicast(int fd, const uint8_t *pkt, size_t len) {
    if (fd < 0 || !pkt || len == 0) return;
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(MDNS_PORT);
    inet_pton(AF_INET, MDNS_ADDR, &dst.sin_addr);
    (void)sendto(fd, pkt, len, 0, (const struct sockaddr *)&dst, sizeof(dst));
}

struct tr_mdns_advertiser {
    int sock;
    int wake_pipe[2];
    pthread_t thread;
    bool started;
    atomic_bool stop;
    pthread_mutex_t mu;
    tr_mdns_service_t svc;
    bool dirty;
};

static void send_announce_snapshot(tr_mdns_advertiser_t *adv, uint32_t ttl) {
    tr_mdns_service_t snap;
    pthread_mutex_lock(&adv->mu);
    snap = adv->svc;
    pthread_mutex_unlock(&adv->mu);

    if (!snap.ipv4[0]) {
        char ips[2][64];
        if (tr_net_local_ipv4s(ips, 2) > 0) {
            snprintf(snap.ipv4, sizeof(snap.ipv4), "%s", ips[0]);
        }
    }
    uint8_t pkt[1024];
    size_t len = tr_mdns_build_announce_packet(&snap, ttl, pkt, sizeof(pkt));
    if (len > 0) {
        send_mdns_multicast(adv->sock, pkt, len);
    }
}

static void *advertiser_thread(void *arg) {
    tr_mdns_advertiser_t *adv = (tr_mdns_advertiser_t *)arg;
    send_announce_snapshot(adv, 120);
    int64_t last_announce = mdns_now_ms();

    uint8_t rx[1500];
    while (!atomic_load(&adv->stop)) {
        struct pollfd pfds[2];
        pfds[0].fd = adv->sock;
        pfds[0].events = POLLIN;
        pfds[1].fd = adv->wake_pipe[0];
        pfds[1].events = POLLIN;

        int rc = poll(pfds, 2, 2000);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pfds[1].revents & POLLIN) {
            char drain[16];
            while (read(adv->wake_pipe[0], drain, sizeof(drain)) > 0) {}
            if (atomic_load(&adv->stop)) break;
            pthread_mutex_lock(&adv->mu);
            bool dirty = adv->dirty;
            adv->dirty = false;
            pthread_mutex_unlock(&adv->mu);
            if (dirty) {
                send_announce_snapshot(adv, 120);
                last_announce = mdns_now_ms();
            }
        }
        if (pfds[0].revents & POLLIN) {
            char host_label[64];
            char host_fqdn[128];
            pthread_mutex_lock(&adv->mu);
            sanitize_label(adv->svc.host_label[0] ? adv->svc.host_label : adv->svc.instance_name,
                           host_label, sizeof(host_label), true);
            pthread_mutex_unlock(&adv->mu);
            snprintf(host_fqdn, sizeof(host_fqdn), "%s.local", host_label);

            bool should_reply = false;
            for (;;) {
                struct sockaddr_in from;
                socklen_t flen = sizeof(from);
                ssize_t n = recvfrom(adv->sock, rx, sizeof(rx), 0, (struct sockaddr *)&from, &flen);
                if (n <= 0) break;
                if (packet_queries_service(rx, (size_t)n, host_fqdn)) {
                    should_reply = true;
                }
            }
            if (should_reply) {
                send_announce_snapshot(adv, 120);
                last_announce = mdns_now_ms();
            }
        }
        int64_t now = mdns_now_ms();
        if (now - last_announce >= 60000LL) {
            send_announce_snapshot(adv, 120);
            last_announce = now;
        }
    }

    send_announce_snapshot(adv, 0); /* Goodbye */
    return NULL;
}

tr_mdns_advertiser_t *tr_mdns_advertiser_start(const tr_mdns_service_t *svc) {
    if (!svc || svc->port == 0) return NULL;
    int sock = open_mdns_socket(true);
    if (sock < 0) return NULL;

    tr_mdns_advertiser_t *adv = (tr_mdns_advertiser_t *)calloc(1, sizeof(*adv));
    if (!adv) {
        close(sock);
        return NULL;
    }
    adv->sock = sock;
    adv->wake_pipe[0] = adv->wake_pipe[1] = -1;
    if (pipe2(adv->wake_pipe, O_NONBLOCK | O_CLOEXEC) != 0) {
        close(sock);
        free(adv);
        return NULL;
    }
    pthread_mutex_init(&adv->mu, NULL);
    atomic_init(&adv->stop, false);
    adv->svc = *svc;
    if (pthread_create(&adv->thread, NULL, advertiser_thread, adv) != 0) {
        pthread_mutex_destroy(&adv->mu);
        close(adv->wake_pipe[0]);
        close(adv->wake_pipe[1]);
        close(sock);
        free(adv);
        return NULL;
    }
    adv->started = true;
    return adv;
}

void tr_mdns_advertiser_update(tr_mdns_advertiser_t *adv, const tr_mdns_service_t *svc) {
    if (!adv || !svc) return;
    pthread_mutex_lock(&adv->mu);
    adv->svc = *svc;
    adv->dirty = true;
    pthread_mutex_unlock(&adv->mu);
    if (adv->wake_pipe[1] >= 0) {
        char b = 1;
        ssize_t ign = write(adv->wake_pipe[1], &b, 1);
        (void)ign;
    }
}

void tr_mdns_advertiser_stop(tr_mdns_advertiser_t *adv) {
    if (!adv) return;
    atomic_store(&adv->stop, true);
    if (adv->wake_pipe[1] >= 0) {
        char b = 1;
        ssize_t ign = write(adv->wake_pipe[1], &b, 1);
        (void)ign;
    }
    if (adv->started) {
        pthread_join(adv->thread, NULL);
        adv->started = false;
    }
    pthread_mutex_destroy(&adv->mu);
    if (adv->wake_pipe[0] >= 0) close(adv->wake_pipe[0]);
    if (adv->wake_pipe[1] >= 0) close(adv->wake_pipe[1]);
    if (adv->sock >= 0) close(adv->sock);
    free(adv);
}

size_t tr_mdns_discover(int timeout_ms, const char *self_id, const char *self_ipv4,
                        tr_mdns_peer_t *out, size_t max_out) {
    if (!out || max_out == 0) return 0;
    if (timeout_ms <= 0) timeout_ms = 650;

    int sock = open_mdns_socket(true);
    if (sock < 0) {
        sock = open_mdns_socket(false);
        if (sock < 0) return 0;
    }

    uint8_t qpkt[128];
    size_t qlen = tr_mdns_build_query_packet(qpkt, sizeof(qpkt));
    if (qlen == 0) {
        close(sock);
        return 0;
    }
    send_mdns_multicast(sock, qpkt, qlen);

    tr_mdns_peer_t raw[TR_MDNS_MAX_PEERS];
    size_t raw_count = 0;

    int64_t deadline = mdns_now_ms() + timeout_ms;
    int64_t retry_at = mdns_now_ms() + (timeout_ms / 2);
    bool retried = false;

    uint8_t rx[2048];
    for (;;) {
        int64_t now = mdns_now_ms();
        if (now >= deadline) break;
        if (!retried && now >= retry_at) {
            send_mdns_multicast(sock, qpkt, qlen);
            retried = true;
        }
        int wait_ms = (int)(deadline - now);
        if (wait_ms > 150) wait_ms = 150;
        struct pollfd pfd = { .fd = sock, .events = POLLIN, .revents = 0 };
        int rc = poll(&pfd, 1, wait_ms);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;
        if (pfd.revents & POLLIN) {
            for (;;) {
                struct sockaddr_in from;
                socklen_t flen = sizeof(from);
                ssize_t n = recvfrom(sock, rx, sizeof(rx), 0, (struct sockaddr *)&from, &flen);
                if (n <= 0) break;
                char src_ip[64] = {0};
                inet_ntop(AF_INET, &from.sin_addr, src_ip, sizeof(src_ip));
                (void)tr_mdns_parse_packet(rx, (size_t)n, src_ip, raw, &raw_count, TR_MDNS_MAX_PEERS);
            }
        }
    }
    close(sock);

    char local_ips[8][64];
    size_t local_ip_n = tr_net_local_ipv4s(local_ips, 8);

    size_t out_n = 0;
    for (size_t i = 0; i < raw_count && out_n < max_out; ++i) {
        bool is_self = false;
        if (self_id && self_id[0] && strcasecmp(raw[i].id, self_id) == 0) {
            is_self = true;
        }
        if (!is_self && self_ipv4 && self_ipv4[0] && raw[i].ipv4[0] &&
            strcmp(raw[i].ipv4, self_ipv4) == 0) {
            is_self = true;
        }
        if (!is_self && raw[i].ipv4[0]) {
            for (size_t li = 0; li < local_ip_n; ++li) {
                if (strcmp(raw[i].ipv4, local_ips[li]) == 0) {
                    is_self = true;
                    break;
                }
            }
        }
        if (is_self) continue;
        out[out_n++] = raw[i];
    }
    return out_n;
}

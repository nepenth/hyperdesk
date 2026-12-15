#include "tr_panel_internal.h"
#include "tr_mdns.h"
#include "tr_net.h"
#include "tr_settings.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int compare_panel_peers(const void *va, const void *vb) {
    const tr_panel_peer_t *a = (const tr_panel_peer_t *)va;
    const tr_panel_peer_t *b = (const tr_panel_peer_t *)vb;
    if (a->online != b->online) return a->online ? -1 : 1;
    if (a->online) {
        bool a_lat = (a->latency_ms >= 0);
        bool b_lat = (b->latency_ms >= 0);
        if (a_lat != b_lat) return a_lat ? -1 : 1;
        if (a_lat && a->latency_ms != b->latency_ms) {
            return (a->latency_ms < b->latency_ms) ? -1 : 1;
        }
    }
    return strcasecmp(a->hostname, b->hostname);
}

static void build_peer_url(tr_panel_peer_t *p, const char *token) {
    const char *scheme = p->tls ? "https" : "http";
    const char *h = p->host[0] ? p->host : p->ipv4;
    if (!h[0]) {
        p->url[0] = '\0';
        return;
    }
    uint16_t port = p->port ? p->port : TR_DEFAULT_PORT;
    bool default_port = (p->tls && port == 443) || (!p->tls && port == 80);
    if (token && token[0]) {
        if (default_port) {
            snprintf(p->url, sizeof(p->url), "%s://%s/?token=%s", scheme, h, token);
        } else {
            snprintf(p->url, sizeof(p->url), "%s://%s:%u/?token=%s", scheme, h, (unsigned)port, token);
        }
    } else {
        if (default_port) {
            snprintf(p->url, sizeof(p->url), "%s://%s", scheme, h);
        } else {
            snprintf(p->url, sizeof(p->url), "%s://%s:%u", scheme, h, (unsigned)port);
        }
    }
}

typedef struct {
    int fd;
    int64_t start_ms;
    bool done;
    bool ok;
    int rtt_ms;
} tcp_probe_t;

static void probe_peers_tcp_parallel(tr_panel_peer_t *peers, size_t count, atomic_bool *stop_flag) {
    if (!peers || count == 0) return;

    tcp_probe_t probes[TR_PANEL_MAX_PEERS];
    memset(probes, 0, sizeof(probes));
    for (size_t i = 0; i < count; ++i) {
        probes[i].fd = -1;
        probes[i].rtt_ms = -1;
    }

    size_t active = 0;
    for (size_t i = 0; i < count; ++i) {
        if (stop_flag && atomic_load(stop_flag)) break;
        const char *target = peers[i].ipv4[0] ? peers[i].ipv4 : peers[i].host;
        uint16_t port = peers[i].port ? peers[i].port : TR_DEFAULT_PORT;
        if (!target[0]) {
            probes[i].done = true;
            continue;
        }

        struct addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        char port_str[16];
        snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

        struct addrinfo *res = NULL;
        if (getaddrinfo(target, port_str, &hints, &res) != 0 || !res) {
            probes[i].done = true;
            continue;
        }

        int fd = socket(res->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, res->ai_protocol);
        if (fd < 0) {
            freeaddrinfo(res);
            probes[i].done = true;
            continue;
        }

        probes[i].start_ms = tr_panel_monotonic_ms();
        int rc = connect(fd, res->ai_addr, res->ai_addrlen);
        freeaddrinfo(res);

        if (rc == 0) {
            close(fd);
            probes[i].done = true;
            probes[i].ok = true;
            probes[i].rtt_ms = 1;
        } else if (errno == EINPROGRESS) {
            probes[i].fd = fd;
            active++;
        } else {
            close(fd);
            probes[i].done = true;
        }
    }

    int64_t deadline = tr_panel_monotonic_ms() + 1200;
    while (active > 0) {
        if (stop_flag && atomic_load(stop_flag)) break;
        int64_t rem = deadline - tr_panel_monotonic_ms();
        if (rem <= 0) break;

        struct pollfd pfds[TR_PANEL_MAX_PEERS];
        size_t idx_map[TR_PANEL_MAX_PEERS];
        nfds_t nfds = 0;
        for (size_t i = 0; i < count; ++i) {
            if (probes[i].fd >= 0) {
                pfds[nfds].fd = probes[i].fd;
                pfds[nfds].events = POLLOUT;
                pfds[nfds].revents = 0;
                idx_map[nfds] = i;
                nfds++;
            }
        }
        if (nfds == 0) break;

        int wait_ms = (rem > 100) ? 100 : (int)rem;
        int pr = poll(pfds, nfds, wait_ms);
        if (pr <= 0) continue;

        int64_t now = tr_panel_monotonic_ms();
        for (nfds_t k = 0; k < nfds; ++k) {
            if (!pfds[k].revents) continue;
            size_t pi = idx_map[k];
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            bool ok = (getsockopt(probes[pi].fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 &&
                       so_err == 0);
            close(probes[pi].fd);
            probes[pi].fd = -1;
            probes[pi].done = true;
            probes[pi].ok = ok;
            if (ok) {
                int64_t rtt = now - probes[pi].start_ms;
                if (rtt < 1) rtt = 1;
                probes[pi].rtt_ms = (int)rtt;
            }
            if (active > 0) active--;
        }
    }

    for (size_t i = 0; i < count; ++i) {
        if (probes[i].fd >= 0) {
            close(probes[i].fd);
            probes[i].fd = -1;
        }
        if (probes[i].ok) {
            peers[i].online = true;
            peers[i].latency_ms = probes[i].rtt_ms;
            peers[i].last_seen_epoch = (int64_t)time(NULL);
        } else {
            peers[i].online = false;
            peers[i].latency_ms = -1;
        }
    }
}

static size_t discover_peers(const char *self_id, atomic_bool *stop_flag,
                             tr_panel_peer_t *out_peers, size_t max_peers) {
    if (!out_peers || max_peers == 0) return 0;

    char self_ips[4][64];
    size_t self_ip_n = tr_net_local_ipv4s(self_ips, 4);
    const char *self_ipv4 = (self_ip_n > 0) ? self_ips[0] : NULL;

    /* 1. Discover LAN peers via mDNS (_hyperdesk._tcp.local.) */
    tr_mdns_peer_t mdns_peers[TR_MDNS_MAX_PEERS];
    size_t mdns_n = 0;
    if (!stop_flag || !atomic_load(stop_flag)) {
        mdns_n = tr_mdns_discover(600, self_id, self_ipv4, mdns_peers, TR_MDNS_MAX_PEERS);
    }

    /* 2. Load saved peers from settings.json */
    tr_saved_peer_t saved[TR_MAX_SAVED_PEERS];
    size_t saved_n = tr_settings_load_peers(saved, TR_MAX_SAVED_PEERS);
    bool saved_used[TR_MAX_SAVED_PEERS];
    memset(saved_used, 0, sizeof(saved_used));

    size_t out_count = 0;

    /* Merge mDNS peers first, enriching with saved peer token/MAC if matched */
    for (size_t i = 0; i < mdns_n && out_count < max_peers; ++i) {
        const tr_mdns_peer_t *mp = &mdns_peers[i];
        tr_panel_peer_t *dst = &out_peers[out_count++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->id, sizeof(dst->id), "%s", mp->id[0] ? mp->id : mp->name);
        snprintf(dst->hostname, sizeof(dst->hostname), "%s", mp->name[0] ? mp->name : mp->host);
        snprintf(dst->host, sizeof(dst->host), "%s", mp->host[0] ? mp->host : mp->ipv4);
        snprintf(dst->ipv4, sizeof(dst->ipv4), "%s", mp->ipv4);
        dst->port = mp->port ? mp->port : TR_DEFAULT_PORT;
        dst->tls = mp->tls;
        dst->is_mdns = true;
        dst->is_desktop = (strcasecmp(mp->device_type, "laptop") != 0);
        dst->latency_ms = -1;

        const char *tok = NULL;
        for (size_t s = 0; s < saved_n; ++s) {
            uint16_t sp = saved[s].port ? saved[s].port : TR_DEFAULT_PORT;
            /* Only attach a saved token when the actual resolved IPv4 + port
             * matches the saved peer's configured host + port, preventing a
             * LAN mDNS spoofer from harvesting saved tokens by mimicking a
             * peer's name or TXT host/id. */
            bool match = (dst->ipv4[0] && saved[s].host[0] &&
                          strcmp(saved[s].host, dst->ipv4) == 0 &&
                          sp == dst->port);
            if (match) {
                saved_used[s] = true;
                dst->is_saved = true;
                snprintf(dst->host, sizeof(dst->host), "%s", saved[s].host);
                dst->port = sp;
                dst->tls = saved[s].tls;
                if (saved[s].token[0]) tok = saved[s].token;
                if (saved[s].mac[0]) {
                    char norm[18];
                    if (tr_wol_normalize_mac(saved[s].mac, norm)) {
                        snprintf(dst->wol_lans[0].mac, sizeof(dst->wol_lans[0].mac), "%s", norm);
                        snprintf(dst->wol_lans[0].broadcast, sizeof(dst->wol_lans[0].broadcast), "%s", saved[s].broadcast);
                        snprintf(dst->wol_lans[0].subnet, sizeof(dst->wol_lans[0].subnet), "%s", saved[s].subnet);
                        dst->wol_lan_count = 1;
                        dst->can_wake = true;
                    }
                }
                break;
            }
        }
        build_peer_url(dst, tok);
    }

    /* Append remaining saved peers (including remote VPN peers or sleeping LAN peers) */
    for (size_t s = 0; s < saved_n && out_count < max_peers; ++s) {
        if (saved_used[s]) continue;
        tr_panel_peer_t *dst = &out_peers[out_count++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->id, sizeof(dst->id), "%s", saved[s].id[0] ? saved[s].id : saved[s].name);
        snprintf(dst->hostname, sizeof(dst->hostname), "%s", saved[s].name);
        snprintf(dst->host, sizeof(dst->host), "%s", saved[s].host);
        struct in_addr v4;
        if (inet_pton(AF_INET, saved[s].host, &v4) == 1) {
            snprintf(dst->ipv4, sizeof(dst->ipv4), "%s", saved[s].host);
        }
        dst->port = saved[s].port ? saved[s].port : TR_DEFAULT_PORT;
        dst->tls = saved[s].tls;
        dst->is_saved = true;
        dst->is_desktop = (strcasecmp(saved[s].device_type, "laptop") != 0);
        dst->latency_ms = -1;
        if (saved[s].mac[0]) {
            char norm[18];
            if (tr_wol_normalize_mac(saved[s].mac, norm)) {
                snprintf(dst->wol_lans[0].mac, sizeof(dst->wol_lans[0].mac), "%s", norm);
                snprintf(dst->wol_lans[0].broadcast, sizeof(dst->wol_lans[0].broadcast), "%s", saved[s].broadcast);
                snprintf(dst->wol_lans[0].subnet, sizeof(dst->wol_lans[0].subnet), "%s", saved[s].subnet);
                dst->wol_lan_count = 1;
                dst->can_wake = true;
            }
        }
        build_peer_url(dst, saved[s].token);
    }

    if (out_count > 0 && (!stop_flag || !atomic_load(stop_flag))) {
        probe_peers_tcp_parallel(out_peers, out_count, stop_flag);
    }

    if (out_count > 1) {
        qsort(out_peers, out_count, sizeof(tr_panel_peer_t), compare_panel_peers);
    }
    return out_count;
}

static void merge_probed_peers(tr_panel_state_t *st, const tr_panel_peer_t *fresh, size_t fresh_count) {
    tr_panel_peer_t prev[TR_PANEL_MAX_PEERS];
    size_t prev_count = st->peer_count;
    if (prev_count > TR_PANEL_MAX_PEERS) prev_count = TR_PANEL_MAX_PEERS;
    if (prev_count > 0) {
        memcpy(prev, st->peers, prev_count * sizeof(tr_panel_peer_t));
    }

    if (fresh_count > TR_PANEL_MAX_PEERS) fresh_count = TR_PANEL_MAX_PEERS;
    bool matched_prev[TR_PANEL_MAX_PEERS];
    memset(matched_prev, 0, sizeof(matched_prev));
    st->peer_count = fresh_count;
    for (size_t i = 0; i < fresh_count; ++i) {
        st->peers[i] = fresh[i];
        tr_panel_peer_t *dst = &st->peers[i];
        dst->probe_misses = 0;
        for (size_t k = 0; k < prev_count; ++k) {
            bool match = (dst->id[0] && prev[k].id[0] && strcmp(dst->id, prev[k].id) == 0) ||
                         (dst->host[0] && strcmp(dst->host, prev[k].host) == 0) ||
                         (strcmp(dst->hostname, prev[k].hostname) == 0);
            if (match) {
                matched_prev[k] = true;
                dst->connecting_until_ms = prev[k].connecting_until_ms;
                dst->waking_until_ms = prev[k].waking_until_ms;
                dst->copied_until_ms = prev[k].copied_until_ms;
                dst->pending_wake_is_err = prev[k].pending_wake_is_err;
                snprintf(dst->pending_wake_feedback, sizeof(dst->pending_wake_feedback), "%s",
                         prev[k].pending_wake_feedback);
                dst->wake_feedback_is_err = prev[k].wake_feedback_is_err;
                dst->wake_feedback_until_ms = prev[k].wake_feedback_until_ms;
                snprintf(dst->wake_feedback, sizeof(dst->wake_feedback), "%s", prev[k].wake_feedback);
                if (!dst->online && prev[k].last_seen_epoch > 0) {
                    dst->last_seen_epoch = prev[k].last_seen_epoch;
                }
                break;
            }
        }
    }

    bool kept_any = false;
    for (size_t k = 0; k < prev_count && st->peer_count < TR_PANEL_MAX_PEERS; ++k) {
        if (!matched_prev[k] && prev[k].online && prev[k].probe_misses < 1) {
            tr_panel_peer_t kept = prev[k];
            kept.probe_misses++;
            st->peers[st->peer_count++] = kept;
            kept_any = true;
        }
    }
    if (kept_any && st->peer_count > 1) {
        qsort(st->peers, st->peer_count, sizeof(tr_panel_peer_t), compare_panel_peers);
    }
    tr_panel_sync_peer_incoming_flags(st);
}

static void *peer_probe_worker(void *arg) {
    tr_wl_panel_t *p = (tr_wl_panel_t *)arg;
    tr_panel_peer_t found[TR_PANEL_MAX_PEERS];
    size_t count = discover_peers(p->probe_self_id, &p->probe_stop, found, TR_PANEL_MAX_PEERS);

    pthread_mutex_lock(&p->probe_mu);
    if (!atomic_load(&p->probe_stop)) {
        if (count > TR_PANEL_MAX_PEERS) count = TR_PANEL_MAX_PEERS;
        if (count > 0) {
            memcpy(p->probe_result, found, count * sizeof(tr_panel_peer_t));
        }
        p->probe_result_count = count;
        p->probe_has_result = true;
    }
    p->probe_done = true;
    pthread_mutex_unlock(&p->probe_mu);
    return NULL;
}

void tr_panel_start_peer_probe_async(tr_wl_panel_t *p) {
    if (p->cfg.fuzz_steps > 0 || !p->probe_mu_init) return;
    if (p->probe_thread_active) {
        pthread_mutex_lock(&p->probe_mu);
        bool finished = p->probe_done;
        pthread_mutex_unlock(&p->probe_mu);
        if (!finished) return;
        pthread_join(p->probe_thread, NULL);
        p->probe_thread_active = false;
    }
    pthread_mutex_lock(&p->probe_mu);
    p->probe_done = false;
    p->probe_has_result = false;
    snprintf(p->probe_self_id, sizeof(p->probe_self_id), "%s", p->state.hostname);
    pthread_mutex_unlock(&p->probe_mu);
    atomic_store(&p->probe_stop, false);
    if (pthread_create(&p->probe_thread, NULL, peer_probe_worker, p) == 0) {
        p->probe_thread_active = true;
        if (p->state.peer_count == 0) {
            p->state.peers_scanning = true;
            p->dirty = true;
        }
    }
}

void tr_panel_poll_peer_probe_result(tr_wl_panel_t *p) {
    if (!p->probe_thread_active || !p->probe_mu_init) return;
    bool done = false;
    bool has_res = false;
    tr_panel_peer_t fresh[TR_PANEL_MAX_PEERS];
    size_t fresh_count = 0;

    pthread_mutex_lock(&p->probe_mu);
    done = p->probe_done;
    has_res = p->probe_has_result;
    if (has_res) {
        fresh_count = p->probe_result_count;
        if (fresh_count > TR_PANEL_MAX_PEERS) fresh_count = TR_PANEL_MAX_PEERS;
        if (fresh_count > 0) {
            memcpy(fresh, p->probe_result, fresh_count * sizeof(tr_panel_peer_t));
        }
        p->probe_has_result = false;
    }
    pthread_mutex_unlock(&p->probe_mu);

    if (done) {
        pthread_join(p->probe_thread, NULL);
        p->probe_thread_active = false;
        p->state.peers_scanning = false;
        if (has_res) {
            merge_probed_peers(&p->state, fresh, fresh_count);
            if (p->pressed.kind == TR_HIT_PEER_ACTION ||
                p->pressed.kind == TR_HIT_PEER_NAME ||
                p->pressed.kind == TR_HIT_PEER_ROW) {
                p->pressed.kind = TR_HIT_NONE;
                p->pressed.peer_index = -1;
            }
            if (p->hovered.kind == TR_HIT_PEER_ACTION ||
                p->hovered.kind == TR_HIT_PEER_NAME ||
                p->hovered.kind == TR_HIT_PEER_ROW) {
                p->hovered.kind = TR_HIT_NONE;
                p->hovered.peer_index = -1;
            }
            double max_sc = tr_panel_max_peers_scroll(&p->layout, p->state.peer_count);
            if (p->scroll_y > max_sc) p->scroll_y = max_sc;
        }
        p->next_probe_ms = tr_panel_monotonic_ms() + 8000;
        p->dirty = true;
    }
}

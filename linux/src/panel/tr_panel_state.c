#include "tr_panel_state.h"
#include "tr_capture.h"
#include "tr_json.h"

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int64_t tr_panel_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static void rebuild_addr_list(tr_panel_state_t *st) {
    char prev_sel[256] = {0};
    if (st->net_addr_index < st->net_addr_count) {
        snprintf(prev_sel, sizeof(prev_sel), "%s", st->net_addrs[st->net_addr_index]);
    }

    st->net_addr_count = 0;
    if (st->net_public_host[0]) {
        snprintf(st->net_addrs[st->net_addr_count++], sizeof(st->net_addrs[0]),
                 "%s", st->net_public_host);
    }

    char ips[8][64];
    size_t n = tr_net_local_ipv4s(ips, 8);
    for (size_t i = 0; i < n && st->net_addr_count < 9; ++i) {
        bool dup = false;
        for (size_t k = 0; k < st->net_addr_count; ++k) {
            if (strcmp(st->net_addrs[k], ips[i]) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            snprintf(st->net_addrs[st->net_addr_count++], sizeof(st->net_addrs[0]), "%s", ips[i]);
        }
    }

    st->net_addr_index = 0;
    if (prev_sel[0]) {
        for (size_t i = 0; i < st->net_addr_count; ++i) {
            if (strcmp(st->net_addrs[i], prev_sel) == 0) {
                st->net_addr_index = i;
                break;
            }
        }
    }
}

void tr_panel_update_share_url_and_qr(tr_panel_state_t *st) {
    if (st->net_port == 0) st->net_port = TR_DEFAULT_PORT;

    if (!st->net_enabled || !st->net_token[0] || st->net_addr_count == 0) {
        st->net_url[0] = '\0';
        st->qr_valid = false;
        st->qr_url[0] = '\0';
        return;
    }
    if (st->net_addr_index >= st->net_addr_count) {
        st->net_addr_index = 0;
    }

    const char *scheme = st->net_tls ? "https" : "http";
    const char *host = st->net_addrs[st->net_addr_index];
    bool default_port = (st->net_tls && st->net_port == 443) || (!st->net_tls && st->net_port == 80);
    if (default_port) {
        snprintf(st->net_url, sizeof(st->net_url), "%s://%s/?token=%s",
                 scheme, host, st->net_token);
    } else {
        snprintf(st->net_url, sizeof(st->net_url), "%s://%s:%u/?token=%s",
                 scheme, host, (unsigned)st->net_port, st->net_token);
    }

    if (st->qr_valid && strcmp(st->qr_url, st->net_url) == 0) {
        return;
    }
    size_t len = strlen(st->net_url);
    st->qr_valid = miniqr_encode((const uint8_t *)st->net_url, len, st->qr_buf);
    if (st->qr_valid) {
        snprintf(st->qr_url, sizeof(st->qr_url), "%s", st->net_url);
    } else {
        st->qr_url[0] = '\0';
    }
}

static bool autostart_desktop_path(char *out, size_t cap) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(out, cap, "%s/autostart/hyperdesk.desktop", xdg);
        return n > 0 && (size_t)n < cap;
    }
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    int n = snprintf(out, cap, "%s/.config/autostart/hyperdesk.desktop", home);
    return n > 0 && (size_t)n < cap;
}

static bool autostart_is_enabled(void) {
    char path[PATH_MAX];
    if (!autostart_desktop_path(path, sizeof(path))) return false;
    struct stat sb;
    return stat(path, &sb) == 0 && S_ISREG(sb.st_mode);
}

bool tr_panel_autostart_set_enabled(bool enable) {
    char path[PATH_MAX];
    if (!autostart_desktop_path(path, sizeof(path))) return false;
    if (!enable) {
        return unlink(path) == 0 || errno == ENOENT;
    }
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        (void)mkdir(dir, 0755);
    }
    FILE *fp = fopen(path, "w");
    if (!fp) return false;
    fprintf(fp,
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=HyperDesk\n"
            "Exec=hyperdesk up\n"
            "X-GNOME-Autostart-enabled=true\n");
    fclose(fp);
    return true;
}

void tr_panel_sync_peer_incoming_flags(tr_panel_state_t *st) {
    if (!st) return;
    for (size_t i = 0; i < st->peer_count; ++i) {
        tr_panel_peer_t *peer = &st->peers[i];
        peer->incoming = false;
        for (size_t j = 0; j < st->incoming_ip_count; ++j) {
            const char *ip = st->incoming_ips[j];
            if (!ip[0]) continue;
            if ((peer->ipv4[0] && strcmp(peer->ipv4, ip) == 0) ||
                (peer->host[0] && strcmp(peer->host, ip) == 0)) {
                peer->incoming = true;
                break;
            }
        }
    }
}

bool tr_panel_local_http_request(uint16_t port, const char *method, const char *path,
                                 const char *json_body, int timeout_ms,
                                 char *resp_buf, size_t resp_cap,
                                 const char **body_out, size_t *body_len_out,
                                 int *http_status_out) {
    if (http_status_out) *http_status_out = 0;
    if (body_out) *body_out = NULL;
    if (body_len_out) *body_len_out = 0;
    if (!resp_buf || resp_cap < 32) return false;

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return false;
    }

    struct pollfd pfd = { .fd = fd, .events = POLLOUT };
    if (poll(&pfd, 1, 300) <= 0) {
        close(fd);
        return false;
    }
    int so_err = 0;
    socklen_t so_len = sizeof(so_err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
        close(fd);
        return false;
    }

    char req[1024];
    int rlen = 0;
    if (json_body) {
        size_t blen = strlen(json_body);
        rlen = snprintf(req, sizeof(req),
                        "%s %s HTTP/1.1\r\n"
                        "Host: 127.0.0.1:%u\r\n"
                        "Origin: http://127.0.0.1:%u\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n\r\n%s",
                        method, path, (unsigned)port, (unsigned)port, blen, json_body);
    } else {
        rlen = snprintf(req, sizeof(req),
                        "%s %s HTTP/1.1\r\n"
                        "Host: 127.0.0.1:%u\r\n"
                        "Connection: close\r\n\r\n",
                        method, path, (unsigned)port);
    }
    if (rlen <= 0 || (size_t)rlen >= sizeof(req) ||
        send(fd, req, (size_t)rlen, MSG_NOSIGNAL) != rlen) {
        close(fd);
        return false;
    }

    size_t total = 0;
    int64_t deadline = tr_panel_monotonic_ms() + timeout_ms;
    while (total + 1 < resp_cap) {
        int64_t rem = deadline - tr_panel_monotonic_ms();
        if (rem <= 0) break;
        pfd.events = POLLIN;
        if (poll(&pfd, 1, (int)rem) <= 0) break;
        ssize_t n = recv(fd, resp_buf + total, resp_cap - 1 - total, 0);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(fd);
    resp_buf[total] = '\0';

    int status = 0;
    if (strncmp(resp_buf, "HTTP/1.", 7) == 0) {
        const char *sp = strchr(resp_buf, ' ');
        if (sp) status = atoi(sp + 1);
    }
    if (http_status_out) *http_status_out = status;

    const char *body = strstr(resp_buf, "\r\n\r\n");
    if (!body) return false;
    body += 4;
    if (body_out) *body_out = body;
    if (body_len_out) *body_len_out = total - (size_t)(body - resp_buf);
    return status > 0;
}

static bool fetch_local_status_port(uint16_t port, tr_panel_state_t *st) {
    char buf[32768];
    const char *body = NULL;
    size_t blen = 0;
    int status = 0;
    if (!tr_panel_local_http_request(port, "GET", "/api/status", NULL, 350,
                                     buf, sizeof(buf), &body, &blen, &status) ||
        status != 200 || blen == 0) {
        return false;
    }

    tr_jv_t *root = tr_json_parse(body, blen);
    if (!root || !tr_jv_is_obj(root)) {
        tr_json_free(root);
        return false;
    }

    st->host_running = true;
    st->host_port = port;
    const char *name = tr_jv_str(tr_jv_get(root, "name"), NULL);
    if (name && name[0]) snprintf(st->hostname, sizeof(st->hostname), "%s", name);

    st->active_sessions = (int)tr_jv_i64(tr_jv_get(root, "connections"), 0);
    st->incoming_ip_count = 0;
    const tr_jv_t *sessions = tr_jv_get(root, "sessions");
    if (tr_jv_is_arr(sessions)) {
        size_t sn = tr_jv_len(sessions);
        for (size_t si = 0; si < sn && st->incoming_ip_count < 16; ++si) {
            const tr_jv_t *item = tr_jv_at(sessions, si);
            if (!tr_jv_is_obj(item)) continue;
            const char *cip = tr_jv_str(tr_jv_get(item, "clientIp"), NULL);
            if (!cip || !cip[0]) cip = tr_jv_str(tr_jv_get(item, "owner"), NULL);
            if (cip && cip[0]) {
                snprintf(st->incoming_ips[st->incoming_ip_count++],
                         sizeof(st->incoming_ips[0]), "%s", cip);
            }
        }
    }
    tr_panel_sync_peer_incoming_flags(st);

    const tr_jv_t *net = tr_jv_get(root, "network");
    if (tr_jv_is_obj(net)) {
        st->net_enabled = tr_jv_bool(tr_jv_get(net, "enabled"), false);
        st->net_listening = tr_jv_bool(tr_jv_get(net, "listening"), st->net_enabled);
        st->net_tls = tr_jv_bool(tr_jv_get(net, "tls"), false);
        st->net_has_password = tr_jv_bool(tr_jv_get(net, "hasPassword"), false);
        int64_t np = tr_jv_i64(tr_jv_get(net, "port"), TR_DEFAULT_PORT);
        if (np > 0 && np <= 65535) st->net_port = (uint16_t)np;
        const char *tok = tr_jv_str(tr_jv_get(net, "token"), NULL);
        if (tok) snprintf(st->net_token, sizeof(st->net_token), "%s", tok);
        const char *pub = tr_jv_str(tr_jv_get(net, "publicHost"), "");
        snprintf(st->net_public_host, sizeof(st->net_public_host), "%s", pub ? pub : "");
        const char *nerr = tr_jv_str(tr_jv_get(net, "error"), "");
        snprintf(st->net_error, sizeof(st->net_error), "%s", nerr ? nerr : "");
    }

    const char *ver = tr_jv_str(tr_jv_get(root, "version"), NULL);
    if (!ver || !ver[0]) {
        const tr_jv_t *upd = tr_jv_get(root, "update");
        ver = tr_jv_str(tr_jv_get(upd, "current"), NULL);
    }
    if (ver && ver[0]) snprintf(st->version, sizeof(st->version), "%s", ver);

    const tr_jv_t *disps = tr_jv_get(root, "displays");
    if (tr_jv_is_arr(disps)) {
        st->display_count = (int)tr_jv_len(disps);
    }

    tr_json_free(root);
    return true;
}

bool tr_panel_post_local_network(uint16_t port, const char *json_body, tr_panel_state_t *st,
                                 char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (port == 0) return false;

    char buf[4096];
    const char *body = NULL;
    size_t blen = 0;
    int status = 0;
    if (!tr_panel_local_http_request(port, "POST", "/api/network", json_body, 1500,
                                     buf, sizeof(buf), &body, &blen, &status)) {
        return false;
    }
    tr_jv_t *root = (body && blen > 0) ? tr_json_parse(body, blen) : NULL;
    if (status != 200) {
        if (err_out && err_cap > 0 && tr_jv_is_obj(root)) {
            const char *e = tr_jv_str(tr_jv_get(root, "error"), NULL);
            if (e && e[0]) snprintf(err_out, err_cap, "%s", e);
        }
        tr_json_free(root);
        return false;
    }
    if (!root || !tr_jv_is_obj(root)) {
        tr_json_free(root);
        return false;
    }
    st->net_enabled = tr_jv_bool(tr_jv_get(root, "enabled"), false);
    st->net_listening = tr_jv_bool(tr_jv_get(root, "listening"), st->net_enabled);
    st->net_tls = tr_jv_bool(tr_jv_get(root, "tls"), false);
    st->net_has_password = tr_jv_bool(tr_jv_get(root, "hasPassword"), false);
    int64_t np = tr_jv_i64(tr_jv_get(root, "port"), TR_DEFAULT_PORT);
    if (np > 0 && np <= 65535) st->net_port = (uint16_t)np;
    const char *tok = tr_jv_str(tr_jv_get(root, "token"), NULL);
    if (tok) snprintf(st->net_token, sizeof(st->net_token), "%s", tok);
    const char *pub = tr_jv_str(tr_jv_get(root, "publicHost"), "");
    snprintf(st->net_public_host, sizeof(st->net_public_host), "%s", pub ? pub : "");
    st->net_error[0] = '\0';
    tr_json_free(root);
    rebuild_addr_list(st);
    return true;
}

static void populate_mock_peers(tr_panel_state_t *st) {
    st->peer_count = 3;
    memset(st->peers, 0, 3 * sizeof(tr_panel_peer_t));

    snprintf(st->peers[0].id, sizeof(st->peers[0].id), "macbook-pro");
    snprintf(st->peers[0].hostname, sizeof(st->peers[0].hostname), "macbook-pro");
    snprintf(st->peers[0].host, sizeof(st->peers[0].host), "192.168.1.24");
    snprintf(st->peers[0].ipv4, sizeof(st->peers[0].ipv4), "192.168.1.24");
    snprintf(st->peers[0].url, sizeof(st->peers[0].url), "https://macbook-pro.lan.example:7444");
    st->peers[0].port = 7444;
    st->peers[0].tls = true;
    st->peers[0].is_mdns = true;
    st->peers[0].online = true;
    st->peers[0].is_desktop = false;
    st->peers[0].latency_ms = 2;

    snprintf(st->peers[1].id, sizeof(st->peers[1].id), "studio-mac");
    snprintf(st->peers[1].hostname, sizeof(st->peers[1].hostname), "studio-mac");
    snprintf(st->peers[1].host, sizeof(st->peers[1].host), "192.168.1.31");
    snprintf(st->peers[1].ipv4, sizeof(st->peers[1].ipv4), "192.168.1.31");
    snprintf(st->peers[1].url, sizeof(st->peers[1].url), "http://192.168.1.31:7444");
    st->peers[1].port = 7444;
    st->peers[1].is_mdns = true;
    st->peers[1].online = true;
    st->peers[1].is_desktop = true;
    st->peers[1].latency_ms = 4;

    snprintf(st->peers[2].id, sizeof(st->peers[2].id), "workstation");
    snprintf(st->peers[2].hostname, sizeof(st->peers[2].hostname), "workstation");
    snprintf(st->peers[2].host, sizeof(st->peers[2].host), "192.168.1.50");
    snprintf(st->peers[2].ipv4, sizeof(st->peers[2].ipv4), "192.168.1.50");
    snprintf(st->peers[2].url, sizeof(st->peers[2].url), "http://192.168.1.50:7444");
    st->peers[2].port = 7444;
    st->peers[2].is_saved = true;
    st->peers[2].online = false;
    st->peers[2].can_wake = true;
    st->peers[2].is_desktop = true;
    st->peers[2].latency_ms = -1;
}

void tr_panel_refresh_live_state(tr_panel_state_t *st, uint16_t host_port, bool fuzz_mode) {
    if (!st->version[0]) {
        snprintf(st->version, sizeof(st->version), "%s", HYPERDESK_VERSION);
    }
    if (st->net_port == 0) {
        st->net_port = TR_DEFAULT_PORT;
    }

    st->launch_at_login = autostart_is_enabled();

    st->host_running = false;
    uint16_t p1 = host_port ? host_port : TR_DEFAULT_ADMIN_PORT;
    (void)fetch_local_status_port(p1, st);

    if (!st->host_running) {
        st->net_listening = false;
        tr_network_settings_t ns;
        tr_settings_load_network(&ns);
        st->net_enabled = ns.enabled;
        st->net_port = ns.port ? ns.port : TR_DEFAULT_PORT;
        st->net_tls = (ns.tls_cert[0] != '\0' && ns.tls_key[0] != '\0');
        snprintf(st->net_token, sizeof(st->net_token), "%s", ns.token);
        snprintf(st->net_public_host, sizeof(st->net_public_host), "%s", ns.public_host);
        snprintf(st->net_error, sizeof(st->net_error), "Host service is not running");
        tr_display_t disps[16];
        int n = tr_capture_list_displays(disps, 16);
        st->display_count = (n > 0) ? n : 0;
    }

    rebuild_addr_list(st);

    if (fuzz_mode && st->peer_count == 0) {
        populate_mock_peers(st);
    }

    if (!st->hostname[0]) {
        char hbuf[128] = { 0 };
        if (gethostname(hbuf, sizeof(hbuf) - 1) == 0 && hbuf[0]) {
            snprintf(st->hostname, sizeof(st->hostname), "%s", hbuf);
        } else {
            snprintf(st->hostname, sizeof(st->hostname), "linux-host");
        }
    }

    tr_panel_update_share_url_and_qr(st);
}

void tr_panel_populate_preview_state(tr_panel_state_t *st) {
    memset(st, 0, sizeof(*st));
    snprintf(st->hostname, sizeof(st->hostname), "omarchy-workstation");
    snprintf(st->version, sizeof(st->version), "%s", HYPERDESK_VERSION);
    st->host_running = true;
    st->host_port = TR_DEFAULT_ADMIN_PORT;
    st->active_sessions = 0;
    st->display_count = 1;
    st->launch_at_login = true;

    st->net_enabled = true;
    st->net_listening = true;
    st->net_tls = true;
    st->net_port = TR_DEFAULT_PORT;
    snprintf(st->net_token, sizeof(st->net_token), "a8f3c92e1b4d7065");
    snprintf(st->net_public_host, sizeof(st->net_public_host), "omarchy.lan.example");
    snprintf(st->net_addrs[0], sizeof(st->net_addrs[0]), "omarchy.lan.example");
    snprintf(st->net_addrs[1], sizeof(st->net_addrs[1]), "192.168.1.42");
    st->net_addr_count = 2;
    st->net_addr_index = 0;

    populate_mock_peers(st);
    tr_panel_update_share_url_and_qr(st);
}

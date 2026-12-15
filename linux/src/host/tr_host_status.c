#include "tr_host_internal.h"
#include "tr_settings.h"
#include "wol/tr_wol.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <errno.h>
#include <unistd.h>

#ifndef HYPERDESK_VERSION
#ifdef TAILREMOTE_VERSION
#define HYPERDESK_VERSION TAILREMOTE_VERSION
#else
#define HYPERDESK_VERSION "0.2.1"
#endif
#endif

void tr_host_write_display_json(tr_jb_t *jb, const tr_display_t *d) {
    tr_jb_obj_begin(jb);
    tr_jb_kv_str(jb, "id", d->id);
    tr_jb_kv_str(jb, "name", d->name[0] ? d->name : d->id);
    float scale = (d->scale > 0.1f) ? d->scale : 1.0f;
    int32_t logical_w = (int32_t)lroundf((float)d->width / scale);
    int32_t logical_h = (int32_t)lroundf((float)d->height / scale);
    tr_jb_kv_int(jb, "width", logical_w > 0 ? logical_w : d->width);
    tr_jb_kv_int(jb, "height", logical_h > 0 ? logical_h : d->height);
    tr_jb_kv_int(jb, "pixelWidth", d->width);
    tr_jb_kv_int(jb, "pixelHeight", d->height);
    tr_jb_kv_int(jb, "refreshRate", d->refresh_hz > 0 ? d->refresh_hz : 60);
    tr_jb_kv_bool(jb, "primary", d->primary);
    tr_jb_kv_bool(jb, "isVirtual", d->headless);
    if (!d->headless) {
        tr_jb_kv_arr_begin(jb, "modes");
        tr_jb_arr_end(jb);
    }
    tr_jb_obj_end(jb);
}

static void format_host_url(char *out, size_t cap, bool tls, const char *host, uint16_t port) {
    const char *scheme = tls ? "https" : "http";
    bool default_port = (tls && port == 443) || (!tls && port == 80);
    if (default_port) {
        snprintf(out, cap, "%s://%s", scheme, host);
    } else {
        snprintf(out, cap, "%s://%s:%u", scheme, host, (unsigned)port);
    }
}

static char *build_status_json(tr_host_t *host, const tailhttp_req_t *req, bool is_net_req, size_t *out_len) {
    tr_display_t displays[TR_MAX_DISPLAYS];
    int disp_count = tr_capture_list_displays(displays, TR_MAX_DISPLAYS);
    if (disp_count < 0) disp_count = 0;

    bool local = tr_host_is_local_request(host, req, is_net_req);
    bool hevc = tr_encoder_supports_hevc();

    tr_net_iface_t ifaces[16];
    size_t iface_n = tr_net_interfaces(ifaces, 16);

    tr_jb_t jb;
    tr_jb_init(&jb, 2048);
    tr_jb_obj_begin(&jb);

    pthread_mutex_lock(&host->mu);
    tr_jb_kv_str(&jb, "name", host->hostname);
    tr_jb_kv_str(&jb, "platform", "linux");
    tr_jb_kv_str(&jb, "deviceType", host->device_type ? host->device_type : "desktop");
    tr_jb_kv_str(&jb, "language", "en");
    tr_jb_kv_str(&jb, "url", host->url);
    tr_jb_kv_bool(&jb, "screenRecording", disp_count > 0);
    tr_jb_kv_bool(&jb, "accessibility", true);

    tr_jb_kv_arr_begin(&jb, "codecs");
    if (hevc) tr_jb_str(&jb, "H265");
    tr_jb_str(&jb, "H264");
    tr_jb_arr_end(&jb);

    tr_jb_kv_bool(&jb, "sameDevice", local && !host->cfg.allow_local_offer);
    tr_jb_kv_bool(&jb, "localSettings", local);

    tr_jb_kv_arr_begin(&jb, "displays");
    for (int i = 0; i < disp_count; ++i) {
        tr_host_write_display_json(&jb, &displays[i]);
    }
    tr_jb_arr_end(&jb);

    uint64_t active_count = 0;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) active_count++;
    }
    tr_jb_kv_uint(&jb, "connections", active_count);
    tr_jb_kv_str(&jb, "networkError", host->net_error);
    tr_jb_kv_bool(&jb, "launchAtLogin", false);
    tr_jb_kv_bool(&jb, "remoteUnlock", false);
    tr_jb_kv_bool(&jb, "displayModes", true);
    tr_jb_kv_bool(&jb, "virtualDisplays", true);
    tr_jb_kv_bool(&jb, "virtualDisplayDriverInstalled", true);

    tr_jb_kv_arr_begin(&jb, "sessions");
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (!s) continue;
        tailrtc_stats_t rstats;
        memset(&rstats, 0, sizeof(rstats));
        if (s->rtc) tailrtc_get_stats(s->rtc, &rstats);

        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "id", s->id);
        if (s->owner[0]) tr_jb_kv_str(&jb, "clientIp", s->owner);
        tr_jb_kv_bool(&jb, "direct", s->direct);
        tr_jb_kv_str(&jb, "connectionState", rstats.connected ? "connected" : "connecting");
        tr_jb_kv_str(&jb, "iceState", rstats.ice_connected ? "connected" : "checking");
        tr_jb_kv_uint(&jb, "width", s->frame_width);
        tr_jb_kv_uint(&jb, "height", s->frame_height);
        tr_jb_kv_int(&jb, "fps", s->fps);
        tr_jb_kv_uint(&jb, "framesEncoded", atomic_load(&s->frames_encoded));
        if (s->backend[0]) tr_jb_kv_str(&jb, "encoder", s->backend);
        tr_jb_kv_str(&jb, "capture", atomic_load(&s->capture_dmabuf) ? "dmabuf" : "shm");
        tr_jb_kv_str(&jb, "networkPath", "direct");
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);

    if (host->last_session_error[0]) {
        tr_jb_kv_str(&jb, "lastSessionError", host->last_session_error);
    }

    tr_jb_kv_str(&jb, "version", HYPERDESK_VERSION);
    tr_jb_kv_obj_begin(&jb, "update");
    tr_jb_kv_str(&jb, "current", HYPERDESK_VERSION);
    tr_jb_kv_str(&jb, "state", "idle");
    tr_jb_obj_end(&jb);

    bool listening = (host->net_http != NULL);
    bool tls = host->net_tls_active;
    uint16_t net_port = listening ? tailhttp_port(host->net_http)
                                  : (host->net.port ? host->net.port : TR_DEFAULT_PORT);

    tr_jb_kv_obj_begin(&jb, "network");
    tr_jb_kv_bool(&jb, "enabled", host->net.enabled);
    tr_jb_kv_bool(&jb, "listening", listening);
    tr_jb_kv_uint(&jb, "port", net_port);
    tr_jb_kv_str(&jb, "bind", host->net.bind_addr[0] ? host->net.bind_addr : "0.0.0.0");
    tr_jb_kv_bool(&jb, "tls", tls);
    tr_jb_kv_bool(&jb, "hasPassword", host->net.password_hash[0] != '\0');
    tr_jb_kv_str(&jb, "publicHost", host->net.public_host);
    if (local) {
        tr_jb_kv_str(&jb, "tlsCert", host->net.tls_cert);
        tr_jb_kv_str(&jb, "tlsKey", host->net.tls_key);
        tr_jb_kv_str(&jb, "token", host->net.token);
    }
    if (host->net_error[0]) tr_jb_kv_str(&jb, "error", host->net_error);
    tr_jb_kv_arr_begin(&jb, "addresses");
    for (size_t i = 0; i < iface_n; ++i) {
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "name", ifaces[i].name);
        tr_jb_kv_str(&jb, "address", ifaces[i].address);
        tr_jb_kv_str(&jb, "label", ifaces[i].label);
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);
    tr_jb_kv_arr_begin(&jb, "urls");
    if (host->net.public_host[0]) {
        char u[384];
        format_host_url(u, sizeof(u), tls, host->net.public_host, net_port);
        tr_jb_str(&jb, u);
    }
    for (size_t i = 0; i < iface_n; ++i) {
        char u[384];
        format_host_url(u, sizeof(u), tls, ifaces[i].address, net_port);
        tr_jb_str(&jb, u);
    }
    tr_jb_arr_end(&jb);
    tr_jb_obj_end(&jb);

    if (local) {
        tr_jb_kv_obj_begin(&jb, "direct");
        tr_jb_kv_bool(&jb, "enabled", listening);
        tr_jb_kv_uint(&jb, "port", net_port);
        tr_jb_kv_bool(&jb, "tls", tls);
        tr_jb_kv_bool(&jb, "hasPassword", host->net.password_hash[0] != '\0');
        tr_jb_kv_str(&jb, "publicHost", host->net.public_host);
        tr_jb_kv_str(&jb, "token", host->net.token);
        if (host->net_error[0]) tr_jb_kv_str(&jb, "error", host->net_error);
        tr_jb_obj_end(&jb);
    }

    if (host->omarchy.detected) {
        tr_jb_kv_obj_begin(&jb, "omarchy");
        tr_jb_kv_str(&jb, "theme", host->omarchy.theme_name);
        if (host->omarchy.bg[0]) tr_jb_kv_str(&jb, "bg", host->omarchy.bg);
        if (host->omarchy.fg[0]) tr_jb_kv_str(&jb, "fg", host->omarchy.fg);
        if (host->omarchy.accent[0]) tr_jb_kv_str(&jb, "accent", host->omarchy.accent);
        if (host->omarchy.surface[0]) tr_jb_kv_str(&jb, "surface", host->omarchy.surface);
        tr_jb_obj_end(&jb);
    }
    pthread_mutex_unlock(&host->mu);

    tr_lan_iface_t lans[16];
    size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);
    tr_jb_kv_arr_begin(&jb, "lan");
    for (size_t i = 0; i < lan_n; ++i) {
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "mac", lans[i].mac);
        tr_jb_kv_str(&jb, "ip", lans[i].ip);
        tr_jb_kv_str(&jb, "broadcast", lans[i].broadcast);
        tr_jb_kv_str(&jb, "subnet", lans[i].subnet);
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);

    if (lan_n > 0) {
        typedef struct {
            char id[128];
            char name[128];
            char mac[18];
            char broadcast[16];
            char subnet[24];
            char device_type[32];
        } wakeable_row_t;
        wakeable_row_t rows[TR_MAX_SAVED_PEERS + TR_WOL_MAX_CACHED_PEERS];
        size_t row_n = 0;

        /* Include saved peers that have a MAC configured on a local LAN subnet (or unspecified subnet) */
        tr_saved_peer_t saved[TR_MAX_SAVED_PEERS];
        size_t saved_n = tr_settings_load_peers(saved, TR_MAX_SAVED_PEERS);
        for (size_t i = 0; i < saved_n && row_n < (sizeof(rows) / sizeof(rows[0])); ++i) {
            char norm_mac[18];
            if (!saved[i].mac[0] || !tr_wol_normalize_mac(saved[i].mac, norm_mac)) continue;
            const tr_lan_iface_t *matched = NULL;
            if (saved[i].subnet[0]) {
                for (size_t k = 0; k < lan_n; ++k) {
                    if (tr_wol_matches_subnet(&lans[k], 1, saved[i].subnet, NULL)) {
                        matched = &lans[k];
                        break;
                    }
                }
                if (!matched) continue;
            } else {
                matched = &lans[0];
            }
            wakeable_row_t *r = &rows[row_n++];
            memset(r, 0, sizeof(*r));
            snprintf(r->id, sizeof(r->id), "%s", saved[i].id[0] ? saved[i].id : saved[i].name);
            snprintf(r->name, sizeof(r->name), "%s", saved[i].name);
            snprintf(r->mac, sizeof(r->mac), "%s", norm_mac);
            snprintf(r->broadcast, sizeof(r->broadcast), "%s",
                     saved[i].broadcast[0] ? saved[i].broadcast : matched->broadcast);
            snprintf(r->subnet, sizeof(r->subnet), "%s",
                     saved[i].subnet[0] ? saved[i].subnet : matched->subnet);
            snprintf(r->device_type, sizeof(r->device_type), "%s",
                     saved[i].device_type[0] ? saved[i].device_type : "desktop");
        }

        /* Merge WoL cache entries not already listed by MAC */
        tr_wol_cached_peer_t cached[TR_WOL_MAX_CACHED_PEERS];
        size_t cached_n = tr_wol_cache_load(cached, TR_WOL_MAX_CACHED_PEERS);
        for (size_t i = 0; i < cached_n && row_n < (sizeof(rows) / sizeof(rows[0])); ++i) {
            for (size_t li = 0; li < cached[i].lan_count; ++li) {
                const tr_lan_iface_t *matched = NULL;
                for (size_t k = 0; k < lan_n; ++k) {
                    if (tr_wol_matches_subnet(&lans[k], 1, cached[i].lans[li].subnet, cached[i].lans[li].ip)) {
                        matched = &lans[k];
                        break;
                    }
                }
                if (!matched) continue;
                bool dup = false;
                for (size_t r = 0; r < row_n; ++r) {
                    if (strcasecmp(rows[r].mac, cached[i].lans[li].mac) == 0) {
                        dup = true;
                        break;
                    }
                }
                if (dup) break;
                wakeable_row_t *r = &rows[row_n++];
                memset(r, 0, sizeof(*r));
                snprintf(r->id, sizeof(r->id), "%s", cached[i].id);
                snprintf(r->name, sizeof(r->name), "%s", cached[i].name);
                snprintf(r->mac, sizeof(r->mac), "%s", cached[i].lans[li].mac);
                snprintf(r->broadcast, sizeof(r->broadcast), "%s",
                         matched->broadcast[0] ? matched->broadcast : cached[i].lans[li].broadcast);
                snprintf(r->subnet, sizeof(r->subnet), "%s", cached[i].lans[li].subnet);
                snprintf(r->device_type, sizeof(r->device_type), "%s",
                         cached[i].device_type[0] ? cached[i].device_type : "desktop");
                break;
            }
        }

        if (row_n > 0) {
            for (size_t i = 1; i < row_n; ++i) {
                wakeable_row_t key = rows[i];
                size_t j = i;
                while (j > 0 && strcasecmp(rows[j - 1].name, key.name) > 0) {
                    rows[j] = rows[j - 1];
                    j--;
                }
                rows[j] = key;
            }
            tr_jb_kv_arr_begin(&jb, "wakeablePeers");
            for (size_t i = 0; i < row_n; ++i) {
                tr_jb_obj_begin(&jb);
                tr_jb_kv_str(&jb, "id", rows[i].id);
                tr_jb_kv_str(&jb, "name", rows[i].name);
                tr_jb_kv_str(&jb, "mac", rows[i].mac);
                tr_jb_kv_str(&jb, "broadcast", rows[i].broadcast);
                tr_jb_kv_str(&jb, "subnet", rows[i].subnet);
                if (rows[i].device_type[0]) tr_jb_kv_str(&jb, "deviceType", rows[i].device_type);
                tr_jb_obj_end(&jb);
            }
            tr_jb_arr_end(&jb);
        }
    }

    tr_jb_obj_end(&jb);
    return tr_jb_take(&jb, out_len);
}

void tr_host_handle_status(tr_host_t *host, tailhttp_conn_t *conn,
                           const tailhttp_req_t *req, bool is_net_req) {
    tr_host_reap_stale_sessions(host);
    size_t jlen = 0;
    char *json = build_status_json(host, req, is_net_req, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

void tr_host_handle_index_html(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req,
                               bool is_net_req, bool inline_status, const char *extra_headers) {
    char idx_path[PATH_MAX];
    snprintf(idx_path, sizeof(idx_path), "%s/index.html", host->web_dir);
    if (!inline_status || strcmp(req->method, "GET") != 0) {
        if (tailhttp_send_file(conn, idx_path, "text/html; charset=utf-8",
                              extra_headers ? extra_headers : "Cache-Control: no-store\r\n") != 0) {
            tailhttp_send_error(conn, 404, "Web UI index.html not found", NULL, false);
        }
        return;
    }

    int fd = open(idx_path, O_RDONLY);
    if (fd < 0) {
        tailhttp_send_error(conn, 404, "Web UI index.html not found", NULL, false);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 512 * 1024) {
        close(fd);
        tailhttp_send_error(conn, 404, "Web UI index.html not found", NULL, false);
        return;
    }
    char *html = (char *)malloc((size_t)st.st_size + 1);
    if (!html) {
        close(fd);
        tailhttp_send_error(conn, 500, "Out of memory", NULL, false);
        return;
    }
    ssize_t r = read(fd, html, (size_t)st.st_size);
    close(fd);
    if (r != st.st_size) {
        free(html);
        tailhttp_send_error(conn, 500, "Failed to read index.html", NULL, false);
        return;
    }
    html[r] = '\0';

    char *script_pos = strstr(html, "<script");
    if (!script_pos) {
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", html, (size_t)r,
                           extra_headers ? extra_headers : "Cache-Control: no-store\r\n");
        free(html);
        return;
    }

    size_t status_len = 0;
    char *status_json = build_status_json(host, req, is_net_req, &status_len);
    size_t safe_len = 0;
    char *safe_json = status_json ? tr_json_escape_inline_script(status_json, status_len, &safe_len) : NULL;
    free(status_json);

    if (!safe_json) {
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", html, (size_t)r,
                           extra_headers ? extra_headers : "Cache-Control: no-store\r\n");
        free(html);
        return;
    }

    const char *prefix = "<script>window.__trInitialStatus=";
    const char *suffix = ";</script>";
    size_t head_len = (size_t)(script_pos - html);
    size_t tail_len = (size_t)r - head_len;
    size_t total = head_len + strlen(prefix) + safe_len + strlen(suffix) + tail_len;
    char *out = (char *)malloc(total + 1);
    if (out) {
        char *w = out;
        memcpy(w, html, head_len); w += head_len;
        memcpy(w, prefix, strlen(prefix)); w += strlen(prefix);
        memcpy(w, safe_json, safe_len); w += safe_len;
        memcpy(w, suffix, strlen(suffix)); w += strlen(suffix);
        memcpy(w, script_pos, tail_len); w += tail_len;
        *w = '\0';
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", out, total,
                           extra_headers ? extra_headers : "Cache-Control: no-store\r\n");
        free(out);
    } else {
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", html, (size_t)r,
                           extra_headers ? extra_headers : "Cache-Control: no-store\r\n");
    }
    free(safe_json);
    free(html);
}

void tr_host_handle_device(tr_host_t *host, tailhttp_conn_t *conn,
                           const tailhttp_req_t *req, bool is_net_req) {
    char caller[64];
    tr_host_get_caller_ip(host, req, is_net_req, caller, sizeof(caller));
    tr_host_reap_stale_sessions(host);
    bool viewing = false;
    char hostname[128] = {0};
    pthread_mutex_lock(&host->mu);
    snprintf(hostname, sizeof(hostname), "%s", host->hostname);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i] && strcmp(host->sessions[i]->owner, caller) == 0) {
            viewing = true;
            break;
        }
    }
    pthread_mutex_unlock(&host->mu);
    tr_jb_t jb;
    tr_jb_init(&jb, 256);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "service", "hyperdesk");
    tr_jb_kv_str(&jb, "name", hostname);
    tr_jb_kv_str(&jb, "deviceType", host->device_type ? host->device_type : "desktop");
    tr_jb_kv_str(&jb, "language", "en");
    tr_jb_kv_bool(&jb, "viewing", viewing);
    tr_lan_iface_t lans[16];
    size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);
    tr_jb_kv_arr_begin(&jb, "lan");
    for (size_t i = 0; i < lan_n; ++i) {
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "mac", lans[i].mac);
        tr_jb_kv_str(&jb, "ip", lans[i].ip);
        tr_jb_kv_str(&jb, "broadcast", lans[i].broadcast);
        tr_jb_kv_str(&jb, "subnet", lans[i].subnet);
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

void tr_host_handle_wake(tr_host_t *host, tailhttp_conn_t *conn,
                         const tailhttp_req_t *req, bool is_net_req, bool local) {
    (void)is_net_req;
    (void)local;
    tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
    if (!body || !tr_jv_is_obj(body)) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Invalid JSON body.", NULL, false);
        return;
    }
    const char *raw_peer = tr_jv_str(tr_jv_get(body, "peer"), NULL);
    const char *raw_mac = tr_jv_str(tr_jv_get(body, "mac"), NULL);
    const char *raw_bcast = tr_jv_str(tr_jv_get(body, "broadcast"), NULL);
    char peer_query[256] = {0};
    char mac_in[32] = {0};
    char bcast_in[16] = {0};
    if (raw_peer && raw_peer[0]) snprintf(peer_query, sizeof(peer_query), "%s", raw_peer);
    if (raw_mac && raw_mac[0]) snprintf(mac_in, sizeof(mac_in), "%s", raw_mac);
    if (raw_bcast && raw_bcast[0]) snprintf(bcast_in, sizeof(bcast_in), "%s", raw_bcast);
    tr_json_free(body);

    tr_lan_iface_t lans[16];
    size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);

    char hostname[128] = {0};
    pthread_mutex_lock(&host->mu);
    snprintf(hostname, sizeof(hostname), "%s", host->hostname);
    pthread_mutex_unlock(&host->mu);

    tr_wol_wake_result_t wr;
    memset(&wr, 0, sizeof(wr));

    if (peer_query[0]) {
        /* 1. Check saved peers first */
        tr_saved_peer_t saved[TR_MAX_SAVED_PEERS];
        size_t saved_n = tr_settings_load_peers(saved, TR_MAX_SAVED_PEERS);
        for (size_t i = 0; i < saved_n; ++i) {
            bool match = (saved[i].id[0] && strcasecmp(saved[i].id, peer_query) == 0) ||
                         (saved[i].name[0] && strcasecmp(saved[i].name, peer_query) == 0) ||
                         (saved[i].host[0] && strcasecmp(saved[i].host, peer_query) == 0);
            if (match && saved[i].mac[0]) {
                tr_lan_iface_t target;
                memset(&target, 0, sizeof(target));
                snprintf(target.mac, sizeof(target.mac), "%s", saved[i].mac);
                snprintf(target.broadcast, sizeof(target.broadcast), "%s", saved[i].broadcast);
                snprintf(target.subnet, sizeof(target.subnet), "%s", saved[i].subnet);
                tr_wol_wake_local(&target, 1, bcast_in[0] ? bcast_in : NULL,
                                  hostname, lans, lan_n, NULL, NULL, &wr);
                if (!wr.ok) {
                    tailhttp_send_error(conn, wr.http_status ? wr.http_status : 500,
                                        wr.error[0] ? wr.error : "Could not send Wake-on-LAN packet.",
                                        NULL, false);
                    return;
                }
                goto send_ok;
            }
        }

        /* 2. Check WoL cache */
        tr_wol_cached_peer_t cached_list[TR_WOL_MAX_CACHED_PEERS];
        size_t cached_n = tr_wol_cache_load(cached_list, TR_WOL_MAX_CACHED_PEERS);
        tr_wol_cached_peer_t found;
        bool has_cached = tr_wol_cache_find_query(cached_list, cached_n, peer_query, &found);
        tr_lan_iface_t target_ifaces[TR_WOL_MAX_PEER_LANS];
        size_t target_n = has_cached
                              ? tr_wol_resolve_interfaces(peer_query, &found, target_ifaces, TR_WOL_MAX_PEER_LANS)
                              : 0;
        if (target_n > 0) {
            tr_wol_wake_local(target_ifaces, target_n, bcast_in[0] ? bcast_in : NULL,
                              hostname, lans, lan_n, NULL, NULL, &wr);
            if (!wr.ok) {
                tailhttp_send_error(conn, wr.http_status ? wr.http_status : 500,
                                    wr.error[0] ? wr.error : "Could not send Wake-on-LAN packet.",
                                    NULL, false);
                return;
            }
            goto send_ok;
        }

        /* 3. Raw MAC passed in peer field */
        char norm_mac[18];
        if (!tr_wol_normalize_mac(peer_query, norm_mac)) {
            char emsg[320];
            snprintf(emsg, sizeof(emsg), "No MAC address found for '%s'.", peer_query);
            tailhttp_send_error(conn, 404, emsg, NULL, false);
            return;
        }
        char err[192] = {0};
        int status = 500;
        if (tr_wol_send_magic_packet(norm_mac, bcast_in[0] ? bcast_in : NULL,
                                     lans, lan_n, err, sizeof(err), &status) != 0) {
            tailhttp_send_error(conn, status,
                                err[0] ? err : "Could not send Wake-on-LAN packet.",
                                NULL, false);
            return;
        }
        wr.ok = true;
        snprintf(wr.mac, sizeof(wr.mac), "%s", norm_mac);
        snprintf(wr.via, sizeof(wr.via), "%s", hostname);
    } else {
        char norm_mac[18];
        if (!tr_wol_normalize_mac(mac_in, norm_mac)) {
            tailhttp_send_error(conn, 400, "Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.",
                                NULL, false);
            return;
        }
        char err[192] = {0};
        int status = 500;
        if (tr_wol_send_magic_packet(norm_mac, bcast_in[0] ? bcast_in : NULL,
                                     lans, lan_n, err, sizeof(err), &status) != 0) {
            tailhttp_send_error(conn, status,
                                err[0] ? err : "Could not send Wake-on-LAN packet.",
                                NULL, false);
            return;
        }
        wr.ok = true;
        snprintf(wr.mac, sizeof(wr.mac), "%s", norm_mac);
        snprintf(wr.via, sizeof(wr.via), "%s", hostname);
    }

send_ok:
    {
        tr_jb_t jb;
        tr_jb_init(&jb, 192);
        tr_jb_obj_begin(&jb);
        tr_jb_kv_bool(&jb, "ok", true);
        tr_jb_kv_str(&jb, "mac", wr.mac);
        tr_jb_kv_str(&jb, "via", wr.via);
        tr_jb_kv_bool(&jb, "relayed", false);
        tr_jb_obj_end(&jb);
        size_t jlen = 0;
        char *json = tr_jb_take(&jb, &jlen);
        tailhttp_send_json(conn, 200, json, jlen, NULL);
        free(json);
    }
}

void tr_host_handle_peers_route(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req) {
    (void)host;
    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/peers") == 0) {
        tr_saved_peer_t peers[TR_MAX_SAVED_PEERS];
        size_t count = tr_settings_load_peers(peers, TR_MAX_SAVED_PEERS);
        tr_jb_t jb;
        tr_jb_init(&jb, 512);
        tr_jb_obj_begin(&jb);
        tr_jb_kv_arr_begin(&jb, "peers");
        for (size_t i = 0; i < count; ++i) {
            tr_jb_obj_begin(&jb);
            tr_jb_kv_str(&jb, "id", peers[i].id);
            tr_jb_kv_str(&jb, "name", peers[i].name);
            tr_jb_kv_str(&jb, "host", peers[i].host);
            tr_jb_kv_uint(&jb, "port", peers[i].port ? peers[i].port : TR_DEFAULT_PORT);
            tr_jb_kv_bool(&jb, "tls", peers[i].tls);
            if (peers[i].token[0]) tr_jb_kv_str(&jb, "token", peers[i].token);
            if (peers[i].mac[0]) tr_jb_kv_str(&jb, "mac", peers[i].mac);
            if (peers[i].broadcast[0]) tr_jb_kv_str(&jb, "broadcast", peers[i].broadcast);
            if (peers[i].subnet[0]) tr_jb_kv_str(&jb, "subnet", peers[i].subnet);
            if (peers[i].device_type[0]) tr_jb_kv_str(&jb, "deviceType", peers[i].device_type);
            tr_jb_obj_end(&jb);
        }
        tr_jb_arr_end(&jb);
        tr_jb_obj_end(&jb);
        size_t jlen = 0;
        char *json = tr_jb_take(&jb, &jlen);
        tailhttp_send_json(conn, 200, json, jlen, NULL);
        free(json);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/peers") == 0) {
        tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
        if (!body || !tr_jv_is_obj(body)) {
            tr_json_free(body);
            tailhttp_send_error(conn, 400, "Invalid JSON body.", NULL, false);
            return;
        }
        tr_saved_peer_t p;
        memset(&p, 0, sizeof(p));
        const char *id = tr_jv_str(tr_jv_get(body, "id"), "");
        const char *name = tr_jv_str(tr_jv_get(body, "name"), "");
        const char *phost = tr_jv_str(tr_jv_get(body, "host"), "");
        int64_t port = tr_jv_i64(tr_jv_get(body, "port"), TR_DEFAULT_PORT);
        p.tls = tr_jv_bool(tr_jv_get(body, "tls"), false);
        const char *tok = tr_jv_str(tr_jv_get(body, "token"), "");
        const char *mac = tr_jv_str(tr_jv_get(body, "mac"), "");
        const char *bcast = tr_jv_str(tr_jv_get(body, "broadcast"), "");
        const char *subnet = tr_jv_str(tr_jv_get(body, "subnet"), "");
        const char *dtype = tr_jv_str(tr_jv_get(body, "deviceType"), "desktop");

        if (!name[0] || !phost[0] || port < 1 || port > 65535) {
            tr_json_free(body);
            tailhttp_send_error(conn, 400, "Peer requires name, host, and valid port.", NULL, false);
            return;
        }
        snprintf(p.id, sizeof(p.id), "%s", id[0] ? id : name);
        snprintf(p.name, sizeof(p.name), "%s", name);
        snprintf(p.host, sizeof(p.host), "%s", phost);
        p.port = (uint16_t)port;
        snprintf(p.token, sizeof(p.token), "%s", tok);
        if (mac[0]) {
            char norm[18];
            if (!tr_wol_normalize_mac(mac, norm)) {
                tr_json_free(body);
                tailhttp_send_error(conn, 400, "Invalid MAC address.", NULL, false);
                return;
            }
            snprintf(p.mac, sizeof(p.mac), "%s", norm);
        }
        snprintf(p.broadcast, sizeof(p.broadcast), "%s", bcast);
        snprintf(p.subnet, sizeof(p.subnet), "%s", subnet);
        snprintf(p.device_type, sizeof(p.device_type), "%s", dtype[0] ? dtype : "desktop");
        tr_json_free(body);

        errno = 0;
        if (!tr_settings_upsert_peer(&p)) {
            if (errno == ENOSPC) {
                tailhttp_send_error(conn, 409, "Maximum number of saved peers (32) reached.", NULL, false);
            } else {
                tailhttp_send_error(conn, 500, "Failed to save peer.", NULL, false);
            }
            return;
        }
        tailhttp_send_json(conn, 200, "{\"ok\":true}", 11, NULL);
        return;
    }

    if (strcmp(req->method, "DELETE") == 0 && strncmp(req->path, "/api/peers/", 11) == 0 &&
        req->path[11] != '\0') {
        const char *target = req->path + 11;
        if (!tr_settings_remove_peer(target)) {
            tailhttp_send_error(conn, 404, "Peer not found.", NULL, false);
            return;
        }
        tailhttp_send_json(conn, 200, "{\"ok\":true}", 11, NULL);
        return;
    }

    tailhttp_send_error(conn, 405, "Method not allowed.", NULL, false);
}

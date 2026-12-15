#include "tr_host_internal.h"
#include "tr_argon2id.h"
#include "tr_settings.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TR_AUTH_MAX_FAILS 10
#define TR_AUTH_WINDOW_MS 60000ULL

static bool is_loopback_ip(const char *ip) {
    return ip && (strcmp(ip, "127.0.0.1") == 0 || strcmp(ip, "::1") == 0);
}

void tr_host_get_caller_ip(const tr_host_t *host, const tailhttp_req_t *req, bool is_net_req,
                           char *out, size_t cap) {
    (void)host;
    (void)is_net_req;
    if (!out || cap == 0) return;
    snprintf(out, cap, "%s", (req && req->peer_ip[0]) ? req->peer_ip : "");
}

bool tr_host_is_local_request(const tr_host_t *host, const tailhttp_req_t *req, bool is_net_req) {
    if (!host || !req || is_net_req) return false;
    if (!is_loopback_ip(req->peer_ip)) return false;
    const char *host_hdr = tailhttp_header(req, "Host");
    if (!host_hdr || !host_hdr[0]) return false;
    uint16_t bound_port = host->http ? tailhttp_port(host->http) : host->cfg.admin_port;
    char expected_ip[64];
    char expected_lh[64];
    snprintf(expected_ip, sizeof(expected_ip), "127.0.0.1:%u", (unsigned)bound_port);
    snprintf(expected_lh, sizeof(expected_lh), "localhost:%u", (unsigned)bound_port);
    return strcmp(host_hdr, expected_ip) == 0 || strcmp(host_hdr, expected_lh) == 0;
}

static bool auth_is_rate_limited(tr_host_t *host, const char *ip) {
    uint64_t now = tr_host_now_ms();
    bool limited = false;
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_AUTH_TRACK; ++i) {
        if (host->auth_fails[i].ip[0] && strcmp(host->auth_fails[i].ip, ip) == 0) {
            if (now - host->auth_fails[i].window_start_ms > TR_AUTH_WINDOW_MS) {
                host->auth_fails[i].fails = 0;
            } else if (host->auth_fails[i].fails >= TR_AUTH_MAX_FAILS) {
                limited = true;
            }
            break;
        }
    }
    pthread_mutex_unlock(&host->mu);
    return limited;
}

static void auth_record_failure(tr_host_t *host, const char *ip) {
    uint64_t now = tr_host_now_ms();
    pthread_mutex_lock(&host->mu);
    int slot = -1;
    for (int i = 0; i < TR_MAX_AUTH_TRACK; ++i) {
        if (host->auth_fails[i].ip[0] && strcmp(host->auth_fails[i].ip, ip) == 0) {
            slot = i;
            break;
        }
        if (!host->auth_fails[i].ip[0] && slot < 0) slot = i;
    }
    if (slot < 0) slot = 0;
    auth_fail_entry_t *e = &host->auth_fails[slot];
    if (strcmp(e->ip, ip) != 0 || now - e->window_start_ms > TR_AUTH_WINDOW_MS) {
        snprintf(e->ip, sizeof(e->ip), "%s", ip);
        e->fails = 1;
        e->window_start_ms = now;
    } else {
        e->fails++;
    }
    pthread_mutex_unlock(&host->mu);
}

static void auth_clear_failures(tr_host_t *host, const char *ip) {
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_AUTH_TRACK; ++i) {
        if (host->auth_fails[i].ip[0] && strcmp(host->auth_fails[i].ip, ip) == 0) {
            host->auth_fails[i].ip[0] = '\0';
            host->auth_fails[i].fails = 0;
            break;
        }
    }
    pthread_mutex_unlock(&host->mu);
}

static bool compute_expected_cookie(tr_host_t *host, char *out, size_t cap, uint64_t *auth_gen_out) {
    char token_copy[65] = {0};
    char pw_hash_copy[160] = {0};
    uint64_t gen = 0;
    pthread_mutex_lock(&host->mu);
    snprintf(token_copy, sizeof(token_copy), "%s", host->net.token);
    snprintf(pw_hash_copy, sizeof(pw_hash_copy), "%s", host->net.password_hash);
    gen = host->auth_gen;
    pthread_mutex_unlock(&host->mu);
    bool ok = tr_auth_derive_session_cookie(token_copy, pw_hash_copy, out, cap);
    tr_argon2id_secure_zero(token_copy, sizeof(token_copy));
    tr_argon2id_secure_zero(pw_hash_copy, sizeof(pw_hash_copy));
    if (ok && auth_gen_out) *auth_gen_out = gen;
    return ok;
}

static bool is_auth_cookie_valid(tr_host_t *host, const tailhttp_req_t *req, uint64_t *auth_gen_out) {
    char cookie[128] = {0};
    if (!tailhttp_cookie(req, "hd_auth", cookie, sizeof(cookie))) return false;
    char expected[65] = {0};
    uint64_t gen = 0;
    bool ok = compute_expected_cookie(host, expected, sizeof(expected), &gen) &&
              tailhttp_const_time_eq(cookie, expected);
    tr_argon2id_secure_zero(cookie, sizeof(cookie));
    tr_argon2id_secure_zero(expected, sizeof(expected));
    if (!ok) return false;
    if (auth_gen_out) *auth_gen_out = gen;
    return true;
}

static bool host_is_streaming(const tailhttp_req_t *req, void *userdata) {
    (void)userdata;
    return strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/files/upload") == 0;
}

static void host_on_network_request(tailhttp_conn_t *conn, const tailhttp_req_t *req, void *userdata);

tailhttp_server_t *tr_host_start_network_listener(tr_host_t *host, const tr_network_settings_t *net,
                                                  char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!host || !net) return NULL;

    bool has_cert = net->tls_cert[0] != '\0';
    bool has_key = net->tls_key[0] != '\0';
    if (has_cert != has_key) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Both tlsCert and tlsKey must be configured together.");
        }
        return NULL;
    }

    tailhttp_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.bind_addr = net->bind_addr[0] ? net->bind_addr : "0.0.0.0";
    cfg.port = net->port ? net->port : TR_DEFAULT_PORT;
    if (has_cert && has_key) {
        cfg.tls_cert_path = net->tls_cert;
        cfg.tls_key_path = net->tls_key;
    }
    cfg.on_request = host_on_network_request;
    cfg.is_streaming = host_is_streaming;
    cfg.userdata = host;

    tailhttp_server_t *srv = tailhttp_create(&cfg);
    if (!srv) {
        if (err_out && err_cap > 0) {
            if (has_cert) {
                snprintf(err_out, err_cap,
                         "Failed to load TLS certificate/key (%s).", net->tls_cert);
            } else {
                snprintf(err_out, err_cap, "Failed to initialize network listener.");
            }
        }
        return NULL;
    }
    if (tailhttp_start(srv) != 0) {
        tailhttp_destroy(srv);
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Failed to bind %s:%u.",
                     cfg.bind_addr, (unsigned)cfg.port);
        }
        return NULL;
    }
    return srv;
}

static void handle_network_control(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req) {
    tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
    const tr_jv_t *en_val = tr_jv_get(body, "enabled");
    const tr_jv_t *port_val = tr_jv_get(body, "port");
    const tr_jv_t *bind_val = tr_jv_get(body, "bind");
    const tr_jv_t *cert_val = tr_jv_get(body, "tlsCert");
    const tr_jv_t *key_val = tr_jv_get(body, "tlsKey");
    const tr_jv_t *pub_val = tr_jv_get(body, "publicHost");
    const tr_jv_t *pw_val = tr_jv_get(body, "password");
    bool clear_pw = tr_jv_bool(tr_jv_get(body, "clearPassword"), false);
    bool want_rotate = tr_jv_bool(tr_jv_get(body, "rotate"), false) ||
                       tr_jv_bool(tr_jv_get(body, "rotateToken"), false);

    bool has_enabled = (en_val != NULL);
    bool want_enabled = has_enabled ? tr_jv_bool(en_val, false) : false;
    bool has_port = (port_val != NULL);
    bool has_bind = (bind_val != NULL && tr_jv_is_str(bind_val));
    bool has_cert = (cert_val != NULL && tr_jv_is_str(cert_val));
    bool has_key = (key_val != NULL && tr_jv_is_str(key_val));
    bool has_pub = (pub_val != NULL && tr_jv_is_str(pub_val));
    bool has_pw = (pw_val != NULL && tr_jv_is_str(pw_val));

    char new_bind[64] = {0};
    char new_cert[512] = {0};
    char new_key[512] = {0};
    char new_pub[256] = {0};
    char new_pw[TR_PASSWORD_MAX_LEN + 2] = {0};
    size_t new_pw_len = 0;
    bool pw_too_long = false;
    if (has_bind) snprintf(new_bind, sizeof(new_bind), "%s", tr_jv_str(bind_val, "0.0.0.0"));
    if (has_cert) snprintf(new_cert, sizeof(new_cert), "%s", tr_jv_str(cert_val, ""));
    if (has_key) snprintf(new_key, sizeof(new_key), "%s", tr_jv_str(key_val, ""));
    if (has_pub) snprintf(new_pub, sizeof(new_pub), "%s", tr_jv_str(pub_val, ""));
    if (has_pw) {
        const char *ps = tr_jv_str(pw_val, "");
        new_pw_len = strlen(ps);
        if (new_pw_len > TR_PASSWORD_MAX_LEN) {
            pw_too_long = true;
        } else if (new_pw_len > 0) {
            memcpy(new_pw, ps, new_pw_len);
            new_pw[new_pw_len] = '\0';
        }
    }

    uint16_t admin_port = host->http ? tailhttp_port(host->http) : host->cfg.admin_port;
    uint16_t parsed_port = 0;
    bool port_ok = !has_port || tr_settings_parse_port_jv(port_val, admin_port, &parsed_port);
    tr_json_free(body);

    if (!port_ok) {
        tr_argon2id_secure_zero(new_pw, sizeof(new_pw));
        tailhttp_send_error(conn, 400,
                            "Port must be between 1024 and 65535 (excluding admin port).",
                            NULL, false);
        return;
    }
    if (pw_too_long || (has_pw && !clear_pw && new_pw_len > 0 && new_pw_len < TR_PASSWORD_MIN_LEN)) {
        tr_argon2id_secure_zero(new_pw, sizeof(new_pw));
        tailhttp_send_error(conn, 400,
                            "Password must be between 6 and 256 characters.",
                            NULL, false);
        return;
    }

    pthread_mutex_lock(&host->net_ctrl_mu);

    pthread_mutex_lock(&host->mu);
    tr_network_settings_t prev = host->net;
    bool was_listening = (host->net_http != NULL);
    pthread_mutex_unlock(&host->mu);

    tr_network_settings_t next = prev;
    if (has_enabled) next.enabled = want_enabled;
    if (has_port) next.port = parsed_port;
    if (has_bind) {
        snprintf(next.bind_addr, sizeof(next.bind_addr), "%s",
                 new_bind[0] ? new_bind : "0.0.0.0");
    }
    if (has_cert) snprintf(next.tls_cert, sizeof(next.tls_cert), "%s", new_cert);
    if (has_key) snprintf(next.tls_key, sizeof(next.tls_key), "%s", new_key);
    if (has_pub) snprintf(next.public_host, sizeof(next.public_host), "%s", new_pub);
    bool password_changed = false;
    if (clear_pw || (has_pw && new_pw_len == 0)) {
        if (next.password_hash[0] != '\0') {
            next.password_hash[0] = '\0';
            password_changed = true;
        }
    } else if (has_pw && new_pw_len > 0) {
        char hashed[TR_ARGON2ID_ENCODED_MAX] = {0};
        pthread_mutex_lock(&host->auth_kdf_mu);
        bool hashed_ok = tr_argon2id_hash_password(new_pw, new_pw_len, hashed, sizeof(hashed));
        pthread_mutex_unlock(&host->auth_kdf_mu);
        tr_argon2id_secure_zero(new_pw, sizeof(new_pw));
        if (!hashed_ok) {
            pthread_mutex_unlock(&host->net_ctrl_mu);
            tailhttp_send_error(conn, 500, "Failed to hash password.", NULL, false);
            return;
        }
        snprintf(next.password_hash, sizeof(next.password_hash), "%s", hashed);
        tr_argon2id_secure_zero(hashed, sizeof(hashed));
        password_changed = true;
    }
    tr_argon2id_secure_zero(new_pw, sizeof(new_pw));
    if (want_rotate) {
        if (!tr_host_generate_random_hex(next.token, 16)) {
            pthread_mutex_unlock(&host->net_ctrl_mu);
            tailhttp_send_error(conn, 500, "Failed to generate secure access token.", NULL, false);
            return;
        }
    }

    if ((next.tls_cert[0] != '\0') != (next.tls_key[0] != '\0')) {
        pthread_mutex_unlock(&host->net_ctrl_mu);
        tailhttp_send_error(conn, 400,
                            "Both tlsCert and tlsKey must be set together (or both cleared).",
                            NULL, false);
        return;
    }

    bool listener_changed =
        (next.port != prev.port) ||
        (strcmp(next.bind_addr, prev.bind_addr) != 0) ||
        (strcmp(next.tls_cert, prev.tls_cert) != 0) ||
        (strcmp(next.tls_key, prev.tls_key) != 0);
    bool need_start = next.enabled && (!was_listening || listener_changed);

    tailhttp_server_t *new_srv = NULL;
    if (need_start) {
        char err[256] = {0};
        new_srv = tr_host_start_network_listener(host, &next, err, sizeof(err));
        if (!new_srv) {
            pthread_mutex_lock(&host->mu);
            snprintf(host->net_error, sizeof(host->net_error), "%s",
                     err[0] ? err : "Failed to start network listener.");
            pthread_mutex_unlock(&host->mu);
            pthread_mutex_unlock(&host->net_ctrl_mu);
            tailhttp_send_error(conn, 500,
                                err[0] ? err : "Failed to start network listener.",
                                NULL, false);
            return;
        }
        next.port = tailhttp_port(new_srv);
    }

    if (!tr_settings_save_network(&next)) {
        if (new_srv) {
            tailhttp_stop(new_srv);
            tailhttp_destroy(new_srv);
        }
        pthread_mutex_unlock(&host->net_ctrl_mu);
        tailhttp_send_error(conn, 500, "Failed to persist network settings.", NULL, false);
        return;
    }

    tailhttp_server_t *to_stop = NULL;
    tr_session_t *to_close[TR_MAX_SESSIONS];
    int close_count = 0;
    bool need_wake = false;
    char url_copy[384] = {0};

    pthread_mutex_lock(&host->mu);
    host->net = next;
    if (new_srv) {
        to_stop = host->net_http;
        host->net_http = new_srv;
        host->net_tls_active = tailhttp_is_tls(new_srv);
    } else if (!next.enabled && host->net_http) {
        to_stop = host->net_http;
        host->net_http = NULL;
        host->net_tls_active = false;
    }
    host->net_error[0] = '\0';
    tr_host_rebuild_url_locked(host);
    snprintf(url_copy, sizeof(url_copy), "%s", host->url);

    if (want_rotate || password_changed || listener_changed || (has_enabled && !want_enabled)) {
        host->auth_gen++;
        for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
            tr_session_t *s = host->sessions[i];
            if (s && s->direct) {
                tr_host_detach_session_locked(host, s);
                to_close[close_count++] = s;
            }
        }
        if (close_count > 0) {
            tr_host_refresh_idle_inhibit_locked(host);
            need_wake = tr_host_update_idle_state_locked(host);
        }
    }
    bool listening = (host->net_http != NULL);
    bool tls = host->net_tls_active;
    pthread_mutex_unlock(&host->mu);

    tr_host_sync_mdns(host);
    pthread_mutex_unlock(&host->net_ctrl_mu);

    for (int i = 0; i < close_count; ++i) {
        tr_host_teardown_session_resources(to_close[i]);
    }
    if (need_wake) tr_host_wake_reaper(host);
    if (to_stop) {
        tailhttp_stop(to_stop);
        tailhttp_destroy(to_stop);
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_bool(&jb, "enabled", next.enabled);
    tr_jb_kv_bool(&jb, "listening", listening);
    tr_jb_kv_uint(&jb, "port", next.port);
    tr_jb_kv_str(&jb, "bind", next.bind_addr);
    tr_jb_kv_bool(&jb, "tls", tls);
    tr_jb_kv_str(&jb, "publicHost", next.public_host);
    tr_jb_kv_str(&jb, "tlsCert", next.tls_cert);
    tr_jb_kv_str(&jb, "tlsKey", next.tls_key);
    tr_jb_kv_str(&jb, "token", next.token);
    tr_jb_kv_bool(&jb, "hasPassword", next.password_hash[0] != '\0');
    tr_jb_kv_str(&jb, "url", url_copy);
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

static void host_handle_request(tr_host_t *host, tailhttp_conn_t *conn,
                                const tailhttp_req_t *req, bool is_net_req) {
    const char *host_hdr = tailhttp_header(req, "Host");
    if (!host_hdr || !host_hdr[0]) {
        tailhttp_send_error(conn, 403, "Host header required.", NULL, false);
        return;
    }

    bool local = tr_host_is_local_request(host, req, is_net_req);
    if (!is_net_req && !local) {
        tailhttp_send_error(conn, 403, "Local access required.", NULL, false);
        return;
    }

    bool is_tls = is_net_req && host->net_tls_active;
    char expected_origin[320];
    snprintf(expected_origin, sizeof(expected_origin), "%s://%s",
             is_tls ? "https" : "http", host_hdr);

    /* Enforce Origin match on state-changing API requests */
    if (strcmp(req->method, "POST") == 0 || strcmp(req->method, "DELETE") == 0 ||
        strcmp(req->method, "PUT") == 0 || strcmp(req->method, "PATCH") == 0) {
        const char *origin = tailhttp_header(req, "Origin");
        if (!tailhttp_origin_matches(origin, expected_origin)) {
            tailhttp_send_error(conn, 403, "Open this action from HyperDesk.", NULL, false);
            return;
        }
    }

    /* Network listener token/cookie authentication */
    uint64_t req_auth_gen = 0;
    if (is_net_req) {
        const char *secure_attr = is_tls ? "; Secure" : "";
        char qtok[128] = {0};
        if (strcmp(req->method, "GET") == 0 && strncmp(req->path, "/api/", 5) != 0 &&
            tailhttp_query_param(req, "token", qtok, sizeof(qtok)) && qtok[0]) {
            if (auth_is_rate_limited(host, req->peer_ip)) {
                tailhttp_send_error(conn, 429, "Too many failed attempts. Try again in a minute.", NULL, true);
                return;
            }
            char cur_tok[65] = {0};
            pthread_mutex_lock(&host->mu);
            snprintf(cur_tok, sizeof(cur_tok), "%s", host->net.token);
            pthread_mutex_unlock(&host->mu);
            if (tailhttp_const_time_eq(qtok, cur_tok)) {
                auth_clear_failures(host, req->peer_ip);
                char expected_cookie[65] = {0};
                if (!compute_expected_cookie(host, expected_cookie, sizeof(expected_cookie), NULL)) {
                    tr_argon2id_secure_zero(cur_tok, sizeof(cur_tok));
                    tailhttp_send_error(conn, 500, "Authentication error.", NULL, true);
                    return;
                }
                char cookie_hdr[256];
                snprintf(cookie_hdr, sizeof(cookie_hdr),
                         "Cache-Control: no-store\r\n"
                         "Referrer-Policy: no-referrer\r\n"
                         "Set-Cookie: hd_auth=%s; HttpOnly; SameSite=Strict; Path=/%s\r\n",
                         expected_cookie, secure_attr);
                tr_argon2id_secure_zero(cur_tok, sizeof(cur_tok));
                tr_argon2id_secure_zero(expected_cookie, sizeof(expected_cookie));
                tr_host_handle_index_html(host, conn, req, is_net_req, true, cookie_hdr);
                return;
            }
            tr_argon2id_secure_zero(cur_tok, sizeof(cur_tok));
            auth_record_failure(host, req->peer_ip);
        }

        if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/auth") == 0) {
            if (auth_is_rate_limited(host, req->peer_ip)) {
                tailhttp_send_error(conn, 429, "Too many failed attempts. Try again in a minute.", NULL, true);
                return;
            }
            tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
            const char *raw = tr_jv_str(tr_jv_get(body, "token"), NULL);
            if (!raw || !raw[0]) raw = tr_jv_str(tr_jv_get(body, "password"), "");

            char cand_raw[TR_PASSWORD_MAX_LEN + 1] = {0};
            char cand_trim[TR_PASSWORD_MAX_LEN + 1] = {0};
            size_t raw_len = raw ? strlen(raw) : 0;
            bool within_cap = (raw_len > 0 && raw_len <= TR_PASSWORD_MAX_LEN);
            if (within_cap) {
                memcpy(cand_raw, raw, raw_len);
                cand_raw[raw_len] = '\0';
                const char *ts = raw;
                const char *te = raw + raw_len;
                while (ts < te && isspace((unsigned char)*ts)) ts++;
                while (te > ts && isspace((unsigned char)te[-1])) te--;
                size_t tlen = (size_t)(te - ts);
                memcpy(cand_trim, ts, tlen);
                cand_trim[tlen] = '\0';
            }
            tr_json_free(body);

            char cur_tok[65] = {0};
            char cur_pw_hash[160] = {0};
            pthread_mutex_lock(&host->mu);
            snprintf(cur_tok, sizeof(cur_tok), "%s", host->net.token);
            snprintf(cur_pw_hash, sizeof(cur_pw_hash), "%s", host->net.password_hash);
            pthread_mutex_unlock(&host->mu);

            bool valid = within_cap && tailhttp_const_time_eq(cand_trim, cur_tok);
            if (!valid && within_cap && cur_pw_hash[0] != '\0') {
                pthread_mutex_lock(&host->auth_kdf_mu);
                valid = tr_argon2id_verify(cur_pw_hash, cand_raw, raw_len);
                pthread_mutex_unlock(&host->auth_kdf_mu);
            }
            tr_argon2id_secure_zero(cand_raw, sizeof(cand_raw));
            tr_argon2id_secure_zero(cand_trim, sizeof(cand_trim));
            tr_argon2id_secure_zero(cur_tok, sizeof(cur_tok));
            tr_argon2id_secure_zero(cur_pw_hash, sizeof(cur_pw_hash));

            if (!valid) {
                auth_record_failure(host, req->peer_ip);
                tailhttp_send_error(conn, 401, "Incorrect password or access token.", NULL, true);
                return;
            }
            auth_clear_failures(host, req->peer_ip);
            char expected_cookie[65] = {0};
            if (!compute_expected_cookie(host, expected_cookie, sizeof(expected_cookie), NULL)) {
                tailhttp_send_error(conn, 500, "Authentication error.", NULL, true);
                return;
            }
            char cookie_hdr[256];
            snprintf(cookie_hdr, sizeof(cookie_hdr),
                     "Set-Cookie: hd_auth=%s; HttpOnly; SameSite=Strict; Path=/%s\r\n",
                     expected_cookie, secure_attr);
            tr_argon2id_secure_zero(expected_cookie, sizeof(expected_cookie));
            tailhttp_send_json(conn, 200, "{}", 2, cookie_hdr);
            return;
        }

        if (strncmp(req->path, "/api/", 5) == 0 && !is_auth_cookie_valid(host, req, &req_auth_gen)) {
            tailhttp_send_error(conn, 401, "Authentication required.", NULL, true);
            return;
        }
    }

    /* API Routes */
    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/device") == 0) {
        tr_host_handle_device(host, conn, req, is_net_req);
        return;
    }

    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/status") == 0) {
        tr_host_handle_status(host, conn, req, is_net_req);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/wake") == 0) {
        tr_host_handle_wake(host, conn, req, is_net_req, local);
        return;
    }

    if (strcmp(req->method, "POST") == 0 &&
        (strcmp(req->path, "/api/network") == 0 || strcmp(req->path, "/api/direct") == 0)) {
        if (!local) {
            tailhttp_send_error(conn, 403, "Local access required.", NULL, false);
            return;
        }
        handle_network_control(host, conn, req);
        return;
    }

    if (strcmp(req->path, "/api/peers") == 0 || strncmp(req->path, "/api/peers/", 11) == 0) {
        if (!local) {
            tailhttp_send_error(conn, 403, "Local access required.", NULL, false);
            return;
        }
        tr_host_handle_peers_route(host, conn, req);
        return;
    }

    if ((strcmp(req->method, "GET") == 0 || strcmp(req->method, "POST") == 0) &&
        strcmp(req->path, "/api/control-state") == 0) {
        tr_host_handle_control_state(host, conn, req, is_net_req);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/offer") == 0) {
        tr_host_handle_offer(host, conn, req, is_net_req, req_auth_gen);
        return;
    }

    if (strncmp(req->path, "/api/sessions/", 14) == 0) {
        tr_host_handle_session_routes(host, conn, req, is_net_req);
        return;
    }

    if (strcmp(req->path, "/api/displays") == 0 || strncmp(req->path, "/api/displays/", 14) == 0) {
        tr_host_handle_displays(host, conn, req);
        return;
    }

    if (strcmp(req->path, "/api/drop-target") == 0) {
        tr_host_handle_drop_target(host, conn, req);
        return;
    }

    if (strcmp(req->path, "/api/clipboard") == 0) {
        tr_host_handle_clipboard(host, conn, req);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/files/upload") == 0) {
        tr_host_handle_upload(host, conn, req);
        return;
    }

    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/files/download") == 0) {
        tr_host_handle_download(host, conn, req);
        return;
    }

    if (strncmp(req->path, "/api/", 5) == 0) {
        tailhttp_send_error(conn, 404, "Endpoint not implemented", NULL, false);
        return;
    }

    /* SPA entry points & static web/ assets */
    if (strcmp(req->path, "/") == 0 || strcmp(req->path, "/index.html") == 0 ||
        strncmp(req->path, "/display/", 9) == 0) {
        bool allow_inline = !is_net_req || is_auth_cookie_valid(host, req, NULL);
        tr_host_handle_index_html(host, conn, req, is_net_req, allow_inline, NULL);
        return;
    }

    tailhttp_serve_static(conn, host->web_dir, req->path);
}

static void host_on_admin_request(tailhttp_conn_t *conn, const tailhttp_req_t *req, void *userdata) {
    tr_host_t *host = (tr_host_t *)userdata;
    host_handle_request(host, conn, req, false);
}

static void host_on_network_request(tailhttp_conn_t *conn, const tailhttp_req_t *req, void *userdata) {
    tr_host_t *host = (tr_host_t *)userdata;
    host_handle_request(host, conn, req, true);
}

int tr_host_start_http(tr_host_t *host) {
    tailhttp_config_t hcfg;
    memset(&hcfg, 0, sizeof(hcfg));
    hcfg.bind_addr = "127.0.0.1";
    hcfg.port = host->cfg.admin_port;
    hcfg.on_request = host_on_admin_request;
    hcfg.is_streaming = host_is_streaming;
    hcfg.userdata = host;

    host->http = tailhttp_create(&hcfg);
    if (!host->http || tailhttp_start(host->http) != 0) {
        if (host->http) {
            tailhttp_destroy(host->http);
            host->http = NULL;
        }
        return -1;
    }
    return 0;
}

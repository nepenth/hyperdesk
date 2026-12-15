#include "tr_settings.h"
#include "tr_argon2id.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static void ensure_parent_dirs(const char *path) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return;
    *slash = '\0';

    for (char *p = dir + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(dir, 0755);
            *p = '/';
        }
    }
    (void)mkdir(dir, 0700);
}

bool tr_settings_config_dir(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(out, cap, "%s/hyperdesk", xdg);
        return n > 0 && (size_t)n < cap;
    }
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    int n = snprintf(out, cap, "%s/.config/hyperdesk", home);
    return n > 0 && (size_t)n < cap;
}

bool tr_settings_path(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    const char *override = getenv("HYPERDESK_SETTINGS_PATH");
    if (override && override[0]) {
        int n = snprintf(out, cap, "%s", override);
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/settings.json", dir);
    return n > 0 && (size_t)n < cap;
}

int tr_settings_lock_acquire(const char *path) {
    if (!path || !path[0]) return -1;
    ensure_parent_dirs(path);

    char lock_path[PATH_MAX];
    int n = snprintf(lock_path, sizeof(lock_path), "%s.lock", path);
    if (n <= 0 || (size_t)n >= sizeof(lock_path)) return -1;

    int fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    (void)fchmod(fd, 0600);

    while (flock(fd, LOCK_EX) != 0) {
        if (errno == EINTR) continue;
        close(fd);
        return -1;
    }
    return fd;
}

void tr_settings_lock_release(int lock_fd) {
    if (lock_fd < 0) return;
    (void)flock(lock_fd, LOCK_UN);
    close(lock_fd);
}

bool tr_settings_write_atomic_0600(const char *path, const char *data, size_t len) {
    if (!path || !path[0] || (!data && len > 0)) return false;
    ensure_parent_dirs(path);

    char tmp[PATH_MAX];
    int tn = snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) return false;

    int fd = mkstemp(tmp);
    if (fd < 0) return false;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        (void)unlink(tmp);
        return false;
    }

    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            (void)unlink(tmp);
            return false;
        }
        written += (size_t)n;
    }

    if (fsync(fd) != 0) {
        close(fd);
        (void)unlink(tmp);
        return false;
    }
    if (close(fd) != 0) {
        (void)unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

bool tr_settings_is_valid_port(int port, uint16_t admin_port) {
    if (port < 1024 || port > 65535) return false;
    if (admin_port != 0 && port == (int)admin_port) return false;
    return true;
}

bool tr_settings_parse_port_jv(const tr_jv_t *v, uint16_t admin_port, uint16_t *port_out) {
    if (!v || v->type != TR_JV_NUMBER) return false;
    int64_t p = 0;
    if (v->u.num.is_int) {
        p = v->u.num.i;
    } else {
        double d = v->u.num.d;
        if (!(d >= 1024.0 && d <= 65535.0)) return false;
        int64_t di = (int64_t)d;
        if ((double)di != d) return false;
        p = di;
    }
    if (p < 1024 || p > 65535) return false;
    if (!tr_settings_is_valid_port((int)p, admin_port)) return false;
    if (port_out) *port_out = (uint16_t)p;
    return true;
}

static tr_jv_t *read_settings_doc(void) {
    char path[PATH_MAX];
    if (!tr_settings_path(path, sizeof(path))) return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    enum { kMaxBytes = 131072 };
    char *buf = (char *)malloc(kMaxBytes);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t n = fread(buf, 1, kMaxBytes - 1, fp);
    fclose(fp);
    if (n == 0) {
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    tr_jv_t *root = tr_json_parse(buf, n);
    free(buf);
    if (!tr_jv_is_obj(root)) {
        tr_json_free(root);
        return NULL;
    }
    return root;
}

static void parse_network_from_doc(const tr_jv_t *root, tr_network_settings_t *out) {
    memset(out, 0, sizeof(*out));
    out->enabled = true;
    out->port = TR_DEFAULT_PORT;
    snprintf(out->bind_addr, sizeof(out->bind_addr), "0.0.0.0");
    if (!root) return;

    const tr_jv_t *net = tr_jv_get(root, "network");
    if (!tr_jv_is_obj(net)) net = tr_jv_get(root, "directNetwork");
    if (!tr_jv_is_obj(net)) return;

    out->enabled = tr_jv_bool(tr_jv_get(net, "enabled"), true);
    uint16_t p = TR_DEFAULT_PORT;
    if (tr_settings_parse_port_jv(tr_jv_get(net, "port"), 0, &p)) {
        out->port = p;
    }
    const char *bind_s = tr_jv_str(tr_jv_get(net, "bind"), NULL);
    if (bind_s && bind_s[0]) {
        snprintf(out->bind_addr, sizeof(out->bind_addr), "%s", bind_s);
    }
    const char *tok = tr_jv_str(tr_jv_get(net, "token"), NULL);
    if (tok && tok[0]) {
        snprintf(out->token, sizeof(out->token), "%s", tok);
    }
    const char *pwh = tr_jv_str(tr_jv_get(net, "passwordHash"), NULL);
    if (pwh && pwh[0] && tr_argon2id_is_valid_encoded(pwh)) {
        snprintf(out->password_hash, sizeof(out->password_hash), "%s", pwh);
    }
    const char *cert = tr_jv_str(tr_jv_get(net, "tlsCert"), NULL);
    if (cert && cert[0]) {
        snprintf(out->tls_cert, sizeof(out->tls_cert), "%s", cert);
    }
    const char *key = tr_jv_str(tr_jv_get(net, "tlsKey"), NULL);
    if (key && key[0]) {
        snprintf(out->tls_key, sizeof(out->tls_key), "%s", key);
    }
    const char *ph = tr_jv_str(tr_jv_get(net, "publicHost"), NULL);
    if (ph && ph[0]) {
        snprintf(out->public_host, sizeof(out->public_host), "%s", ph);
    }
}

static size_t parse_peers_from_doc(const tr_jv_t *root, tr_saved_peer_t *out, size_t max_out) {
    if (!root || !out || max_out == 0) return 0;
    const tr_jv_t *arr = tr_jv_get(root, "peers");
    if (!tr_jv_is_arr(arr)) return 0;
    size_t n = tr_jv_len(arr);
    size_t count = 0;
    for (size_t i = 0; i < n && count < max_out; ++i) {
        const tr_jv_t *item = tr_jv_at(arr, i);
        if (!tr_jv_is_obj(item)) continue;
        const char *host = tr_jv_str(tr_jv_get(item, "host"), "");
        const char *name = tr_jv_str(tr_jv_get(item, "name"), "");
        if (!host[0] && !name[0]) continue;
        tr_saved_peer_t *dst = &out[count++];
        memset(dst, 0, sizeof(*dst));
        const char *id = tr_jv_str(tr_jv_get(item, "id"), "");
        snprintf(dst->id, sizeof(dst->id), "%s", id[0] ? id : (name[0] ? name : host));
        snprintf(dst->name, sizeof(dst->name), "%s", name[0] ? name : host);
        snprintf(dst->host, sizeof(dst->host), "%s", host);
        int64_t p = tr_jv_i64(tr_jv_get(item, "port"), TR_DEFAULT_PORT);
        dst->port = (p >= 1 && p <= 65535) ? (uint16_t)p : TR_DEFAULT_PORT;
        dst->tls = tr_jv_bool(tr_jv_get(item, "tls"), false);
        snprintf(dst->token, sizeof(dst->token), "%s", tr_jv_str(tr_jv_get(item, "token"), ""));
        snprintf(dst->mac, sizeof(dst->mac), "%s", tr_jv_str(tr_jv_get(item, "mac"), ""));
        snprintf(dst->broadcast, sizeof(dst->broadcast), "%s", tr_jv_str(tr_jv_get(item, "broadcast"), ""));
        snprintf(dst->subnet, sizeof(dst->subnet), "%s", tr_jv_str(tr_jv_get(item, "subnet"), ""));
        snprintf(dst->device_type, sizeof(dst->device_type), "%s",
                 tr_jv_str(tr_jv_get(item, "deviceType"), "desktop"));
    }
    return count;
}

static bool write_settings_state_locked(const char *path,
                                        const tr_network_settings_t *net,
                                        const tr_saved_peer_t *peers, size_t peer_count) {
    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_obj_begin(&jb);

    tr_jb_kv_obj_begin(&jb, "network");
    tr_jb_kv_bool(&jb, "enabled", net->enabled);
    tr_jb_kv_uint(&jb, "port", net->port ? net->port : TR_DEFAULT_PORT);
    tr_jb_kv_str(&jb, "bind", net->bind_addr[0] ? net->bind_addr : "0.0.0.0");
    tr_jb_kv_str(&jb, "token", net->token);
    if (net->password_hash[0]) tr_jb_kv_str(&jb, "passwordHash", net->password_hash);
    if (net->tls_cert[0]) tr_jb_kv_str(&jb, "tlsCert", net->tls_cert);
    if (net->tls_key[0]) tr_jb_kv_str(&jb, "tlsKey", net->tls_key);
    if (net->public_host[0]) tr_jb_kv_str(&jb, "publicHost", net->public_host);
    tr_jb_obj_end(&jb);

    tr_jb_kv_arr_begin(&jb, "peers");
    for (size_t i = 0; i < peer_count; ++i) {
        const tr_saved_peer_t *p = &peers[i];
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "id", p->id);
        tr_jb_kv_str(&jb, "name", p->name);
        tr_jb_kv_str(&jb, "host", p->host);
        tr_jb_kv_uint(&jb, "port", p->port ? p->port : TR_DEFAULT_PORT);
        tr_jb_kv_bool(&jb, "tls", p->tls);
        if (p->token[0]) tr_jb_kv_str(&jb, "token", p->token);
        if (p->mac[0]) tr_jb_kv_str(&jb, "mac", p->mac);
        if (p->broadcast[0]) tr_jb_kv_str(&jb, "broadcast", p->broadcast);
        if (p->subnet[0]) tr_jb_kv_str(&jb, "subnet", p->subnet);
        if (p->device_type[0]) tr_jb_kv_str(&jb, "deviceType", p->device_type);
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);

    tr_jb_obj_end(&jb);

    size_t len = 0;
    char *json = tr_jb_take(&jb, &len);
    if (!json) return false;
    bool ok = tr_settings_write_atomic_0600(path, json, len);
    free(json);
    return ok;
}

void tr_settings_load_network(tr_network_settings_t *out) {
    if (!out) return;
    tr_jv_t *root = read_settings_doc();
    parse_network_from_doc(root, out);
    tr_json_free(root);
}

bool tr_settings_save_network(const tr_network_settings_t *cfg) {
    if (!cfg) return false;
    char path[PATH_MAX];
    if (!tr_settings_path(path, sizeof(path))) return false;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;
    tr_jv_t *root = read_settings_doc();
    tr_saved_peer_t peers[TR_MAX_SAVED_PEERS];
    size_t peer_n = parse_peers_from_doc(root, peers, TR_MAX_SAVED_PEERS);
    tr_json_free(root);
    bool ok = write_settings_state_locked(path, cfg, peers, peer_n);
    tr_settings_lock_release(lock_fd);
    return ok;
}

size_t tr_settings_load_peers(tr_saved_peer_t *out, size_t max_out) {
    tr_jv_t *root = read_settings_doc();
    size_t n = parse_peers_from_doc(root, out, max_out);
    tr_json_free(root);
    return n;
}

bool tr_settings_upsert_peer(const tr_saved_peer_t *peer) {
    if (!peer || (!peer->name[0] && !peer->host[0])) return false;
    char path[PATH_MAX];
    if (!tr_settings_path(path, sizeof(path))) return false;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;

    tr_jv_t *root = read_settings_doc();
    tr_network_settings_t net;
    parse_network_from_doc(root, &net);
    tr_saved_peer_t peers[TR_MAX_SAVED_PEERS];
    size_t peer_n = parse_peers_from_doc(root, peers, TR_MAX_SAVED_PEERS);
    tr_json_free(root);

    tr_saved_peer_t norm = *peer;
    if (!norm.id[0]) {
        snprintf(norm.id, sizeof(norm.id), "%s", norm.name[0] ? norm.name : norm.host);
    }
    if (!norm.name[0]) {
        snprintf(norm.name, sizeof(norm.name), "%s", norm.host);
    }
    if (norm.port == 0) norm.port = TR_DEFAULT_PORT;
    if (!norm.device_type[0]) snprintf(norm.device_type, sizeof(norm.device_type), "desktop");

    bool replaced = false;
    for (size_t i = 0; i < peer_n; ++i) {
        if (strcasecmp(peers[i].id, norm.id) == 0 ||
            strcasecmp(peers[i].name, norm.name) == 0 ||
            (norm.host[0] && strcasecmp(peers[i].host, norm.host) == 0 && peers[i].port == norm.port)) {
            peers[i] = norm;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        if (peer_n >= TR_MAX_SAVED_PEERS) {
            tr_settings_lock_release(lock_fd);
            errno = ENOSPC;
            return false;
        }
        peers[peer_n++] = norm;
    }

    bool ok = write_settings_state_locked(path, &net, peers, peer_n);
    tr_settings_lock_release(lock_fd);
    return ok;
}

bool tr_settings_remove_peer(const char *id_or_name) {
    if (!id_or_name || !id_or_name[0]) return false;
    char path[PATH_MAX];
    if (!tr_settings_path(path, sizeof(path))) return false;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;

    tr_jv_t *root = read_settings_doc();
    tr_network_settings_t net;
    parse_network_from_doc(root, &net);
    tr_saved_peer_t peers[TR_MAX_SAVED_PEERS];
    size_t peer_n = parse_peers_from_doc(root, peers, TR_MAX_SAVED_PEERS);
    tr_json_free(root);

    size_t out_n = 0;
    bool removed = false;
    for (size_t i = 0; i < peer_n; ++i) {
        if (strcasecmp(peers[i].id, id_or_name) == 0 ||
            strcasecmp(peers[i].name, id_or_name) == 0 ||
            strcasecmp(peers[i].host, id_or_name) == 0) {
            removed = true;
            continue;
        }
        peers[out_n++] = peers[i];
    }
    bool ok = removed ? write_settings_state_locked(path, &net, peers, out_n) : false;
    tr_settings_lock_release(lock_fd);
    return ok;
}

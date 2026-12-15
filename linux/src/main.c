#include "tr_capture.h"
#include "tr_encoder.h"
#include "host/tr_host.h"
#include "tr_json.h"
#include "tr_net.h"
#include "tr_omarchy.h"
#include "panel/tr_panel.h"
#include "tr_settings.h"
#include "tr_argon2id.h"
#include "wol/tr_wol.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#ifndef HYPERDESK_VERSION
#ifdef TAILREMOTE_VERSION
#define HYPERDESK_VERSION TAILREMOTE_VERSION
#else
#define HYPERDESK_VERSION "0.1.0"
#endif
#endif

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static bool dir_has_index(const char *dir) {
    if (!dir || !dir[0]) return false;
    char p[PATH_MAX];
    int n = snprintf(p, sizeof(p), "%s/index.html", dir);
    if (n <= 0 || (size_t)n >= sizeof(p)) return false;
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void resolve_default_web_dir(char *out, size_t cap) {
    const char *candidates[] = {
        "web",
        "../web",
        "/usr/share/hyperdesk/web",
        "/usr/local/share/hyperdesk/web",
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        if (dir_has_index(candidates[i])) {
            snprintf(out, cap, "%s", candidates[i]);
            return;
        }
    }
    snprintf(out, cap, "web");
}

static void print_help(void) {
    printf(
        "HyperDesk %s (Linux / Omarchy native host)\n\n"
        "Usage:\n"
        "  hyperdesk                           Open the native Wayland Hub UI (or 'up' when headless)\n"
        "  hyperdesk panel [options]           Open the native Wayland / Omarchy Hub UI\n"
        "  hyperdesk up [options]              Start the HyperDesk LAN/VPN host server\n"
        "  hyperdesk status [--port N]         Show host, network, TLS, display, and encoder status\n"
        "  hyperdesk url [--port N]            Print the full authenticated viewer URL\n"
        "  hyperdesk token show [--port N]     Print the raw access token\n"
        "  hyperdesk token rotate [--port N]   Rotate the access token\n"
        "  hyperdesk password set [--port N]   Set or change host login password (Argon2id)\n"
        "  hyperdesk password clear [--port N] Remove host login password (token-only)\n"
        "  hyperdesk tls set --cert F --key F [--host H] [--port N]\n"
        "                                      Enable HTTPS with a PEM certificate and key\n"
        "  hyperdesk tls off [--port N]        Disable HTTPS and fall back to HTTP\n"
        "  hyperdesk peer list                 List saved LAN/VPN peers\n"
        "  hyperdesk peer add <name> <host> [--port N] [--tls] [--token T] [--mac M]\n"
        "                                      Save or update a peer\n"
        "  hyperdesk peer remove <name|id>     Remove a saved peer\n"
        "  hyperdesk wake <peer|mac> [--broadcast IP]\n"
        "                                      Send a local LAN Wake-on-LAN magic packet\n"
        "  hyperdesk --version, -v             Print version\n"
        "  hyperdesk --help, -h                Show this help\n\n"
        "Options for 'panel':\n"
        "  --port <N>                          Local admin HTTP port (default: 7442)\n"
        "  --theme <colors.toml>               Override Omarchy theme palette file\n"
        "  --render-preview <out.png>          Render headless HiDPI PNG screenshot and exit\n"
        "  --scale <1..4>                      Scale factor for --render-preview (default: 2)\n\n"
        "Options for 'up':\n"
        "  --port <N>                          LAN/VPN HTTP(S) listen port (default: 7444)\n"
        "  --admin-port <N>                    Localhost admin API port (default: 7442)\n"
        "  --bind <IP>                         Bind address (default: 0.0.0.0)\n"
        "  --token <TOKEN>                     Override access token\n"
        "  --tls-cert <FILE>                   PEM certificate chain for HTTPS\n"
        "  --tls-key <FILE>                    PEM private key for HTTPS\n"
        "  --public-host <HOST>                Preferred hostname (e.g. wildcard TLS domain)\n"
        "  --web-dir <DIR>                     Path to web/ static assets\n"
        "  --headless                          Create a headless Hyprland output if no display exists\n"
        "  --allow-local                       Allow WebRTC offers from 127.0.0.1 (testing)\n",
        HYPERDESK_VERSION);
}

typedef enum {
    STATUS_Q_OK = 0,
    STATUS_Q_NOT_RUNNING = 1,
    STATUS_Q_TIMEOUT = 2,
    STATUS_Q_BAD_RESPONSE = 3,
} status_query_err_t;

static tr_jv_t *local_admin_request(uint16_t port, const char *method, const char *path,
                                    const char *body_json, int *http_status_out,
                                    status_query_err_t *err_out) {
    if (err_out) *err_out = STATUS_Q_BAD_RESPONSE;
    if (http_status_out) *http_status_out = 0;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NULL;

    struct timeval tv_conn = { .tv_sec = 0, .tv_usec = 500000 };
    struct timeval tv_recv = { .tv_sec = 4, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv_conn, sizeof(tv_conn));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv_recv, sizeof(tv_recv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int e = errno;
        close(fd);
        if (err_out) {
            *err_out = (e == ECONNREFUSED || e == ENOENT) ? STATUS_Q_NOT_RUNNING : STATUS_Q_TIMEOUT;
        }
        return NULL;
    }

    size_t blen = body_json ? strlen(body_json) : 0;
    char hdr[1024];
    int hlen;
    if (strcmp(method, "GET") == 0) {
        hlen = snprintf(hdr, sizeof(hdr),
                        "GET %s HTTP/1.0\r\n"
                        "Host: 127.0.0.1:%u\r\n"
                        "Connection: close\r\n\r\n",
                        path, (unsigned)port);
    } else {
        hlen = snprintf(hdr, sizeof(hdr),
                        "%s %s HTTP/1.0\r\n"
                        "Host: 127.0.0.1:%u\r\n"
                        "Origin: http://127.0.0.1:%u\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n\r\n",
                        method, path, (unsigned)port, (unsigned)port, blen);
    }
    if (hlen <= 0 || (size_t)hlen >= sizeof(hdr) ||
        send(fd, hdr, (size_t)hlen, 0) != hlen ||
        (blen > 0 && send(fd, body_json, blen, 0) != (ssize_t)blen)) {
        int e = errno;
        close(fd);
        if (err_out) {
            *err_out = (e == EAGAIN || e == EWOULDBLOCK || e == ETIMEDOUT)
                           ? STATUS_Q_TIMEOUT
                           : STATUS_Q_BAD_RESPONSE;
        }
        return NULL;
    }

    const size_t cap = 65536;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        close(fd);
        return NULL;
    }

    size_t total = 0;
    bool timed_out = false;
    while (total + 1 < cap) {
        ssize_t n = recv(fd, buf + total, cap - 1 - total, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT) timed_out = true;
            break;
        }
        if (n == 0) break;
        total += (size_t)n;
    }
    close(fd);
    buf[total] = '\0';

    if (timed_out) {
        free(buf);
        if (err_out) *err_out = STATUS_Q_TIMEOUT;
        return NULL;
    }
    if (strncmp(buf, "HTTP/1.", 7) != 0) {
        free(buf);
        return NULL;
    }
    const char *sp = strchr(buf, ' ');
    int code = sp ? atoi(sp + 1) : 0;
    if (http_status_out) *http_status_out = code;

    const char *body = strstr(buf, "\r\n\r\n");
    if (!body) {
        free(buf);
        return NULL;
    }
    body += 4;
    tr_jv_t *root = tr_json_parse(body, strlen(body));
    free(buf);
    if (code >= 200 && code < 300 && root && tr_jv_is_obj(root)) {
        if (err_out) *err_out = STATUS_Q_OK;
        return root;
    }
    if (root && tr_jv_is_obj(root)) {
        if (err_out) *err_out = STATUS_Q_OK;
        return root;
    }
    tr_json_free(root);
    return NULL;
}

static tr_jv_t *query_local_status(uint16_t port, status_query_err_t *err_out) {
    int code = 0;
    tr_jv_t *root = local_admin_request(port, "GET", "/api/status", NULL, &code, err_out);
    if (code != 200) {
        tr_json_free(root);
        if (err_out && *err_out == STATUS_Q_OK) *err_out = STATUS_Q_BAD_RESPONSE;
        return NULL;
    }
    return root;
}

static bool has_executable_in_path(const char *name) {
    const char *path = getenv("PATH");
    if (!path || !path[0]) return false;
    const char *p = path;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t dir_len = colon ? (size_t)(colon - p) : strlen(p);
        if (dir_len > 0 && dir_len + 1 + strlen(name) + 1 < PATH_MAX) {
            char full[PATH_MAX];
            memcpy(full, p, dir_len);
            full[dir_len] = '/';
            strcpy(full + dir_len + 1, name);
            if (access(full, X_OK) == 0) return true;
        }
        if (!colon) break;
        p = colon + 1;
    }
    return false;
}

static const char *probe_pipewire_state(void) {
#ifndef TAILREMOTE_HAS_PIPEWIRE
    return "disabled";
#else
    const char *remote = getenv("PIPEWIRE_REMOTE");
    if (!remote || !remote[0]) remote = "pipewire-0";
    const char *dirs[2] = { getenv("PIPEWIRE_RUNTIME_DIR"), getenv("XDG_RUNTIME_DIR") };
    for (int i = 0; i < 2; ++i) {
        if (!dirs[i] || !dirs[i][0]) continue;
        char sock[PATH_MAX];
        int n = snprintf(sock, sizeof(sock), "%s/%s", dirs[i], remote);
        if (n > 0 && (size_t)n < sizeof(sock) && access(sock, F_OK) == 0) {
            return "ok";
        }
    }
    return "no-socket";
#endif
}

static bool probe_gbm_available(void) {
    bool has_rw_node = false;
    for (int idx = 128; idx <= 135; ++idx) {
        char dev[32];
        snprintf(dev, sizeof(dev), "/dev/dri/renderD%d", idx);
        if (access(dev, R_OK | W_OK) == 0) {
            has_rw_node = true;
            break;
        }
    }
    if (!has_rw_node) return false;
    void *gbm = dlopen("libgbm.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!gbm) return false;
    dlclose(gbm);
    return true;
}

static void print_local_diagnostics(void) {
    const char *sess_type = getenv("XDG_SESSION_TYPE");
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    const char *wl_dpy = getenv("WAYLAND_DISPLAY");
    const char *hypr_sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    printf("Env:        %s/%s, WAYLAND_DISPLAY=%s, hyprland=%s\n",
           (sess_type && sess_type[0]) ? sess_type : "unset",
           (desktop && desktop[0]) ? desktop : "unset",
           (wl_dpy && wl_dpy[0]) ? wl_dpy : "unset",
           (hypr_sig && hypr_sig[0]) ? "yes" : "no");

    const char *render_state = "none";
    struct stat st;
    if (stat("/dev/dri/renderD128", &st) == 0) {
        render_state = (access("/dev/dri/renderD128", R_OK | W_OK) == 0) ? "rw" : "denied";
    }

    tr_encoder_probe_t enc;
    tr_encoder_probe(&enc);
    const char *codecs = "none";
    if (enc.hevc && enc.h264) codecs = "H265,H264";
    else if (enc.hevc) codecs = "H265";
    else if (enc.h264) codecs = "H264";

    const char *gbm_state = probe_gbm_available() ? "yes" : "no";
    if (enc.vendor[0]) {
        printf("GPU/Enc:    renderD128=%s, encoder=%s (%s), codecs=%s, gbm=%s\n",
               render_state, enc.backend, enc.vendor, codecs, gbm_state);
    } else {
        printf("GPU/Enc:    renderD128=%s, encoder=%s, codecs=%s, gbm=%s\n",
               render_state, enc.backend, codecs, gbm_state);
    }

    const char *pw_state = probe_pipewire_state();
    bool has_wl_clip = has_executable_in_path("wl-copy") && has_executable_in_path("wl-paste");
    printf("Subsystems: pipewire=%s, wl-clipboard=%s\n",
           pw_state, has_wl_clip ? "ok" : "missing");
    printf("Logs:       journalctl --user -u hyperdesk-host.service -n 50 --no-pager\n");
}

static void append_meta(char *buf, size_t cap, size_t *len, const char *part) {
    if (!part || !part[0] || *len + 1 >= cap) return;
    int n = snprintf(buf + *len, cap - *len, "%s%s", *len > 0 ? ", " : "", part);
    if (n > 0) {
        size_t added = (size_t)n;
        *len = (*len + added < cap) ? (*len + added) : (cap - 1);
    }
}

static bool str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

static bool detect_hyprland(void) {
    const char *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (sig && sig[0] != '\0') return true;

    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    if (desktop && str_contains_ci(desktop, "hyprland")) return true;

    char hypr_dir[PATH_MAX];
    const char *xdg_rt = getenv("XDG_RUNTIME_DIR");
    int n = (xdg_rt && xdg_rt[0] != '\0')
                ? snprintf(hypr_dir, sizeof(hypr_dir), "%s/hypr", xdg_rt)
                : snprintf(hypr_dir, sizeof(hypr_dir), "/run/user/%u/hypr", (unsigned)geteuid());
    if (n <= 0 || (size_t)n >= sizeof(hypr_dir)) return false;

    DIR *d = opendir(hypr_dir);
    if (!d) return false;
    bool found = false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' &&
            (ent->d_name[1] == '\0' || (ent->d_name[1] == '.' && ent->d_name[2] == '\0'))) {
            continue;
        }
        char sock[PATH_MAX];
        int sn = snprintf(sock, sizeof(sock), "%s/%s/.socket.sock", hypr_dir, ent->d_name);
        if (sn > 0 && (size_t)sn < sizeof(sock) && access(sock, F_OK) == 0) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

static const char *detect_platform_tag(const tr_jv_t *status_root) {
    if (status_root != NULL) {
        if (tr_jv_is_obj(tr_jv_get(status_root, "omarchy"))) {
            return "linux/omarchy";
        }
    } else {
        tr_omarchy_theme_t omarchy;
        if (tr_omarchy_read_theme(&omarchy) && omarchy.detected) {
            return "linux/omarchy";
        }
    }
    if (detect_hyprland()) {
        return "linux/hyprland";
    }
    return "linux/wayland";
}

static int cmd_status(int argc, char **argv) {
    uint16_t port = TR_DEFAULT_ADMIN_PORT;
    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int v = atoi(argv[++i]);
            if (v > 0 && v <= 65535) port = (uint16_t)v;
        }
    }

    status_query_err_t qerr = STATUS_Q_OK;
    tr_jv_t *root = query_local_status(port, &qerr);

    printf("HyperDesk %s (%s)\n", HYPERDESK_VERSION, detect_platform_tag(root));

    if (!root) {
        if (qerr == STATUS_Q_NOT_RUNNING) {
            printf("Status:     Not running (start with: systemctl --user start hyperdesk-host.service)\n");
        } else if (qerr == STATUS_Q_TIMEOUT) {
            printf("Status:     Unresponsive (timed out querying 127.0.0.1:%u/api/status)\n", (unsigned)port);
        } else {
            printf("Status:     Error (invalid response from 127.0.0.1:%u/api/status)\n", (unsigned)port);
        }
        print_local_diagnostics();
        return 1;
    }

    printf("Status:     Running\n");

    const char *url = tr_jv_str(tr_jv_get(root, "url"), "");
    printf("URL:        %s\n", url[0] ? url : "(unavailable)");

    const tr_jv_t *net = tr_jv_get(root, "network");
    bool net_listening = tr_jv_bool(tr_jv_get(net, "listening"), false);
    bool net_tls = tr_jv_bool(tr_jv_get(net, "tls"), false);
    bool has_password = tr_jv_bool(tr_jv_get(net, "hasPassword"), false);
    int64_t net_port = tr_jv_i64(tr_jv_get(net, "port"), TR_DEFAULT_PORT);
    const char *net_bind = tr_jv_str(tr_jv_get(net, "bind"), "0.0.0.0");
    const char *pub_host = tr_jv_str(tr_jv_get(net, "publicHost"), "");
    if (net_listening) {
        printf("Network:    listening on %s:%lld (%s)%s%s\n",
               net_bind, (long long)net_port, net_tls ? "HTTPS/TLS" : "HTTP",
               pub_host[0] ? ", host=" : "", pub_host[0] ? pub_host : "");
    } else {
        printf("Network:    disabled\n");
    }
    printf("Password:   %s\n", has_password ? "set (Argon2id, alongside access token)" : "not set (access token only)");

    const tr_jv_t *displays = tr_jv_get(root, "displays");
    size_t disp_count = tr_jv_is_arr(displays) ? tr_jv_len(displays) : 0;
    if (disp_count > 0) {
        printf("Displays:   %zu\n", disp_count);
        for (size_t i = 0; i < disp_count; ++i) {
            const tr_jv_t *d = tr_jv_at(displays, i);
            const char *name = tr_jv_str(tr_jv_get(d, "name"), "");
            if (!name[0]) name = tr_jv_str(tr_jv_get(d, "id"), "Display");
            int64_t w = tr_jv_i64(tr_jv_get(d, "width"), 0);
            int64_t h = tr_jv_i64(tr_jv_get(d, "height"), 0);
            int64_t pw = tr_jv_i64(tr_jv_get(d, "pixelWidth"), 0);
            int64_t ph = tr_jv_i64(tr_jv_get(d, "pixelHeight"), 0);
            int64_t hz = tr_jv_i64(tr_jv_get(d, "refreshRate"), 0);

            char meta[256];
            meta[0] = '\0';
            size_t mlen = 0;
            char tmp[64];
            if (w > 0 && h > 0) {
                snprintf(tmp, sizeof(tmp), "%lldx%lld", (long long)w, (long long)h);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (pw > 0 && ph > 0 && (pw != w || ph != h)) {
                snprintf(tmp, sizeof(tmp), "%lldx%lld px", (long long)pw, (long long)ph);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (hz > 0) {
                snprintf(tmp, sizeof(tmp), "%lldHz", (long long)hz);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (tr_jv_bool(tr_jv_get(d, "primary"), false)) append_meta(meta, sizeof(meta), &mlen, "primary");
            if (tr_jv_bool(tr_jv_get(d, "isVirtual"), false)) append_meta(meta, sizeof(meta), &mlen, "virtual");
            if (mlen > 0) {
                printf("  - %s (%s)\n", name, meta);
            } else {
                printf("  - %s\n", name);
            }
        }
    } else {
        printf("Displays:   none\n");
    }

    const tr_jv_t *sessions = tr_jv_get(root, "sessions");
    size_t sess_count = tr_jv_is_arr(sessions) ? tr_jv_len(sessions) : 0;
    int64_t conns = tr_jv_i64(tr_jv_get(root, "connections"), 0);

    if (sess_count > 0) {
        printf("Sessions:\n");
        for (size_t i = 0; i < sess_count; ++i) {
            const tr_jv_t *s = tr_jv_at(sessions, i);
            int64_t w = tr_jv_i64(tr_jv_get(s, "width"), 0);
            int64_t h = tr_jv_i64(tr_jv_get(s, "height"), 0);
            int64_t fps = tr_jv_i64(tr_jv_get(s, "fps"), 0);
            const char *enc = tr_jv_str(tr_jv_get(s, "encoder"), "");
            const char *cap = tr_jv_str(tr_jv_get(s, "capture"), "");
            const char *cstate = tr_jv_str(tr_jv_get(s, "connectionState"), "");
            const char *istate = tr_jv_str(tr_jv_get(s, "iceState"), "");
            const tr_jv_t *frames_v = tr_jv_get(s, "framesEncoded");

            char meta[384];
            meta[0] = '\0';
            size_t mlen = 0;
            char tmp[64];
            if (w > 0 && h > 0) {
                snprintf(tmp, sizeof(tmp), "%lldx%lld", (long long)w, (long long)h);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (fps > 0) {
                snprintf(tmp, sizeof(tmp), "%lldfps", (long long)fps);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (enc[0]) append_meta(meta, sizeof(meta), &mlen, enc);
            if (cap[0]) append_meta(meta, sizeof(meta), &mlen, cap);
            append_meta(meta, sizeof(meta), &mlen, "direct");
            if (cstate[0]) append_meta(meta, sizeof(meta), &mlen, cstate);
            if (istate[0] && strcmp(istate, "connected") != 0) {
                snprintf(tmp, sizeof(tmp), "ice=%s", istate);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (tr_jv_is_num(frames_v)) {
                snprintf(tmp, sizeof(tmp), "frames=%lld", (long long)tr_jv_i64(frames_v, 0));
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (mlen > 0) {
                printf("  - %s\n", meta);
            } else {
                const char *sid = tr_jv_str(tr_jv_get(s, "id"), "active");
                printf("  - %s\n", sid[0] ? sid : "active");
            }
        }
    } else if (conns > 0) {
        printf("Sessions:   %lld\n", (long long)conns);
    } else {
        printf("Sessions:   none\n");
    }

    const char *last_err = tr_jv_str(tr_jv_get(root, "lastSessionError"), "");
    if (last_err[0]) {
        printf("LastError:  %s\n", last_err);
    }
    const char *net_err = tr_jv_str(tr_jv_get(root, "networkError"), "");
    if (net_err[0]) {
        printf("NetworkError: %s\n", net_err);
    }

    print_local_diagnostics();
    tr_json_free(root);
    return 0;
}

static int cmd_url(int argc, char **argv) {
    uint16_t port = TR_DEFAULT_ADMIN_PORT;
    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int v = atoi(argv[++i]);
            if (v > 0 && v <= 65535) port = (uint16_t)v;
        }
    }
    status_query_err_t qerr = STATUS_Q_OK;
    tr_jv_t *root = query_local_status(port, &qerr);
    if (!root) {
        fprintf(stderr, "HyperDesk is not running on 127.0.0.1:%u\n", (unsigned)port);
        return 1;
    }
    const char *url = tr_jv_str(tr_jv_get(root, "url"), "");
    const char *tok = tr_jv_str(tr_jv_get(tr_jv_get(root, "network"), "token"), "");
    if (url[0] && tok[0]) {
        printf("%s/?token=%s\n", url, tok);
    } else if (url[0]) {
        printf("%s\n", url);
    }
    tr_json_free(root);
    return 0;
}

static bool read_password_prompt(const char *prompt, char *out, size_t cap) {
    if (!out || cap < 2) return false;
    bool is_tty = isatty(STDIN_FILENO) != 0;
    struct termios oldt, newt;
    bool echo_off = false;
    if (is_tty) {
        fprintf(stderr, "%s", prompt);
        fflush(stderr);
        if (tcgetattr(STDIN_FILENO, &oldt) == 0) {
            newt = oldt;
            newt.c_lflag &= (tcflag_t)~ECHO;
            if (tcsetattr(STDIN_FILENO, TCSANOW, &newt) == 0) {
                echo_off = true;
            }
        }
    }
    char *res = fgets(out, (int)cap, stdin);
    if (echo_off) {
        (void)tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
        fprintf(stderr, "\n");
    }
    if (!res) {
        tr_argon2id_secure_zero(out, cap);
        return false;
    }
    size_t len = strlen(out);
    while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r')) {
        out[--len] = '\0';
    }
    return true;
}

static int cmd_token(int argc, char **argv) {
    if (argc < 1 || (strcmp(argv[0], "rotate") != 0 && strcmp(argv[0], "show") != 0)) {
        fprintf(stderr, "Usage: hyperdesk token show [--port N]\n"
                        "       hyperdesk token rotate [--port N]\n");
        return 1;
    }
    uint16_t port = TR_DEFAULT_ADMIN_PORT;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int v = atoi(argv[++i]);
            if (v > 0 && v <= 65535) port = (uint16_t)v;
        }
    }

    if (strcmp(argv[0], "show") == 0) {
        status_query_err_t qerr = STATUS_Q_OK;
        tr_jv_t *root = query_local_status(port, &qerr);
        if (root) {
            const char *tok = tr_jv_str(tr_jv_get(tr_jv_get(root, "network"), "token"), "");
            if (tok && tok[0]) {
                printf("%s\n", tok);
                tr_json_free(root);
                return 0;
            }
            tr_json_free(root);
        }
        tr_network_settings_t net;
        tr_settings_load_network(&net);
        if (net.token[0]) {
            printf("%s\n", net.token);
            return 0;
        }
        fprintf(stderr, "No access token configured yet. Start HyperDesk first.\n");
        return 1;
    }

    int code = 0;
    status_query_err_t qerr = STATUS_Q_OK;
    tr_jv_t *resp = local_admin_request(port, "POST", "/api/network", "{\"rotateToken\":true}",
                                        &code, &qerr);
    if (resp && code == 200) {
        const char *url = tr_jv_str(tr_jv_get(resp, "url"), "");
        const char *tok = tr_jv_str(tr_jv_get(resp, "token"), "");
        printf("Token rotated.\n");
        if (tok[0]) printf("Token: %s\n", tok);
        if (url[0] && tok[0]) printf("URL: %s/?token=%s\n", url, tok);
        tr_json_free(resp);
        return 0;
    }
    if (resp) {
        const char *err = tr_jv_str(tr_jv_get(resp, "error"), "Failed to rotate token");
        fprintf(stderr, "%s\n", err);
        tr_json_free(resp);
        return 1;
    }

    /* Host not running: rotate directly in settings.json */
    tr_network_settings_t net;
    tr_settings_load_network(&net);
    net.token[0] = '\0';
    if (!tr_settings_save_network(&net)) {
        fprintf(stderr, "Failed to update settings file.\n");
        return 1;
    }
    printf("Cleared persisted token; a new token will be generated on next start.\n");
    return 0;
}

static int cmd_password(int argc, char **argv) {
    if (argc < 1 || (strcmp(argv[0], "set") != 0 && strcmp(argv[0], "clear") != 0)) {
        fprintf(stderr, "Usage: hyperdesk password set [--port N]\n"
                        "       hyperdesk password clear [--port N]\n");
        return 1;
    }
    uint16_t port = TR_DEFAULT_ADMIN_PORT;
    const char *positional = NULL;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int v = atoi(argv[++i]);
            if (v > 0 && v <= 65535) port = (uint16_t)v;
        } else if (!positional && argv[i][0] != '-') {
            positional = argv[i];
        }
    }

    if (strcmp(argv[0], "clear") == 0) {
        int code = 0;
        status_query_err_t qerr = STATUS_Q_OK;
        tr_jv_t *resp = local_admin_request(port, "POST", "/api/network",
                                            "{\"clearPassword\":true}", &code, &qerr);
        if (resp && code == 200) {
            printf("Host password cleared (access token login remains active).\n");
            tr_json_free(resp);
            return 0;
        }
        if (resp) {
            fprintf(stderr, "%s\n", tr_jv_str(tr_jv_get(resp, "error"), "Failed to clear password"));
            tr_json_free(resp);
            return 1;
        }
        tr_network_settings_t net;
        tr_settings_load_network(&net);
        net.password_hash[0] = '\0';
        if (!tr_settings_save_network(&net)) {
            fprintf(stderr, "Failed to update settings file.\n");
            return 1;
        }
        printf("Host password cleared in settings.json.\n");
        return 0;
    }

    char pw[TR_PASSWORD_MAX_LEN + 4] = {0};
    char confirm[TR_PASSWORD_MAX_LEN + 4] = {0};
    if (positional) {
        size_t plen = strlen(positional);
        if (plen > TR_PASSWORD_MAX_LEN) {
            fprintf(stderr, "Password must be at most %u characters.\n", TR_PASSWORD_MAX_LEN);
            return 1;
        }
        memcpy(pw, positional, plen + 1);
    } else {
        if (!read_password_prompt("New HyperDesk password: ", pw, sizeof(pw))) {
            fprintf(stderr, "Aborted.\n");
            return 1;
        }
        if (isatty(STDIN_FILENO)) {
            if (!read_password_prompt("Confirm password: ", confirm, sizeof(confirm))) {
                tr_argon2id_secure_zero(pw, sizeof(pw));
                fprintf(stderr, "Aborted.\n");
                return 1;
            }
            if (strcmp(pw, confirm) != 0) {
                tr_argon2id_secure_zero(pw, sizeof(pw));
                tr_argon2id_secure_zero(confirm, sizeof(confirm));
                fprintf(stderr, "Passwords do not match.\n");
                return 1;
            }
            tr_argon2id_secure_zero(confirm, sizeof(confirm));
        }
    }

    size_t pw_len = strlen(pw);
    if (pw_len < TR_PASSWORD_MIN_LEN || pw_len > TR_PASSWORD_MAX_LEN) {
        tr_argon2id_secure_zero(pw, sizeof(pw));
        fprintf(stderr, "Password must be between %u and %u characters.\n",
                TR_PASSWORD_MIN_LEN, TR_PASSWORD_MAX_LEN);
        return 1;
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "password", pw);
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *payload = tr_jb_take(&jb, &jlen);

    int code = 0;
    status_query_err_t qerr = STATUS_Q_OK;
    tr_jv_t *resp = payload
        ? local_admin_request(port, "POST", "/api/network", payload, &code, &qerr)
        : NULL;
    if (payload) {
        tr_argon2id_secure_zero(payload, jlen);
        free(payload);
    }

    if (resp && code == 200) {
        tr_argon2id_secure_zero(pw, sizeof(pw));
        printf("Host password updated (Argon2id). Existing viewer sessions were signed out.\n");
        tr_json_free(resp);
        return 0;
    }
    if (resp) {
        tr_argon2id_secure_zero(pw, sizeof(pw));
        fprintf(stderr, "%s\n", tr_jv_str(tr_jv_get(resp, "error"), "Failed to set password"));
        tr_json_free(resp);
        return 1;
    }

    /* Host not running: hash with Argon2id and save directly to settings.json */
    tr_network_settings_t net;
    tr_settings_load_network(&net);
    bool hashed = tr_argon2id_hash_password(pw, pw_len, net.password_hash, sizeof(net.password_hash));
    tr_argon2id_secure_zero(pw, sizeof(pw));
    if (!hashed || !tr_settings_save_network(&net)) {
        fprintf(stderr, "Failed to hash or persist password.\n");
        return 1;
    }
    printf("Host password saved (Argon2id) to settings.json.\n");
    return 0;
}

static int cmd_tls(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr, "Usage: hyperdesk tls set --cert <pem> --key <pem> [--host <hostname>] [--port N]\n"
                        "       hyperdesk tls off [--port N]\n");
        return 1;
    }
    uint16_t port = TR_DEFAULT_ADMIN_PORT;
    bool turn_off = false;
    const char *cert = NULL;
    const char *key = NULL;
    const char *pub_host = NULL;

    if (strcmp(argv[0], "off") == 0) {
        turn_off = true;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
                int v = atoi(argv[++i]);
                if (v > 0 && v <= 65535) port = (uint16_t)v;
            }
        }
    } else if (strcmp(argv[0], "set") == 0) {
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--cert") == 0 && i + 1 < argc) {
                cert = argv[++i];
            } else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) {
                key = argv[++i];
            } else if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
                pub_host = argv[++i];
            } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
                int v = atoi(argv[++i]);
                if (v > 0 && v <= 65535) port = (uint16_t)v;
            } else {
                fprintf(stderr, "Unknown option: %s\n", argv[i]);
                return 1;
            }
        }
        if (!cert || !cert[0] || !key || !key[0]) {
            fprintf(stderr, "Both --cert and --key are required.\n");
            return 1;
        }
    } else {
        fprintf(stderr, "Unknown tls subcommand: %s\n", argv[0]);
        return 1;
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "tlsCert", turn_off ? "" : cert);
    tr_jb_kv_str(&jb, "tlsKey", turn_off ? "" : key);
    if (turn_off) {
        tr_jb_kv_str(&jb, "publicHost", "");
    } else if (pub_host) {
        tr_jb_kv_str(&jb, "publicHost", pub_host);
    }
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *payload = tr_jb_take(&jb, &jlen);

    int code = 0;
    status_query_err_t qerr = STATUS_Q_OK;
    tr_jv_t *resp = local_admin_request(port, "POST", "/api/network", payload, &code, &qerr);
    free(payload);

    if (resp && code == 200) {
        const char *url = tr_jv_str(tr_jv_get(resp, "url"), "");
        bool tls = tr_jv_bool(tr_jv_get(resp, "tls"), false);
        printf("TLS %s. URL: %s\n", tls ? "enabled" : "disabled", url);
        tr_json_free(resp);
        return 0;
    }
    if (resp) {
        const char *err = tr_jv_str(tr_jv_get(resp, "error"), "TLS update failed");
        fprintf(stderr, "%s\n", err);
        tr_json_free(resp);
        return 1;
    }

    /* Host not running: save directly to settings.json */
    tr_network_settings_t net;
    tr_settings_load_network(&net);
    snprintf(net.tls_cert, sizeof(net.tls_cert), "%s", turn_off ? "" : cert);
    snprintf(net.tls_key, sizeof(net.tls_key), "%s", turn_off ? "" : key);
    if (turn_off) {
        net.public_host[0] = '\0';
    } else if (pub_host) {
        snprintf(net.public_host, sizeof(net.public_host), "%s", pub_host);
    }
    if (!tr_settings_save_network(&net)) {
        fprintf(stderr, "Failed to persist TLS settings.\n");
        return 1;
    }
    printf("TLS settings saved (restart HyperDesk to apply).\n");
    return 0;
}

static int cmd_peer(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr, "Usage: hyperdesk peer list | add <name> <host> [options] | remove <name|id>\n");
        return 1;
    }
    if (strcmp(argv[0], "list") == 0) {
        tr_saved_peer_t peers[TR_MAX_SAVED_PEERS];
        size_t n = tr_settings_load_peers(peers, TR_MAX_SAVED_PEERS);
        if (n == 0) {
            printf("No saved peers.\n");
            return 0;
        }
        for (size_t i = 0; i < n; ++i) {
            printf("  %s  %s://%s:%u",
                   peers[i].name,
                   peers[i].tls ? "https" : "http",
                   peers[i].host,
                   (unsigned)(peers[i].port ? peers[i].port : TR_DEFAULT_PORT));
            if (peers[i].mac[0]) printf("  mac=%s", peers[i].mac);
            printf("\n");
        }
        return 0;
    }
    if (strcmp(argv[0], "add") == 0) {
        if (argc < 3) {
            fprintf(stderr, "Usage: hyperdesk peer add <name> <host> [--port N] [--tls] [--token T] [--mac M] [--broadcast IP]\n");
            return 1;
        }
        tr_saved_peer_t p;
        memset(&p, 0, sizeof(p));
        snprintf(p.id, sizeof(p.id), "%s", argv[1]);
        snprintf(p.name, sizeof(p.name), "%s", argv[1]);
        snprintf(p.host, sizeof(p.host), "%s", argv[2]);
        p.port = TR_DEFAULT_PORT;
        snprintf(p.device_type, sizeof(p.device_type), "desktop");
        for (int i = 3; i < argc; ++i) {
            if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
                int v = atoi(argv[++i]);
                if (v <= 0 || v > 65535) {
                    fprintf(stderr, "Invalid --port\n");
                    return 1;
                }
                p.port = (uint16_t)v;
            } else if (strcmp(argv[i], "--tls") == 0) {
                p.tls = true;
            } else if (strcmp(argv[i], "--token") == 0 && i + 1 < argc) {
                snprintf(p.token, sizeof(p.token), "%s", argv[++i]);
            } else if (strcmp(argv[i], "--mac") == 0 && i + 1 < argc) {
                char norm[18];
                if (!tr_wol_normalize_mac(argv[++i], norm)) {
                    fprintf(stderr, "Invalid MAC address\n");
                    return 1;
                }
                snprintf(p.mac, sizeof(p.mac), "%s", norm);
            } else if (strcmp(argv[i], "--broadcast") == 0 && i + 1 < argc) {
                snprintf(p.broadcast, sizeof(p.broadcast), "%s", argv[++i]);
            } else if (strcmp(argv[i], "--device") == 0 && i + 1 < argc) {
                snprintf(p.device_type, sizeof(p.device_type), "%s", argv[++i]);
            } else {
                fprintf(stderr, "Unknown option: %s\n", argv[i]);
                return 1;
            }
        }
        if (!tr_settings_upsert_peer(&p)) {
            fprintf(stderr, "Failed to save peer.\n");
            return 1;
        }
        printf("Saved peer '%s' (%s://%s:%u)\n", p.name, p.tls ? "https" : "http", p.host, (unsigned)p.port);
        return 0;
    }
    if (strcmp(argv[0], "remove") == 0 || strcmp(argv[0], "rm") == 0) {
        if (argc < 2) {
            fprintf(stderr, "Usage: hyperdesk peer remove <name|id>\n");
            return 1;
        }
        if (!tr_settings_remove_peer(argv[1])) {
            fprintf(stderr, "Peer '%s' not found.\n", argv[1]);
            return 1;
        }
        printf("Removed peer '%s'.\n", argv[1]);
        return 0;
    }
    fprintf(stderr, "Unknown peer subcommand: %s\n", argv[0]);
    return 1;
}

static int cmd_wake(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr, "Usage: hyperdesk wake <peer|mac> [--broadcast IP]\n");
        return 1;
    }
    const char *target = argv[0];
    const char *bcast = NULL;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--broadcast") == 0 && i + 1 < argc) {
            bcast = argv[++i];
        }
    }

    tr_lan_iface_t lans[16];
    size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);
    char hostname[128] = "linux-host";
    (void)gethostname(hostname, sizeof(hostname) - 1);

    /* Check saved peers first */
    tr_saved_peer_t saved[TR_MAX_SAVED_PEERS];
    size_t saved_n = tr_settings_load_peers(saved, TR_MAX_SAVED_PEERS);
    for (size_t i = 0; i < saved_n; ++i) {
        bool match = (strcasecmp(saved[i].id, target) == 0) ||
                     (strcasecmp(saved[i].name, target) == 0) ||
                     (strcasecmp(saved[i].host, target) == 0);
        if (match && saved[i].mac[0]) {
            tr_lan_iface_t iface;
            memset(&iface, 0, sizeof(iface));
            snprintf(iface.mac, sizeof(iface.mac), "%s", saved[i].mac);
            snprintf(iface.broadcast, sizeof(iface.broadcast), "%s", saved[i].broadcast);
            snprintf(iface.subnet, sizeof(iface.subnet), "%s", saved[i].subnet);
            tr_wol_wake_result_t wr;
            tr_wol_wake_local(&iface, 1, bcast, hostname, lans, lan_n, NULL, NULL, &wr);
            if (!wr.ok) {
                fprintf(stderr, "%s\n", wr.error[0] ? wr.error : "Wake-on-LAN failed");
                return 1;
            }
            printf("Sent Wake-on-LAN magic packet to %s (%s)\n", saved[i].name, wr.mac);
            return 0;
        }
    }

    char norm_mac[18];
    if (!tr_wol_normalize_mac(target, norm_mac)) {
        fprintf(stderr, "No saved peer or valid MAC found for '%s'.\n", target);
        return 1;
    }
    char err[192] = {0};
    int status = 0;
    if (tr_wol_send_magic_packet(norm_mac, bcast, lans, lan_n, err, sizeof(err), &status) != 0) {
        fprintf(stderr, "%s\n", err[0] ? err : "Wake-on-LAN failed");
        return 1;
    }
    printf("Sent Wake-on-LAN magic packet to %s\n", norm_mac);
    return 0;
}

static int cmd_up(int argc, char **argv) {
    tr_host_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.admin_port = TR_DEFAULT_ADMIN_PORT;

    char default_web[PATH_MAX];
    resolve_default_web_dir(default_web, sizeof(default_web));
    cfg.web_dir = default_web;

    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid --port value\n");
                return 1;
            }
            cfg.port = (uint16_t)p;
        } else if (strcmp(argv[i], "--admin-port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid --admin-port value\n");
                return 1;
            }
            cfg.admin_port = (uint16_t)p;
        } else if (strcmp(argv[i], "--bind") == 0 && i + 1 < argc) {
            cfg.bind_addr = argv[++i];
        } else if (strcmp(argv[i], "--web-dir") == 0 && i + 1 < argc) {
            cfg.web_dir = argv[++i];
        } else if (strcmp(argv[i], "--headless") == 0) {
            cfg.headless = true;
        } else if (strcmp(argv[i], "--token") == 0 && i + 1 < argc) {
            cfg.token = argv[++i];
        } else if (strcmp(argv[i], "--tls-cert") == 0 && i + 1 < argc) {
            cfg.tls_cert = argv[++i];
        } else if (strcmp(argv[i], "--tls-key") == 0 && i + 1 < argc) {
            cfg.tls_key = argv[++i];
        } else if (strcmp(argv[i], "--public-host") == 0 && i + 1 < argc) {
            cfg.public_host = argv[++i];
        } else if (strcmp(argv[i], "--allow-local") == 0) {
            cfg.allow_local_offer = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_help();
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    tr_host_t *host = tr_host_create(&cfg);
    if (!host) {
        fprintf(stderr, "Failed to initialize HyperDesk host\n");
        return 1;
    }
    if (tr_host_start(host) != 0) {
        fprintf(stderr, "Failed to start local admin server on 127.0.0.1:%u\n", (unsigned)cfg.admin_port);
        tr_host_destroy(host);
        return 1;
    }

    printf("HyperDesk %s running\n", HYPERDESK_VERSION);
    printf("  Admin API:  http://127.0.0.1:%u\n", (unsigned)tr_host_admin_port(host));
    if (tr_host_network_port(host) > 0) {
        printf("  Viewer URL: %s/?token=%s\n", tr_host_url(host), tr_host_token(host));
        printf("  Transport:  %s (port %u, mDNS _hyperdesk._tcp)\n",
               tr_host_is_tls(host) ? "HTTPS (TLS)" : "HTTP",
               (unsigned)tr_host_network_port(host));
    } else {
        printf("  Network:    disabled\n");
    }
    printf("Press Ctrl+C to stop.\n");
    fflush(stdout);

    struct timespec ts = { .tv_sec = 0, .tv_nsec = 200000000L };
    while (!g_stop) {
        nanosleep(&ts, NULL);
    }

    printf("\nShutting down HyperDesk...\n");
    tr_host_destroy(host);
    return 0;
}

static int cmd_panel(int argc, char **argv) {
    tr_panel_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.host_port = TR_DEFAULT_ADMIN_PORT;
    cfg.preview_scale = 2;

    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid --port value\n");
                return 1;
            }
            cfg.host_port = (uint16_t)p;
        } else if (strcmp(argv[i], "--theme") == 0 && i + 1 < argc) {
            cfg.theme_path = argv[++i];
        } else if (strcmp(argv[i], "--render-preview") == 0 && i + 1 < argc) {
            cfg.render_preview_path = argv[++i];
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            int s = atoi(argv[++i]);
            if (s < 1 || s > 4) {
                fprintf(stderr, "Invalid --scale value (expected 1..4)\n");
                return 1;
            }
            cfg.preview_scale = s;
        } else if (strcmp(argv[i], "--fuzz-seed") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Invalid --fuzz-seed value\n");
                return 1;
            }
            const char *s = argv[++i];
            char *end = NULL;
            errno = 0;
            unsigned long long v = strtoull(s, &end, 0);
            if (s[0] < '0' || s[0] > '9' || errno != 0 || !end || *end != '\0') {
                fprintf(stderr, "Invalid --fuzz-seed value\n");
                return 1;
            }
            cfg.fuzz_seed = (uint64_t)v;
        } else if (strcmp(argv[i], "--fuzz-steps") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Invalid --fuzz-steps value\n");
                return 1;
            }
            const char *s = argv[++i];
            char *end = NULL;
            errno = 0;
            long long v = strtoll(s, &end, 10);
            if (s[0] < '0' || s[0] > '9' || errno != 0 || !end || *end != '\0' || v < 1 || v > INT_MAX) {
                fprintf(stderr, "Invalid --fuzz-steps value\n");
                return 1;
            }
            cfg.fuzz_steps = (int)v;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_help();
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    if (cfg.render_preview_path && cfg.render_preview_path[0]) {
        return tr_panel_render_preview(&cfg);
    }
    return tr_panel_run(&cfg);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        const char *wl = getenv("WAYLAND_DISPLAY");
        if (wl && wl[0] != '\0') {
            return cmd_panel(0, NULL);
        }
        return cmd_up(0, NULL);
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
        printf("hyperdesk %s (%s)\n", HYPERDESK_VERSION, detect_platform_tag(NULL));
        return 0;
    }
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        print_help();
        return 0;
    }
    if (strcmp(argv[1], "status") == 0) {
        return cmd_status(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "url") == 0) {
        return cmd_url(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "token") == 0) {
        return cmd_token(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "password") == 0) {
        return cmd_password(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "tls") == 0) {
        return cmd_tls(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "peer") == 0) {
        return cmd_peer(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "wake") == 0) {
        return cmd_wake(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "panel") == 0) {
        return cmd_panel(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "--render-preview") == 0) {
        return cmd_panel(argc - 1, argv + 1);
    }
    if (strcmp(argv[1], "up") == 0) {
        return cmd_up(argc - 2, argv + 2);
    }
    fprintf(stderr, "Unknown command: %s\n\n", argv[1]);
    print_help();
    return 1;
}

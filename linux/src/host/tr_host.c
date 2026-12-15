#include "tr_host_internal.h"
#include "tr_settings.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>

#define TR_SESSION_CONNECT_TIMEOUT_MS 30000ULL
#define TR_SESSION_REAP_DISCONN_MS    5000ULL
#define TR_IDLE_VDISP_CLEANUP_MS      3000ULL

static const char *detect_device_type(void) {
    DIR *dir = opendir("/sys/class/power_supply");
    if (!dir) return "desktop";
    const char *result = "desktop";
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        if (strncmp(ent->d_name, "BAT", 3) == 0) {
            result = "laptop";
            break;
        }
        char path[PATH_MAX];
        int n = snprintf(path, sizeof(path), "/sys/class/power_supply/%s/type", ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(path)) continue;
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char buf[32] = {0};
        bool is_battery = fgets(buf, sizeof(buf), f) && strncmp(buf, "Battery", 7) == 0;
        fclose(f);
        if (!is_battery) continue;
        n = snprintf(path, sizeof(path), "/sys/class/power_supply/%s/scope", ent->d_name);
        if (n > 0 && (size_t)n < sizeof(path)) {
            FILE *sf = fopen(path, "r");
            if (sf) {
                char scope[32] = {0};
                bool is_device = fgets(scope, sizeof(scope), sf) && strncmp(scope, "Device", 6) == 0;
                fclose(sf);
                if (is_device) continue;
            }
        }
        result = "laptop";
        break;
    }
    closedir(dir);
    return result;
}

uint64_t tr_host_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

bool tr_host_generate_random_hex(char *out, size_t nbytes) {
    uint8_t raw[32];
    if (!out || nbytes == 0 || nbytes > sizeof(raw)) return false;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t got = 0;
    while (got < nbytes) {
        ssize_t r = read(fd, raw + got, nbytes - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got < nbytes) {
        memset(raw, 0, sizeof(raw));
        return false;
    }
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < nbytes; ++i) {
        out[i * 2]     = hex[raw[i] >> 4];
        out[i * 2 + 1] = hex[raw[i] & 0xF];
    }
    out[nbytes * 2] = '\0';
    memset(raw, 0, sizeof(raw));
    return true;
}

void tr_host_refresh_idle_inhibit_locked(tr_host_t *host) {
    if (!host) return;
    bool any_connected = false;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i] && atomic_load(&host->sessions[i]->connected)) {
            any_connected = true;
            break;
        }
    }
    if (host->input) {
        tr_input_set_idle_inhibit(host->input, any_connected);
    }
    tr_sleep_inhibit_set(&host->sleep_inhibit, any_connected);
}

bool tr_host_detach_session_locked(tr_host_t *host, tr_session_t *s) {
    if (!host || !s) return false;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i] == s) {
            host->sessions[i] = NULL;
            atomic_store(&s->tearing_down, true);
            atomic_store(&s->connected, false);
            return true;
        }
    }
    return false;
}

void tr_host_wake_reaper(tr_host_t *host) {
    if (!host) return;
    pthread_mutex_lock(&host->reaper_mu);
    pthread_cond_signal(&host->reaper_cv);
    pthread_mutex_unlock(&host->reaper_mu);
}

bool tr_host_update_idle_state_locked(tr_host_t *host) {
    if (!host) return false;
    bool any_active = (host->pending_offers > 0);
    for (int i = 0; !any_active && i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) {
            any_active = true;
        }
    }
    if (any_active) {
        host->idle_since_ms = 0;
        return false;
    }
    if (host->dynamic_headless && host->headless_name[0] != '\0') {
        uint64_t now = tr_host_now_ms();
        if (host->vdisp_lease_until_ms > now) {
            host->idle_since_ms = 0;
            return true;
        }
        if (host->idle_since_ms == 0) {
            host->idle_since_ms = now;
            return true;
        }
    } else {
        host->idle_since_ms = 0;
        host->vdisp_lease_until_ms = 0;
    }
    return false;
}

void tr_host_rebuild_url_locked(tr_host_t *host) {
    if (!host) return;
    if (host->net_http) {
        bool tls = host->net_tls_active;
        uint16_t port = tailhttp_port(host->net_http);
        char target_host[256] = {0};
        if (host->net.public_host[0]) {
            snprintf(target_host, sizeof(target_host), "%s", host->net.public_host);
        } else {
            char ips[4][64];
            size_t n = tr_net_local_ipv4s(ips, 4);
            snprintf(target_host, sizeof(target_host), "%s", n > 0 ? ips[0] : "127.0.0.1");
        }
        const char *scheme = tls ? "https" : "http";
        bool default_port = (tls && port == 443) || (!tls && port == 80);
        if (default_port) {
            snprintf(host->url, sizeof(host->url), "%s://%s", scheme, target_host);
        } else {
            snprintf(host->url, sizeof(host->url), "%s://%s:%u", scheme, target_host, (unsigned)port);
        }
    } else {
        uint16_t admin_port = host->http ? tailhttp_port(host->http) : host->cfg.admin_port;
        snprintf(host->url, sizeof(host->url), "http://127.0.0.1:%u", (unsigned)admin_port);
    }
}

void tr_host_sync_mdns(tr_host_t *host) {
    if (!host) return;

    tr_mdns_service_t svc;
    memset(&svc, 0, sizeof(svc));
    bool should_advertise = false;

    pthread_mutex_lock(&host->mu);
    if (!host->stopping && host->net_http != NULL) {
        should_advertise = true;
        snprintf(svc.instance_name, sizeof(svc.instance_name), "%s", host->hostname);
        snprintf(svc.host_label, sizeof(svc.host_label), "%s", host->hostname);
        snprintf(svc.id, sizeof(svc.id), "%s", host->hostname);
        snprintf(svc.device_type, sizeof(svc.device_type), "%s",
                 host->device_type ? host->device_type : "desktop");
        snprintf(svc.public_host, sizeof(svc.public_host), "%s", host->net.public_host);
        svc.port = tailhttp_port(host->net_http);
        svc.tls = host->net_tls_active;
    }
    pthread_mutex_unlock(&host->mu);

    if (should_advertise) {
        char ips[4][64];
        size_t n = tr_net_local_ipv4s(ips, 4);
        if (n > 0) {
            snprintf(svc.ipv4, sizeof(svc.ipv4), "%s", ips[0]);
        }
        if (host->mdns) {
            tr_mdns_advertiser_update(host->mdns, &svc);
        } else {
            host->mdns = tr_mdns_advertiser_start(&svc);
        }
    } else if (host->mdns) {
        tr_mdns_advertiser_stop(host->mdns);
        host->mdns = NULL;
    }
}

void tr_host_reap_stale_sessions(tr_host_t *host) {
    if (!host) return;
    uint64_t now = tr_host_now_ms();
    tr_session_t *dead[TR_MAX_SESSIONS];
    int dead_count = 0;
    bool need_wake = false;

    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (!s || atomic_load(&s->connected)) continue;
        uint64_t disc = atomic_load(&s->disconnected_ms);
        bool expired = false;
        if (disc > 0) {
            expired = (now >= disc && (now - disc) >= TR_SESSION_REAP_DISCONN_MS);
        } else {
            expired = (now >= s->created_ms && (now - s->created_ms) >= TR_SESSION_CONNECT_TIMEOUT_MS);
        }
        if (expired) {
            host->sessions[i] = NULL;
            atomic_store(&s->tearing_down, true);
            atomic_store(&s->connected, false);
            dead[dead_count++] = s;
        }
    }
    if (dead_count > 0) {
        tr_host_refresh_idle_inhibit_locked(host);
        need_wake = tr_host_update_idle_state_locked(host);
    }
    pthread_mutex_unlock(&host->mu);

    for (int i = 0; i < dead_count; ++i) {
        tr_host_teardown_session_resources(dead[i]);
    }
    if (need_wake) {
        tr_host_wake_reaper(host);
    }
}

static void cleanup_idle_virtual_display(tr_host_t *host) {
    if (!host) return;
    char vdisp[64] = {0};
    uint64_t now = tr_host_now_ms();

    pthread_mutex_lock(&host->vdisp_mu);
    pthread_mutex_lock(&host->mu);
    bool any_active = (host->pending_offers > 0);
    for (int i = 0; !any_active && i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) {
            any_active = true;
        }
    }
    if (any_active) {
        host->idle_since_ms = 0;
    } else if (host->dynamic_headless && host->headless_name[0] != '\0') {
        if (host->vdisp_lease_until_ms > now) {
            host->idle_since_ms = 0;
        } else if (host->idle_since_ms == 0) {
            host->idle_since_ms = now;
        } else if (now >= host->idle_since_ms &&
                   (now - host->idle_since_ms) >= TR_IDLE_VDISP_CLEANUP_MS) {
            snprintf(vdisp, sizeof(vdisp), "%s", host->headless_name);
            host->headless_name[0] = '\0';
            host->dynamic_headless = false;
            host->idle_since_ms = 0;
            host->vdisp_lease_until_ms = 0;
        }
    } else {
        host->idle_since_ms = 0;
        host->vdisp_lease_until_ms = 0;
    }
    pthread_mutex_unlock(&host->mu);

    if (vdisp[0]) {
        tr_capture_remove_headless(vdisp);
    }
    pthread_mutex_unlock(&host->vdisp_mu);
}

static void *reaper_thread_main(void *arg) {
    tr_host_t *host = (tr_host_t *)arg;

    pthread_mutex_lock(&host->reaper_mu);
    while (!host->reaper_stop) {
        pthread_mutex_unlock(&host->reaper_mu);
        pthread_mutex_lock(&host->mu);
        bool idle_pending = host->dynamic_headless && host->headless_name[0] != '\0' &&
                            (host->idle_since_ms > 0 || host->vdisp_lease_until_ms > 0);
        pthread_mutex_unlock(&host->mu);
        pthread_mutex_lock(&host->reaper_mu);
        if (host->reaper_stop) break;

        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        ts.tv_sec += idle_pending ? 1 : 5;
        pthread_cond_timedwait(&host->reaper_cv, &host->reaper_mu, &ts);
        if (host->reaper_stop) break;
        pthread_mutex_unlock(&host->reaper_mu);

        tr_host_reap_stale_sessions(host);
        cleanup_idle_virtual_display(host);

        pthread_mutex_lock(&host->reaper_mu);
    }
    pthread_mutex_unlock(&host->reaper_mu);
    return NULL;
}

tr_host_t *tr_host_create(const tr_host_config_t *cfg) {
    if (!cfg) return NULL;
    tr_host_t *host = (tr_host_t *)calloc(1, sizeof(*host));
    if (!host) return NULL;

    host->cfg = *cfg;
    if (host->cfg.admin_port == 0) host->cfg.admin_port = TR_DEFAULT_ADMIN_PORT;

    if (cfg->web_dir && cfg->web_dir[0]) {
        snprintf(host->web_dir, sizeof(host->web_dir), "%s", cfg->web_dir);
    } else {
        snprintf(host->web_dir, sizeof(host->web_dir), "web");
    }

    if (gethostname(host->hostname, sizeof(host->hostname) - 1) != 0 || !host->hostname[0]) {
        snprintf(host->hostname, sizeof(host->hostname), "linux-host");
    }
    host->device_type = detect_device_type();

    tr_settings_load_network(&host->net);
    bool cli_overrode_token = false;
    if (cfg->port > 0) {
        host->net.port = cfg->port;
        host->net.enabled = true;
    }
    if (cfg->bind_addr && cfg->bind_addr[0]) {
        snprintf(host->net.bind_addr, sizeof(host->net.bind_addr), "%s", cfg->bind_addr);
    }
    if (cfg->token && cfg->token[0]) {
        snprintf(host->net.token, sizeof(host->net.token), "%s", cfg->token);
        cli_overrode_token = true;
    }
    if (cfg->tls_cert && cfg->tls_cert[0]) {
        snprintf(host->net.tls_cert, sizeof(host->net.tls_cert), "%s", cfg->tls_cert);
    }
    if (cfg->tls_key && cfg->tls_key[0]) {
        snprintf(host->net.tls_key, sizeof(host->net.tls_key), "%s", cfg->tls_key);
    }
    if (cfg->public_host && cfg->public_host[0]) {
        snprintf(host->net.public_host, sizeof(host->net.public_host), "%s", cfg->public_host);
    }
    if (!host->net.token[0]) {
        if (!tr_host_generate_random_hex(host->net.token, 16)) {
            fprintf(stderr, "[host] failed to generate cryptographic access token from /dev/urandom\n");
            free(host);
            return NULL;
        }
        if (!cli_overrode_token) {
            (void)tr_settings_save_network(&host->net);
        }
    }

    pthread_mutex_init(&host->mu, NULL);
    pthread_mutex_init(&host->net_ctrl_mu, NULL);
    pthread_mutex_init(&host->auth_kdf_mu, NULL);
    pthread_mutex_init(&host->vdisp_mu, NULL);
    pthread_mutex_init(&host->reaper_mu, NULL);
    pthread_condattr_t cv_attr;
    pthread_condattr_init(&cv_attr);
    pthread_condattr_setclock(&cv_attr, CLOCK_MONOTONIC);
    pthread_cond_init(&host->reaper_cv, &cv_attr);
    pthread_condattr_destroy(&cv_attr);
    tr_sleep_inhibit_init(&host->sleep_inhibit);
    host->transfer = tr_transfer_create();
    host->input = tr_input_create();
    tr_omarchy_read_theme(&host->omarchy);
    return host;
}

int tr_host_start(tr_host_t *host) {
    if (!host) return -1;

    pthread_mutex_lock(&host->mu);
    host->stopping = false;
    pthread_mutex_unlock(&host->mu);

    if (host->cfg.headless) {
        tr_display_t d[4];
        if (tr_capture_list_displays(d, 4) <= 0) {
            tr_capture_ensure_headless(1920, 1080, 60, 1.0f,
                                       host->headless_name, sizeof(host->headless_name));
        }
    }

    if (tr_host_start_http(host) != 0) return -1;

    if (host->net.enabled) {
        char err[256] = {0};
        tailhttp_server_t *srv = tr_host_start_network_listener(host, &host->net, err, sizeof(err));
        pthread_mutex_lock(&host->mu);
        if (srv) {
            host->net_http = srv;
            host->net.port = tailhttp_port(srv);
            host->net_tls_active = tailhttp_is_tls(srv);
            host->net_error[0] = '\0';
        } else {
            host->net_tls_active = false;
            snprintf(host->net_error, sizeof(host->net_error), "%s",
                     err[0] ? err : "Failed to start network listener.");
        }
        tr_host_rebuild_url_locked(host);
        pthread_mutex_unlock(&host->mu);
    } else {
        pthread_mutex_lock(&host->mu);
        host->net_tls_active = false;
        host->net_error[0] = '\0';
        tr_host_rebuild_url_locked(host);
        pthread_mutex_unlock(&host->mu);
    }

    tr_host_sync_mdns(host);

    host->reaper_stop = false;
    if (pthread_create(&host->reaper_thread, NULL, reaper_thread_main, host) == 0) {
        host->reaper_started = true;
    }

    char note[384];
    snprintf(note, sizeof(note), "Listening at %s", host->url);
    tr_omarchy_notify("HyperDesk ready", note);
    return 0;
}

void tr_host_stop(tr_host_t *host) {
    if (!host) return;
    pthread_mutex_lock(&host->mu);
    host->stopping = true;
    pthread_mutex_unlock(&host->mu);

    if (host->reaper_started) {
        pthread_mutex_lock(&host->reaper_mu);
        host->reaper_stop = true;
        pthread_cond_broadcast(&host->reaper_cv);
        pthread_mutex_unlock(&host->reaper_mu);
        pthread_join(host->reaper_thread, NULL);
        host->reaper_started = false;
    }

    if (host->mdns) {
        tr_mdns_advertiser_stop(host->mdns);
        host->mdns = NULL;
    }

    /* Stop loopback control server before network listener */
    if (host->http) {
        tailhttp_stop(host->http);
        tailhttp_destroy(host->http);
        host->http = NULL;
    }
    if (host->net_http) {
        tailhttp_stop(host->net_http);
        tailhttp_destroy(host->net_http);
        host->net_http = NULL;
        host->net_tls_active = false;
    }

    tr_session_t *to_close[TR_MAX_SESSIONS];
    int close_count = 0;
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) {
            tr_session_t *s = host->sessions[i];
            tr_host_detach_session_locked(host, s);
            to_close[close_count++] = s;
        }
    }
    tr_host_refresh_idle_inhibit_locked(host);
    pthread_mutex_unlock(&host->mu);

    for (int i = 0; i < close_count; ++i) {
        tr_host_teardown_session_resources(to_close[i]);
    }

    if (host->headless_name[0]) {
        tr_capture_remove_headless(host->headless_name);
        host->headless_name[0] = '\0';
    }
}

void tr_host_destroy(tr_host_t *host) {
    if (!host) return;
    tr_host_stop(host);
    if (host->input) tr_input_destroy(host->input);
    if (host->transfer) tr_transfer_destroy(host->transfer);
    pthread_cond_destroy(&host->reaper_cv);
    pthread_mutex_destroy(&host->reaper_mu);
    pthread_mutex_destroy(&host->vdisp_mu);
    pthread_mutex_destroy(&host->auth_kdf_mu);
    pthread_mutex_destroy(&host->net_ctrl_mu);
    pthread_mutex_destroy(&host->mu);
    free(host);
}

uint16_t tr_host_admin_port(const tr_host_t *host) {
    return (host && host->http) ? tailhttp_port(host->http) : 0;
}

uint16_t tr_host_network_port(const tr_host_t *host) {
    return (host && host->net_http) ? tailhttp_port(host->net_http) : 0;
}

bool tr_host_is_tls(const tr_host_t *host) {
    return host ? host->net_tls_active : false;
}

const char *tr_host_url(const tr_host_t *host) {
    return host ? host->url : "";
}

const char *tr_host_token(const tr_host_t *host) {
    return host ? host->net.token : "";
}

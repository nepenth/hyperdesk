#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t admin_port;        /* Localhost control/admin HTTP port (default 7442) */
    uint16_t port;              /* LAN/VPN HTTP(S) listen port (0 = use settings/default 7444) */
    const char *bind_addr;      /* Optional bind IP override (default settings or "0.0.0.0") */
    const char *web_dir;        /* Path to static web/ assets */
    bool headless;              /* Ensure a headless Hyprland output if no display exists */
    const char *token;          /* Optional pre-set access token (auto-generated if NULL) */
    const char *tls_cert;       /* Optional PEM certificate chain path for HTTPS */
    const char *tls_key;        /* Optional PEM private key path for HTTPS */
    const char *public_host;    /* Optional public/LAN DNS hostname (e.g. for wildcard TLS cert) */
    bool allow_local_offer;     /* Allow /api/offer from 127.0.0.1 (for local testing) */
} tr_host_config_t;

typedef struct tr_host tr_host_t;

tr_host_t *tr_host_create(const tr_host_config_t *cfg);
int tr_host_start(tr_host_t *host);
void tr_host_stop(tr_host_t *host);
void tr_host_destroy(tr_host_t *host);

uint16_t tr_host_admin_port(const tr_host_t *host);
uint16_t tr_host_network_port(const tr_host_t *host);
bool tr_host_is_tls(const tr_host_t *host);
const char *tr_host_url(const tr_host_t *host);
const char *tr_host_token(const tr_host_t *host);

#ifdef __cplusplus
}
#endif

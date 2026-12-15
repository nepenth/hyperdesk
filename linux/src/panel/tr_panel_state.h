#pragma once

#include "MiniQr.h"
#include "tr_mdns.h"
#include "tr_net.h"
#include "tr_panel.h"
#include "tr_settings.h"
#include "wol/tr_wol.h"

#ifndef HYPERDESK_VERSION
#ifdef TAILREMOTE_VERSION
#define HYPERDESK_VERSION TAILREMOTE_VERSION
#else
#define HYPERDESK_VERSION "0.1.0"
#endif
#endif

#define TR_PANEL_MAX_PEERS 32

typedef struct {
    char id[128];
    char hostname[128];
    char host[256];
    char ipv4[64];
    char url[384];
    uint16_t port;
    bool tls;
    bool is_mdns;
    bool is_saved;
    tr_lan_iface_t wol_lans[TR_WOL_MAX_PEER_LANS];
    size_t wol_lan_count;
    bool online;
    bool viewing;
    bool incoming;
    bool can_wake;
    bool is_desktop;
    int latency_ms; /* < 0 if unknown */
    int probe_misses;
    int64_t last_seen_epoch;

    /* Transient UI states */
    int64_t connecting_until_ms;
    int64_t waking_until_ms;
    int64_t copied_until_ms;
    char pending_wake_feedback[96];
    bool pending_wake_is_err;
    char wake_feedback[96];
    bool wake_feedback_is_err;
    int64_t wake_feedback_until_ms;
} tr_panel_peer_t;

typedef struct {
    char hostname[128];
    char version[64];
    bool host_running;
    uint16_t host_port;
    int active_sessions;
    int display_count;
    bool launch_at_login;

    /* LAN / VPN Share State */
    bool net_enabled;
    bool net_listening;
    bool net_tls;
    bool net_has_password;
    uint16_t net_port;
    char net_token[65];
    char net_public_host[256];
    char net_addrs[9][256];
    size_t net_addr_count;
    size_t net_addr_index;
    char net_url[384];
    uint8_t qr_buf[MINIQR_BUF_LEN];
    bool qr_valid;
    char qr_url[384];
    int64_t copied_until_ms;
    char net_error[192];
    bool port_editing;
    char port_buf[8];
    bool port_err;

    /* Cached AI CLI detection for troubleshooting helper */
    bool has_ai_cli;
    char ai_cli_name[32];

    tr_panel_peer_t peers[TR_PANEL_MAX_PEERS];
    size_t peer_count;
    bool peers_scanning;
    char incoming_ips[16][64];
    size_t incoming_ip_count;

    char toast_text[128];
    int64_t toast_until_ms;
} tr_panel_state_t;

int64_t tr_panel_monotonic_ms(void);
void tr_panel_update_share_url_and_qr(tr_panel_state_t *st);
bool tr_panel_autostart_set_enabled(bool enable);
void tr_panel_sync_peer_incoming_flags(tr_panel_state_t *st);
bool tr_panel_local_http_request(uint16_t port, const char *method, const char *path,
                                 const char *json_body, int timeout_ms,
                                 char *resp_buf, size_t resp_cap,
                                 const char **body_out, size_t *body_len_out,
                                 int *http_status_out);
bool tr_panel_post_local_network(uint16_t port, const char *json_body, tr_panel_state_t *st,
                                 char *err_out, size_t err_cap);
void tr_panel_refresh_live_state(tr_panel_state_t *st, uint16_t host_port, bool fuzz_mode);
void tr_panel_populate_preview_state(tr_panel_state_t *st);

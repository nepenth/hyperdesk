#pragma once

#include "tr_host.h"
#include "tr_capture_fit.h"
#include "tr_audio.h"
#include "tr_capture.h"
#include "tr_encoder.h"
#include "tailhttp/tailhttp.h"
#include "tr_input.h"
#include "tr_json.h"
#include "tr_mdns.h"
#include "tr_net.h"
#include "tr_omarchy.h"
#include "tr_settings.h"
#include "transfer/tr_transfer.h"
#include "tailrtc.h"

#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>

#define TR_MAX_SESSIONS              8
#define TR_MAX_DISPLAYS              16
#define TR_MAX_AUTH_TRACK            64

typedef struct {
    bool active;
    uint64_t id;
    char owner[64];
    bool invalidated;
} pending_offer_t;

typedef struct {
    char ip[64];
    int fails;
    uint64_t window_start_ms;
} auth_fail_entry_t;

typedef struct tr_session {
    bool in_use;
    char id[40];
    char owner[64];
    char display_id[64];
    char host_ip[64];
    bool direct;
    int fps;
    uint32_t max_bitrate_bps;
    bool show_cursor;
    bool audio_enabled;
    tr_codec_t codec;
    tr_capture_limits_t capture_limits;
    uint32_t max_capture_width;
    uint32_t max_capture_height;
    int enc_fps;

    struct tr_host *host;
    tailrtc_t *rtc;
    tr_capture_t *cap;
    tr_encoder_t *enc;
    tr_audio_t *audio;
    tr_input_t *input;

    pthread_mutex_t media_mu;
    atomic_bool force_idr;
    atomic_bool connected;
    atomic_bool pacer_active;
    atomic_bool tearing_down;
    atomic_bool capture_dmabuf;
    atomic_uint_fast64_t frames_encoded;
    atomic_uint_fast64_t disconnected_ms;
    uint64_t created_ms;
    double total_encode_sec;
    uint32_t frame_width;
    uint32_t frame_height;
    uint32_t target_bitrate_bps;
    char backend[64];
    char last_error[128];
    int64_t first_video_pts_us;
    int64_t first_audio_pts_us;
    uint32_t last_pointer_seq;
} tr_session_t;

struct tr_host {
    tr_host_config_t cfg;
    char web_dir[PATH_MAX];
    char hostname[128];
    const char *device_type;
    tr_network_settings_t net;
    char url[384];
    char headless_name[64];
    bool dynamic_headless;
    uint64_t idle_since_ms;
    uint64_t vdisp_lease_until_ms;

    tailhttp_server_t *http;       /* Loopback admin API (127.0.0.1:7442) */
    tailhttp_server_t *net_http;   /* LAN/VPN HTTP(S) server (0.0.0.0:7444) */
    tr_mdns_advertiser_t *mdns;    /* _hyperdesk._tcp.local. mDNS advertiser */
    bool net_tls_active;
    char net_error[256];
    tr_transfer_t *transfer;
    tr_input_t *input;
    tr_omarchy_theme_t omarchy;
    tr_sleep_inhibit_t sleep_inhibit;

    pthread_mutex_t mu;
    pthread_mutex_t net_ctrl_mu;
    pthread_mutex_t auth_kdf_mu;
    pthread_mutex_t vdisp_mu;
    bool stopping;
    uint64_t auth_gen;
    int pending_offers;
    uint64_t next_pending_offer_id;
    pending_offer_t pending_offers_list[TR_MAX_SESSIONS];
    tr_session_t *sessions[TR_MAX_SESSIONS];
    auth_fail_entry_t auth_fails[TR_MAX_AUTH_TRACK];
    char last_session_error[256];

    pthread_t reaper_thread;
    bool reaper_started;
    pthread_mutex_t reaper_mu;
    pthread_cond_t reaper_cv;
    bool reaper_stop;
};

/* tr_host.c */
uint64_t tr_host_now_ms(void);
bool tr_host_generate_random_hex(char *out, size_t nbytes);
void tr_host_refresh_idle_inhibit_locked(tr_host_t *host);
bool tr_host_detach_session_locked(tr_host_t *host, tr_session_t *s);
void tr_host_wake_reaper(tr_host_t *host);
bool tr_host_update_idle_state_locked(tr_host_t *host);
void tr_host_reap_stale_sessions(tr_host_t *host);
void tr_host_rebuild_url_locked(tr_host_t *host);
void tr_host_sync_mdns(tr_host_t *host);

/* tr_host_http.c */
void tr_host_get_caller_ip(const tr_host_t *host, const tailhttp_req_t *req, bool is_net_req,
                           char *out, size_t cap);
bool tr_host_is_local_request(const tr_host_t *host, const tailhttp_req_t *req, bool is_net_req);
tailhttp_server_t *tr_host_start_network_listener(tr_host_t *host, const tr_network_settings_t *net,
                                                  char *err_out, size_t err_cap);
int tr_host_start_http(tr_host_t *host);

/* tr_host_status.c */
void tr_host_write_display_json(tr_jb_t *jb, const tr_display_t *d);
void tr_host_handle_status(tr_host_t *host, tailhttp_conn_t *conn,
                           const tailhttp_req_t *req, bool is_net_req);
void tr_host_handle_index_html(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req,
                               bool is_net_req, bool inline_status, const char *extra_headers);
void tr_host_handle_device(tr_host_t *host, tailhttp_conn_t *conn,
                           const tailhttp_req_t *req, bool is_net_req);
void tr_host_handle_wake(tr_host_t *host, tailhttp_conn_t *conn,
                         const tailhttp_req_t *req, bool is_net_req, bool local);
void tr_host_handle_peers_route(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);

/* tr_host_media.c */
tailrtc_t *tr_host_create_rtc(tr_session_t *s);
tr_capture_t *tr_host_create_capture(tr_session_t *s);
void tr_host_start_audio(tr_session_t *s);
void tr_host_teardown_session_resources(tr_session_t *s);

/* tr_host_offer.c */
void tr_host_handle_offer(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req,
                          bool is_net_req, uint64_t offer_auth_gen);

/* tr_host_sessions.c */
bool tr_host_parse_valid_fps(const tr_jv_t *v, int *out);
bool tr_host_parse_bitrate_limit(const tr_jv_t *obj, uint32_t *out);
void tr_host_handle_control_state(tr_host_t *host, tailhttp_conn_t *conn,
                                  const tailhttp_req_t *req, bool is_net_req);
void tr_host_handle_session_routes(tr_host_t *host, tailhttp_conn_t *conn,
                                   const tailhttp_req_t *req, bool is_net_req);
void tr_host_handle_displays(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);

/* tr_host_transfer.c */
void tr_host_handle_drop_target(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);
void tr_host_handle_clipboard(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);
void tr_host_handle_upload(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);
void tr_host_handle_download(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req);

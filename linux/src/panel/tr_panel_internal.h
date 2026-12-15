#pragma once

#include "tr_panel_view.h"

#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>

typedef struct {
    struct wl_buffer *buffer;
    uint8_t *data;
    size_t size;
    int phys_w;
    int phys_h;
    bool busy;
} tr_shm_buf_t;

typedef struct {
    struct wl_output *output;
    uint32_t name;
    int scale;
} tr_output_info_t;

typedef struct {
    tr_gfx_t gfx;
    tr_panel_config_t cfg;

    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;

    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;

    struct wl_cursor_theme *cursor_theme;
    struct wl_surface *cursor_surface;
    uint32_t pointer_enter_serial;
    bool cursor_is_pointer;

    tr_output_info_t outputs[8];
    size_t output_count;
    int scale;

    tr_shm_buf_t bufs[2];
    int width;
    int height;
    bool configured;
    bool running;
    bool dirty;

    /* Input state */
    double ptr_x;
    double ptr_y;
    bool ptr_inside;
    double scroll_y;
    tr_hit_t hovered;
    tr_hit_t pressed;
    uint32_t kbd_mods;

    /* Live Omarchy theme inotify */
    int inotify_fd;
    int wd_current;
    int wd_theme;
    char config_base[PATH_MAX];

    /* UI state */
    tr_omarchy_theme_t theme;
    tr_palette_t pal;
    tr_panel_state_t state;
    tr_layout_t layout;
    int64_t last_refresh_ms;

    /* Async LAN mDNS + saved peer discovery & TCP RTT probing */
    pthread_t probe_thread;
    pthread_mutex_t probe_mu;
    bool probe_mu_init;
    atomic_bool probe_stop;
    bool probe_thread_active;
    bool probe_done;
    bool probe_has_result;
    char probe_self_id[128];
    tr_panel_peer_t probe_result[TR_PANEL_MAX_PEERS];
    size_t probe_result_count;
    int64_t next_probe_ms;

    /* Async Wake-on-LAN worker */
    pthread_t wake_thread;
    pthread_mutex_t wake_mu;
    bool wake_mu_init;
    bool wake_thread_active;
    bool wake_done;
    char wake_peer_id[128];
    char wake_peer_host[256];
    char wake_feedback[96];
    bool wake_is_err;
    int wake_evfd;

    /* Non-blocking wl-copy / AI helper child watchers */
    struct {
        pid_t pid;
        int kind;
        uint32_t gen;
        char peer_id[128];
        int64_t deadline_ms;
    } pending_clips[4];

    struct {
        bool active;
        uint32_t gen;
        bool copy_done;
        bool copy_ok;
        bool term_done;
        bool term_ok;
        char cli[32];
    } pending_ai_fix;
} tr_wl_panel_t;

void tr_panel_start_peer_probe_async(tr_wl_panel_t *p);
void tr_panel_poll_peer_probe_result(tr_wl_panel_t *p);

bool tr_panel_gfx_load(tr_gfx_t *g);
void tr_panel_gfx_unload(tr_gfx_t *g);

void tr_panel_show_toast(tr_wl_panel_t *p, const char *msg, int64_t duration_ms);
void tr_panel_poll_pending_clips(tr_wl_panel_t *p, int64_t now, bool *any_pending);
void tr_panel_cleanup_pending_clips(tr_wl_panel_t *p);
void tr_panel_poll_wake_result(tr_wl_panel_t *p, int64_t now);
void tr_panel_cleanup_wake(tr_wl_panel_t *p);
void tr_panel_action_copy_url(tr_wl_panel_t *p);
void tr_panel_relayout(tr_wl_panel_t *p);
void tr_panel_action_commit_port_edit(tr_wl_panel_t *p);
void tr_panel_handle_click(tr_wl_panel_t *p, tr_hit_t hit);

extern const struct xdg_surface_listener tr_panel_xdg_surface_listener;
extern const struct xdg_toplevel_listener tr_panel_xdg_toplevel_listener;
extern const struct wl_surface_listener tr_panel_surface_listener;
extern const struct wl_registry_listener tr_panel_registry_listener;
void tr_panel_fuzz_step(tr_wl_panel_t *p, uint64_t *rng);

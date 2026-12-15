#include "tr_host_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool release_pending_offer_locked(tr_host_t *host, uint64_t offer_id) {
    bool invalidated = false;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->pending_offers_list[i].active && host->pending_offers_list[i].id == offer_id) {
            invalidated = host->pending_offers_list[i].invalidated;
            memset(&host->pending_offers_list[i], 0, sizeof(host->pending_offers_list[i]));
            if (host->pending_offers > 0) host->pending_offers--;
            return invalidated;
        }
    }
    return true;
}

static void release_pending_offer(tr_host_t *host, uint64_t offer_id) {
    if (!host) return;
    pthread_mutex_lock(&host->mu);
    release_pending_offer_locked(host, offer_id);
    bool need_wake = tr_host_update_idle_state_locked(host);
    pthread_mutex_unlock(&host->mu);
    if (need_wake) tr_host_wake_reaper(host);
}

void tr_host_handle_offer(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req,
                          bool is_net_req, uint64_t offer_auth_gen) {
    if (!is_net_req && !host->cfg.allow_local_offer && tr_host_is_local_request(host, req, is_net_req)) {
        tailhttp_send_error(conn, 403, "Open HyperDesk from another device on your LAN or VPN", NULL, false);
        return;
    }
    tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
    if (!tr_jv_is_obj(body)) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Invalid JSON body", NULL, false);
        return;
    }

    const char *offer_sdp = tr_jv_str(tr_jv_get(body, "sdp"), NULL);
    const char *display_id = tr_jv_str(tr_jv_get(body, "displayID"), NULL);
    if (!offer_sdp || !offer_sdp[0] || !display_id || !display_id[0]) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Missing sdp or displayID", NULL, false);
        return;
    }

    int fps = 60;
    uint32_t max_bps = 50000000u;
    const tr_jv_t *fps_v = tr_jv_get(body, "fps");
    if (fps_v && !tr_host_parse_valid_fps(fps_v, &fps)) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Unsupported frame rate", NULL, false);
        return;
    }
    if (!tr_host_parse_bitrate_limit(body, &max_bps)) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Invalid maxBitrateMbps", NULL, false);
        return;
    }
    bool want_audio = tr_jv_bool(tr_jv_get(body, "audio"), false);
    bool show_cursor = tr_jv_bool(tr_jv_get(body, "showCursor"), false);
    const char *codec_req = tr_jv_str(tr_jv_get(body, "codec"), "");
    const char *pref_codec = tr_jv_str(tr_jv_get(body, "preferredCodec"), "");
    int hevc_level = 0;
    const tr_jv_t *hlv = tr_jv_get(body, "hevcLevel");
    if (tr_jv_is_int(hlv)) {
        int lvl = (int)tr_jv_i64(hlv, 0);
        if (tr_capture_fit_is_valid_hevc_level(lvl)) hevc_level = lvl;
    }
    uint32_t max_capture_w = 0;
    uint32_t max_capture_h = 0;
    const tr_jv_t *mwv = tr_jv_get(body, "maxWidth");
    const tr_jv_t *mhv = tr_jv_get(body, "maxHeight");
    if (tr_jv_is_int(mwv) && tr_jv_is_int(mhv)) {
        int64_t mw = tr_jv_i64(mwv, 0);
        int64_t mh = tr_jv_i64(mhv, 0);
        if (mw >= 320 && mh >= 320 && mw <= 16384 && mh <= 16384) {
            max_capture_w = (uint32_t)mw;
            max_capture_h = (uint32_t)mh;
        }
    }

    char owner[64];
    tr_host_get_caller_ip(host, req, is_net_req, owner, sizeof(owner));

    tr_host_reap_stale_sessions(host);

    bool has_slot = false;
    bool is_stopping = false;
    bool auth_revoked = false;
    uint64_t offer_id = 0;
    pthread_mutex_lock(&host->vdisp_mu);
    pthread_mutex_lock(&host->mu);
    is_stopping = host->stopping;
    if (is_net_req && (!host->net_http || host->auth_gen != offer_auth_gen)) {
        auth_revoked = true;
    }
    if (!is_stopping && !auth_revoked) {
        int sess_slot = -1;
        int pend_slot = -1;
        for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
            if (!host->sessions[i] && sess_slot < 0) sess_slot = i;
            if (!host->pending_offers_list[i].active && pend_slot < 0) pend_slot = i;
        }
        if (sess_slot >= 0 && pend_slot >= 0) {
            has_slot = true;
            offer_id = ++host->next_pending_offer_id;
            host->pending_offers_list[pend_slot].active = true;
            host->pending_offers_list[pend_slot].id = offer_id;
            snprintf(host->pending_offers_list[pend_slot].owner,
                     sizeof(host->pending_offers_list[pend_slot].owner), "%s", owner);
            host->pending_offers_list[pend_slot].invalidated = false;
            host->pending_offers++;
            host->idle_since_ms = 0;
        }
    }
    pthread_mutex_unlock(&host->mu);
    pthread_mutex_unlock(&host->vdisp_mu);

    if (is_stopping || auth_revoked || !has_slot) {
        tr_json_free(body);
        if (auth_revoked) {
            tailhttp_send_error(conn, 401, "Access token revoked", NULL, false);
        } else {
            tailhttp_send_error(conn, is_stopping ? 503 : 429,
                                is_stopping ? "Host shutting down" : "Host session limit reached",
                                NULL, false);
        }
        return;
    }

    /* Verify display exists */
    tr_display_t displays[TR_MAX_DISPLAYS];
    int dcount = tr_capture_list_displays(displays, TR_MAX_DISPLAYS);
    bool disp_found = false;
    for (int i = 0; i < dcount; ++i) {
        if (strcmp(displays[i].id, display_id) == 0) {
            disp_found = true;
            break;
        }
    }
    if (!disp_found) {
        release_pending_offer(host, offer_id);
        tr_json_free(body);
        tailhttp_send_error(conn, 404, "Display unavailable", NULL, false);
        return;
    }

    /* Collect prioritized local LAN/VPN host IPs for ICE answer */
    char ip_storage[8][64];
    const char *host_ips[8];
    size_t ip_count = 0;

    char primary_ip[64] = {0};
    const char *host_hdr = tailhttp_header(req, "Host");
    if (tr_net_resolve_host_ip(host_hdr, owner, primary_ip, sizeof(primary_ip)) && primary_ip[0]) {
        snprintf(ip_storage[ip_count], sizeof(ip_storage[ip_count]), "%s", primary_ip);
        host_ips[ip_count] = ip_storage[ip_count];
        ip_count++;
    }

    char all_ips[8][64];
    size_t n = tr_net_local_ipv4s(all_ips, 8);
    for (size_t i = 0; i < n && ip_count < 8; ++i) {
        bool dup = false;
        for (size_t j = 0; j < ip_count; ++j) {
            if (strcmp(ip_storage[j], all_ips[i]) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            snprintf(ip_storage[ip_count], sizeof(ip_storage[ip_count]), "%s", all_ips[i]);
            host_ips[ip_count] = ip_storage[ip_count];
            ip_count++;
        }
    }
    if (ip_count == 0) {
        snprintf(ip_storage[0], sizeof(ip_storage[0]), "127.0.0.1");
        host_ips[0] = ip_storage[0];
        ip_count = 1;
    }

    tr_session_t *s = (tr_session_t *)calloc(1, sizeof(*s));
    if (!s) {
        release_pending_offer(host, offer_id);
        tr_json_free(body);
        tailhttp_send_error(conn, 500, "Out of memory", NULL, false);
        return;
    }
    s->in_use = true;
    if (!tr_host_generate_random_hex(s->id, 16)) {
        free(s);
        release_pending_offer(host, offer_id);
        tr_json_free(body);
        tailhttp_send_error(conn, 500, "Failed to generate session ID", NULL, false);
        return;
    }
    snprintf(s->owner, sizeof(s->owner), "%s", owner);
    snprintf(s->display_id, sizeof(s->display_id), "%s", display_id);
    snprintf(s->host_ip, sizeof(s->host_ip), "%s", host_ips[0]);
    s->direct = is_net_req;
    s->fps = fps;
    s->max_bitrate_bps = max_bps;
    s->target_bitrate_bps = max_bps > 12000000u ? 12000000u : max_bps;
    s->show_cursor = show_cursor;
    s->audio_enabled = want_audio;
    s->host = host;
    s->created_ms = tr_host_now_ms();
    pthread_mutex_init(&s->media_mu, NULL);
    atomic_init(&s->force_idr, true);
    atomic_init(&s->connected, false);
    atomic_init(&s->pacer_active, false);
    atomic_init(&s->tearing_down, false);
    atomic_init(&s->frames_encoded, 0);
    atomic_init(&s->disconnected_ms, 0);
    s->input = tr_input_create_for_display(s->display_id);

    s->rtc = tr_host_create_rtc(s);
    if (!s->rtc) {
        tr_host_teardown_session_resources(s);
        release_pending_offer(host, offer_id);
        tr_json_free(body);
        tailhttp_send_error(conn, 500, "WebRTC initialization failed", NULL, false);
        return;
    }

    const char *want_codec = codec_req[0] ? codec_req : (pref_codec[0] ? pref_codec : "H264");
    if ((strcasecmp(want_codec, "H265") == 0 || strcasecmp(want_codec, "HEVC") == 0) &&
        tr_encoder_supports_hevc()) {
        tailrtc_set_preferred_codec(s->rtc, "H265");
    } else {
        tailrtc_set_preferred_codec(s->rtc, "H264");
    }

    char answer_sdp[16384];
    int rc = tailrtc_handle_offer(s->rtc, offer_sdp, host_ips, ip_count,
                                  answer_sdp, sizeof(answer_sdp));
    tr_json_free(body);

    if (rc != 0) {
        pthread_mutex_lock(&host->mu);
        snprintf(host->last_session_error, sizeof(host->last_session_error),
                 "tailrtc_handle_offer failed (%d)", rc);
        pthread_mutex_unlock(&host->mu);
        tr_host_teardown_session_resources(s);
        release_pending_offer(host, offer_id);
        tailhttp_send_error(conn, 400, "SDP offer negotiation failed", NULL, false);
        return;
    }

    tailrtc_stats_t rstats;
    tailrtc_get_stats(s->rtc, &rstats);
    s->codec = (rstats.negotiated_codec == TAILRTC_CODEC_H265) ? TR_CODEC_HEVC : TR_CODEC_H264;
    s->capture_limits = (s->codec == TR_CODEC_HEVC)
        ? tr_capture_fit_resolve_hevc(rstats.negotiated_fmtp, hevc_level)
        : tr_capture_fit_resolve_h264(rstats.negotiated_profile_level_id);
    s->max_capture_width = max_capture_w;
    s->max_capture_height = max_capture_h;

    tr_capture_t *new_cap = tr_host_create_capture(s);
    if (!new_cap || tr_capture_start(new_cap) != 0) {
        if (new_cap) tr_capture_destroy(new_cap);
        pthread_mutex_lock(&host->mu);
        snprintf(host->last_session_error, sizeof(host->last_session_error),
                 "Wayland capture failed to start");
        pthread_mutex_unlock(&host->mu);
        tr_host_teardown_session_resources(s);
        release_pending_offer(host, offer_id);
        tailhttp_send_error(conn, 500, "Screen capture failed to start", NULL, false);
        return;
    }
    pthread_mutex_lock(&s->media_mu);
    s->cap = new_cap;
    if (atomic_load(&s->connected)) {
        tr_capture_request_settle(new_cap);
    }
    pthread_mutex_unlock(&s->media_mu);

    if (want_audio && rstats.audio_enabled) {
        tr_host_start_audio(s);
    }

    char sid_copy[40];
    snprintf(sid_copy, sizeof(sid_copy), "%s", s->id);

    bool published = false;
    bool stopping_now = false;
    bool offer_invalidated = false;
    auth_revoked = false;
    bool need_wake = false;
    pthread_mutex_lock(&host->mu);
    stopping_now = host->stopping;
    offer_invalidated = release_pending_offer_locked(host, offer_id);
    if (is_net_req && (!host->net_http || host->auth_gen != offer_auth_gen)) {
        auth_revoked = true;
    }
    if (!stopping_now && !auth_revoked && !offer_invalidated) {
        for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
            if (!host->sessions[i]) {
                s->created_ms = tr_host_now_ms();
                host->sessions[i] = s;
                host->idle_since_ms = 0;
                if (host->headless_name[0] && strcmp(s->display_id, host->headless_name) == 0) {
                    host->vdisp_lease_until_ms = 0;
                }
                published = true;
                tr_host_refresh_idle_inhibit_locked(host);
                break;
            }
        }
    }
    if (!published) {
        need_wake = tr_host_update_idle_state_locked(host);
    }
    pthread_mutex_unlock(&host->mu);
    if (need_wake) tr_host_wake_reaper(host);

    if (!published) {
        tr_host_teardown_session_resources(s);
        if (auth_revoked) {
            tailhttp_send_error(conn, 401, "Access token revoked", NULL, false);
        } else if (offer_invalidated) {
            tailhttp_send_error(conn, 409, "The other desktop is controlling this one.",
                                "reverse-control", false);
        } else {
            tailhttp_send_error(conn, stopping_now ? 503 : 429,
                                stopping_now ? "Host shutting down" : "Host session limit reached",
                                NULL, false);
        }
        return;
    }

    tr_jb_t jb;
    tr_jb_init(&jb, strlen(answer_sdp) + 128);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "sessionID", sid_copy);
    tr_jb_kv_str(&jb, "sdp", answer_sdp);
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

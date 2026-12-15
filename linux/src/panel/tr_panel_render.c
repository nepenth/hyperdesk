#include "tr_panel_view.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

void tr_panel_render(const tr_gfx_t *g, cairo_t *cr, int scale,
                     tr_layout_t *l, const tr_palette_t *pal,
                     const tr_panel_state_t *st, double scroll_y,
                     tr_hit_t hovered, tr_hit_t pressed, int64_t now_ms) {
    const tr_text_style_t f_title   = { "Inter, Sans", 13.5, TR_PANGO_WEIGHT_SEMIBOLD, TR_PANGO_ALIGN_CENTER, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_section = { "Inter, Sans", 12.0, TR_PANGO_WEIGHT_SEMIBOLD, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_host    = { "Inter, Sans", 15.0, TR_PANGO_WEIGHT_SEMIBOLD, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_hint    = { "Inter, Sans", 12.0, TR_PANGO_WEIGHT_NORMAL, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_mono    = { "JetBrains Mono, Monospace", 11.5, TR_PANGO_WEIGHT_MEDIUM, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_MIDDLE };
    const tr_text_style_t f_port    = { "JetBrains Mono, Monospace", 10.5, TR_PANGO_WEIGHT_MEDIUM, TR_PANGO_ALIGN_CENTER, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_btn     = { "Inter, Sans", 12.5, TR_PANGO_WEIGHT_SEMIBOLD, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_pill    = { "Inter, Sans", 11.5, TR_PANGO_WEIGHT_SEMIBOLD, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_badge   = { "JetBrains Mono, Monospace", 9.5, TR_PANGO_WEIGHT_SEMIBOLD, TR_PANGO_ALIGN_CENTER, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_peer    = { "Inter, Sans", 13.5, TR_PANGO_WEIGHT_SEMIBOLD, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_sub     = { "Inter, Sans", 11.5, TR_PANGO_WEIGHT_NORMAL, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_pbtn    = { "Inter, Sans", 11.5, TR_PANGO_WEIGHT_SEMIBOLD, TR_PANGO_ALIGN_CENTER, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_ver     = { "JetBrains Mono, Monospace", 11.0, TR_PANGO_WEIGHT_MEDIUM, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_END };
    const tr_text_style_t f_footer  = { "Inter, Sans", 12.0, TR_PANGO_WEIGHT_NORMAL, TR_PANGO_ALIGN_LEFT, TR_PANGO_ELLIPSIZE_END };

    g->save(cr);
    g->scale(cr, (double)scale, (double)scale);

    /* 1. Window background */
    tr_panel_set_color(g, cr, pal->bg);
    g->rectangle(cr, 0, 0, (double)l->width, (double)l->height);
    g->fill(cr);

    /* 2. Header bar: Left status pill | Center HyperDesk (+ HTTPS badge) | Right close button */
    bool online = st->host_running && st->net_listening && !st->net_error[0];
    bool has_display = (st->host_running || st->display_count > 0);
    bool is_ready = online && has_display;

    char status_txt[48];
    if (!st->host_running) {
        snprintf(status_txt, sizeof(status_txt), "Offline");
    } else if (!st->net_enabled) {
        snprintf(status_txt, sizeof(status_txt), "Paused");
    } else if (!online) {
        snprintf(status_txt, sizeof(status_txt), "Error");
    } else if (!has_display) {
        snprintf(status_txt, sizeof(status_txt), "No Display");
    } else if (st->active_sessions > 0) {
        snprintf(status_txt, sizeof(status_txt), "%d connected", st->active_sessions);
    } else {
        snprintf(status_txt, sizeof(status_txt), "Ready");
    }

    double st_tw = 0.0, st_th = 0.0;
    tr_panel_measure_text(g, cr, status_txt, &f_pill, 120.0, &st_tw, &st_th);
    double pill_w = st_tw + 28.0;
    if (pill_w < 68.0) pill_w = 68.0;
    if (pill_w > 128.0) pill_w = 128.0;
    double pill_h = 24.0;
    double pill_x = (double)TR_OUTER_MARGIN;
    double pill_y = 11.0;

    tr_rgba_t pill_bg = is_ready ? pal->emerald_bg : pal->warning_bg;
    tr_rgba_t pill_bd = is_ready ? pal->emerald_border : pal->warning_border;
    tr_rgba_t pill_fg = is_ready ? pal->emerald_fg : pal->warning;
    tr_rgba_t dot_col = is_ready ? pal->emerald : pal->warning;

    tr_panel_fill_stroke_rounded_rect(g, cr, pill_x, pill_y, pill_w, pill_h, pill_h * 0.5,
                                      pill_bg, pill_bd, 1.0);
    tr_panel_draw_circle_dot(g, cr, pill_x + 11.5, pill_y + pill_h * 0.5, 3.2, dot_col);
    tr_panel_draw_text_box(g, cr, status_txt, pill_x + 19.0, pill_y, pill_w - 24.0, pill_h,
                           &f_pill, pill_fg);

    /* Centered brand emblem + title */
    {
        double tw = 0.0, th = 0.0;
        tr_panel_measure_text(g, cr, "HyperDesk", &f_title, 160.0, &tw, &th);
        double icon_sz = 18.0;
        double icon_gap = 7.0;
        double tls_w = st->net_tls ? 46.0 : 0.0;
        double gap = st->net_tls ? 6.0 : 0.0;
        double total_w = icon_sz + icon_gap + tw + gap + tls_w;
        double sx = floor(((double)l->width - total_w) * 0.5);
        tr_panel_draw_icon_brand(g, cr, sx, 14.0, icon_sz, pal);
        tr_text_style_t f_brand = f_title;
        f_brand.align = TR_PANGO_ALIGN_LEFT;
        tr_panel_draw_text_box(g, cr, "HyperDesk", sx + icon_sz + icon_gap, 10.0, tw + 4.0, 26.0, &f_brand, pal->fg);
        if (st->net_tls) {
            double bx = sx + icon_sz + icon_gap + tw + gap;
            double by = 14.0;
            tr_panel_fill_stroke_rounded_rect(g, cr, bx, by, tls_w, 18.0, 9.0,
                                              pal->emerald_bg, pal->emerald_border, 1.0);
            tr_panel_draw_text_box(g, cr, "HTTPS", bx, by, tls_w, 18.0, &f_badge, pal->emerald_fg);
        }
    }

    /* Header right: Close button */
    {
        bool close_hot = (hovered.kind == TR_HIT_CLOSE_BTN);
        bool close_prs = (pressed.kind == TR_HIT_CLOSE_BTN);
        if (close_hot || close_prs) {
            tr_panel_fill_stroke_rounded_rect(g, cr, l->close_btn.x, l->close_btn.y,
                                              l->close_btn.w, l->close_btn.h, 13.0,
                                              close_prs ? pal->press : pal->hover,
                                              tr_panel_rgba_make(0, 0, 0, 0), 0.0);
        }
        tr_panel_draw_icon_close(g, cr, l->close_btn.x + l->close_btn.w * 0.5,
                                 l->close_btn.y + l->close_btn.h * 0.5,
                                 (close_hot || close_prs) ? pal->fg : pal->fg_muted);
    }

    /* 3. Share section header */
    tr_panel_draw_text_box(g, cr, "Share This Device", (double)TR_OUTER_MARGIN + 2.0, l->share_title_y,
                           220.0, 20.0, &f_section, pal->fg_secondary);

    /* 4. LAN / VPN Share Card */
    tr_panel_draw_card(g, cr, l->share_card, pal);
    {
        double badge_x = l->share_card.x + (double)TR_CARD_PAD;
        double badge_y = l->share_card.y + (double)TR_CARD_PAD;
        tr_panel_fill_stroke_rounded_rect(g, cr, badge_x, badge_y, 40.0, 40.0, 10.0,
                                          st->net_enabled ? pal->accent_bg : tr_panel_rgba_with_alpha(pal->fg, 0.06),
                                          tr_panel_rgba_make(0, 0, 0, 0), 0.0);
        tr_panel_draw_icon_network(g, cr, badge_x + 20.0, badge_y + 20.0,
                                   st->net_enabled ? pal->accent_icon : pal->fg_muted);

        double text_x = badge_x + 52.0;
        const char *title = st->hostname[0] ? st->hostname : "LAN / VPN Host";
        double max_title_w = l->net_toggle.x - text_x - 74.0;
        if (max_title_w < 80.0) max_title_w = 80.0;
        double title_tw = 0.0, title_th = 0.0;
        tr_panel_measure_text(g, cr, title, &f_host, max_title_w, &title_tw, &title_th);
        if (title_tw > max_title_w) title_tw = max_title_w;
        tr_panel_draw_text_box(g, cr, title, text_x, l->share_card.y + 15.0,
                               title_tw + 4.0, 22.0, &f_host, pal->fg);

        /* Editable :port pill */
        {
            char port_txt[20];
            if (st->port_editing) {
                snprintf(port_txt, sizeof(port_txt), ":%s|", st->port_buf);
            } else {
                snprintf(port_txt, sizeof(port_txt), ":%u",
                         (unsigned)(st->net_port ? st->net_port : TR_DEFAULT_PORT));
            }
            double ptw = 0.0, pth = 0.0;
            tr_panel_measure_text(g, cr, port_txt, &f_port, 72.0, &ptw, &pth);
            double pw = ptw + 14.0;
            if (st->port_editing && pw < 62.0) pw = 62.0;
            double px = text_x + title_tw + 8.0;
            double py = l->share_card.y + 16.0;
            double max_pw = l->net_toggle.x - px - 8.0;
            if (max_pw > 36.0 && pw > max_pw) pw = max_pw;
            l->net_port_pill = (tr_rect_t){ px, py, pw, 20.0 };

            bool port_hot = (hovered.kind == TR_HIT_NET_PORT);
            tr_rgba_t pbg = st->port_editing ? pal->bg
                          : port_hot         ? pal->hover
                                             : pal->seg_track;
            tr_rgba_t pbd = st->port_editing ? (st->port_err ? pal->warning : pal->accent)
                          : port_hot         ? pal->border_strong
                                             : pal->border;
            tr_rgba_t pfg = st->port_editing ? pal->fg
                          : port_hot         ? pal->fg
                                             : pal->fg_secondary;
            tr_panel_fill_stroke_rounded_rect(g, cr, px, py, pw, 20.0, 10.0,
                                              pbg, pbd, st->port_editing ? 1.5 : 1.0);
            tr_panel_draw_text_box(g, cr, port_txt, px, py, pw, 20.0, &f_port, pfg);
        }

        const char *sub = st->net_error[0] ? st->net_error
            : st->net_enabled
            ? (st->net_tls
                ? (st->net_has_password ? "HTTPS ready · Password & token enabled" : "LAN / VPN ready over HTTPS (mDNS active)")
                : (st->net_has_password ? "LAN / VPN · Password & token enabled" : "Accessible on your LAN or VPN"))
            : "Turn on to share over LAN or VPN";
        double sub_w = l->net_toggle.x - text_x - 12.0;
        tr_panel_draw_text_box(g, cr, sub, text_x, l->share_card.y + 37.0,
                               sub_w, 18.0, &f_hint, st->net_error[0] ? pal->warning : pal->fg_secondary);

        tr_panel_draw_toggle_switch(g, cr, l->net_toggle, st->net_enabled,
                                    hovered.kind == TR_HIT_NET_TOGGLE, pal);

        if (st->net_enabled) {
            tr_panel_draw_hline(g, cr, l->share_card.x + (double)TR_CARD_PAD,
                                l->share_card.x + l->share_card.w - (double)TR_CARD_PAD,
                                l->share_card.y + 66.5, pal->divider);

            if (st->net_addr_count > 0) {
                bool addr_hot = (st->net_addr_count > 1 && hovered.kind == TR_HIT_NET_ADDR);
                tr_panel_fill_stroke_rounded_rect(g, cr, l->net_addr.x, l->net_addr.y,
                                                  l->net_addr.w, l->net_addr.h, 8.0,
                                                  addr_hot ? pal->hover : tr_panel_rgba_with_alpha(pal->fg, 0.05),
                                                  addr_hot ? pal->border_strong : pal->border, 1.0);
                const char *addr_lbl = st->net_addrs[st->net_addr_index];
                tr_panel_draw_text_box(g, cr, addr_lbl, l->net_addr.x + 10.0, l->net_addr.y,
                                       l->net_addr.w - 28.0, l->net_addr.h, &f_mono, pal->fg);
                if (st->net_addr_count > 1) {
                    tr_panel_draw_icon_chevron_down(g, cr, l->net_addr.x + l->net_addr.w - 13.0,
                                                    l->net_addr.y + l->net_addr.h * 0.5, pal->fg_secondary);
                }
            } else {
                tr_panel_draw_text_box(g, cr, "No local network interface found",
                                       l->net_addr.x, l->net_addr.y,
                                       l->net_addr.w, l->net_addr.h, &f_hint, pal->fg_muted);
            }

            bool has_url = (st->net_url[0] != '\0' && st->net_error[0] == '\0');
            tr_hit_kind_t hit_k = has_url ? TR_HIT_NET_COPY : TR_HIT_AI_FIX;
            tr_panel_draw_share_action_btn(g, cr, l->net_copy, &f_btn, pal, has_url,
                                           has_url && (now_ms < st->copied_until_ms),
                                           st->has_ai_cli, hovered.kind == hit_k, pressed.kind == hit_k);

            bool rot_hot = (hovered.kind == TR_HIT_NET_ROTATE);
            bool rot_prs = (pressed.kind == TR_HIT_NET_ROTATE);
            tr_panel_fill_stroke_rounded_rect(g, cr, l->net_rotate.x, l->net_rotate.y,
                                              l->net_rotate.w, l->net_rotate.h, 8.0,
                                              rot_prs ? pal->press : rot_hot ? pal->hover : tr_panel_rgba_with_alpha(pal->fg, 0.05),
                                              rot_hot ? pal->border_strong : pal->border, 1.0);
            tr_panel_draw_icon_refresh(g, cr, l->net_rotate.x + l->net_rotate.w * 0.5,
                                       l->net_rotate.y + l->net_rotate.h * 0.5,
                                       rot_hot ? pal->fg : pal->fg_secondary);

            if (st->qr_valid) {
                tr_panel_draw_qr_badge(g, cr, l->net_qr, st->qr_buf, st->qr_valid,
                                       hovered.kind == TR_HIT_NET_QR, pal);
            }
        }
    }

    /* 5. Devices section header */
    tr_panel_draw_text_box(g, cr, "Devices", (double)TR_OUTER_MARGIN + 2.0, l->peers_title_y,
                           180.0, 20.0, &f_section, pal->fg_secondary);

    /* 6. Peers Card */
    tr_panel_draw_card(g, cr, l->peers_card, pal);

    g->save(cr);
    tr_panel_path_rounded_rect(g, cr, l->peers_card.x + 1.0, l->peers_card.y + (double)TR_PEERS_PAD_Y,
                               l->peers_card.w - 2.0, l->peers_card.h - 2.0 * (double)TR_PEERS_PAD_Y,
                               (double)TR_CARD_RADIUS - 3.0);
    g->clip(cr);

    if (st->peer_count == 0) {
        tr_text_style_t f_empty = f_hint;
        f_empty.align = TR_PANGO_ALIGN_CENTER;
        tr_panel_draw_text_box(g, cr,
                               st->peers_scanning ? "Scanning LAN devices..." : "No HyperDesk devices found",
                               l->peers_card.x + 16.0, l->peers_card.y + l->peers_card.h * 0.5 - 12.0,
                               l->peers_card.w - 32.0, 24.0, &f_empty, pal->fg_muted);
    } else {
        for (size_t i = 0; i < st->peer_count; ++i) {
            const tr_panel_peer_t *peer = &st->peers[i];
            tr_rect_t row = tr_panel_peer_row_rect(l, i, scroll_y);
            if (row.y + row.h < l->peers_card.y || row.y > l->peers_card.y + l->peers_card.h) {
                continue;
            }

            bool row_hot = ((hovered.kind == TR_HIT_PEER_ROW ||
                             hovered.kind == TR_HIT_PEER_NAME ||
                             hovered.kind == TR_HIT_PEER_ACTION) &&
                            hovered.peer_index == (int)i);
            if (row_hot) {
                tr_panel_set_color(g, cr, pal->hover);
                g->rectangle(cr, row.x, row.y, row.w, row.h);
                g->fill(cr);
            }

            if (i > 0) {
                tr_panel_draw_hline(g, cr, row.x + 60.0,
                                    row.x + row.w - ((double)TR_CARD_PAD - 1.0),
                                    row.y + 0.5, pal->divider);
            }

            double tile_x = row.x + ((double)TR_CARD_PAD - 1.0);
            double tile_y = row.y + (row.h - 34.0) * 0.5;
            tr_panel_fill_stroke_rounded_rect(g, cr, tile_x, tile_y, 34.0, 34.0, 9.0,
                                              peer->online ? pal->accent_bg : tr_panel_rgba_with_alpha(pal->fg, 0.05),
                                              tr_panel_rgba_make(0, 0, 0, 0), 0.0);
            tr_panel_draw_icon_device(g, cr, tile_x + 17.0, tile_y + 17.0, peer->is_desktop,
                                      peer->online ? pal->accent_icon : pal->fg_muted);

            bool has_action = peer->online || peer->can_wake;
            tr_rect_t btn = tr_panel_peer_action_btn_rect(&row);
            bool btn_hot = (has_action && hovered.kind == TR_HIT_PEER_ACTION && hovered.peer_index == (int)i);
            bool btn_prs = (has_action && pressed.kind == TR_HIT_PEER_ACTION && pressed.peer_index == (int)i);

            double text_x = row.x + 60.0;
            double text_w = has_action
                ? (btn.x - text_x - 12.0)
                : ((row.x + row.w - ((double)TR_CARD_PAD - 1.0)) - text_x);
            tr_panel_draw_text_box(g, cr, peer->hostname, text_x, row.y + 9.0, text_w, 21.0,
                                   &f_peer, peer->online ? pal->fg : pal->fg_secondary);

            bool peer_copied = (now_ms < peer->copied_until_ms);
            bool has_wake_fb = (!peer->online && peer->wake_feedback[0] && now_ms < peer->wake_feedback_until_ms);

            if (peer_copied) {
                tr_panel_draw_dot_label(g, cr, text_x, row.y + 29.0, text_w,
                                        pal->emerald, pal->emerald_fg, "Copied", &f_sub);
            } else if (has_wake_fb) {
                tr_rgba_t fb_col = peer->wake_feedback_is_err ? pal->warning : pal->emerald_fg;
                tr_panel_draw_dot_label(g, cr, text_x, row.y + 29.0, text_w,
                                        fb_col, fb_col, peer->wake_feedback, &f_sub);
            } else if (peer->incoming) {
                tr_panel_draw_dot_label(g, cr, text_x, row.y + 29.0, text_w,
                                        pal->accent, pal->accent_icon, "Controlling this PC", &f_sub);
            } else if (peer->online) {
                int bars = 3;
                if (peer->latency_ms >= 0) {
                    bars = (peer->latency_ms < 60) ? 3 : (peer->latency_ms < 150 ? 2 : 1);
                }
                tr_panel_draw_signal_bars(g, cr, text_x, row.y + 42.5, bars,
                                          pal->emerald, tr_panel_rgba_with_alpha(pal->fg, 0.18));

                char sub[96];
                const char *tag = peer->tls ? "HTTPS" : (peer->is_mdns ? "LAN" : "Saved");
                if (peer->latency_ms >= 0) {
                    snprintf(sub, sizeof(sub), "%d ms · %s", peer->latency_ms, tag);
                } else {
                    snprintf(sub, sizeof(sub), "Online · %s", tag);
                }
                tr_panel_draw_text_box(g, cr, sub, text_x + 15.0, row.y + 29.0, text_w - 15.0, 18.0,
                                       &f_sub, pal->fg_secondary);
            } else {
                char off_sub[64];
                if (peer->last_seen_epoch > 0) {
                    int64_t now_sec = (int64_t)time(NULL);
                    int64_t elapsed = now_sec > peer->last_seen_epoch ? (now_sec - peer->last_seen_epoch) : 0;
                    if (elapsed < 60) {
                        snprintf(off_sub, sizeof(off_sub), "Offline · just now");
                    } else if (elapsed < 3600) {
                        snprintf(off_sub, sizeof(off_sub), "Offline · %lldm ago", (long long)(elapsed / 60));
                    } else if (elapsed < 86400) {
                        snprintf(off_sub, sizeof(off_sub), "Offline · %lldh ago", (long long)(elapsed / 3600));
                    } else {
                        snprintf(off_sub, sizeof(off_sub), "Offline · %lldd ago", (long long)(elapsed / 86400));
                    }
                } else {
                    snprintf(off_sub, sizeof(off_sub), peer->is_saved ? "Saved · Offline" : "Offline");
                }
                tr_panel_draw_dot_label(g, cr, text_x, row.y + 29.0, text_w,
                                        pal->fg_muted, pal->fg_muted, off_sub, &f_sub);
            }

            if (peer->online) {
                bool connecting = (now_ms < peer->connecting_until_ms);
                const char *plabel = connecting ? "Connecting..." : (peer->viewing ? "Show" : "Connect");
                tr_panel_draw_secondary_btn(g, cr, btn, plabel, connecting, btn_hot, btn_prs, &f_pbtn, pal);
            } else if (peer->can_wake) {
                bool waking = (now_ms < peer->waking_until_ms);
                tr_panel_draw_secondary_btn(g, cr, btn, waking ? "Waking..." : "Wake",
                                            waking, btn_hot, btn_prs, &f_pbtn, pal);
            }
        }

        double max_sc = tr_panel_max_peers_scroll(l, st->peer_count);
        if (max_sc > 0.5) {
            double total_h = (double)st->peer_count * (double)TR_PEER_ROW_H;
            double thumb_h = (l->peers_card.h / total_h) * (l->peers_card.h - 12.0);
            if (thumb_h < 24.0) thumb_h = 24.0;
            double frac = scroll_y / max_sc;
            double thumb_y = l->peers_card.y + 6.0 + frac * (l->peers_card.h - 12.0 - thumb_h);
            tr_panel_path_rounded_rect(g, cr, l->peers_card.x + l->peers_card.w - 5.5, thumb_y, 3.5, thumb_h, 1.75);
            tr_panel_set_color(g, cr, tr_panel_rgba_with_alpha(pal->fg, 0.24));
            g->fill(cr);
        }
    }
    g->restore(cr);

    /* 7. Footer Bar */
    tr_panel_draw_hline(g, cr, (double)TR_OUTER_MARGIN, (double)l->width - (double)TR_OUTER_MARGIN,
                        l->footer.y + 0.5, tr_panel_rgba_with_alpha(pal->fg, pal->is_light ? 0.08 : 0.06));
    {
        bool ver_hot = (hovered.kind == TR_HIT_FOOTER_VERSION);
        bool ver_prs = (pressed.kind == TR_HIT_FOOTER_VERSION);
        if (ver_hot || ver_prs) {
            tr_panel_fill_stroke_rounded_rect(g, cr, l->footer_version.x, l->footer_version.y,
                                              l->footer_version.w, l->footer_version.h, 6.0,
                                              ver_prs ? pal->press : pal->hover,
                                              tr_panel_rgba_make(0, 0, 0, 0), 0.0);
        }
        char ver_str[72];
        snprintf(ver_str, sizeof(ver_str), "v%s", st->version[0] ? st->version : HYPERDESK_VERSION);
        tr_panel_draw_text_box(g, cr, ver_str, (double)TR_OUTER_MARGIN, l->footer_version.y,
                               l->footer_version.w, l->footer_version.h,
                               &f_ver, ver_hot ? pal->fg_secondary : pal->fg_muted);

        bool login_hot = (hovered.kind == TR_HIT_LAUNCH_LOGIN);
        double login_tw = 0.0, login_th = 0.0;
        tr_panel_measure_text(g, cr, "Launch at Login", &f_footer, 200.0, &login_tw, &login_th);
        double right_edge = (double)l->width - (double)TR_OUTER_MARGIN;
        double label_x = right_edge - login_tw;
        l->launch_login_box.x = floor(label_x - 8.0 - l->launch_login_box.w);
        l->launch_login_hit.x = l->launch_login_box.x;
        l->launch_login_hit.w = right_edge - l->launch_login_hit.x;
        tr_panel_draw_checkbox(g, cr, l->launch_login_box, st->launch_at_login, login_hot, pal);
        tr_panel_draw_text_box(g, cr, "Launch at Login",
                               label_x, l->footer.y,
                               login_tw + 2.0, l->footer.h,
                               &f_footer, login_hot ? pal->fg : pal->fg_secondary);
    }

    /* 8. Toast overlay */
    if (st->toast_text[0] && now_ms < st->toast_until_ms) {
        double tw = 0.0, th = 0.0;
        tr_panel_measure_text(g, cr, st->toast_text, &f_pill, 280.0, &tw, &th);
        double box_w = tw + 24.0;
        double box_h = 28.0;
        double box_x = ((double)l->width - box_w) * 0.5;
        double box_y = l->footer.y - box_h - 10.0;
        tr_panel_fill_stroke_rounded_rect(g, cr, box_x, box_y, box_w, box_h, 14.0,
                                          pal->fg, tr_panel_rgba_make(0, 0, 0, 0), 0.0);
        tr_text_style_t f_toast = f_pill;
        f_toast.align = TR_PANGO_ALIGN_CENTER;
        tr_panel_draw_text_box(g, cr, st->toast_text, box_x, box_y, box_w, box_h, &f_toast, pal->bg);
    }

    /* 1px outer hairline */
    tr_panel_set_color(g, cr, tr_panel_rgba_with_alpha(pal->fg, pal->is_light ? 0.14 : 0.12));
    g->set_line_width(cr, 1.0);
    g->rectangle(cr, 0.5, 0.5, (double)l->width - 1.0, (double)l->height - 1.0);
    g->stroke(cr);

    g->restore(cr);
}

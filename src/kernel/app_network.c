// SmolOS — Network app.
//
// Front-end for the virtio-net driver + protocol stack. Shows the
// chipset, MAC, link/DHCP state, IPv4/netmask/gateway/DNS, and packet
// counters. Bottom of the window has a text field for a hostname or
// dotted-quad and a Ping button; results print in a scrollback log.

#include "kernel.h"
#include "wm.h"
#include "net.h"

#define NET_LOG_LINES 8
#define NET_LOG_COLS  64

typedef struct {
    char     input[64];
    int      cur;
    char     log[NET_LOG_LINES][NET_LOG_COLS];
    int      log_head;
    int      log_count;
    int      ping_active;     // 1 while we're waiting for a reply
    uint32_t ping_target;
    uint64_t ping_deadline_ticks;
    uint32_t pending_resolve_target;   // 0 if not resolving
    uint64_t resolve_deadline_ticks;   // give up after this (PIT ticks)
    char     pending_host[64];
    int      btn_pressed;
} net_state_t;

static void log_push(net_state_t *s, const char *line) {
    int slot = (s->log_head + s->log_count) % NET_LOG_LINES;
    if (s->log_count == NET_LOG_LINES) {
        slot = s->log_head;
        s->log_head = (s->log_head + 1) % NET_LOG_LINES;
    } else {
        s->log_count++;
    }
    int i = 0;
    while (line[i] && i < NET_LOG_COLS - 1) { s->log[slot][i] = line[i]; i++; }
    s->log[slot][i] = 0;
}

static void net_paint(window_t *w, net_state_t *s) {
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);

    // Top groupbox: interface info.
    int gx = cx + 8, gy = cy + 8, gw = cw - 16, gh = 110;
    wm_draw_groupbox(gx, gy, gw, gh, "Interface");

    char buf[80];
    int row = gy + 22;
    int col1 = gx + 12, col2 = gx + 110;

    if (!net_present()) {
        gfx_text(col1, row, "Status:", COL_BLACK, COL_LIGHT_GRAY, 1);
        gfx_text(col2, row, "no NIC found", COL_RED, COL_LIGHT_GRAY, 1);
        row += 16;
        gfx_text(col1, row, "Hint:", COL_BLACK, COL_LIGHT_GRAY, 1);
        gfx_text(col2, row,
                 "boot with -nic user,model=virtio-net-pci",
                 COL_DARK_GRAY, COL_LIGHT_GRAY, 1);
    } else {
        gfx_text(col1, row, "Adapter:", COL_BLACK, COL_LIGHT_GRAY, 1);
        gfx_text(col2, row, net_chipset(), COL_BLACK, COL_LIGHT_GRAY, 1);
        row += 16;
        char macs[24];
        net_mac_str(net_mac(), macs, sizeof(macs));
        gfx_text(col1, row, "MAC:", COL_BLACK, COL_LIGHT_GRAY, 1);
        gfx_text(col2, row, macs, COL_BLACK, COL_LIGHT_GRAY, 1);
        row += 16;
        gfx_text(col1, row, "Link:", COL_BLACK, COL_LIGHT_GRAY, 1);
        gfx_text(col2, row, net_link_up() ? "up" : "down",
                 net_link_up() ? COL_GREEN : COL_RED, COL_LIGHT_GRAY, 1);
        row += 16;
        gfx_text(col1, row, "Status:", COL_BLACK, COL_LIGHT_GRAY, 1);
        gfx_text(col2, row, net_status_str(), COL_BLACK, COL_LIGHT_GRAY, 1);
        row += 16;
        ksnprintf(buf, sizeof(buf), "RX %u pkt / %u B    TX %u pkt / %u B",
                  (unsigned)net_rx_packets(), (unsigned)net_rx_bytes(),
                  (unsigned)net_tx_packets(), (unsigned)net_tx_bytes());
        gfx_text(col1, row, buf, COL_DARK_GRAY, COL_LIGHT_GRAY, 1);
    }

    // Middle groupbox: IPv4 config.
    int g2y = gy + gh + 8, g2h = 80;
    wm_draw_groupbox(gx, g2y, gw, g2h, "TCP/IP");
    char ips[24];
    int r = g2y + 22;
    net_ip_str(net_local_ip(), ips, sizeof(ips));
    gfx_text(col1, r, "Address:", COL_BLACK, COL_LIGHT_GRAY, 1);
    gfx_text(col2, r, net_local_ip() ? ips : "(none)",
             net_local_ip() ? COL_BLACK : COL_DARK_GRAY, COL_LIGHT_GRAY, 1);
    r += 16;
    net_ip_str(net_subnet(), ips, sizeof(ips));
    gfx_text(col1, r, "Subnet:", COL_BLACK, COL_LIGHT_GRAY, 1);
    gfx_text(col2, r, net_subnet() ? ips : "(none)", COL_BLACK, COL_LIGHT_GRAY, 1);
    r += 16;
    net_ip_str(net_gateway_ip(), ips, sizeof(ips));
    gfx_text(col1, r, "Gateway:", COL_BLACK, COL_LIGHT_GRAY, 1);
    gfx_text(col2, r, net_gateway_ip() ? ips : "(none)", COL_BLACK, COL_LIGHT_GRAY, 1);
    r += 16;
    net_ip_str(net_dns_ip(), ips, sizeof(ips));
    gfx_text(col1, r, "DNS:", COL_BLACK, COL_LIGHT_GRAY, 1);
    gfx_text(col2, r, net_dns_ip() ? ips : "(none)", COL_BLACK, COL_LIGHT_GRAY, 1);

    // Ping section.
    int g3y = g2y + g2h + 8, g3h = ch - (g3y - cy) - 12;
    wm_draw_groupbox(gx, g3y, gw, g3h, "Ping");
    int field_y = g3y + 22;
    int field_h = 22;
    int btn_w = 80;
    int btn_x = gx + gw - btn_w - 12;
    gfx_text(gx + 12, field_y + 6, "Host:", COL_BLACK, COL_LIGHT_GRAY, 1);
    int field_x = gx + 60;
    int field_w = btn_x - field_x - 8;
    wm_draw_field(field_x, field_y, field_w, field_h);
    gfx_text(field_x + 6, field_y + 6, s->input, COL_BLACK, COL_WHITE, 1);
    int caret = field_x + 6 + 8 * s->cur;
    gfx_vline(caret, field_y + 4, field_h - 8, COL_BLACK);
    wm_draw_button(btn_x, field_y, btn_w, field_h,
                   s->ping_active ? "..." : "Ping", s->btn_pressed);

    // Log scrollback.
    int log_y = field_y + field_h + 8;
    int log_h = g3y + g3h - log_y - 8;
    wm_draw_panel_sunken(gx + 8, log_y, gw - 16, log_h);
    gfx_fill(gx + 9, log_y + 1, gw - 18, log_h - 2, COL_BLACK);
    int lh = 12;
    int max_lines = log_h / lh;
    int n = s->log_count;
    if (n > max_lines) n = max_lines;
    for (int i = 0; i < n; i++) {
        int slot = (s->log_head + s->log_count - n + i) % NET_LOG_LINES;
        gfx_text(gx + 14, log_y + 4 + i * lh, s->log[slot],
                 COL_GREEN, COL_BLACK, 1);
    }
}

static void start_ping(net_state_t *s, uint32_t ip) {
    char ips[24], line[80];
    net_ip_str(ip, ips, sizeof(ips));
    ksnprintf(line, sizeof(line), "PING %s (32 bytes)", ips);
    log_push(s, line);
    if (!net_ping(ip)) {
        log_push(s, "  failed: no link / no IP");
        return;
    }
    s->ping_active = 1;
    s->ping_target = ip;
    s->ping_deadline_ticks = pit_ticks() + 300;     // 3 s
}

static void do_ping_input(net_state_t *s) {
    if (s->input[0] == 0) return;
    s->btn_pressed = 1;

    uint32_t ip;
    if (net_parse_ip(s->input, &ip)) {
        start_ping(s, ip);
        return;
    }
    // Hostname — kick a DNS resolution.
    int r = net_resolve(s->input, &ip);
    if (r == 1) {
        start_ping(s, ip);
        return;
    }
    if (r < 0) {
        log_push(s, "  could not resolve (no such host)");
        s->btn_pressed = 0;
        return;
    }
    int i = 0;
    while (s->input[i] && i < (int)sizeof(s->pending_host) - 1) {
        s->pending_host[i] = s->input[i]; i++;
    }
    s->pending_host[i] = 0;
    s->pending_resolve_target = 1;
    s->resolve_deadline_ticks = pit_ticks() + 500;     // 5 s
    char line[80];
    ksnprintf(line, sizeof(line), "Resolving %s ...", s->input);
    log_push(s, line);
}

static int net_event(window_t *w, wm_msg_t *m) {
    net_state_t *s = (net_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    (void)cx; (void)cw; (void)ch;

    switch (m->type) {
        case WM_EVT_PAINT: net_paint(w, s); return 0;
        case WM_EVT_TIMER: {
            // Resolve pending DNS, fire ping if it lands.
            if (s->pending_resolve_target) {
                uint32_t ip;
                int r = net_resolve(s->pending_host, &ip);
                if (r < 0) {
                    s->pending_resolve_target = 0;
                    log_push(s, "  could not resolve (no such host)");
                } else if (r == 1) {
                    s->pending_resolve_target = 0;
                    char ips[24], line[80];
                    net_ip_str(ip, ips, sizeof(ips));
                    ksnprintf(line, sizeof(line), "  -> %s", ips);
                    log_push(s, line);
                    start_ping(s, ip);
                } else if (pit_ticks() > s->resolve_deadline_ticks) {
                    // Without this the 10 Hz timer re-sent a DNS query
                    // every tick forever for an unresolvable name.
                    s->pending_resolve_target = 0;
                    log_push(s, "  resolve failed (timeout)");
                }
            }
            // Check ping outcome.
            if (s->ping_active) {
                if (net_ping_replied()) {
                    char ips[24], line[80];
                    net_ip_str(s->ping_target, ips, sizeof(ips));
                    ksnprintf(line, sizeof(line),
                              "Reply from %s: %u ms",
                              ips, (unsigned)net_ping_last_ms());
                    log_push(s, line);
                    s->ping_active = 0;
                    s->btn_pressed = 0;
                } else if (pit_ticks() > s->ping_deadline_ticks) {
                    log_push(s, "Request timed out.");
                    s->ping_active = 0;
                    s->btn_pressed = 0;
                }
            }
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_KEY: {
            if (m->ch == KEY_ENTER) {
                do_ping_input(s);
            } else if (m->ch == KEY_BACKSPACE) {
                if (s->cur > 0) { s->input[--s->cur] = 0; }
            } else if (m->ch >= 0x20 && m->ch <= 0x7E &&
                       s->cur < (int)sizeof(s->input) - 1) {
                s->input[s->cur++] = m->ch;
                s->input[s->cur] = 0;
            }
            wm_invalidate(w);
            return 0;
        }
        case WM_EVT_MOUSE_DOWN: {
            // Hit-test the Ping button.
            int gx = cx + 8, gw = cw - 16;
            int g3y_field = cy + 8 + 110 + 8 + 80 + 8 + 22;
            int btn_w = 80;
            int btn_x = gx + gw - btn_w - 12;
            int field_h = 22;
            if (m->x >= btn_x && m->x < btn_x + btn_w &&
                m->y >= g3y_field && m->y < g3y_field + field_h) {
                do_ping_input(s);
                wm_invalidate(w);
            }
            return 0;
        }
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void network_launch(void) {
    net_state_t *s = (net_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    int w = 480, h = 420;
    if (!wm_create("Network", (W - w) / 2, (H - h) / 2,
              w, h, COL_LIGHT_GRAY, net_event, s)) kfree(s);   // 17th window: no slot
    log_push(s, "Network ready. Type a host or IP and press Enter.");
}

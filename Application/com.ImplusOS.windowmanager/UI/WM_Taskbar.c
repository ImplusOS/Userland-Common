#include "WM_Taskbar.h"

#include "../SceneGraph/WM_Workspace.h"
#include "WM_Icons.h"

#include "../Compositor/WM_Damage.h"
#include "../Compositor/WM_Raster.h"
#include "../Core/WM_Assets.h"
#include "../Font/WM_Font.h"
#include "../SceneGraph/WM_Node.h"
#include "../../../../Userland/API/Source/Broker.h"
#include "../../../../Userland/API/Source/Time.h"
#include "../../../../Userland/API/Source/TimeZone.h"
#include "../../../../Userland/API/Source/Network.h"
#include "../../../../Userland/API/Source/Process.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define NTP_TIMEOUT_MS   5000u

#define TB_PAD           WM_PX(3)
#define TB_BTN_GAP       WM_PX(4)
#define TB_TRAY_ICON_W   WM_PX(34u)
#define TB_NOTIF_W       WM_PX(34u)
#define TB_BATTERY_W     WM_PX(66u)
#define TB_BATTERY_ICON_W WM_PX(20u)
#define TB_BATTERY_ICON_H WM_PX(11u)
#define TB_BATTERY_LOW   10u
#define TB_CLOCK_W       WM_PX(96u)
#define TB_CLOCK_PAD     WM_PX(8)
#define TB_CLOCK_MARGIN  WM_PX(6)
#define TB_CLOCK_FONT    (THEME_FONT_SMALL - 1.0f)
#define TB_SEP_GAP       WM_PX(8)
#define TB_ICON_SZ       WM_PX(18u)
#define TB_APP_ICON_SZ   WM_PX(24u)
#define TB_PAGER_CELL    WM_PX(22)
#define TB_PAGER_H       WM_PX(18u)

static void split_clock(const char *text, char *date, size_t date_size,
                        const char **time_part)
{
    date[0] = '\0';
    *time_part = text;
    const char *space = strchr(text, ' ');
    if (!space) return;
    size_t n = (size_t)(space - text);
    if (n >= date_size) n = date_size - 1u;
    memcpy(date, text, n);
    date[n] = '\0';
    *time_part = space + 1;
}

static uint32_t measure_clock_width(wm_state_t *state)
{
    if (!state->font.loaded || !state->clock_text[0]) return TB_CLOCK_W;
    char date[sizeof(state->clock_text)];
    const char *time_part;
    split_clock(state->clock_text, date, sizeof(date), &time_part);
    uint32_t w = wm_font_measure(&state->font, time_part, TB_CLOCK_FONT);
    uint32_t dw = wm_font_measure(&state->font, date, TB_CLOCK_FONT);
    if (dw > w) w = dw;
    return w + (uint32_t)TB_CLOCK_PAD * 2u;
}

static uint32_t clock_slot_width(const wm_state_t *state)
{
    return state->clock_width ? state->clock_width : TB_CLOCK_W;
}

bool wm_taskbar_update_clock(wm_state_t *state)
{
    if (!state) return false;

    char next_clock[sizeof(state->clock_text)] = {0};

    if (state->ntp.ntp_ready) {
        uint64_t now_ms = get_uptime_ms();
        uint64_t elapsed_ms = now_ms > state->ntp.ntp_base_uptime_ms ?
            now_ms - state->ntp.ntp_base_uptime_ms : 0u;
        time_t now_sec = state->ntp.ntp_base_sec + (time_t)(elapsed_ms / 1000ULL);
        struct tm r;
        if (!timezone_local(settings_timezone_rule(&state->settings), now_sec, &r))
            return false;
        snprintf(next_clock, sizeof(next_clock),
                 "%04d/%02d/%02d %02d:%02d:%02d",
                 r.tm_year + 1900, r.tm_mon + 1, r.tm_mday,
                 r.tm_hour, r.tm_min, r.tm_sec);
    } else {
        rtc_time_t t;
        if (sys_get_rtc_time(&t) < 0) return false;
        struct tm utc;
        memset(&utc, 0, sizeof(utc));
        utc.tm_year = (int)t.year - 1900;
        utc.tm_mon = (int)t.month - 1;
        utc.tm_mday = (int)t.day;
        utc.tm_hour = (int)t.hour;
        utc.tm_min = (int)t.minute;
        utc.tm_sec = (int)t.second;
        struct tm r;
        if (!timezone_local(settings_timezone_rule(&state->settings),
                            mktime(&utc), &r)) return false;
        snprintf(next_clock, sizeof(next_clock),
                 "%04d/%02d/%02d %02d:%02d:%02d",
                 r.tm_year + 1900, r.tm_mon + 1, r.tm_mday,
                 r.tm_hour, r.tm_min, r.tm_sec);
    }

    if (strcmp(state->clock_text, next_clock) == 0) return false;
    memcpy(state->clock_text, next_clock, sizeof(state->clock_text));

    uint32_t width = measure_clock_width(state);
    if (width != state->clock_width) {
        state->clock_width = width;
        wm_rect_t dock = wm_taskbar_rect(state);
        wm_region_add(&state->compositor.damage, dock,
            (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                        state->compositor.framebuffer_height});
    }
    return true;
}

static uint32_t wm_taskbar_resolve_ipv4(const char *host)
{
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    struct addrinfo *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || res == NULL) return 0u;

    uint32_t ip = 0u;
    if (res->ai_addr != NULL && res->ai_addrlen >= sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)res->ai_addr;
        ip = ntohl(sin->sin_addr.s_addr);
    }
    freeaddrinfo(res);
    return ip;
}

void wm_taskbar_start_ntp(wm_state_t *state)
{
    if (!state || state->ntp.ntp_local_port != 0u) return;

    uint32_t ip = wm_taskbar_resolve_ipv4("time.google.com");
    if (ip == 0u) return;

    uint16_t port = 0u;
    for (uint16_t try_port = 49152u; try_port < 65535u; ++try_port) {
        if (udp_bind_port(try_port) >= 0) { port = try_port; break; }
    }
    if (port == 0u) return;

    uint8_t packet[48] = {0};
    packet[0] = 0x1Bu;
    if (!udp_send(ip, port, 123u, packet, 48)) {
        udp_unbind_port(port);
        return;
    }

    state->ntp.ntp_server_ip = ip;
    state->ntp.ntp_local_port = port;
    state->ntp.ntp_poll_start_ms = get_uptime_ms();
    state->ntp.ntp_ready = false;
}

void wm_taskbar_poll_ntp(wm_state_t *state)
{
    if (!state || state->ntp.ntp_local_port == 0u) return;

    uint64_t now_ms = get_uptime_ms();
    if (now_ms - state->ntp.ntp_poll_start_ms > NTP_TIMEOUT_MS) {
        udp_unbind_port(state->ntp.ntp_local_port);
        state->ntp.ntp_local_port = 0u;
        return;
    }

    uint8_t buf[8u + 48u];
    int32_t received = udp_recv(state->ntp.ntp_local_port, buf, sizeof(buf));
    if (received <= 0) return;

    if (received < 8 + 48) {
        udp_unbind_port(state->ntp.ntp_local_port);
        state->ntp.ntp_local_port = 0u;
        return;
    }

    uint32_t src_ip = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8u) |
                      ((uint32_t)buf[2] << 16u) | ((uint32_t)buf[3] << 24u);
    uint16_t src_port = (uint16_t)((uint16_t)buf[4] |
                                   ((uint16_t)buf[5] << 8u));
    uint8_t mode = (uint8_t)(buf[8] & 0x07u);
    uint8_t stratum = buf[9];
    if (src_ip != state->ntp.ntp_server_ip || src_port != 123u ||
        (mode != 4u && mode != 5u) || stratum == 0u || stratum >= 16u) {
        udp_unbind_port(state->ntp.ntp_local_port);
        state->ntp.ntp_local_port = 0u;
        return;
    }

    uint32_t ntp_sec = ((uint32_t)buf[48] << 24u) | ((uint32_t)buf[49] << 16u) |
                       ((uint32_t)buf[50] << 8u) | (uint32_t)buf[51];

    if (ntp_sec < 2208988800u) {
        udp_unbind_port(state->ntp.ntp_local_port);
        state->ntp.ntp_local_port = 0u;
        return;
    }
    time_t unix_sec = (time_t)(ntp_sec - 2208988800u);

    (void)broker_set_clock((int64_t)unix_sec);

    state->ntp.ntp_base_sec = unix_sec;
    state->ntp.ntp_base_uptime_ms = get_uptime_ms();
    state->ntp.ntp_ready = true;

    udp_unbind_port(state->ntp.ntp_local_port);
    state->ntp.ntp_local_port = 0u;
}

wm_rect_t wm_taskbar_rect(const wm_state_t *state)
{
    if (!state || state->compositor.framebuffer_width == 0u)
        return (wm_rect_t){0, 0, 0, 0};
    uint32_t height = state->theme.dock_height;
    if (height < WM_PX(34u)) height = WM_PX(34u);
    if (height > state->compositor.framebuffer_height)
        height = state->compositor.framebuffer_height;
    return (wm_rect_t){
        0,
        (int32_t)(state->compositor.framebuffer_height - height),
        state->compositor.framebuffer_width,
        height
    };
}

static int32_t battery_x(const wm_state_t *state, wm_rect_t dock)
{
    const int32_t clock_x = (int32_t)dock.w - (int32_t)clock_slot_width(state) -
                            TB_CLOCK_MARGIN;
    return clock_x - (state->power.has_battery ? (int32_t)TB_BATTERY_W : 0);
}

static int32_t tray_left_x(const wm_state_t *state, wm_rect_t dock)
{
    return battery_x(state, dock) - 3 * (int32_t)TB_TRAY_ICON_W;
}

static int32_t notif_x(const wm_state_t *state, wm_rect_t dock)
{
    return tray_left_x(state, dock) - TB_SEP_GAP - (int32_t)TB_NOTIF_W;
}

static int32_t pager_x(const wm_state_t *state, wm_rect_t dock)
{
    return notif_x(state, dock) - TB_SEP_GAP - (int32_t)WM_WORKSPACE_COUNT * TB_PAGER_CELL;
}

wm_rect_t wm_taskbar_clock_rect(const wm_state_t *state)
{
    wm_rect_t dock = wm_taskbar_rect(state);
    if (dock.w == 0u) return (wm_rect_t){0, 0, 0, 0};
    uint32_t w = clock_slot_width(state);
    int32_t x = (int32_t)dock.w - (int32_t)w - TB_CLOCK_MARGIN;
    if (x < 0) x = 0;
    return (wm_rect_t){x, dock.y, w, dock.h};
}

static uint32_t square_button_size(wm_rect_t dock)
{
    return dock.h > (uint32_t)TB_PAD * 2u ? dock.h - (uint32_t)TB_PAD * 2u : 0u;
}

static int32_t tasks_left_x(wm_rect_t dock)
{
    return TB_PAD + (int32_t)square_button_size(dock) + TB_BTN_GAP;
}

static bool cursor_in(const wm_state_t *state, wm_rect_t r)
{
    int32_t cx = (int32_t)state->scene.cursor_x;
    int32_t cy = (int32_t)state->scene.cursor_y;
    return cx >= r.x && cx < r.x + (int32_t)r.w &&
           cy >= r.y && cy < r.y + (int32_t)r.h;
}

static bool on_taskbar(const wm_window_t *w)
{
    return w && w->visible && !w->away && !w->is_system && !w->close_requested &&
           w->parent_id == 0u;
}

static uint32_t visible_window_count(const wm_state_t *state)
{
    uint32_t count = 0u;
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        const wm_window_t *w = state->scene.id_table[id];
        if (on_taskbar(w)) ++count;
    }
    return count;
}

static void task_layout(const wm_state_t *state, wm_rect_t dock,
                        uint32_t *button_width, uint32_t *slot_count,
                        int32_t *start_x)
{
    uint32_t count = visible_window_count(state);
    int32_t left  = tasks_left_x(dock);
    int32_t right = pager_x(state, dock) - WM_PX(8);
    uint32_t available = right > left ? (uint32_t)(right - left) : 0u;
    uint32_t width = (count == 0u) ? 0u : available / count;
    uint32_t slots = count;
    if (count != 0u && width == 0u) { width = 1u; slots = available; }
    uint32_t pitch = square_button_size(dock) + (uint32_t)TB_BTN_GAP;
    if (width > pitch) width = pitch;
    *button_width = width;
    *slot_count   = slots;
    *start_x      = left;
}

static uint32_t destination_radius(const wm_state_t *state, wm_rect_t box)
{
    return wm_min_u32(state->theme.corner_radius, wm_pill_radius(box.w, box.h));
}

static void draw_destination(wm_state_t *state, wm_canvas_t *canvas,
                             wm_rect_t box, uint32_t plate, bool active,
                             bool hovered)
{
    const theme_t *th = &state->theme.color;
    if (!active && !hovered) return;
    uint32_t container = active
        ? th->accent_soft
        : color_mix(plate, th->text, THEME_HOVER_PCT);
    wm_canvas_fill_rounded(canvas, box, destination_radius(state, box),
                           container);
}

static void tray_icon(wm_state_t *state, wm_canvas_t *canvas, int32_t x,
                      wm_rect_t dock, uint32_t plate, wm_icon_kind_t kind,
                      bool active, bool emphasised)
{
    const theme_t *th = &state->theme.color;
    wm_rect_t btn = {x, dock.y + TB_PAD, TB_TRAY_ICON_W,
                     dock.h - (uint32_t)TB_PAD * 2u};
    bool hover = cursor_in(state, btn);
    draw_destination(state, canvas, btn, plate, active, hover);
    uint32_t tint = active      ? th->text :
                    emphasised  ? th->accent :
                                  th->text_dim;
    wm_icon_draw(canvas,
        (wm_rect_t){btn.x + (int32_t)(btn.w - TB_ICON_SZ) / 2,
                    btn.y + (int32_t)(btn.h - TB_ICON_SZ) / 2,
                    TB_ICON_SZ, TB_ICON_SZ},
        kind, tint);
}

static void draw_battery(wm_state_t *state, wm_canvas_t *canvas, wm_rect_t dock)
{
    if (!state->power.has_battery) return;
    const theme_t *th = &state->theme.color;
    const power_battery_t *battery = &state->power.battery;
    const wm_rect_t body = {battery_x(state, dock) + WM_PX(4),
                            dock.y + (int32_t)(dock.h - TB_BATTERY_ICON_H) / 2,
                            TB_BATTERY_ICON_W, TB_BATTERY_ICON_H};
    const uint32_t line = WM_PX(1u);
    const uint32_t inset = line * 2u;
    const uint32_t color = battery->charging ? th->accent
                         : battery->percent <= TB_BATTERY_LOW ? th->danger : th->text_dim;
    wm_canvas_stroke_rounded(canvas, body, WM_PX(2u), line, th->text_dim);
    wm_canvas_fill(canvas, (wm_rect_t){body.x + (int32_t)body.w, body.y + (int32_t)body.h / 3,
                                       WM_PX(2u), body.h / 3u + 1u}, th->text_dim);
    const uint32_t width = ((body.w - inset * 2u) * battery->percent + 99u) / 100u;
    if (width != 0u) {
        wm_canvas_fill(canvas, (wm_rect_t){body.x + (int32_t)inset, body.y + (int32_t)inset,
                                           width, body.h - inset * 2u}, color);
    }
    char text[8];
    snprintf(text, sizeof(text), "%u%%", (unsigned)battery->percent);
    wm_font_draw(&state->font, canvas, body.x + (int32_t)body.w + WM_PX(5),
                 dock.y + ((int32_t)dock.h - (int32_t)TB_CLOCK_FONT) / 2, text, th->text,
                 TB_CLOCK_FONT, TB_BATTERY_W);
}

static void draw_running_mark(wm_canvas_t *canvas, wm_rect_t btn, bool active, bool minimized,
                              const theme_t *th)
{
    if (minimized) return;
    const uint32_t height = WM_PX(3u);
    const uint32_t width = wm_min_u32(active ? WM_PX(16u) : WM_PX(6u), btn.w);
    wm_canvas_fill_rounded(canvas,
        (wm_rect_t){btn.x + (int32_t)(btn.w - width) / 2, btn.y + (int32_t)(btn.h - height) + 1,
                    width, height}, height / 2u, active ? th->accent : th->text_dim);
}

static void draw_pager(wm_state_t *state, wm_canvas_t *canvas, wm_rect_t dock, uint32_t plate)
{
    const theme_t *th = &state->theme.color;
    for (uint32_t i = 0u; i < WM_WORKSPACE_COUNT; ++i) {
        const wm_rect_t cell = {pager_x(state, dock) + (int32_t)i * TB_PAGER_CELL + 2,
                                dock.y + (int32_t)(dock.h - TB_PAGER_H) / 2,
                                (uint32_t)TB_PAGER_CELL - WM_PX(4u), TB_PAGER_H};
        const bool current = i == state->scene.workspace;
        const uint32_t back = current ? th->accent_soft
                            : cursor_in(state, cell) ? color_mix(plate, th->text, THEME_HOVER_PCT)
                                                     : plate;
        wm_canvas_fill_rounded(canvas, cell, THEME_RADIUS_SMALL, back);
        if (!current && wm_workspace_used(state, i)) {
            wm_canvas_stroke_rounded(canvas, cell, THEME_RADIUS_SMALL, 1u, th->border);
        }
        const char number[2] = {(char)('1' + (char)i), '\0'};
        const uint32_t w = wm_font_measure(&state->font, number, TB_CLOCK_FONT);
        wm_font_draw(&state->font, canvas, cell.x + ((int32_t)cell.w - (int32_t)w) / 2,
                     cell.y + ((int32_t)cell.h - (int32_t)TB_CLOCK_FONT) / 2, number,
                     current ? th->text : th->text_dim, TB_CLOCK_FONT, cell.w);
    }
}

void wm_taskbar_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    if (!state || !canvas) return;
    wm_rect_t dock = wm_taskbar_rect(state);
    if (dock.w == 0u) return;
    if (!wm_rect_intersects(dock, canvas->clip)) return;

    const theme_t *th = &state->theme.color;

    uint32_t plate = th->surface;
    wm_canvas_fill(canvas, dock, plate);
    wm_canvas_fill(canvas, (wm_rect_t){0, dock.y, dock.w, 1u}, th->border);

    int32_t pad = TB_PAD;

    uint32_t square = square_button_size(dock);
    wm_rect_t start = {pad, dock.y + pad, square, square};
    bool start_hover = cursor_in(state, start);
    draw_destination(state, canvas, start, plate, state->launcher_open, start_hover);
    {
        uint32_t isz = WM_PX(24u);
        wm_rect_t ir = {start.x + (int32_t)(start.w - isz) / 2,
                        start.y + (int32_t)(start.h - isz) / 2, isz, isz};
        const wm_icon_image_t *logo = &state->assets.logo;
        if (logo->pixels && logo->width && logo->height) {
            wm_canvas_blit_scaled(canvas, ir, logo->pixels,
                                  logo->width, logo->height, 255u,
                                  THEME_RADIUS_SMALL);
        } else {
            wm_icon_draw(canvas, ir, WM_ICON_APPS,
                state->launcher_open ? th->text
                                     : th->text_dim);
        }
    }

    uint32_t btn_w = 0u, slots = 0u;
    int32_t btn_x = 0;
    task_layout(state, dock, &btn_w, &slots, &btn_x);
    uint32_t drawn = 0u;
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS && btn_w != 0u; ++id) {
        wm_window_t *win = state->scene.id_table[id];
        if (!on_taskbar(win)) continue;
        if (drawn >= slots) break;

        uint32_t gap = btn_w > (uint32_t)TB_BTN_GAP * 2u ? (uint32_t)TB_BTN_GAP : 0u;
        wm_rect_t btn = {btn_x, dock.y + pad, btn_w - gap, square};
        bool hover = cursor_in(state, btn);
        bool active = wm_scene_group_has_focus(state, win);
        draw_destination(state, canvas, btn, plate, active, hover);


        uint32_t on_container = active ? th->text
                                       : th->text_dim;

        if (btn.w >= TB_ICON_SZ) {
            uint32_t isz = wm_min_u32(TB_APP_ICON_SZ, wm_min_u32(btn.w, btn.h));
            int32_t ix = btn.x + (int32_t)(btn.w - isz) / 2;
            int32_t iy = btn.y + (int32_t)(btn.h - isz) / 2;
            wm_icon_draw_app(canvas, (wm_rect_t){ix, iy, isz, isz},
                             wm_assets_window_app(&state->assets, win), on_container, 255u);
        }
        draw_running_mark(canvas, btn, active, win->minimized, th);
        btn_x += (int32_t)btn_w;
        ++drawn;
    }

    draw_pager(state, canvas, dock, plate);

    {
        wm_rect_t nbtn = {notif_x(state, dock), dock.y + pad, TB_NOTIF_W,
                          dock.h - (uint32_t)pad * 2u};
        bool nhover = cursor_in(state, nbtn);
        bool nactive = state->notification_center_open;
        draw_destination(state, canvas, nbtn, plate, nactive, nhover);
        wm_icon_draw(canvas,
            (wm_rect_t){nbtn.x + (int32_t)(nbtn.w - TB_ICON_SZ) / 2,
                        nbtn.y + (int32_t)(nbtn.h - TB_ICON_SZ) / 2,
                        TB_ICON_SZ, TB_ICON_SZ},
            WM_ICON_NOTIFICATIONS,
            nactive ? th->text : th->text_dim);
        if (state->notification_unread_count) {

            wm_rect_t badge = {nbtn.x + (int32_t)nbtn.w - WM_PX(15), nbtn.y + WM_PX(7), WM_PX(10u), WM_PX(10u)};
            wm_canvas_fill_rounded(canvas, badge, WM_PX(5u), plate);
            wm_canvas_fill_rounded(canvas,
                (wm_rect_t){badge.x + 2, badge.y + 2, WM_PX(6u), WM_PX(6u)}, WM_PX(3u), th->danger);
        }
    }

    wm_canvas_fill(canvas,
        (wm_rect_t){tray_left_x(state, dock) - TB_SEP_GAP / 2, dock.y + pad + WM_PX(8),
                    1u, dock.h - (uint32_t)pad * 2u - WM_PX(16u)},
        th->border);

    {
        int32_t tx = tray_left_x(state, dock);
        bool wifi_connected = state->wifi_panel.status.state == WIFI_STATE_ASSOCIATED;
        tray_icon(state, canvas, tx, dock, plate, WM_ICON_IME,
                  state->tray_panel.open == WM_TRAY_PANEL_INPUT,
                  state->settings.ime_on);
        tray_icon(state, canvas, tx + (int32_t)TB_TRAY_ICON_W, dock, plate,
                  wifi_connected ? WM_ICON_WIFI : WM_ICON_WIFI_OFF,
                  state->wifi_panel.open, wifi_connected);
        tray_icon(state, canvas, tx + 2 * (int32_t)TB_TRAY_ICON_W, dock, plate,
                  state->settings.muted || state->settings.volume == 0u
                      ? WM_ICON_VOLUME_MUTE : WM_ICON_VOLUME,
                  state->tray_panel.open == WM_TRAY_PANEL_SOUND, false);
        draw_battery(state, canvas, dock);
    }

    if (state->clock_text[0]) {
        wm_rect_t cr = wm_taskbar_clock_rect(state);
        wm_rect_t hit = {cr.x, dock.y + pad, cr.w, dock.h - (uint32_t)pad * 2u};
        draw_destination(state, canvas, hit, plate, false, cursor_in(state, hit));

        char date[sizeof(state->clock_text)];
        const char *time_part;
        split_clock(state->clock_text, date, sizeof(date), &time_part);

        float size = TB_CLOCK_FONT;
        int32_t line_h = (int32_t)size + WM_PX(4);
        int32_t lines = date[0] ? 2 : 1;
        int32_t block = line_h * (lines - 1) + (int32_t)size;

        int32_t ty = dock.y + 1 + ((int32_t)dock.h - 1 - block) / 2;
        int32_t right = cr.x + (int32_t)cr.w - TB_CLOCK_PAD;
        const char *rows[2] = { time_part, date };
        for (int32_t i = 0; i < lines; ++i) {
            uint32_t tw = wm_font_measure(&state->font, rows[i], size);
            int32_t tx = right - (int32_t)tw;
            if (tx < cr.x + 2) tx = cr.x + 2;
            wm_font_draw(&state->font, canvas, tx, ty + i * line_h,
                         rows[i], th->text, size, cr.w);
        }
    }
}

wm_taskbar_hit_t wm_taskbar_hit_test(wm_state_t *state, int32_t x, int32_t y)
{
    wm_taskbar_hit_t result = {WM_TASKBAR_HIT_NONE, 0u, 0u};
    if (!state) return result;
    wm_rect_t dock = wm_taskbar_rect(state);
    if (!wm_rect_intersects((wm_rect_t){x, y, 1u, 1u}, dock)) return result;

    if (x >= TB_PAD && x < TB_PAD + (int32_t)square_button_size(dock)) {
        result.kind = WM_TASKBAR_HIT_LAUNCHER;
        return result;
    }

    int32_t nx = notif_x(state, dock);
    if (x >= nx && x < nx + (int32_t)TB_NOTIF_W) {
        result.kind = WM_TASKBAR_HIT_NOTIFICATION;
        return result;
    }

    const int32_t px = pager_x(state, dock);
    if (x >= px && x < px + (int32_t)WM_WORKSPACE_COUNT * TB_PAGER_CELL) {
        result.kind = WM_TASKBAR_HIT_WORKSPACE;
        result.index = (uint32_t)((x - px) / TB_PAGER_CELL);
        result.window_id = result.index;
        return result;
    }

    int32_t tx = tray_left_x(state, dock);
    if (x >= tx && x < tx + (int32_t)TB_TRAY_ICON_W) { result.kind = WM_TASKBAR_HIT_IME; return result; }
    if (x >= tx + (int32_t)TB_TRAY_ICON_W && x < tx + 2 * (int32_t)TB_TRAY_ICON_W) { result.kind = WM_TASKBAR_HIT_NETWORK; return result; }
    if (x >= tx + 2 * (int32_t)TB_TRAY_ICON_W && x < tx + 3 * (int32_t)TB_TRAY_ICON_W) { result.kind = WM_TASKBAR_HIT_AUDIO; return result; }

    wm_rect_t cr = wm_taskbar_clock_rect(state);
    if (x >= cr.x) { result.kind = WM_TASKBAR_HIT_CLOCK; return result; }

    uint32_t btn_w = 0u, slots = 0u;
    int32_t btn_x = 0;
    task_layout(state, dock, &btn_w, &slots, &btn_x);
    uint32_t tested = 0u;
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS && btn_w != 0u; ++id) {
        wm_window_t *win = state->scene.id_table[id];
        if (!on_taskbar(win)) continue;
        if (tested >= slots) break;
        if (x >= btn_x && x < btn_x + (int32_t)btn_w) {
            result.kind = WM_TASKBAR_HIT_WINDOW;
            result.window_id = id;
            return result;
        }
        btn_x += (int32_t)btn_w;
        ++tested;
    }
    return result;
}

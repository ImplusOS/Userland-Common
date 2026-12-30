#include "../../../../Userland/API/Source/Language.h"
#include "WM_Lock.h"

#include "../Animation/WM_Animation.h"
#include "../Compositor/WM_Compositor.h"
#include "../Compositor/WM_Damage.h"
#include "../Compositor/WM_Raster.h"
#include "../Core/WM_Away.h"
#include "../Font/WM_Font.h"
#include "../IME/WM_Ime.h"
#include "../Shot/WM_Screenshot.h"
#include "../UI/WM_Icons.h"
#include "../UI/WM_Notification.h"
#include "../UI/WM_TrayPanel.h"
#include "../../../../Userland/API/Source/Accounts.h"
#include "../../../../Userland/API/Source/Broker.h"
#include "../../../../Userland/API/Source/Process.h"
#include "../../../../Userland/API/Source/Session.h"
#include "../../../../Kernel/Source/Include/Kernel/KeyCodes.h"

#include <stdio.h>
#include <string.h>

#define FIELD_W        WM_PX(300u)
#define FIELD_H        WM_PX(40u)
#define BUTTON_H       WM_PX(36u)
#define BUTTON_W       WM_PX(220u)
#define AVATAR         WM_PX(72u)
#define TIME_FONT      WM_PX(72.0f)
#define DOT            WM_PX(8u)
#define DOT_GAP        WM_PX(12)
#define SHADE          0x73000000u
#define TRIES_FREE     3u
#define WAIT_POWER_MAX 6u

static wm_rect_t screen_rect(const wm_state_t *state)
{
    return (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                       state->compositor.framebuffer_height};
}

static wm_rect_t field_rect(const wm_state_t *state)
{
    const wm_rect_t s = screen_rect(state);
    return (wm_rect_t){((int32_t)s.w - (int32_t)FIELD_W) / 2,
                       (int32_t)(s.h * 62u / 100u), FIELD_W, FIELD_H};
}

static wm_rect_t avatar_rect(const wm_state_t *state)
{
    const wm_rect_t field = field_rect(state);
    return (wm_rect_t){field.x + (int32_t)(field.w - AVATAR) / 2,
                       field.y - (int32_t)AVATAR - WM_PX(52), AVATAR, AVATAR};
}

static int32_t clock_top(const wm_state_t *state)
{
    const int32_t wanted = (int32_t)(screen_rect(state).h / 8u);
    return wm_max_i32(wm_min_i32(wanted, avatar_rect(state).y - WM_PX(136)), 0);
}

static wm_rect_t switch_rect(const wm_state_t *state)
{
    const wm_rect_t s = screen_rect(state);
    return (wm_rect_t){((int32_t)s.w - (int32_t)BUTTON_W) / 2,
                       (int32_t)s.h - WM_PX(24) - (int32_t)BUTTON_H, BUTTON_W, BUTTON_H};
}

static void damage_entry(wm_state_t *state)
{
    const wm_rect_t f = field_rect(state);
    wm_region_add(&state->compositor.damage,
                  (wm_rect_t){f.x - WM_PX(80), f.y - WM_PX(8), f.w + WM_PX(160u), f.h + WM_PX(48u)},
                  screen_rect(state));
}

static void forget_password(wm_lock_t *lock)
{
    memset(lock->password, 0, sizeof(lock->password));
    lock->length = 0u;
}

void wm_lock_input_seen(wm_state_t *state)
{
    state->lock.last_input_ms = get_uptime_ms();
}

bool wm_lock_active(const wm_state_t *state)
{
    return state->lock.active;
}

static bool has_password(const session_t *session)
{
    account_t accounts[ACCOUNTS_MAX];
    const uint32_t count = accounts_list(accounts, ACCOUNTS_MAX);
    bool known = false;
    for (uint32_t i = 0u; i < count && !known; ++i) {
        known = strcmp(accounts[i].name, session->user) == 0;
    }
    return known;
}

bool wm_lock_possible(void)
{
    session_t session;
    return session_get(&session) && has_password(&session);
}

void wm_lock_close_popups(wm_state_t *state)
{
    wm_ime_finish(state);
    state->launcher_open = false;
    state->search_len = 0u;
    state->search_text[0] = '\0';
    state->search_active = false;
    state->wifi_panel.open = false;
    state->wifi_panel.password_active = false;
    wm_notification_close_center(state);
    wm_tray_panel_close(state);
    state->input.dragging = false;
    state->input.resizing = false;
    wm_screenshot_cancel(state);
}

void wm_lock_open(wm_state_t *state)
{
    forget_password(&state->lock);
    state->lock.active = false;
    state->lock.failures = 0u;
    state->lock.wait_until_ms = 0u;
    state->lock.message[0] = '\0';
}

bool wm_lock_engage(wm_state_t *state)
{
    wm_lock_t *lock = &state->lock;
    if (lock->active) return true;
    session_t session;
    if (!session_get(&session)) return false;
    if (!has_password(&session)) {
        wm_notification_add(state, TR("画面のロック"), TR("このユーザーにはパスワードがありません。"));
        return false;
    }
    wm_lock_close_popups(state);
    forget_password(lock);
    snprintf(lock->user, sizeof(lock->user), "%s", session.user);
    lock->message[0] = '\0';
    lock->active = true;
    lock->shown_ms = get_uptime_ms();
    lock->shake_ms = 0u;
    wm_compositor_damage_all(state);
    return true;
}

static void try_unlock(wm_state_t *state)
{
    wm_lock_t *lock = &state->lock;
    const uint64_t now = get_uptime_ms();
    if (now < lock->wait_until_ms) {
        snprintf(lock->message, sizeof(lock->message), TR("%u 秒待ってからやり直してください。"),
                 (unsigned)((lock->wait_until_ms - now + 999u) / 1000u));
        damage_entry(state);
        return;
    }
    const broker_result_t result = broker_verify(lock->password);
    const bool right = result == BROKER_DONE;
    forget_password(lock);
    if (result == BROKER_TRY_LATER) {
        snprintf(lock->message, sizeof(lock->message), TR("しばらく待ってからやり直してください。"));
        lock->shake_ms = get_uptime_ms();
        damage_entry(state);
        return;
    }
    if (right) {
        lock->active = false;
        lock->failures = 0u;
        lock->last_input_ms = get_uptime_ms();
        wm_compositor_damage_all(state);
        return;
    }
    ++lock->failures;
    if (lock->failures > TRIES_FREE) {
        const uint32_t power = wm_min_u32(lock->failures - TRIES_FREE, WAIT_POWER_MAX);
        lock->wait_until_ms = get_uptime_ms() + (1000ull << power);
    }
    snprintf(lock->message, sizeof(lock->message), TR("パスワードが違います。"));
    lock->shake_ms = get_uptime_ms();
    damage_entry(state);
}

void wm_lock_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    wm_lock_t *lock = &state->lock;
    if (!event->pressed) return;
    if (event->keycode == KEY_ENTER) {
        if (lock->length != 0u) try_unlock(state);
        return;
    }
    if (event->keycode == KEY_ESC) {
        forget_password(lock);
    } else if (event->keycode == KEY_BACKSPACE) {
        if (lock->length != 0u) lock->password[--lock->length] = '\0';
    } else if (event->ascii >= 32u && event->ascii < 127u &&
               lock->length + 1u < sizeof(lock->password)) {
        lock->password[lock->length++] = (char)event->ascii;
        lock->password[lock->length] = '\0';
    } else {
        return;
    }
    if (get_uptime_ms() >= lock->wait_until_ms) lock->message[0] = '\0';
    damage_entry(state);
}

static bool inside(wm_rect_t r, int32_t x, int32_t y)
{
    return x >= r.x && y >= r.y && x < r.x + (int32_t)r.w && y < r.y + (int32_t)r.h;
}

void wm_lock_press(wm_state_t *state, int32_t x, int32_t y)
{
    if (inside(switch_rect(state), x, y)) wm_away_switch_user(state);
}

bool wm_lock_poll(wm_state_t *state, uint64_t now_ms)
{
    wm_lock_t *lock = &state->lock;
    if (lock->active) {
        bool changed = false;
        if (strcmp(lock->clock, state->clock_text) != 0) {
            const bool minute = strncmp(lock->clock, state->clock_text, 16u) != 0;
            memcpy(lock->clock, state->clock_text, sizeof(lock->clock));
            if (minute) {
                const wm_rect_t s = screen_rect(state);
                wm_region_add(&state->compositor.damage,
                              (wm_rect_t){0, clock_top(state), s.w, WM_PX(160u)}, s);
                changed = true;
            }
        }
        const bool animating =
            wm_anim_progress(state, lock->shown_ms, 280u, now_ms) < 1.0f ||
            (!state->settings.reduce_motion && lock->shake_ms != 0u &&
             now_ms < lock->shake_ms + 400u);
        if (animating) {
            wm_compositor_damage_all(state);
            changed = true;
        }
        return changed;
    }
    const uint32_t minutes = state->settings.lock_after_minutes;
    if (minutes == 0u || now_ms < lock->last_input_ms ||
        now_ms - lock->last_input_ms < (uint64_t)minutes * 60000u) return false;
    lock->last_input_ms = now_ms;
    return wm_lock_engage(state);
}

static void centered(wm_state_t *state, wm_canvas_t *canvas, int32_t x_off, int32_t y,
                     const char *text, float size, uint32_t color, uint32_t weight)
{
    const uint32_t w = canvas->width;
    const uint32_t tw = wm_font_measure_weight(&state->font, text, size, weight);
    wm_font_draw_weight(&state->font, canvas, ((int32_t)w - (int32_t)tw) / 2 + x_off, y, text,
                        color, size, tw + WM_PX(8u), weight);
}

void wm_lock_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    const wm_lock_t *lock = &state->lock;
    if (!lock->active) return;
    const uint64_t now_ms = get_uptime_ms();
    const float fade = wm_ease_out_cubic(
        wm_anim_progress(state, lock->shown_ms, 280u, now_ms));
    const int32_t dy = (int32_t)((1.0f - fade) * (float)WM_PX(18) + 0.5f);
    int32_t dx = 0;
    if (!state->settings.reduce_motion && lock->shake_ms != 0u &&
        now_ms >= lock->shake_ms && now_ms - lock->shake_ms < 380u) {
        const float t = (float)(now_ms - lock->shake_ms) / 380.0f;
        const float phase = t * 3.0f;
        const float frac = phase - (float)(int32_t)phase;
        const float tri = frac < 0.5f ? frac * 4.0f - 1.0f : 3.0f - frac * 4.0f;
        dx = (int32_t)((1.0f - t) * (float)WM_PX(10) * tri);
    }
    const wm_rect_t screen = screen_rect(state);
    const theme_t *th = &state->theme.color;
    wm_canvas_fill(canvas, screen, 0xFF202028u);
    wm_compositor_draw_wallpaper(state, canvas);
    wm_canvas_fill(canvas, screen,
                   (((SHADE >> 24) * (uint32_t)(fade * 255.0f + 0.5f) / 255u) << 24));

    char date[16] = {0};
    char clock[8] = {0};
    if (strlen(state->clock_text) >= 16u) {
        memcpy(date, state->clock_text, 10u);
        memcpy(clock, state->clock_text + 11, 5u);
    }
    const int32_t top = clock_top(state);
    centered(state, canvas, 0, top + dy, clock, TIME_FONT, 0xFFFFFFFFu, TEXT_WEIGHT_LIGHT);
    centered(state, canvas, 0, top + WM_PX(96) + dy, date, THEME_FONT_TITLE, 0xFFFFFFFFu, TEXT_WEIGHT_REGULAR);

    wm_rect_t field = field_rect(state);
    field.x += dx;
    field.y += dy;
    wm_rect_t avatar = avatar_rect(state);
    avatar.x += dx;
    avatar.y += dy;
    wm_canvas_fill_rounded(canvas, avatar, AVATAR / 2u, th->accent);
    wm_icon_draw(canvas, (wm_rect_t){avatar.x + WM_PX(16), avatar.y + WM_PX(16), AVATAR - WM_PX(32u),
                                     AVATAR - WM_PX(32u)}, WM_ICON_PERSON, th->on_accent);
    centered(state, canvas, dx, field.y - WM_PX(38), lock->user, THEME_FONT_LARGE, 0xFFFFFFFFu,
             TEXT_WEIGHT_SEMIBOLD);

    wm_canvas_fill_bordered(canvas, field, THEME_RADIUS, th->accent, th->surface);
    if (lock->length == 0u) {
        wm_font_draw(&state->font, canvas, field.x + WM_PX(14),
                     field.y + ((int32_t)field.h - (int32_t)THEME_FONT_BODY) / 2,
                     TR("パスワード"), th->text_dim, THEME_FONT_BODY, field.w - WM_PX(28u));
    }
    const uint32_t shown = wm_min_u32(lock->length, (field.w - WM_PX(28u)) / (uint32_t)DOT_GAP);
    for (uint32_t i = 0u; i < shown; ++i) {
        wm_canvas_fill_rounded(canvas,
            (wm_rect_t){field.x + WM_PX(14) + (int32_t)i * DOT_GAP,
                        field.y + ((int32_t)field.h - (int32_t)DOT) / 2, DOT, DOT},
            DOT / 2u, th->text);
    }
    if (lock->message[0] != '\0') {
        centered(state, canvas, dx, field.y + (int32_t)field.h + WM_PX(14), lock->message,
                 THEME_FONT_BODY, 0xFFFFFFFFu, TEXT_WEIGHT_REGULAR);
    }

    const wm_rect_t other = switch_rect(state);
    const char *label = TR("ユーザーを切り替える");
    const uint32_t lw = wm_font_measure(&state->font, label, THEME_FONT_BODY);
    wm_canvas_fill_rounded(canvas, other, THEME_RADIUS, 0x40FFFFFFu);
    wm_font_draw(&state->font, canvas, other.x + ((int32_t)other.w - (int32_t)lw) / 2,
                 other.y + ((int32_t)other.h - (int32_t)THEME_FONT_BODY) / 2, label,
                 0xFFFFFFFFu, THEME_FONT_BODY, other.w);
}

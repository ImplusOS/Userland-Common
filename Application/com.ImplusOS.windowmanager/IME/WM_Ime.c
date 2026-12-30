#include "../../../../Userland/API/Source/Language.h"
#include "WM_Ime.h"

#include "../Animation/WM_Animation.h"
#include "../Compositor/WM_Damage.h"
#include "../Compositor/WM_Raster.h"
#include "../Font/WM_Font.h"
#include "../SceneGraph/WM_Node.h"
#include "../UI/WM_Desktop.h"
#include "../UI/WM_Notification.h"
#include "../UI/WM_Taskbar.h"
#include "../../../../Userland/API/Source/Process.h"
#include "../../../../Kernel/Source/Include/Kernel/KeyCodes.h"

#include <stdio.h>
#include <string.h>

#define ENGINE_PATH \
    "/Userland/com.ImplusOS.inputmethod/com.ImplusOS.inputmethod.ELF"

#define REPLY_LIMIT_MS 6000u
#define PAD_X          WM_PX(12)
#define PAD_Y          WM_PX(8)
#define LINE_H         WM_PX(28u)
#define LABEL_W        WM_PX(24)
#define NOTE_GAP       WM_PX(16)
#define TEXT_SIZE      THEME_FONT_LARGE

static wm_rect_t screen_rect(const wm_state_t *state)
{
    return (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                       state->compositor.framebuffer_height};
}

static void damage_popup(wm_state_t *state)
{
    const wm_rect_t r = state->ime.popup;
    if (r.w == 0u) return;
    wm_region_add(&state->compositor.damage,
                  (wm_rect_t){r.x - WM_PX(12), r.y - WM_PX(12), r.w + WM_PX(24u), r.h + WM_PX(24u)},
                  screen_rect(state));
}

static bool composing(const wm_ime_t *ime)
{
    return ime->preedit_count != 0u;
}

static char *next_field(char **text)
{
    char *field = *text;
    char *tab = strchr(field, '\t');
    if (tab != NULL) {
        *tab = '\0';
        *text = tab + 1;
    } else {
        *text = field + strlen(field);
    }
    return field;
}

static wm_window_t *target_window(wm_state_t *state)
{
    wm_window_t *window = wm_scene_find(&state->scene, state->ime.window_id);
    return window != NULL && window->owner_pid > 0 && !window->close_requested
               ? window : NULL;
}

static bool to_desktop(const wm_state_t *state)
{
    return state->ime.window_id == 0u && wm_desktop_editing();
}

static void send_text(wm_state_t *state, const char *text)
{
    if (to_desktop(state)) {
        wm_desktop_insert_text(state, text);
        return;
    }
    const wm_window_t *window = target_window(state);
    if (window == NULL) return;
    uint32_t left = (uint32_t)strlen(text);
    while (left != 0u) {
        uint32_t take = left < WM_TEXT_INPUT_MAX ? left : WM_TEXT_INPUT_MAX;
        while (take < left && take > 0u && ((uint8_t)text[take] & 0xC0u) == 0x80u) --take;
        if (take == 0u) return;
        wm_text_input_t message;
        memset(&message, 0, sizeof(message));
        message.header.type = WM_TEXT_INPUT;
        message.header.window_id = window->id;
        message.length = take;
        memcpy(message.text, text, take);
        (void)ipc_send_message(window->owner_pid, &message, sizeof(message));
        text += take;
        left -= take;
    }
}

static void send_key(wm_state_t *state, input_keyboard_event_t event)
{
    if (to_desktop(state)) {
        event.pressed = 1u;
        (void)wm_desktop_key(state, &event);
        return;
    }
    const wm_window_t *window = target_window(state);
    if (window == NULL) return;
    wm_ime_key_t message;
    memset(&message, 0, sizeof(message));
    message.header.type = WM_KEYBOARD_EVENT;
    message.header.window_id = window->id;
    for (uint32_t pressed = 2u; pressed-- > 0u;) {
        event.pressed = (uint8_t)pressed;
        message.event = event;
        (void)ipc_send_message(window->owner_pid, &message, sizeof(message));
    }
}

static wm_rect_t place_popup(wm_state_t *state, uint32_t width, uint32_t height)
{
    const wm_rect_t screen = screen_rect(state);
    const wm_window_t *window = target_window(state);
    int32_t x = PAD_X;
    int32_t top = 0;
    int32_t bottom = wm_taskbar_rect(state).y - (int32_t)height - PAD_X;
    if (to_desktop(state)) {
        const wm_rect_t caret = wm_desktop_caret(state);
        x = caret.x - PAD_X;
        top = caret.y;
        bottom = top + (int32_t)caret.h + WM_PX(10);
    } else if (window != NULL) {
        const int32_t title = window->is_system ? 0 : (int32_t)state->theme.title_height;
        if (state->ime.caret_window == window->id) {
            x = window->frame.x + state->ime.caret.x - PAD_X;
            top = window->frame.y + title + state->ime.caret.y;
            bottom = top + (int32_t)state->ime.caret.h + WM_PX(6);
        } else {
            x = window->frame.x + PAD_X;
            bottom = window->frame.y + title + (int32_t)window->frame.h -
                     (int32_t)height - PAD_X;
            top = bottom;
        }
    }
    if (bottom + (int32_t)height > (int32_t)screen.h) bottom = top - (int32_t)height - WM_PX(6);
    if (bottom < 0) bottom = 0;
    if (x + (int32_t)width > (int32_t)screen.w) x = (int32_t)(screen.w - width);
    if (x < 0) x = 0;
    return (wm_rect_t){x, bottom, width, height};
}

static void layout_popup(wm_state_t *state)
{
    wm_ime_t *ime = &state->ime;
    damage_popup(state);
    ime->popup = (wm_rect_t){0, 0, 0u, 0u};
    if (!composing(ime)) {
        ime->popup_shown = false;
        return;
    }
    uint32_t preedit = 0u;
    for (uint32_t i = 0u; i < ime->preedit_count; ++i) {
        preedit += wm_font_measure(&state->font, ime->preedit[i].text, TEXT_SIZE);
    }
    uint32_t widest = preedit;
    for (uint32_t i = 0u; i < ime->candidate_count; ++i) {
        const wm_ime_candidate_t *c = &ime->candidates[i];
        uint32_t w = (uint32_t)LABEL_W +
                     wm_font_measure(&state->font, c->text, TEXT_SIZE);
        if (c->note[0] != '\0') {
            w += (uint32_t)NOTE_GAP +
                 wm_font_measure(&state->font, c->note, THEME_FONT_SMALL);
        }
        if (w > widest) widest = w;
    }
    ime->popup = place_popup(state, widest + 2u * (uint32_t)PAD_X + WM_PX(8u),
                             (1u + ime->candidate_count) * LINE_H + 2u * (uint32_t)PAD_Y);
    if (!ime->popup_shown) {
        ime->popup_shown = true;
        ime->popup_shown_ms = get_uptime_ms();
    }
    damage_popup(state);
}

static void clear_composition(wm_state_t *state)
{
    state->ime.preedit_count = 0u;
    state->ime.candidate_count = 0u;
    layout_popup(state);
}

static void engine_lost(wm_state_t *state)
{
    wm_ime_t *ime = &state->ime;
    for (; ime->pending_count != 0u; --ime->pending_count) {
        send_key(state, ime->pending[ime->pending_head]);
        ime->pending_head = (ime->pending_head + 1u) % WM_IME_PENDING_MAX;
    }
    ime->pid = 0;
    ime->ready = false;
    clear_composition(state);
}

void wm_ime_set_enabled(wm_state_t *state, bool on)
{
    wm_ime_t *ime = &state->ime;
    if (!on) {
        wm_ime_finish(state);
        return;
    }
    if (ime->pid > 0) return;
    ime->ready = false;
    ime->pid = process_spawn(ENGINE_PATH);
    if (ime->pid <= 0) {
        ime->pid = 0;
        wm_notification_add(state, TR("日本語入力"), TR("変換エンジンを起動できませんでした。"));
    }
}

static bool wants_key(const wm_ime_t *ime, const input_keyboard_event_t *event)
{
    if ((event->modifiers & (INPUT_KBD_MOD_CTRL | INPUT_KBD_MOD_ALT)) != 0u) return false;
    if (composing(ime) || ime->pending_count != 0u) {
        return event->keycode != KEY_LEFTSHIFT && event->keycode != KEY_RIGHTSHIFT &&
               event->keycode != KEY_CAPSLOCK;
    }
    return event->ascii >= 32u && event->ascii < 127u;
}

bool wm_ime_filter_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    wm_ime_t *ime = &state->ime;
    const uint32_t slot = event->keycode % WM_IME_HELD_KEYS;
    if (!event->pressed) {
        const bool swallowed = ime->held[slot] == event->keycode;
        if (swallowed) ime->held[slot] = 0u;
        return swallowed;
    }
    if (!ime->ready || !state->settings.ime_on || !wants_key(ime, event)) return false;
    if (ime->pending_count == WM_IME_PENDING_MAX) return true;
    if (!composing(ime) && ime->pending_count == 0u) {
        ime->window_id = state->scene.focused_id;
        if (target_window(state) == NULL && !to_desktop(state)) return false;
    }

    wm_ime_key_t message;
    memset(&message, 0, sizeof(message));
    message.header.type = WM_IME_KEY;
    message.header.request_id = ime->next_request + 1u;
    message.event = *event;
    if (ipc_send_message(ime->pid, &message, sizeof(message)) != 0) {
        engine_lost(state);
        return false;
    }
    ++ime->next_request;
    ime->pending[(ime->pending_head + ime->pending_count) % WM_IME_PENDING_MAX] = *event;
    ++ime->pending_count;
    if (ime->pending_count == 1u) ime->waiting_since_ms = get_uptime_ms();
    ime->held[slot] = event->keycode;
    return true;
}

static void add_preedit(wm_ime_t *ime, const char *text, bool chosen)
{
    if (ime->preedit_count == WM_IME_SEGMENTS_MAX) return;
    wm_ime_segment_t *segment = &ime->preedit[ime->preedit_count++];
    snprintf(segment->text, sizeof(segment->text), "%s", text);
    segment->chosen = chosen;
}

static void add_candidate(wm_ime_t *ime, char *fields, bool chosen)
{
    if (ime->candidate_count == WM_IME_CANDIDATES_MAX) return;
    wm_ime_candidate_t *candidate = &ime->candidates[ime->candidate_count++];
    snprintf(candidate->label, sizeof(candidate->label), "%s", next_field(&fields));
    snprintf(candidate->text, sizeof(candidate->text), "%s", next_field(&fields));
    snprintf(candidate->note, sizeof(candidate->note), "%s", next_field(&fields));
    candidate->chosen = chosen;
}

static void apply_state(wm_state_t *state, uint32_t request)
{
    wm_ime_t *ime = &state->ime;
    bool consumed = false;
    ime->preedit_count = 0u;
    ime->candidate_count = 0u;
    for (char *line = ime->text; line != NULL && *line != '\0';) {
        char *end = strchr(line, '\n');
        if (end != NULL) *end++ = '\0';
        char *value = line + 1;
        switch (line[0]) {
        case WM_IME_LINE_READY:            ime->ready = true; break;
        case WM_IME_LINE_FAILED:
            wm_notification_add(state, TR("日本語入力"), TR("変換エンジンを起動できませんでした。"));
            engine_lost(state);
            return;
        case WM_IME_LINE_CONSUMED:         consumed = true; break;
        case WM_IME_LINE_RESULT:           send_text(state, value); break;
        case WM_IME_LINE_SEGMENT:          add_preedit(ime, value, false); break;
        case WM_IME_LINE_CHOSEN:           add_preedit(ime, value, true); break;
        case WM_IME_LINE_CANDIDATE:        add_candidate(ime, value, false); break;
        case WM_IME_LINE_CANDIDATE_CHOSEN: add_candidate(ime, value, true); break;
        default: break;
        }
        line = end;
    }
    if (request != 0u && ime->pending_count != 0u) {
        const input_keyboard_event_t event = ime->pending[ime->pending_head];
        ime->pending_head = (ime->pending_head + 1u) % WM_IME_PENDING_MAX;
        --ime->pending_count;
        ime->waiting_since_ms = get_uptime_ms();
        if (!consumed && !ime->finishing) send_key(state, event);
        if (ime->pending_count == 0u) ime->finishing = false;
    }
    layout_popup(state);
}

void wm_ime_handle_state(wm_state_t *state, const ipc_message_t *message)
{
    wm_ime_t *ime = &state->ime;
    if (ime->pid <= 0 || message->sender_pid != ime->pid ||
        message->size < sizeof(wm_ime_state_t)) return;
    wm_ime_state_t part;
    memcpy(&part, message->data, sizeof(part));
    if (part.part == 0u) ime->text_used = 0u;
    if (part.length > WM_IME_STATE_PART_MAX ||
        ime->text_used + part.length >= sizeof(ime->text)) return;
    memcpy(ime->text + ime->text_used, part.text, part.length);
    ime->text_used += part.length;
    if (part.part + 1u < part.parts) return;
    ime->text[ime->text_used] = '\0';
    apply_state(state, part.header.request_id);
}

void wm_ime_set_text_cursor(wm_state_t *state, const ipc_message_t *message)
{
    if (message->size < sizeof(wm_text_cursor_t)) return;
    wm_text_cursor_t cursor;
    memcpy(&cursor, message->data, sizeof(cursor));
    const wm_window_t *window = wm_scene_find(&state->scene, cursor.header.window_id);
    if (window == NULL || window->owner_pid != message->sender_pid) return;
    state->ime.caret_window = cursor.height != 0u ? window->id : 0u;
    state->ime.caret = (wm_rect_t){cursor.x, cursor.y, 1u, cursor.height};
    if (composing(&state->ime)) layout_popup(state);
}

void wm_ime_finish(wm_state_t *state)
{
    wm_ime_t *ime = &state->ime;
    if (!ime->ready || ime->finishing ||
        (!composing(ime) && ime->pending_count == 0u) ||
        ime->pending_count == WM_IME_PENDING_MAX) return;
    const input_keyboard_event_t enter = { .keycode = KEY_ENTER, .pressed = 1u };
    wm_ime_key_t message;
    memset(&message, 0, sizeof(message));
    message.header.type = WM_IME_KEY;
    message.header.request_id = ++ime->next_request;
    message.event = enter;
    if (ipc_send_message(ime->pid, &message, sizeof(message)) != 0) {
        engine_lost(state);
        return;
    }
    ime->pending[(ime->pending_head + ime->pending_count) % WM_IME_PENDING_MAX] = enter;
    if (ime->pending_count++ == 0u) ime->waiting_since_ms = get_uptime_ms();
    ime->finishing = true;
}

bool wm_ime_poll(wm_state_t *state, uint64_t now_ms)
{
    wm_ime_t *ime = &state->ime;
    if ((composing(ime) || ime->pending_count != 0u) &&
        ime->window_id != state->scene.focused_id) {
        wm_ime_finish(state);
    }
    if (ime->popup_shown &&
        wm_anim_progress(state, ime->popup_shown_ms, 160u, now_ms) < 1.0f) {
        damage_popup(state);
        return true;
    }
    if (ime->pid <= 0 || ime->pending_count == 0u ||
        now_ms - ime->waiting_since_ms < REPLY_LIMIT_MS) return false;
    engine_lost(state);
    wm_notification_add(state, TR("日本語入力"), TR("変換エンジンが応答しなくなりました。"));
    return true;
}

static void draw_text(wm_state_t *state, wm_canvas_t *canvas, int32_t x, int32_t line,
                      const char *text, uint32_t color, float size)
{
    wm_font_draw(&state->font, canvas, x, line + ((int32_t)LINE_H - (int32_t)size) / 2,
                 text, color, size, 0xFFFFu);
}

void wm_ime_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    const wm_ime_t *ime = &state->ime;
    wm_rect_t box = ime->popup;
    if (box.w == 0u) return;
    const float e = wm_ease_out_cubic(
        wm_anim_progress(state, ime->popup_shown_ms, 160u, get_uptime_ms()));
    const uint32_t pct = (uint32_t)(e * 100.0f + 0.5f);
    box.y += (int32_t)((1.0f - e) * (float)WM_PX(6) + 0.5f);
    const wm_rect_t halo = {box.x - WM_PX(12), box.y - WM_PX(12), box.w + WM_PX(24u), box.h + WM_PX(24u)};
    if (!wm_rect_intersects(halo, canvas->clip)) return;
    const theme_t *th = &state->theme.color;
    wm_canvas_popup_surface(canvas, box, THEME_RADIUS_SMALL, WM_SHADOW_POPUP,
                            THEME_SHADOW, (uint8_t)(e * 255.0f + 0.5f),
                            color_alpha(th->border, pct), color_alpha(th->surface, pct));
    int32_t x = box.x + PAD_X;
    int32_t line = box.y + PAD_Y;
    for (uint32_t i = 0u; i < ime->preedit_count; ++i) {
        const wm_ime_segment_t *segment = &ime->preedit[i];
        const uint32_t w = wm_font_measure(&state->font, segment->text, TEXT_SIZE);
        if (segment->chosen) {
            wm_canvas_fill_rounded(canvas, (wm_rect_t){x, line, w, LINE_H - WM_PX(4u)},
                                   2u, color_alpha(th->accent_soft, pct));
        }
        draw_text(state, canvas, x, line, segment->text, color_alpha(th->text, pct), TEXT_SIZE);
        wm_canvas_fill_rounded(canvas,
            (wm_rect_t){x, line + (int32_t)LINE_H - WM_PX(4), w > 2u ? w - 2u : w,
                        segment->chosen ? 2u : 1u}, 0u, color_alpha(th->accent, pct));
        x += (int32_t)w;
    }
    for (uint32_t i = 0u; i < ime->candidate_count; ++i) {
        const wm_ime_candidate_t *c = &ime->candidates[i];
        line += (int32_t)LINE_H;
        if (c->chosen) {
            wm_canvas_fill_rounded(canvas,
                (wm_rect_t){box.x + WM_PX(4), line, box.w - WM_PX(8u), LINE_H},
                THEME_RADIUS_SMALL, color_alpha(th->accent_soft, pct));
        }
        draw_text(state, canvas, box.x + PAD_X, line, c->label,
                  color_alpha(th->text_dim, pct), THEME_FONT_SMALL);
        draw_text(state, canvas, box.x + PAD_X + LABEL_W, line, c->text,
                  color_alpha(th->text, pct), TEXT_SIZE);
        if (c->note[0] != '\0') {
            const uint32_t w = wm_font_measure(&state->font, c->note, THEME_FONT_SMALL);
            draw_text(state, canvas, box.x + (int32_t)box.w - PAD_X - (int32_t)w, line,
                      c->note, color_alpha(th->text_dim, pct), THEME_FONT_SMALL);
        }
    }
}

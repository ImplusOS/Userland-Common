#include "WM_StickyKeys.h"

#include "../Compositor/WM_Damage.h"
#include "../Compositor/WM_Raster.h"
#include "../Animation/WM_Animation.h"
#include "../Font/WM_Font.h"
#include "../UI/WM_Taskbar.h"
#include "../../../API/Source/Keymap.h"
#include "../../../../Userland/API/Source/Process.h"
#include "../../../../Kernel/Source/Include/Kernel/KeyCodes.h"

#include <string.h>

#define KEY_COUNT (sizeof(g_keys) / sizeof(g_keys[0]))
#define PILL_W    WM_PX(64u)
#define PILL_H    WM_PX(28u)
#define PILL_GAP  WM_PX(6u)
#define PILL_FONT ((float)WM_PX(14u))
#define PILLS_MAX 4u

typedef enum { KEPT_NOT, KEPT_ONCE, KEPT_LOCKED } kept_t;

typedef struct {
    uint16_t    keycode;
    uint8_t     modifier;
    uint8_t     pill;
    kept_t      kept;
    bool        down;
    bool        combined;
} sticky_key_t;

static sticky_key_t g_keys[] = {
    {.keycode = KEY_LEFTCTRL, .modifier = INPUT_KBD_MOD_CTRL, .pill = 0u},
    {.keycode = KEY_RIGHTCTRL, .modifier = INPUT_KBD_MOD_CTRL, .pill = 0u},
    {.keycode = KEY_LEFTSHIFT, .modifier = INPUT_KBD_MOD_SHIFT, .pill = 1u},
    {.keycode = KEY_RIGHTSHIFT, .modifier = INPUT_KBD_MOD_SHIFT, .pill = 1u},
    {.keycode = KEY_LEFTALT, .modifier = INPUT_KBD_MOD_ALT, .pill = 2u},
    {.keycode = KEY_RIGHTALT, .modifier = INPUT_KBD_MOD_ALT, .pill = 2u},
    {.keycode = KEY_LEFTMETA, .modifier = 0u, .pill = 3u},
    {.keycode = KEY_RIGHTMETA, .modifier = 0u, .pill = 3u},
};

static const char *const k_pill_names[PILLS_MAX] = {"Ctrl", "Shift", "Alt", "Meta"};
static uint16_t g_used_by;
static uint64_t g_pill_shown_ms[PILLS_MAX];

static kept_t pill_kept(uint32_t pill)
{
    kept_t kept = KEPT_NOT;
    for (uint32_t i = 0u; i < KEY_COUNT; ++i) {
        if (g_keys[i].pill == pill && g_keys[i].kept > kept) kept = g_keys[i].kept;
    }
    return kept;
}

static sticky_key_t *find_key(uint16_t keycode)
{
    for (uint32_t i = 0u; i < KEY_COUNT; ++i) {
        if (g_keys[i].keycode == keycode) return &g_keys[i];
    }
    return NULL;
}

static bool is_meta(const sticky_key_t *key)
{
    return key->modifier == 0u;
}

static uint8_t kept_modifiers(void)
{
    uint8_t modifiers = 0u;
    for (uint32_t i = 0u; i < KEY_COUNT; ++i) {
        if (g_keys[i].kept != KEPT_NOT) modifiers |= g_keys[i].modifier;
    }
    return modifiers;
}

static wm_rect_t pills_rect(const wm_state_t *state)
{
    const wm_rect_t dock = wm_taskbar_rect(state);
    const uint32_t width = PILLS_MAX * (PILL_W + PILL_GAP);
    return (wm_rect_t){dock.x + (int32_t)dock.w - (int32_t)width,
                       dock.y - (int32_t)(PILL_H + PILL_GAP), width, PILL_H};
}

static void damage_pills(wm_state_t *state)
{
    const wm_rect_t screen = {0, 0, state->compositor.framebuffer_width,
                              state->compositor.framebuffer_height};
    wm_region_add(&state->compositor.damage, pills_rect(state), screen);
}

static uint8_t shifted_ascii(uint8_t ascii)
{
    static const char plain[] = "1234567890-=[]\\;'`,./";
    static const char upper[] = "!@#$%^&*()_+{}|:\"~<>?";
    if (ascii >= 'a' && ascii <= 'z') return (uint8_t)(ascii - 'a' + 'A');
    if (ascii >= 'A' && ascii <= 'Z') return (uint8_t)(ascii - 'A' + 'a');
    const char *at = ascii != 0u ? strchr(plain, (char)ascii) : NULL;
    return at != NULL ? (uint8_t)upper[at - plain] : ascii;
}

static void deliver(wm_state_t *state, input_keyboard_event_t event, wm_key_sink_t sink)
{
    const uint8_t kept = kept_modifiers();
    if ((kept & INPUT_KBD_MOD_SHIFT) != 0u && (event.modifiers & INPUT_KBD_MOD_SHIFT) == 0u) {
        event.ascii = shifted_ascii(event.ascii);
    }
    event.modifiers |= kept;
    keymap_apply(state->settings.keyboard, &event);
    sink(state, &event);
}

static void let_go(wm_state_t *state, sticky_key_t *key, wm_key_sink_t sink)
{
    key->kept = KEPT_NOT;
    damage_pills(state);
    deliver(state, (input_keyboard_event_t){.keycode = key->keycode}, sink);
}

static void let_go_all(wm_state_t *state, bool locked_too, wm_key_sink_t sink)
{
    for (uint32_t i = 0u; i < KEY_COUNT; ++i) {
        sticky_key_t *key = &g_keys[i];
        if (key->down) continue;
        if (key->kept == KEPT_ONCE || (locked_too && key->kept == KEPT_LOCKED)) {
            let_go(state, key, sink);
        }
    }
}

static void modifier_pressed(wm_state_t *state, sticky_key_t *key,
                             const input_keyboard_event_t *event, wm_key_sink_t sink)
{
    if (key->down) return;
    key->down = true;
    key->combined = false;
    if (key->kept == KEPT_NOT) deliver(state, *event, sink);
}

static void modifier_released(wm_state_t *state, sticky_key_t *key, wm_key_sink_t sink)
{
    key->down = false;
    if (key->combined || key->kept == KEPT_LOCKED ||
        (key->kept == KEPT_ONCE && is_meta(key))) {
        let_go(state, key, sink);
        return;
    }
    key->kept = key->kept == KEPT_NOT ? KEPT_ONCE : KEPT_LOCKED;
    damage_pills(state);
}

void wm_sticky_keys_filter(wm_state_t *state, const input_keyboard_event_t *event,
                           wm_key_sink_t sink)
{
    sticky_key_t *key = find_key(event->keycode);
    if (!state->settings.sticky_keys) {
        let_go_all(state, true, sink);
        if (key != NULL) key->down = false;
        deliver(state, *event, sink);
        return;
    }
    if (key != NULL) {
        if (event->pressed) {
            modifier_pressed(state, key, event, sink);
        } else {
            modifier_released(state, key, sink);
        }
        return;
    }
    if (event->pressed) {
        for (uint32_t i = 0u; i < KEY_COUNT; ++i) {
            if (g_keys[i].down) g_keys[i].combined = true;
        }
        g_used_by = event->keycode;
    }
    deliver(state, *event, sink);
    if (!event->pressed && event->keycode == g_used_by) {
        g_used_by = 0u;
        let_go_all(state, false, sink);
    }
}

void wm_sticky_keys_clicked(wm_state_t *state, wm_key_sink_t sink)
{
    for (uint32_t i = 0u; i < KEY_COUNT; ++i) {
        if (g_keys[i].down) g_keys[i].combined = true;
    }
    let_go_all(state, false, sink);
}

void wm_sticky_keys_reset(wm_state_t *state)
{
    for (uint32_t i = 0u; i < KEY_COUNT; ++i) {
        g_keys[i].kept = KEPT_NOT;
        g_keys[i].down = false;
        g_keys[i].combined = false;
    }
    g_used_by = 0u;
    damage_pills(state);
}

bool wm_sticky_keys_tick(wm_state_t *state, uint64_t now_ms)
{
    if (!state) return false;
    bool animating = false;
    for (uint32_t pill = 0u; pill < PILLS_MAX; ++pill) {
        if (pill_kept(pill) == KEPT_NOT) {
            g_pill_shown_ms[pill] = 0u;
            continue;
        }
        if (g_pill_shown_ms[pill] == 0u) g_pill_shown_ms[pill] = now_ms;
        if (wm_anim_progress(state, g_pill_shown_ms[pill], 160u, now_ms) < 1.0f)
            animating = true;
    }
    if (animating) damage_pills(state);
    return animating;
}

void wm_sticky_keys_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    const wm_rect_t place = pills_rect(state);
    const wm_theme_t *th = &state->theme;
    const uint64_t now_ms = get_uptime_ms();
    for (uint32_t pill = 0u; pill < PILLS_MAX; ++pill) {
        kept_t kept = pill_kept(pill);
        if (kept == KEPT_NOT) continue;
        if (g_pill_shown_ms[pill] == 0u) g_pill_shown_ms[pill] = now_ms;
        const float e = wm_ease_out_cubic(
            wm_anim_progress(state, g_pill_shown_ms[pill], 160u, now_ms));
        const uint32_t pct = (uint32_t)(e * 100.0f + 0.5f);
        const bool locked = kept == KEPT_LOCKED;
        const int32_t dy = (int32_t)((1.0f - e) * (float)WM_PX(6) + 0.5f);
        const wm_rect_t box = {place.x + (int32_t)(pill * (PILL_W + PILL_GAP)),
                               place.y + dy, PILL_W, PILL_H};
        wm_canvas_fill_rounded(canvas, box, PILL_H / 2u,
                               color_alpha(locked ? th->color.accent : th->color.surface, pct));
        wm_canvas_stroke_rounded(canvas, box, PILL_H / 2u, 1u,
                                 color_alpha(th->color.accent, pct));
        const uint32_t width = wm_font_measure(&state->font, k_pill_names[pill], PILL_FONT);
        wm_font_draw(&state->font, canvas, box.x + ((int32_t)PILL_W - (int32_t)width) / 2,
                     box.y + ((int32_t)PILL_H - (int32_t)PILL_FONT) / 2, k_pill_names[pill],
                     color_alpha(locked ? th->color.on_accent : th->color.text, pct),
                     PILL_FONT, PILL_W);
    }
}

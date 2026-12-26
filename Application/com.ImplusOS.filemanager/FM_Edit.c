#include "FM.h"

#include <stdio.h>
#include <string.h>

#include "Clipboard.h"
#include "Input.h"
#include "../../../Kernel/Source/Include/Kernel/KeyCodes.h"

void fm_edit_set(fm_edit_t *e, const char *text)
{
    snprintf(e->buf, sizeof(e->buf), "%s", text ? text : "");
    e->len = (uint32_t)strlen(e->buf);
    e->caret = e->anchor = e->len;
}

void fm_edit_select_all(fm_edit_t *e)
{
    e->anchor = 0;
    e->caret = e->len;
}

static uint32_t utf8_prev(const fm_edit_t *e, uint32_t i)
{
    if (i == 0) return 0;
    --i;
    while (i > 0 && ((unsigned char)e->buf[i] & 0xC0u) == 0x80u) --i;
    return i;
}

static uint32_t utf8_next(const fm_edit_t *e, uint32_t i)
{
    if (i >= e->len) return e->len;
    ++i;
    while (i < e->len && ((unsigned char)e->buf[i] & 0xC0u) == 0x80u) ++i;
    return i;
}

static bool edit_delete_selection(fm_edit_t *e)
{
    uint32_t a = e->anchor < e->caret ? e->anchor : e->caret;
    uint32_t b = e->anchor < e->caret ? e->caret : e->anchor;
    if (a == b) return false;
    memmove(e->buf + a, e->buf + b, e->len - b + 1u);
    e->len -= b - a;
    e->caret = e->anchor = a;
    return true;
}

void fm_edit_insert(fm_edit_t *e, const char *text)
{
    (void)edit_delete_selection(e);
    const uint32_t length = (uint32_t)strlen(text);
    if (e->len + length >= sizeof(e->buf)) return;
    memmove(e->buf + e->caret + length, e->buf + e->caret, e->len - e->caret + 1u);
    memcpy(e->buf + e->caret, text, length);
    e->len += length;
    e->caret += length;
    e->anchor = e->caret;
}

bool fm_edit_key(fm_edit_t *e, const input_keyboard_event_t *ev)
{
    bool shift = (ev->modifiers & INPUT_KBD_MOD_SHIFT) != 0u;
    bool ctrl = (ev->modifiers & INPUT_KBD_MOD_CTRL) != 0u;
    switch (ev->keycode) {
    case KEY_LEFT:
        if (!shift && e->anchor != e->caret) {
            e->caret = e->anchor = e->anchor < e->caret ? e->anchor : e->caret;
        } else {
            e->caret = utf8_prev(e, e->caret);
            if (!shift) e->anchor = e->caret;
        }
        return true;
    case KEY_RIGHT:
        if (!shift && e->anchor != e->caret) {
            e->caret = e->anchor = e->anchor > e->caret ? e->anchor : e->caret;
        } else {
            e->caret = utf8_next(e, e->caret);
            if (!shift) e->anchor = e->caret;
        }
        return true;
    case KEY_HOME: e->caret = 0; if (!shift) e->anchor = 0; return true;
    case KEY_END:  e->caret = e->len; if (!shift) e->anchor = e->len; return true;
    case KEY_DELETE:
        if (!edit_delete_selection(e) && e->caret < e->len) {
            uint32_t n = utf8_next(e, e->caret);
            memmove(e->buf + e->caret, e->buf + n, e->len - n + 1u);
            e->len -= n - e->caret;
        }
        return true;
    case KEY_BACKSPACE:
        if (!edit_delete_selection(e) && e->caret > 0) {
            uint32_t p = utf8_prev(e, e->caret);
            memmove(e->buf + p, e->buf + e->caret, e->len - e->caret + 1u);
            e->len -= e->caret - p;
            e->caret = e->anchor = p;
        }
        return true;
    default:
        break;
    }
    if (ctrl && ev->keycode == KEY_A) { fm_edit_select_all(e); return true; }
    if (ctrl && (ev->keycode == KEY_C || ev->keycode == KEY_X)) {
        const uint32_t from = e->anchor < e->caret ? e->anchor : e->caret;
        const uint32_t to = e->anchor < e->caret ? e->caret : e->anchor;
        if (from != to) (void)clipboard_set_text(e->buf + from, to - from);
        if (ev->keycode == KEY_X) (void)edit_delete_selection(e);
        return true;
    }
    if (ctrl && ev->keycode == KEY_V) {
        char text[sizeof(e->buf)];
        if (clipboard_get_line(text, sizeof(text))) fm_edit_insert(e, text);
        return true;
    }
    if (!ctrl && ev->ascii >= 32u && ev->ascii < 127u) {
        const char typed[2] = { (char)ev->ascii, '\0' };
        fm_edit_insert(e, typed);
        return true;
    }
    return false;
}

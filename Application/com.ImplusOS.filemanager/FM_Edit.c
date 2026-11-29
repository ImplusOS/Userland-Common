/*
 * One line of editable text (fm_edit_t): the address bar, the search box
 * and a name being renamed. The keyboard delivers ASCII only, so typing is
 * ASCII; the caret and deletions still step over whole UTF-8 sequences so a
 * Japanese name already in the field is never cut in half.
 */

#include "FM.h"

#include <stdio.h>
#include <string.h>

#include "Input.h"
#include "../../../Kernel/Source/include/kernel/keycodes.h"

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

/* Returns true when the key was an editing key (handled or not). */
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
    if (!ctrl && ev->ascii >= 32u && ev->ascii < 127u) {
        (void)edit_delete_selection(e);
        if (e->len + 1u < sizeof(e->buf)) {
            memmove(e->buf + e->caret + 1, e->buf + e->caret, e->len - e->caret + 1u);
            e->buf[e->caret] = (char)ev->ascii;
            ++e->len;
            ++e->caret;
            e->anchor = e->caret;
        }
        return true;
    }
    return false;
}


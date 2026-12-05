/*
 * Dialogs in the scene graph (WM_SET_WINDOW_PARENT): a dialog is centred
 * over its parent, the family is raised, minimized and restored together,
 * a modal dialog takes its parent's focus, and closing it hands the focus
 * back. Built against the host libc with the compositor, decoration,
 * animation and kernel calls stubbed out.
 */

#include "../Animation/WM_Animation.h"
#include "../Compositor/WM_Damage.h"
#include "../Core/WM_Display.h"
#include "../Decoration/WM_Decoration.h"
#include "../SceneGraph/WM_Node.h"
#include "../../../../Userland/API/Source/Memory.h"
#include "../../../../Userland/API/Source/Process.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- display (Core/WM_Display.c) ---------------------------------- */

uint32_t get_display_width(void) { return 1280u; }
uint32_t get_display_height(void) { return 800u; }
int64_t display_get_topology(display_topology_t *out) { (void)out; return -1; }
int64_t display_get_monitor_info(uint32_t index, display_monitor_info_t *out)
{
    (void)index;
    (void)out;
    return -1;
}
bool wm_compositor_resize(wm_state_t *state, uint32_t width, uint32_t height)
{
    state->compositor.framebuffer_width = width;
    state->compositor.framebuffer_height = height;
    return true;
}
void wm_compositor_generate_background(wm_state_t *state) { (void)state; }
void wm_compositor_damage_all(wm_state_t *state) { (void)state; }

/* ---- kernel ------------------------------------------------------- */

#define SHM_MAX 256
static void *g_shm[SHM_MAX];

int32_t os_shared_memory_create(uint32_t size)
{
    for (int32_t i = 1; i < SHM_MAX; ++i) {
        if (!g_shm[i]) {
            g_shm[i] = calloc(1, size);
            return g_shm[i] ? i : -1;
        }
    }
    return -1;
}
void *os_shared_memory_map(int32_t handle) { return g_shm[handle]; }
int32_t os_shared_memory_grant(int32_t handle, int32_t pid)
{
    (void)handle;
    (void)pid;
    return 0;
}
int32_t os_shared_memory_unmap(int32_t handle, void *address)
{
    (void)handle;
    (void)address;
    return 0;
}
int32_t os_shared_memory_close(int32_t handle)
{
    free(g_shm[handle]);
    g_shm[handle] = NULL;
    return 0;
}

int32_t process_get_current_pid(void) { return 1; }
int32_t get_process_info(int32_t pid, process_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->pid = pid;
    out->state = 1u;
    snprintf(out->name, sizeof(out->name), "app%d", (int)pid);
    return 0;
}
static int32_t g_killed;
int32_t process_kill(int32_t pid)
{
    g_killed = pid;
    return 0;
}
int32_t ipc_send_message(int32_t pid, const void *message, uint32_t size)
{
    (void)pid;
    (void)message;
    (void)size;
    return 0;
}
uint64_t get_uptime_ms(void) { return 0u; }

/* ---- animation and decoration ------------------------------------- */

void wm_animation_start(wm_state_t *state, wm_window_t *window,
                        wm_transition_t transition, uint32_t duration_ms)
{
    (void)state;
    (void)duration_ms;
    window->transition = transition;
}

uint32_t wm_decoration_title_button_count(const wm_window_t *window)
{
    return window && window->parent_id != 0u ? 1u : (uint32_t)WM_TITLE_BUTTON_COUNT;
}
bool wm_decoration_has_title_buttons(uint32_t frame_width, uint32_t count)
{
    (void)count;
    return frame_width >= 120u;
}
wm_rect_t wm_decoration_title_button_rect(const wm_state_t *state, wm_rect_t frame,
                                          wm_title_button_t which)
{
    uint32_t step = WM_TITLE_BUTTON_SIZE + WM_TITLE_BUTTON_GAP;
    int32_t right = frame.x + (int32_t)frame.w - (int32_t)WM_TITLE_BUTTON_MARGIN;
    int32_t x = right - (int32_t)WM_TITLE_BUTTON_SIZE - (int32_t)((uint32_t)which * step);
    int32_t y = frame.y +
        ((int32_t)state->theme.title_height - (int32_t)WM_TITLE_BUTTON_SIZE) / 2;
    return (wm_rect_t){x, y, WM_TITLE_BUTTON_SIZE, WM_TITLE_BUTTON_SIZE};
}

/* ---- helpers ------------------------------------------------------ */

static wm_state_t g_state;

static void reset(void)
{
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id)
        if (g_state.scene.id_table[id]) wm_scene_destroy_immediate(&g_state, id);
    memset(&g_state, 0, sizeof(g_state));
    g_state.theme.title_height = WM_TITLE_HEIGHT;
    g_state.theme.dock_height = WM_DOCK_HEIGHT;
    g_state.compositor.framebuffer_width = 1280u;
    g_state.compositor.framebuffer_height = 800u;
    wm_display_set_fallback(&g_state, 1280u, 800u);
    g_killed = 0;
}

static wm_window_t *make(int32_t pid, wm_rect_t frame)
{
    int32_t id = wm_scene_create_window(&g_state, pid, frame, 0u, "w");
    assert(id > 0);
    wm_window_t *window = wm_scene_find(&g_state.scene, (uint32_t)id);
    /* Where the test says, not where the cascade put it. */
    assert(wm_scene_set_frame(&g_state, window, frame));
    window->transition = WM_TRANSITION_NONE;
    window->visual_alpha = 1.0f;
    return window;
}

/* Finish every transition, as wm_animation_tick() does once they run out. */
static void settle(void)
{
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        wm_window_t *window = g_state.scene.id_table[id];
        if (!window || window->transition == WM_TRANSITION_NONE) continue;
        wm_transition_t done = window->transition;
        window->transition = WM_TRANSITION_NONE;
        window->visual_alpha = 1.0f;
        if (done == WM_TRANSITION_MINIMIZE) window->minimized = true;
        else if (done == WM_TRANSITION_CLOSE) wm_scene_destroy_immediate(&g_state, id);
    }
}

static wm_window_t *top(void) { return g_state.scene.layer_top[WM_LAYER_NORMAL]; }
static uint32_t focused(void) { return g_state.scene.focused_id; }

/* ---- tests -------------------------------------------------------- */

static void test_dialog_is_centred_and_on_top(void)
{
    reset();
    wm_window_t *main_w = make(10, (wm_rect_t){100, 100, 800u, 500u});
    wm_window_t *other = make(20, (wm_rect_t){300, 200, 400u, 300u});
    wm_window_t *dialog = make(10, (wm_rect_t){0, 0, 300u, 150u});
    assert(wm_scene_set_parent(&g_state, dialog, main_w,
                               WM_PARENT_MODAL | WM_PARENT_FIXED_SIZE));
    assert(dialog->parent_id == main_w->id && dialog->modal && dialog->fixed_size);
    assert(dialog->frame.x == 100 + (800 - 300) / 2);
    assert(dialog->frame.y == 100 + (500 - 150) / 2);
    assert(dialog->frame.w == 300u && dialog->frame.h == 150u);
    /* The family comes up together, the dialog above its parent. */
    assert(top() == dialog && dialog->z_next == main_w && main_w->z_next == other);
    assert(focused() == dialog->id);
    assert(wm_scene_group_root(&g_state, dialog) == main_w);
    assert(wm_scene_group_has_focus(&g_state, main_w));
    assert(!wm_scene_group_has_focus(&g_state, other));
}

static void test_modal_dialog_takes_the_parents_input(void)
{
    reset();
    wm_window_t *main_w = make(10, (wm_rect_t){100, 100, 800u, 500u});
    wm_window_t *other = make(20, (wm_rect_t){150, 150, 400u, 300u});
    wm_window_t *dialog = make(10, (wm_rect_t){0, 0, 300u, 150u});
    assert(wm_scene_set_parent(&g_state, dialog, main_w, WM_PARENT_MODAL));

    wm_scene_raise(&g_state, other);
    wm_scene_focus(&g_state, other);
    assert(top() == other && focused() == other->id);

    /* Bringing the parent back brings its dialog with it, and the focus
     * meant for the parent lands on the dialog. */
    wm_scene_raise(&g_state, main_w);
    wm_scene_focus(&g_state, main_w);
    assert(top() == dialog && dialog->z_next == main_w);
    assert(focused() == dialog->id);
    assert(wm_scene_input_target(&g_state, main_w) == dialog);
    assert(wm_scene_input_target(&g_state, other) == other);

    /* A dialog that is not modal leaves its parent its input. */
    dialog->modal = false;
    assert(wm_scene_input_target(&g_state, main_w) == main_w);
}

static void test_family_minimizes_and_restores_together(void)
{
    reset();
    wm_window_t *other = make(20, (wm_rect_t){150, 150, 400u, 300u});
    wm_window_t *main_w = make(10, (wm_rect_t){100, 100, 800u, 500u});
    wm_window_t *dialog = make(10, (wm_rect_t){0, 0, 300u, 150u});
    assert(wm_scene_set_parent(&g_state, dialog, main_w, WM_PARENT_MODAL));
    assert(focused() == dialog->id);

    /* Minimizing the dialog takes the parent down too, and the focus
     * leaves the family rather than going to the parent on its way out. */
    wm_scene_minimize(&g_state, dialog);
    assert(main_w->transition == WM_TRANSITION_MINIMIZE);
    assert(dialog->transition == WM_TRANSITION_MINIMIZE);
    assert(focused() == other->id);
    settle();
    assert(main_w->minimized && dialog->minimized);

    wm_scene_restore(&g_state, main_w);
    assert(!main_w->minimized && !dialog->minimized);
    assert(main_w->transition == WM_TRANSITION_RESTORE);
    assert(dialog->transition == WM_TRANSITION_RESTORE);
    assert(top() == dialog && dialog->z_next == main_w);
    assert(focused() == dialog->id);
}

static void test_closing_the_dialog_returns_focus_to_its_parent(void)
{
    reset();
    wm_window_t *main_w = make(10, (wm_rect_t){100, 100, 800u, 500u});
    wm_window_t *other = make(20, (wm_rect_t){150, 150, 400u, 300u});
    wm_window_t *dialog = make(10, (wm_rect_t){0, 0, 300u, 150u});
    uint32_t main_id = main_w->id, dialog_id = dialog->id;
    assert(wm_scene_set_parent(&g_state, dialog, main_w, WM_PARENT_MODAL));
    (void)other;

    dialog->owner_destroying = true;   /* WM_DESTROY_WINDOW from its owner */
    wm_scene_destroy_window(&g_state, dialog_id);
    assert(focused() == main_id);
    settle();
    assert(wm_scene_find(&g_state.scene, dialog_id) == NULL);
    assert(focused() == main_id);
    assert(top() == main_w);
    /* The app still has its main window: it is not killed for this. */
    assert(g_killed == 0);
}

static void test_dialog_outliving_its_parent_becomes_a_top_level(void)
{
    reset();
    wm_window_t *main_w = make(10, (wm_rect_t){100, 100, 800u, 500u});
    wm_window_t *dialog = make(10, (wm_rect_t){0, 0, 300u, 150u});
    assert(wm_scene_set_parent(&g_state, dialog, main_w, WM_PARENT_MODAL));
    uint32_t main_id = main_w->id;
    wm_scene_destroy_immediate(&g_state, main_id);
    assert(dialog->parent_id == 0u && !dialog->modal);
    assert(wm_scene_parent(&g_state, dialog) == NULL);
    /* The freed id, reused, does not adopt it. */
    wm_window_t *next = make(30, (wm_rect_t){0, 0, 200u, 200u});
    assert(next->id == main_id);
    assert(wm_scene_parent(&g_state, dialog) == NULL);
}

static void test_cycles_are_refused(void)
{
    reset();
    wm_window_t *a = make(10, (wm_rect_t){100, 100, 600u, 400u});
    wm_window_t *b = make(10, (wm_rect_t){0, 0, 300u, 200u});
    wm_window_t *c = make(10, (wm_rect_t){0, 0, 200u, 100u});
    assert(!wm_scene_set_parent(&g_state, a, a, 0u));
    assert(wm_scene_set_parent(&g_state, b, a, 0u));
    assert(wm_scene_set_parent(&g_state, c, b, 0u));
    assert(!wm_scene_set_parent(&g_state, a, c, 0u));
    assert(a->parent_id == 0u);
    assert(wm_scene_group_root(&g_state, c) == a);
    /* Raising the root brings both generations up, in order. */
    wm_scene_raise(&g_state, a);
    assert(top() == c && c->z_next == b && b->z_next == a);
    /* And a top-level again on request. */
    assert(wm_scene_set_parent(&g_state, c, NULL, 0u));
    assert(c->parent_id == 0u && wm_scene_group_root(&g_state, c) == c);
}

static void test_dialog_frame_has_close_only_and_no_resize_edges(void)
{
    reset();
    wm_window_t *main_w = make(10, (wm_rect_t){100, 100, 800u, 500u});
    wm_window_t *dialog = make(10, (wm_rect_t){0, 0, 300u, 150u});
    assert(wm_scene_set_parent(&g_state, dialog, main_w,
                               WM_PARENT_MODAL | WM_PARENT_FIXED_SIZE));
    wm_hit_zone_t zone = WM_HIT_NONE;
    wm_rect_t f = dialog->frame;
    int32_t title_mid = f.y + (int32_t)WM_TITLE_HEIGHT / 2;

    wm_rect_t close = wm_decoration_title_button_rect(&g_state,
        (wm_rect_t){f.x, f.y, f.w, WM_TITLE_HEIGHT}, WM_TITLE_BUTTON_CLOSE);
    assert(wm_scene_hit_test(&g_state, close.x + 4, close.y + 4, &zone) == dialog);
    assert(zone == WM_HIT_CLOSE);

    wm_rect_t maximize = wm_decoration_title_button_rect(&g_state,
        (wm_rect_t){f.x, f.y, f.w, WM_TITLE_HEIGHT}, WM_TITLE_BUTTON_MAXIMIZE);
    assert(wm_scene_hit_test(&g_state, maximize.x + 4, maximize.y + 4, &zone) == dialog);
    assert(zone == WM_HIT_TITLE);

    assert(wm_scene_hit_test(&g_state, f.x + 1, title_mid, &zone) == dialog);
    assert(zone == WM_HIT_TITLE);
    int32_t bottom = f.y + (int32_t)WM_TITLE_HEIGHT + (int32_t)f.h - 1;
    assert(wm_scene_hit_test(&g_state, f.x + 50, bottom, &zone) == dialog);
    assert(zone == WM_HIT_CONTENT);

    /* The parent keeps its edges. */
    assert(wm_scene_hit_test(&g_state, main_w->frame.x + 1,
                             main_w->frame.y + 200, &zone) == main_w);
    assert(zone == WM_HIT_RESIZE_LEFT);
}

int main(void)
{
    test_dialog_is_centred_and_on_top();
    test_modal_dialog_takes_the_parents_input();
    test_family_minimizes_and_restores_together();
    test_closing_the_dialog_returns_focus_to_its_parent();
    test_dialog_outliving_its_parent_becomes_a_top_level();
    test_cycles_are_refused();
    test_dialog_frame_has_close_only_and_no_resize_edges();
    reset();
    printf("WM_SceneTest: all assertions passed\n");
    return 0;
}

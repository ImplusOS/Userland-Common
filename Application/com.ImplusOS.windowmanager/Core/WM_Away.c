#include "WM_Away.h"

#include <string.h>

#include "../../../API/Source/Broker.h"
#include "../../../API/Source/Language.h"
#include "../../../API/Source/Process.h"
#include "../../../API/Source/Window.h"
#include "../Compositor/WM_Compositor.h"
#include "../Compositor/WM_Gpu.h"
#include "../Input/WM_StickyKeys.h"
#include "../Lock/WM_Lock.h"
#include "../UI/WM_Notification.h"
#include "WM_Display.h"
#include "WM_Power.h"
#include "WM_Settings.h"

#define LEAVE_TIME_MS   5000u
#define START_POLL_MS   5u

static bool is_shown(void)
{
    return desktop_shown() == process_get_current_pid();
}

void wm_away_wait_for_screen(void)
{
    while (!is_shown()) sleep_ms(START_POLL_MS);
}

static void come_back(wm_state_t *state)
{
    state->away.phase = WM_AWAY_HERE;
    memset(&state->input, 0, sizeof(state->input));
    wm_lock_open(state);
    wm_settings_apply_display(state);
    wm_compositor_take_screen(state);
    (void)wm_display_reconfigure_if_needed(state);
    wm_sticky_keys_reset(state);
    wm_lock_input_seen(state);
    wm_power_input_seen(state);
    wm_compositor_damage_all(state);
    state->compositor.next_frame_ms = 0u;
}

void wm_away_switch_user(wm_state_t *state)
{
    if (state->away.phase != WM_AWAY_HERE) return;
    wm_lock_close_popups(state);
    state->away.phase = WM_AWAY_LEAVING;
    state->away.since_ms = get_uptime_ms();
    wm_compositor_leave_screen(state);
    if (broker_switch_user() == BROKER_DONE) return;
    come_back(state);
    wm_notification_add(state, TR("ユーザーの切り替え"), TR("切り替えられませんでした。"));
}

bool wm_away_poll(wm_state_t *state, uint64_t now_ms)
{
    if (state->away.phase == WM_AWAY_HERE) return false;
    const bool shown = is_shown();
    if (state->away.phase == WM_AWAY_LEAVING && !shown) {
        state->away.phase = WM_AWAY_GONE;
    } else if (shown && (state->away.phase == WM_AWAY_GONE ||
                         now_ms - state->away.since_ms >= LEAVE_TIME_MS)) {
        come_back(state);
    }
    return state->away.phase != WM_AWAY_HERE;
}

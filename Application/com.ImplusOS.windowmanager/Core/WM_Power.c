#include "WM_Power.h"

#include <stdio.h>

#include "../../../API/Source/Language.h"
#include "../../../API/Source/Process.h"
#include "../../../../Kernel/Source/Include/Kernel/KeyCodes.h"
#include "../Compositor/WM_Compositor.h"
#include "../Compositor/WM_Damage.h"
#include "../Lock/WM_Lock.h"
#include "../UI/WM_Notification.h"
#include "../UI/WM_Taskbar.h"

#define BATTERY_POLL_MS   5000u
#define BATTERY_LOW       10u
#define BATTERY_LOW_CLEAR 15u
#define LAST_FRAME_WAIT_MS 1000u

static void show_again(wm_state_t *state)
{
    if (state->power.display_off) {
        state->power.display_off = false;
        (void)display_set_power(true);
    }
    wm_compositor_damage_all(state);
    state->compositor.next_frame_ms = 0u;
}

void wm_power_input_seen(wm_state_t *state)
{
    state->power.last_input_ms = get_uptime_ms();
    if (state->power.display_off) show_again(state);
}

void wm_power_suspend(wm_state_t *state)
{
    if (state->power.sleep_asked) return;
    if (wm_lock_possible()) (void)wm_lock_engage(state);
    state->power.sleep_asked = true;
    state->power.sleep_asked_ms = get_uptime_ms();
    wm_compositor_damage_all(state);
    state->compositor.next_frame_ms = 0u;
}

bool wm_power_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    switch (event->keycode) {
    case KEY_POWER:
        if (!event->pressed) return true;
        if (state->settings.power_button == SETTINGS_POWER_BUTTON_OFF) system_shutdown();
        if (state->settings.power_button == SETTINGS_POWER_BUTTON_SLEEP) wm_power_suspend(state);
        return true;
    case KEY_SLEEP:
    case KEY_LID_CLOSED:
        if (event->pressed) wm_power_suspend(state);
        return true;
    case KEY_WAKEUP:
    case KEY_LID_OPENED:
        if (event->pressed) show_again(state);
        return true;
    default:
        return false;
    }
}

static bool battery_poll(wm_state_t *state, uint64_t now_ms)
{
    wm_power_t *power = &state->power;
    if (power->battery_read_ms != 0u && now_ms - power->battery_read_ms < BATTERY_POLL_MS)
        return false;
    power->battery_read_ms = now_ms;
    power_battery_t battery;
    const bool present = power_battery_read(&battery);
    const bool same = present == power->has_battery &&
                      (!present || (battery.percent == power->battery.percent &&
                                    battery.charging == power->battery.charging &&
                                    battery.discharging == power->battery.discharging));
    if (same) return false;
    power->has_battery = present;
    power->battery = battery;
    if (!present || !battery.discharging || battery.percent >= BATTERY_LOW_CLEAR) {
        power->low_told = false;
    } else if (battery.percent <= BATTERY_LOW && !power->low_told) {
        char text[64];
        power->low_told = true;
        snprintf(text, sizeof(text), TR("残り %u%% です。電源につないでください。"),
                 (unsigned)battery.percent);
        wm_notification_add(state, TR("バッテリー残量が少なくなっています"), text);
    }
    wm_region_add(&state->compositor.damage, wm_taskbar_rect(state),
                  (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                              state->compositor.framebuffer_height});
    return true;
}

bool wm_power_poll(wm_state_t *state, uint64_t now_ms, bool frame_pending)
{
    wm_power_t *power = &state->power;
    if (power->sleep_asked &&
        (!frame_pending || now_ms - power->sleep_asked_ms >= LAST_FRAME_WAIT_MS)) {
        power->sleep_asked = false;
        power->last_input_ms = now_ms;
        (void)system_sleep();
        return true;
    }
    const uint32_t minutes = state->settings.display_off_minutes;
    if (!power->display_off && minutes != 0u && now_ms > power->last_input_ms &&
        now_ms - power->last_input_ms >= (uint64_t)minutes * 60000u) {
        power->last_input_ms = now_ms;
        power->display_off = display_set_power(false) >= 0;
    }
    return battery_poll(state, now_ms);
}

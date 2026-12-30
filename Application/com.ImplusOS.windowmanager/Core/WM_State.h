#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "../../../../Userland/API/Source/IPC.h"
#include "../../../../Userland/API/Source/Input.h"
#include "../../../../Userland/API/Source/Graphics.h"
#include "../../../../Userland/API/Source/WM_Protocol.h"
#include "../../../../Userland/API/Source/WiFi.h"
#include "../../../API/Source/Theme.h"
#include "../Theme/WM_Scale.h"
#include "../../../API/Source/Settings.h"
#include "../../../API/Source/Power.h"

#define WM_MAX_WINDOWS                 128u
#define WM_MAX_INPUT_SUBSCRIPTIONS     32u
#define WM_MAX_NOTIFICATIONS           4u
#define WM_MAX_NOTIFICATION_HISTORY    8u
#define WM_MAX_LAUNCHER_APPS           96u
#define WM_MAX_DAMAGE_RECTS            32u
#define WM_EVENT_QUEUE_SIZE            64u
#define WM_TITLE_MAX                   64u
#define WM_APP_NAME_MAX                48u
#define WM_APP_PATH_MAX                128u

#define WM_APP_ARG_MAX                 256u
#define WM_APP_COMMENT_MAX             96u
#define WM_THEME_PATH_MAX              128u
#define WM_SURFACE_MAX_BYTES           (64u * 1024u * 1024u)

#define WM_TASKBAR_AT_TOP              0

#define WM_TITLE_HEIGHT                27u
#define WM_CORNER_RADIUS               THEME_RADIUS
#define WM_SHADOW_SIZE                 8u

#define WM_SHADOW_POPUP                WM_PX(10u)
#define WM_SHADOW_CARD                  WM_PX(6u)
#define WM_DOCK_HEIGHT                 40u
#define WM_DOCK_MARGIN                 0u
#define WM_TITLE_BUTTON_SIZE           WM_PX(23u)
#define WM_TITLE_BUTTON_GAP             WM_PX(1u)
#define WM_TITLE_BUTTON_MARGIN          WM_PX(4u)
#define WM_MIN_WINDOW_WIDTH            WM_PX(160u)
#define WM_MIN_WINDOW_HEIGHT           WM_PX(80u)
#define WM_CURSOR_WIDTH                14u
#define WM_CURSOR_HEIGHT               22u

#define WM_SEARCH_MAX                  128u

typedef struct {
    int32_t x;
    int32_t y;
    uint32_t w;
    uint32_t h;
} wm_rect_t;

typedef struct {
    wm_rect_t rects[WM_MAX_DAMAGE_RECTS];
    uint32_t count;
    bool full;
} wm_region_t;

typedef enum {
    WM_LAYER_DESKTOP = 0,
    WM_LAYER_NORMAL,
    WM_LAYER_FLOATING,
    WM_LAYER_PANEL,
    WM_LAYER_OVERLAY,
    WM_LAYER_CURSOR,
    WM_LAYER_COUNT
} wm_layer_t;

typedef enum {
    WM_HIT_NONE = 0,
    WM_HIT_CONTENT,
    WM_HIT_TITLE,
    WM_HIT_CLOSE,
    WM_HIT_MAXIMIZE,
    WM_HIT_MINIMIZE,
    WM_HIT_RESIZE_LEFT,
    WM_HIT_RESIZE_RIGHT,
    WM_HIT_RESIZE_TOP,
    WM_HIT_RESIZE_BOTTOM,
    WM_HIT_RESIZE_TOP_LEFT,
    WM_HIT_RESIZE_TOP_RIGHT,
    WM_HIT_RESIZE_BOTTOM_LEFT,
    WM_HIT_RESIZE_BOTTOM_RIGHT
} wm_hit_zone_t;

typedef enum {
    WM_TRANSITION_NONE = 0,
    WM_TRANSITION_SHOW,
    WM_TRANSITION_CLOSE,
    WM_TRANSITION_MINIMIZE,
    WM_TRANSITION_RESTORE,
    WM_TRANSITION_WORKSPACE
} wm_transition_t;

typedef enum {
    WM_CURSOR_DEFAULT = 0,
    WM_CURSOR_RESIZE_HORIZONTAL,
    WM_CURSOR_RESIZE_VERTICAL,
    WM_CURSOR_RESIZE_DIAGONAL_NW_SE,
    WM_CURSOR_RESIZE_DIAGONAL_NE_SW
} wm_cursor_style_t;

typedef struct {
    theme_t color;

    uint32_t title_height;
    uint32_t corner_radius;
    uint32_t shadow_size;
    uint32_t dock_height;
} wm_theme_t;

typedef struct {
    uint32_t *pixels;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    wm_rect_t clip;
} wm_canvas_t;

typedef struct {
    void *impl;
    bool loaded;
} wm_font_t;

typedef struct wm_window {
    uint32_t id;
    int32_t owner_pid;

    char owner_name[64];
    wm_rect_t frame;
    wm_rect_t restore_frame;
    uint32_t bg_color;
    char title[WM_TITLE_MAX];

    bool visible;
    bool has_focus;
    bool is_system;
    bool minimized;
    bool away;
    uint32_t workspace;
    bool maximized;
    bool refit;
    bool close_requested;

    bool owner_handles_close;

    bool owner_destroying;

    uint32_t parent_id;

    bool modal;

    bool fixed_size;
    bool hover_close;
    bool hover_maximize;
    bool hover_minimize;

    wm_layer_t layer;
    struct wm_window *z_prev;
    struct wm_window *z_next;

    uint32_t *surface;
    uint32_t surface_bytes;
    int32_t surface_shared_memory_handle;
    bool surface_opaque;
    wm_region_t damage;

    uint8_t *shadow_mask;
    uint32_t shadow_mask_width;
    uint32_t shadow_mask_height;
    uint32_t shadow_mask_capacity;
    uint32_t shadow_cache_frame_width;
    uint32_t shadow_cache_frame_height;
    uint32_t shadow_cache_radius;
    uint32_t shadow_cache_size;
    uint8_t shadow_cache_alpha;

    wm_transition_t transition;
    uint64_t transition_started_ms;
    uint32_t transition_duration_ms;
    float visual_alpha;
    float visual_scale;
    float visual_scale_x;
    float visual_scale_y;
    float visual_offset_x;
    float visual_offset_y;
    float transition_offset_x;
    wm_rect_t frame_anim_from;
    uint64_t frame_anim_start_ms;
    uint32_t frame_anim_duration_ms;
    bool frame_anim_active;
} wm_window_t;

#define WM_WORKSPACE_COUNT 4u

static inline bool wm_window_on_screen(const wm_window_t *window)
{
    return window->visible && !window->minimized && !window->away;
}

static inline float wm_window_scale_x(const wm_window_t *window)
{
    if (!window) return 1.0f;
    if (window->visual_scale_x > 0.0f) return window->visual_scale_x;
    return window->visual_scale > 0.0f ? window->visual_scale : 1.0f;
}

static inline float wm_window_scale_y(const wm_window_t *window)
{
    if (!window) return 1.0f;
    if (window->visual_scale_y > 0.0f) return window->visual_scale_y;
    return window->visual_scale > 0.0f ? window->visual_scale : 1.0f;
}

static inline bool wm_window_is_scaled(const wm_window_t *window)
{
    const float sx = wm_window_scale_x(window);
    const float sy = wm_window_scale_y(window);
    return sx < 0.999f || sx > 1.001f || sy < 0.999f || sy > 1.001f;
}

typedef struct {
    int32_t subscriber_pid;
    uint32_t window_id;
    uint32_t input_types;
} wm_input_subscription_t;

typedef struct {
    wm_window_t *id_table[WM_MAX_WINDOWS + 1u];
    wm_window_t *layer_top[WM_LAYER_COUNT];
    wm_window_t *layer_bottom[WM_LAYER_COUNT];
    uint32_t window_count;
    uint32_t focused_id;
    uint32_t workspace;
    wm_input_subscription_t input_subs[WM_MAX_INPUT_SUBSCRIPTIONS];
    uint32_t input_sub_count;
    uint32_t cursor_x;
    uint32_t cursor_y;
    bool cursor_visible;
    wm_cursor_style_t cursor_style;
} wm_scene_t;

typedef struct {
    uint32_t *shadow;
    uint32_t *background;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    uint32_t framebuffer_stride;
    uint32_t *mapped_framebuffer;
    uint32_t buffer_bytes;
    wm_region_t damage;
    uint32_t previous_cursor_x;
    uint32_t previous_cursor_y;
    bool previous_cursor_visible;
    wm_cursor_style_t previous_cursor_style;
    uint64_t next_frame_ms;

    bool layer_render;
} wm_compositor_t;

typedef struct {
    display_monitor_info_t info;
    wm_rect_t bounds;
} wm_monitor_layout_t;

typedef struct {
    uint32_t *pixels;
    uint32_t width;
    uint32_t height;
} wm_icon_image_t;

typedef enum {
    WM_APP_KIND_NATIVE = 0,
    WM_APP_KIND_LINUX
} wm_app_kind_t;

typedef enum {
    WM_APP_CATEGORY_SYSTEM = 0,
    WM_APP_CATEGORY_INTERNET,
    WM_APP_CATEGORY_DEVELOPMENT,
    WM_APP_CATEGORY_GRAPHICS,
    WM_APP_CATEGORY_MULTIMEDIA,
    WM_APP_CATEGORY_OFFICE,
    WM_APP_CATEGORY_GAME,
    WM_APP_CATEGORY_UTILITY,
    WM_APP_CATEGORY_OTHER,
    WM_APP_CATEGORY_COUNT
} wm_app_category_t;

typedef struct {
    char name[WM_APP_NAME_MAX];
    char path[WM_APP_PATH_MAX];
    char argument[WM_APP_ARG_MAX];
    char comment[WM_APP_COMMENT_MAX];

    char icon_path[WM_APP_PATH_MAX];
    char badge[4];

    int32_t vector_icon;
    wm_app_category_t category;
    wm_app_kind_t kind;

    bool linux_backed;
    uint32_t *icon_pixels;
    uint32_t icon_width;
    uint32_t icon_height;
} wm_launcher_app_t;

typedef struct {
    wm_launcher_app_t apps[WM_MAX_LAUNCHER_APPS];
    uint32_t app_count;
    uint32_t *wallpaper_pixels;
    uint32_t wallpaper_width;
    uint32_t wallpaper_height;
    wm_icon_image_t logo;
    uint32_t app_icon_load_index;
    bool metadata_loaded;
    bool icons_loaded;
    bool wallpaper_load_attempted;
} wm_assets_t;

typedef struct {
    char title[64];
    char message[128];
    uint64_t start_ms;
    uint32_t duration_ms;
    bool active;
    float anim_offset_y;
    int32_t layout_y;
    uint64_t anim_last_ms;
    bool layout_valid;
} wm_notification_t;

typedef struct {
    char title[64];
    char message[128];
    uint64_t created_ms;
    bool valid;
} wm_notification_history_t;

typedef struct {
    ipc_message_t messages[WM_EVENT_QUEUE_SIZE];
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    uint32_t dropped;
    int32_t last_mouse_index;
} wm_event_queue_t;

typedef struct {
    bool dragging;
    bool resizing;
    uint32_t active_window_id;
    wm_hit_zone_t resize_zone;
    int32_t pointer_start_x;
    int32_t pointer_start_y;
    wm_rect_t frame_start;
    uint8_t previous_buttons;
    bool sticky_click;
    uint8_t modifiers;
    int32_t menu_x;
    int32_t menu_y;
    uint64_t last_title_click_ms;
    uint32_t last_title_click_window;
    uint32_t last_hover_window_id;
    wm_hit_zone_t last_hover_zone;
    uint64_t last_pointer_frame_ms;
    uint64_t last_kernel_pointer_sequence;
} wm_input_state_t;

typedef enum {
    WM_AWAY_HERE = 0,
    WM_AWAY_LEAVING,
    WM_AWAY_GONE,
} wm_away_phase_t;

typedef struct {
    wm_away_phase_t phase;
    uint64_t        since_ms;
    bool            shutdown_warned;
} wm_away_t;

typedef struct {
    time_t ntp_base_sec;
    uint64_t ntp_base_uptime_ms;
    uint64_t ntp_poll_start_ms;
    uint16_t ntp_local_port;
    uint32_t ntp_server_ip;
    bool ntp_ready;
} wm_ntp_state_t;

typedef struct {
    float pos;
    float target;
    uint64_t last_ms;
} wm_scroll_t;

#define WM_WIFI_PASSWORD_MAX 63u

typedef struct {
    bool open;
    wifi_scan_result_t results[WIFI_MAX_SCAN_RESULTS];
    uint32_t result_count;
    wm_scroll_t scroll;
    int32_t selected_index;
    char password[WM_WIFI_PASSWORD_MAX + 1u];
    uint32_t password_len;
    bool password_active;
    wifi_status_t status;
    uint64_t last_status_poll_ms;
    uint64_t last_results_poll_ms;
    uint64_t scan_started_ms;
    bool scan_active;
} wm_wifi_panel_t;

typedef enum {
    WM_TRAY_PANEL_NONE = 0,
    WM_TRAY_PANEL_SOUND,
    WM_TRAY_PANEL_INPUT
} wm_tray_panel_kind_t;

#define WM_IME_SEGMENTS_MAX   24u
#define WM_IME_CANDIDATES_MAX 9u
#define WM_IME_PENDING_MAX    32u
#define WM_IME_HELD_KEYS      64u
#define WM_IME_TEXT_MAX       4096u

typedef struct {
    char text[192];
    bool chosen;
} wm_ime_segment_t;

typedef struct {
    char label[8];
    char text[128];
    char note[96];
    bool chosen;
} wm_ime_candidate_t;

typedef struct {
    int32_t  pid;
    bool     ready;
    bool     finishing;
    uint32_t window_id;
    uint32_t next_request;
    uint64_t waiting_since_ms;

    input_keyboard_event_t pending[WM_IME_PENDING_MAX];
    uint32_t pending_head;
    uint32_t pending_count;
    uint16_t held[WM_IME_HELD_KEYS];

    wm_ime_segment_t preedit[WM_IME_SEGMENTS_MAX];
    uint32_t preedit_count;
    wm_ime_candidate_t candidates[WM_IME_CANDIDATES_MAX];
    uint32_t candidate_count;

    uint32_t  caret_window;
    wm_rect_t caret;
    wm_rect_t popup;
    uint64_t  popup_shown_ms;
    bool      popup_shown;

    char     text[WM_IME_TEXT_MAX];
    uint32_t text_used;
} wm_ime_t;

typedef struct {
    wm_tray_panel_kind_t open;
    wm_tray_panel_kind_t shown;
    bool dragging;
} wm_tray_panel_t;

typedef struct {
    bool     active;
    char     user[64];
    char     password[128];
    uint32_t length;
    char     message[96];
    char     clock[32];
    uint32_t failures;
    uint64_t wait_until_ms;
    uint64_t last_input_ms;
    uint64_t shown_ms;
    uint64_t shake_ms;
} wm_lock_t;

typedef struct {
    bool            display_off;
    bool            sleep_asked;
    bool            has_battery;
    bool            low_told;
    power_battery_t battery;
    uint64_t        sleep_asked_ms;
    uint64_t        battery_read_ms;
    uint64_t        last_input_ms;
} wm_power_t;

typedef struct {
    bool shown;
    bool active;
    uint64_t start_ms;
    float from;
    float hidden;
} wm_panel_anim_t;

typedef struct {
    wm_scene_t scene;
    wm_compositor_t compositor;
    display_topology_t display_topology;
    wm_monitor_layout_t monitors[DISPLAY_MAX_MONITORS];
    uint32_t monitor_count;
    wm_theme_t theme;
    wm_font_t font;
    wm_assets_t assets;
    wm_event_queue_t event_queue;
    wm_input_state_t input;
    wm_away_t away;
    wm_notification_t notifications[WM_MAX_NOTIFICATIONS];
    wm_notification_history_t notification_history[WM_MAX_NOTIFICATION_HISTORY];
    uint32_t notification_history_count;
    uint32_t notification_history_next;
    uint32_t notification_unread_count;
    wm_scroll_t notification_center_scroll;
    bool notification_center_open;
    bool launcher_open;
    wm_panel_anim_t launcher_anim;
    wm_panel_anim_t notification_anim;
    wm_panel_anim_t wifi_anim;
    wm_scroll_t launcher_scroll;
    int32_t launcher_hover_index;

    int32_t launcher_selected_index;
    uint32_t taskbar_hover_kind;
    uint32_t taskbar_hover_window_id;
    char clock_text[32];
    uint32_t clock_width;
    char search_text[WM_SEARCH_MAX];
    uint32_t search_len;
    bool search_active;

    uint16_t menu_rows[WM_MAX_LAUNCHER_APPS];
    uint32_t filter_count;
    uint32_t filter_generation;
    bool running;
    wm_ntp_state_t ntp;
    wm_wifi_panel_t wifi_panel;
    wm_tray_panel_t tray_panel;
    wm_panel_anim_t tray_anim;
    desktop_settings_t settings;
    wm_ime_t ime;
    wm_lock_t lock;
    wm_power_t power;
    uint32_t zoom;
    bool meta_down;
    bool meta_alone;
} wm_state_t;

extern wm_state_t g_wm_state;

static inline int32_t wm_max_i32(int32_t a, int32_t b) { return a > b ? a : b; }
static inline int32_t wm_min_i32(int32_t a, int32_t b) { return a < b ? a : b; }
static inline uint32_t wm_min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static inline uint32_t wm_max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }

static inline uint32_t wm_pill_radius(uint32_t w, uint32_t h) { return wm_min_u32(w, h) / 2u; }

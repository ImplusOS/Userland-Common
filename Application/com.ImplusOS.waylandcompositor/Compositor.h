#pragma once

#include "Keymap.h"

#include <stdint.h>
#include <stdbool.h>

#include "Window.h"

#define WLC_MAX_CLIENTS   4u
#define WLC_MAX_ID        0x4000u
#define WLC_MAX_WINDOWS   32u
#define WLC_RX_CAP        (128u * 1024u)
#define WLC_TX_CAP        (16u * 1024u)
#define WLC_MAX_RX_FDS    16u
#define WLC_MIME_MAX      32u
#define WLC_DRAG_MIME_MAX 128u
#define WLC_DRAG_LIST_MAX 4096u

enum {
    O_NONE = 0, O_DISPLAY, O_REGISTRY, O_CALLBACK, O_COMPOSITOR, O_SHM,
    O_SHM_POOL, O_BUFFER, O_SURFACE, O_REGION, O_XDG_WM_BASE, O_XDG_SURFACE,
    O_XDG_TOPLEVEL, O_XDG_POPUP, O_POSITIONER, O_SEAT, O_POINTER, O_KEYBOARD,
    O_OUTPUT, O_SUBCOMPOSITOR, O_SUBSURFACE, O_DDM, O_DATA_DEVICE,
    O_DATA_SOURCE
};

typedef struct {
    uint8_t  type;

    int32_t  pool_index;

    int32_t  b_pool;
    uint32_t b_off, b_w, b_h, b_stride, b_fmt;

    uint32_t s_pending_buf, s_current_buf, s_frame_cb, s_xdg;
    int32_t  s_window;
    int32_t  s_dx, s_dy;
    uint32_t s_pending_scale, s_scale;

    uint32_t x_surface, x_role;

    uint32_t r_xdg;

    int32_t  p_ax, p_ay, p_ox, p_oy;
    uint32_t p_aw, p_ah, p_w, p_h;
    uint32_t p_anchor, p_gravity;

    char     d_mime[WLC_MIME_MAX];
    bool     d_png;
    char    *d_list;
    uint32_t d_list_size, d_actions;
} wlc_obj_t;

typedef struct wlc_client {
    int32_t    fd;
    wlc_obj_t *obj;
    uint8_t   *rx;
    uint32_t   rxlen;
    int32_t    rx_fds[WLC_MAX_RX_FDS];
    uint32_t   fd_head, fd_tail;

    uint32_t   seat_version;
    uint32_t   pointer;
    uint32_t   keyboard;
    uint32_t   output;
    uint32_t   data_device;
    uint32_t   ddm_version;
    uint32_t   offer;
    uint32_t   source;
    uint64_t   offer_serial;
    uint32_t   offers_made;
    char      *taken_text;
    size_t     taken_text_size;
    char      *taken_png;
    size_t     taken_png_size;
    bool       keymap_sent;
    uint32_t   keymap_generation;
    bool       broken;
} wlc_client_t;

typedef struct {
    bool          used;
    bool          mapped;
    bool          popup;
    wlc_client_t *client;
    uint32_t      surface;
    uint32_t      xdg_surface;
    uint32_t      role;
    uint32_t      parent_surface;
    int32_t       x, y;
    uint32_t      w, h;
    uint32_t      buffer_w, buffer_h;
    char          title[96];

    uint32_t     *pixels;
    uint32_t      pix_cap;
} wlc_window_t;

typedef enum {
    WLC_GRAB_NONE = 0,
    WLC_GRAB_MOVE,
    WLC_GRAB_RESIZE
} wlc_grab_kind_t;

#define WLC_EDGE_TOP     1u
#define WLC_EDGE_BOTTOM  2u
#define WLC_EDGE_LEFT    4u
#define WLC_EDGE_RIGHT   8u

typedef struct {
    uint32_t   *canvas;
    uint32_t    w, h;
    uint32_t    panel_w, panel_h;
    uint32_t    scale;
    bool        hosted;
    window_id_t win;
    uint32_t   *fb;
    uint32_t    fb_stride;
} wlc_output_t;

extern wlc_client_t g_clients[WLC_MAX_CLIENTS];
extern wlc_window_t g_windows[WLC_MAX_WINDOWS];
extern int32_t      g_zorder[WLC_MAX_WINDOWS];
extern uint32_t     g_zcount;
extern wlc_output_t g_out;
extern bool         g_dirty;

uint32_t wlc_now_ms(void);

int32_t wlc_window_alloc(wlc_client_t *c, uint32_t surface, uint32_t xdg_surface);
void    wlc_window_free(int32_t index);
void    wlc_window_raise(int32_t index);
void    wlc_window_place(int32_t index);
int32_t wlc_window_at(int32_t x, int32_t y, int32_t *out_local_x, int32_t *out_local_y);

void    wlc_grab_begin(wlc_grab_kind_t kind, int32_t index, uint32_t edges);

void    wlc_grab_end(void);
bool    wlc_grab_active(void);

bool    wlc_grab_motion(int32_t x, int32_t y);
int32_t wlc_window_focus_candidate(void);
void    wlc_damage_all(void);

uint32_t wlc_output_client_scale(void);
void wlc_output_announce(void);

void wlc_client_init_slots(void);
bool wlc_client_accept(int32_t fd);
void wlc_client_drop(wlc_client_t *c);
bool wlc_client_pump(wlc_client_t *c);
bool wlc_frames_done(void);
bool wlc_clipboard_poll(void);

const wlc_window_t *wlc_drag_picture(void);

void wlc_seat_pointer_motion(int32_t x, int32_t y);
void wlc_seat_pointer_button(uint32_t button, bool pressed);
void wlc_seat_pointer_axis(int32_t steps);
void wlc_seat_pointer_leave_all(void);
void wlc_seat_layout(keymap_layout_t layout);
void wlc_seat_text(const char *text);
void wlc_seat_key(uint16_t evdev_code, bool pressed, uint32_t modifiers);
void wlc_seat_refresh_focus(void);

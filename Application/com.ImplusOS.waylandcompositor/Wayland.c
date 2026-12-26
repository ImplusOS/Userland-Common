#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "Clipboard.h"
#include "Compositor.h"
#include "File.h"
#include "Memory.h"
#include "Process.h"

extern uint64_t syscall1(uint64_t, uint64_t);
extern uint64_t syscall2(uint64_t, uint64_t, uint64_t);
extern uint64_t syscall3(uint64_t, uint64_t, uint64_t, uint64_t);

#define SYS_UNIX_SEND       225
#define SYS_UNIX_SENDMSG    227
#define SYS_UNIX_RECVMSG    228
#define SYS_UNIX_CLOSE      229

struct msghdr_k {
    uint64_t name; uint32_t namelen; uint32_t _p0;
    uint64_t iov;  uint64_t iovlen;
    uint64_t control; uint64_t controllen;
    int32_t flags; uint32_t _p1;
};
struct iovec_k  { uint64_t base; uint64_t len; };
struct cmsghdr_k { uint32_t len; uint32_t _pad; int32_t level; int32_t type; };

static int32_t u_send(int32_t fd, const void *b, uint32_t n)
{
    return (int32_t)syscall3(SYS_UNIX_SEND, (uint64_t)fd,
                             (uint64_t)(uintptr_t)b, n);
}

static int32_t u_send_fd(int32_t fd, const void *b, uint32_t n, int32_t passfd)
{
    struct iovec_k iov = { (uint64_t)(uintptr_t)b, n };
    uint8_t cbuf[sizeof(struct cmsghdr_k) + sizeof(int32_t)];
    struct cmsghdr_k *c = (struct cmsghdr_k *)cbuf;
    struct msghdr_k msg;

    c->len = (uint32_t)sizeof(cbuf);
    c->_pad = 0;
    c->level = 1;
    c->type = 1;
    memcpy(cbuf + sizeof(*c), &passfd, sizeof(passfd));

    memset(&msg, 0, sizeof(msg));
    msg.iov = (uint64_t)(uintptr_t)&iov;
    msg.iovlen = 1;
    msg.control = (uint64_t)(uintptr_t)cbuf;
    msg.controllen = sizeof(cbuf);
    return (int32_t)syscall2(SYS_UNIX_SENDMSG, (uint64_t)fd,
                             (uint64_t)(uintptr_t)&msg);
}

#define WLC_MSG_CAP 512u

typedef struct {
    uint8_t  b[WLC_MSG_CAP];
    uint32_t n;
    bool     overflow;
} wlc_msg_t;

static void w_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t r_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void m_begin(wlc_msg_t *m, uint32_t id, uint16_t op)
{
    m->n = 8;
    m->overflow = false;
    w_u32(m->b, id);
    w_u32(m->b + 4, (uint32_t)op);
}

static void m_u32(wlc_msg_t *m, uint32_t v)
{
    if (m->n + 4u > WLC_MSG_CAP) { m->overflow = true; return; }
    w_u32(m->b + m->n, v);
    m->n += 4u;
}

static void m_i32(wlc_msg_t *m, int32_t v) { m_u32(m, (uint32_t)v); }

static void m_fixed(wlc_msg_t *m, int32_t whole) { m_i32(m, whole * 256); }

static void m_str(wlc_msg_t *m, const char *s)
{
    uint32_t len = (uint32_t)strlen(s) + 1u;
    uint32_t pad = (len + 3u) & ~3u;
    if (m->n + 4u + pad > WLC_MSG_CAP) { m->overflow = true; return; }
    w_u32(m->b + m->n, len);
    m->n += 4u;
    memset(m->b + m->n, 0, pad);
    memcpy(m->b + m->n, s, len - 1u);
    m->n += pad;
}

static void m_array_empty(wlc_msg_t *m) { m_u32(m, 0u); }

#define WLC_SEND_BUDGET_MS 250u

static void send_all(wlc_client_t *c, const uint8_t *b, uint32_t n)
{
    uint32_t off = 0u;
    uint32_t started = wlc_now_ms();
    uint32_t spins = 0u;

    while (off < n) {
        int32_t r = u_send(c->fd, b + off, n - off);
        if (r > 0) { off += (uint32_t)r; continue; }
        if (r != -11) break;
        if (wlc_now_ms() - started > WLC_SEND_BUDGET_MS) break;
        if (++spins < 64u) process_yield(); else sleep_ms(1);
    }
    if (off < n) {
        c->broken = true;
    }
}

static void m_send(wlc_msg_t *m, wlc_client_t *c)
{
    if (m->overflow || !c || c->fd < 0) return;
    w_u32(m->b + 4, (m->n << 16) | r_u32(m->b + 4));
    send_all(c, m->b, m->n);
}

static void m_send_fd(wlc_msg_t *m, wlc_client_t *c, int32_t passfd)
{
    if (m->overflow || !c || c->fd < 0) return;
    w_u32(m->b + 4, (m->n << 16) | r_u32(m->b + 4));
    (void)u_send_fd(c->fd, m->b, m->n, passfd);
}

wlc_client_t g_clients[WLC_MAX_CLIENTS];

static void copies_forget_client(const wlc_client_t *c);
static void offer_clipboard(wlc_client_t *c, uint64_t serial);

static uint32_t g_serial = 1u;
static uint32_t next_serial(void) { return g_serial++; }

static int32_t g_pointer_focus = -1;
static int32_t g_keyboard_focus = -1;

static wlc_obj_t *obj(wlc_client_t *c, uint32_t id)
{
    if (!c || !c->obj || id == 0u || id >= WLC_MAX_ID) return NULL;
    return &c->obj[id];
}

static wlc_obj_t *obj_set(wlc_client_t *c, uint32_t id, uint8_t type)
{
    wlc_obj_t *o = obj(c, id);
    if (!o) return NULL;
    memset(o, 0, sizeof(*o));
    o->type = type;
    o->s_window = -1;
    o->pool_index = -1;
    o->b_pool = -1;
    return o;
}

static void wl_delete_id(wlc_client_t *c, uint32_t id)
{
    wlc_msg_t m;
    m_begin(&m, 1u, 1u);
    m_u32(&m, id);
    m_send(&m, c);
}

static void obj_destroy(wlc_client_t *c, uint32_t id)
{
    wlc_obj_t *o = obj(c, id);
    if (!o || o->type == O_NONE) return;
    memset(o, 0, sizeof(*o));
    wl_delete_id(c, id);
}

#define WLC_MAX_POOLS 64u

typedef struct {
    int32_t       handle;
    uint8_t      *base;
    uint32_t      size;
    uint32_t      refs;
    wlc_client_t *owner;
} wlc_pool_t;

static wlc_pool_t g_pools[WLC_MAX_POOLS];

static int32_t pool_alloc(wlc_client_t *c, int32_t handle, uint8_t *base,
                          uint32_t size)
{
    for (uint32_t i = 0; i < WLC_MAX_POOLS; i++) {
        if (g_pools[i].handle >= 0) continue;
        g_pools[i].handle = handle;
        g_pools[i].base = base;
        g_pools[i].size = size;
        g_pools[i].refs = 1u;
        g_pools[i].owner = c;
        return (int32_t)i;
    }
    return -1;
}

static wlc_pool_t *pool_get(int32_t index)
{
    if (index < 0 || (uint32_t)index >= WLC_MAX_POOLS) return NULL;
    if (g_pools[index].handle < 0) return NULL;
    return &g_pools[index];
}

static void pool_ref(int32_t index)
{
    wlc_pool_t *p = pool_get(index);
    if (p) p->refs++;
}

static void pool_unref(int32_t index)
{
    wlc_pool_t *p = pool_get(index);
    if (!p) return;
    if (p->refs > 0u) p->refs--;
    if (p->refs == 0u) {
        (void)os_shared_memory_unmap(p->handle, p->base);
        memset(p, 0, sizeof(*p));
        p->handle = -1;
    }
}

static void pool_drop_client(wlc_client_t *c)
{
    for (uint32_t i = 0; i < WLC_MAX_POOLS; i++) {
        if (g_pools[i].handle >= 0 && g_pools[i].owner == c) {
            (void)os_shared_memory_unmap(g_pools[i].handle, g_pools[i].base);
            memset(&g_pools[i], 0, sizeof(g_pools[i]));
            g_pools[i].handle = -1;
        }
    }
}

static void pool_init_table(void)
{
    for (uint32_t i = 0; i < WLC_MAX_POOLS; i++) g_pools[i].handle = -1;
}

void wlc_client_init_slots(void)
{
    pool_init_table();
    for (uint32_t i = 0; i < WLC_MAX_CLIENTS; i++) {
        memset(&g_clients[i], 0, sizeof(g_clients[i]));
        g_clients[i].fd = -1;
    }
}

bool wlc_client_accept(int32_t fd)
{
    for (uint32_t i = 0; i < WLC_MAX_CLIENTS; i++) {
        wlc_client_t *c = &g_clients[i];
        if (c->fd >= 0) continue;

        if (!c->obj) c->obj = (wlc_obj_t *)malloc(sizeof(wlc_obj_t) * WLC_MAX_ID);
        if (!c->rx)  c->rx  = (uint8_t *)malloc(WLC_RX_CAP);
        if (!c->obj || !c->rx) {
            (void)syscall1(SYS_UNIX_CLOSE, (uint64_t)fd);
            return false;
        }
        memset(c->obj, 0, sizeof(wlc_obj_t) * WLC_MAX_ID);
        c->fd = fd;
        c->rxlen = 0;
        c->fd_head = c->fd_tail = 0;
        c->seat_version = 0;
        c->pointer = c->keyboard = c->output = 0;
        c->data_device = c->offer = c->source = 0u;
        c->offer_serial = 0u;
        c->keymap_sent = false;
        c->broken = false;
        c->obj[1].type = O_DISPLAY;
        c->obj[1].s_window = -1;
        return true;
    }
    (void)syscall1(SYS_UNIX_CLOSE, (uint64_t)fd);
    return false;
}

void wlc_client_drop(wlc_client_t *c)
{
    if (!c || c->fd < 0) return;

    for (uint32_t i = 0; i < WLC_MAX_WINDOWS; i++) {
        if (g_windows[i].used && g_windows[i].client == c) {
            wlc_window_free((int32_t)i);
        }
    }
    pool_drop_client(c);
    if (c->obj) memset(c->obj, 0, sizeof(wlc_obj_t) * WLC_MAX_ID);
    (void)syscall1(SYS_UNIX_CLOSE, (uint64_t)c->fd);
    c->fd = -1;
    c->rxlen = 0;
    c->fd_head = c->fd_tail = 0;
    c->pointer = c->keyboard = c->output = 0;
    c->data_device = c->offer = c->source = 0u;
    copies_forget_client(c);
    if (g_pointer_focus >= 0 && !g_windows[g_pointer_focus].used) g_pointer_focus = -1;
    if (g_keyboard_focus >= 0 && !g_windows[g_keyboard_focus].used) g_keyboard_focus = -1;
    wlc_damage_all();
}

#define WLC_FIRST_SERVER_ID 0xFF000000u
#define WLC_COPIES_MAX      8u
#define WLC_COPY_WAIT_MS    30000u
#define WLC_CLIPBOARD_MS    200u
#define WLC_FIONBIO         0x5421u
#define WLC_AGAIN           (-11)

typedef struct {
    int32_t       fd;
    bool          to_client;
    wlc_client_t *client;
    char         *text;
    size_t        size;
    size_t        at;
    uint32_t      started_ms;
} wlc_copy_t;

static wlc_copy_t g_copies[WLC_COPIES_MAX];
static uint32_t g_next_offer = WLC_FIRST_SERVER_ID;

static const char *const k_text_mimes[] = {
    "text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "STRING",
};
#define WLC_TEXT_MIMES (sizeof(k_text_mimes) / sizeof(k_text_mimes[0]))

static wlc_copy_t *copy_begin(int32_t fd, bool to_client, wlc_client_t *c)
{
    int32_t on = 1;
    for (uint32_t i = 0u; i < WLC_COPIES_MAX; ++i) {
        wlc_copy_t *copy = &g_copies[i];
        if (copy->client != NULL) continue;
        if (file_ioctl(fd, WLC_FIONBIO, &on) < 0) return NULL;
        memset(copy, 0, sizeof(*copy));
        copy->fd = fd;
        copy->to_client = to_client;
        copy->client = c;
        copy->started_ms = wlc_now_ms();
        return copy;
    }
    return NULL;
}

static void copy_end(wlc_copy_t *copy)
{
    (void)file_close(copy->fd);
    free(copy->text);
    memset(copy, 0, sizeof(*copy));
}

static void copies_forget_client(const wlc_client_t *c)
{
    for (uint32_t i = 0u; i < WLC_COPIES_MAX; ++i) {
        if (g_copies[i].client == c) copy_end(&g_copies[i]);
    }
}

static bool copy_out(wlc_copy_t *copy)
{
    while (copy->at < copy->size) {
        const int64_t n = file_write(copy->fd, copy->text + copy->at, copy->size - copy->at);
        if (n == WLC_AGAIN) return false;
        if (n <= 0) break;
        copy->at += (size_t)n;
    }
    return true;
}

static bool copy_in(wlc_copy_t *copy)
{
    for (;;) {
        if (copy->size - copy->at < 4096u) {
            const size_t next = copy->size + 65536u;
            char *more = next <= CLIPBOARD_MAX + 65536u ? realloc(copy->text, next) : NULL;
            if (more == NULL) return true;
            copy->text = more;
            copy->size = next;
        }
        const int64_t n = file_read(copy->fd, copy->text + copy->at, copy->size - copy->at);
        if (n == WLC_AGAIN) return false;
        if (n > 0) {
            copy->at += (size_t)n;
            continue;
        }
        if (n == 0) {
            const uint64_t serial = clipboard_set_text(copy->text, copy->at);
            if (serial != 0u) copy->client->offer_serial = serial;
        }
        return true;
    }
}

static void cancel_source(wlc_client_t *c)
{
    const wlc_obj_t *o = obj(c, c->source);
    if (o && o->type == O_DATA_SOURCE) {
        wlc_msg_t m;
        m_begin(&m, c->source, 2u);
        m_send(&m, c);
    }
    c->source = 0u;
}

static void offer_clipboard(wlc_client_t *c, uint64_t serial)
{
    if (c == NULL || c->data_device == 0u || serial == 0u || serial == c->offer_serial) return;
    cancel_source(c);
    c->offer_serial = serial;
    c->offer = g_next_offer++;
    wlc_msg_t m;
    m_begin(&m, c->data_device, 0u);
    m_u32(&m, c->offer);
    m_send(&m, c);
    for (uint32_t i = 0u; i < WLC_TEXT_MIMES; ++i) {
        m_begin(&m, c->offer, 0u);
        m_str(&m, k_text_mimes[i]);
        m_send(&m, c);
    }
    m_begin(&m, c->data_device, 5u);
    m_u32(&m, c->offer);
    m_send(&m, c);
}

bool wlc_clipboard_poll(void)
{
    static uint32_t polled_ms;
    const uint32_t now = wlc_now_ms();
    bool any = false;
    for (uint32_t i = 0u; i < WLC_COPIES_MAX; ++i) {
        wlc_copy_t *copy = &g_copies[i];
        if (copy->client == NULL) continue;
        any = true;
        if ((copy->to_client ? copy_out(copy) : copy_in(copy)) ||
            now - copy->started_ms > WLC_COPY_WAIT_MS) copy_end(copy);
    }
    if (now - polled_ms >= WLC_CLIPBOARD_MS) {
        polled_ms = now;
        if (g_keyboard_focus >= 0 && g_windows[g_keyboard_focus].used) {
            offer_clipboard(g_windows[g_keyboard_focus].client, clipboard_serial());
        }
    }
    return any;
}

static bool read_string(const uint8_t *a, uint32_t n, char *out, uint32_t cap)
{
    if (n < 4u) return false;
    const uint32_t size = r_u32(a);
    if (size == 0u || size > n - 4u || size > cap || a[4u + size - 1u] != 0u) return false;
    memcpy(out, a + 4, size);
    return true;
}

static int32_t mime_rank(const char *mime)
{
    for (uint32_t i = 0u; i < WLC_TEXT_MIMES; ++i) {
        if (strcmp(mime, k_text_mimes[i]) == 0) return (int32_t)i;
    }
    return -1;
}

static void req_data_source(wlc_client_t *c, uint32_t id, uint16_t op,
                            const uint8_t *a, uint32_t n)
{
    char mime[WLC_MIME_MAX];
    if (op == 1u) {
        if (c->source == id) c->source = 0u;
        obj_destroy(c, id);
        return;
    }
    if (op != 0u || !read_string(a, n, mime, sizeof(mime))) return;
    wlc_obj_t *o = obj(c, id);
    const int32_t rank = mime_rank(mime);
    const int32_t before = mime_rank(o->d_mime);
    if (rank >= 0 && (before < 0 || rank < before)) {
        snprintf(o->d_mime, sizeof(o->d_mime), "%s", mime);
    }
}

static void take_selection(wlc_client_t *c, uint32_t source)
{
    const wlc_obj_t *o = obj(c, source);
    int32_t ends[2] = {-1, -1};
    if (!o || o->type != O_DATA_SOURCE || o->d_mime[0] == '\0' || file_pipe(ends) != 0) return;
    if (c->source != source) cancel_source(c);
    c->source = source;
    wlc_msg_t m;
    m_begin(&m, source, 1u);
    m_str(&m, o->d_mime);
    m_send_fd(&m, c, ends[1]);
    (void)file_close(ends[1]);
    if (copy_begin(ends[0], false, c) == NULL) (void)file_close(ends[0]);
}

static void req_data_device(wlc_client_t *c, uint32_t id, uint16_t op,
                            const uint8_t *a, uint32_t n)
{
    if (op == 2u) {
        if (c->data_device == id) c->data_device = 0u;
        obj_destroy(c, id);
    } else if (op == 1u && n >= 4u && r_u32(a) != 0u) {
        take_selection(c, r_u32(a));
    }
}

static int32_t take_passed_fd(wlc_client_t *c)
{
    if (c->fd_tail == c->fd_head) return -1;
    const int32_t fd = c->rx_fds[c->fd_tail];
    c->fd_tail = (c->fd_tail + 1u) % WLC_MAX_RX_FDS;
    return fd;
}

static void req_offer(wlc_client_t *c, uint16_t op)
{
    if (op != 1u) return;
    const int32_t fd = take_passed_fd(c);
    if (fd < 0) return;
    wlc_copy_t *copy = copy_begin(fd, true, c);
    if (copy == NULL) {
        (void)file_close(fd);
        return;
    }
    copy->text = clipboard_get_text(&copy->size);
    if (copy->text == NULL) copy->size = 0u;
}

struct global { uint32_t name; const char *iface; uint32_t version; };

static const struct global G[] = {
    { 1, "wl_compositor",           4 },
    { 2, "wl_shm",                  1 },
    { 3, "wl_subcompositor",        1 },
    { 4, "xdg_wm_base",             3 },
    { 5, "wl_seat",                 5 },
    { 6, "wl_output",               3 },
    { 7, "wl_data_device_manager",  3 },
};
#define NGLOBAL (sizeof(G) / sizeof(G[0]))

static void send_shm_formats(wlc_client_t *c, uint32_t shm)
{
    wlc_msg_t m;
    m_begin(&m, shm, 0u); m_u32(&m, 0u); m_send(&m, c);
    m_begin(&m, shm, 0u); m_u32(&m, 1u); m_send(&m, c);
}

static void send_output_info(wlc_client_t *c, uint32_t out)
{
    wlc_msg_t m;

    m_begin(&m, out, 0u);
    m_i32(&m, 0); m_i32(&m, 0);
    m_i32(&m, (int32_t)(g_out.w / 4u));
    m_i32(&m, (int32_t)(g_out.h / 4u));
    m_i32(&m, 0);
    m_str(&m, "ImplusOS");
    m_str(&m, "Wayland");
    m_i32(&m, 0);
    m_send(&m, c);

    m_begin(&m, out, 1u);
    m_u32(&m, 0x3u);
    m_i32(&m, (int32_t)g_out.w);
    m_i32(&m, (int32_t)g_out.h);
    m_i32(&m, 60000);
    m_send(&m, c);

    m_begin(&m, out, 3u); m_i32(&m, 1); m_send(&m, c);
    m_begin(&m, out, 2u); m_send(&m, c);
}

#define TEXT_KEYS           48u
#define TEXT_KEY_EVDEV_BASE 600u
#define KEYMAP_BYTES_MAX    8192u

static uint32_t g_text_keys[TEXT_KEYS];
static uint32_t g_text_key_next;
static keymap_layout_t g_layout;
static int32_t g_keymap_shm = -1;
static void *g_keymap_text;
static uint32_t g_keymap_size;
static uint32_t g_keymap_generation = 1u;

static uint32_t keymap_write(char *out, uint32_t cap)
{
    uint32_t n = (uint32_t)snprintf(out, cap,
        "xkb_keymap {\n"
        "  xkb_keycodes { include \"evdev+aliases(qwerty)\"\n"
        "    maximum = %u;\n", TEXT_KEY_EVDEV_BASE + TEXT_KEYS + 8u);
    for (uint32_t i = 0u; i < TEXT_KEYS; ++i) {
        n += (uint32_t)snprintf(out + n, cap - n, "    <IM%02u> = %u;\n",
                                i, TEXT_KEY_EVDEV_BASE + i + 8u);
    }
    n += (uint32_t)snprintf(out + n, cap - n,
        "  };\n"
        "  xkb_types { include \"complete\" };\n"
        "  xkb_compatibility { include \"complete\" };\n"
        "  xkb_symbols { include \"%s\"\n", keymap_xkb_symbols(g_layout));
    for (uint32_t i = 0u; i < TEXT_KEYS; ++i) {
        if (g_text_keys[i] == 0u) continue;
        n += (uint32_t)snprintf(out + n, cap - n, "    key <IM%02u> { [ 0x%x ] };\n",
                                i, (unsigned)keymap_keysym(g_text_keys[i]));
    }
    n += (uint32_t)snprintf(out + n, cap - n, "  };\n};\n");
    return n + 1u;
}

static bool keymap_prepare(void)
{
    if (g_keymap_shm >= 0) return true;
    const int32_t h = os_shared_memory_create(KEYMAP_BYTES_MAX);
    if (h < 0) return false;
    char *p = (char *)os_shared_memory_map(h);
    if (!p) return false;
    g_keymap_size = keymap_write(p, KEYMAP_BYTES_MAX);
    g_keymap_shm = h;
    g_keymap_text = p;
    return true;
}

static void keymap_changed(void)
{
    if (g_keymap_shm >= 0) {
        (void)os_shared_memory_unmap(g_keymap_shm, g_keymap_text);
        (void)os_shared_memory_close(g_keymap_shm);
    }
    g_keymap_shm = -1;
    ++g_keymap_generation;
}

static void send_keymap(wlc_client_t *c, uint32_t kbd)
{
    if (!keymap_prepare()) return;
    const uint32_t size = g_keymap_size;

    int32_t fd = os_memfd_from_shm(g_keymap_shm);
    if (fd < 0) return;

    wlc_msg_t m;
    m_begin(&m, kbd, 0u);
    m_u32(&m, 1u);
    m_u32(&m, size);
    m_send_fd(&m, c, fd);

    (void)file_close(fd);
    c->keymap_sent = true;
    c->keymap_generation = g_keymap_generation;

    m_begin(&m, kbd, 5u);
    m_i32(&m, 25);
    m_i32(&m, 400);
    m_send(&m, c);
}

static void send_pointer_frame(wlc_client_t *c)
{
    if (!c || !c->pointer || c->seat_version < 5u) return;
    wlc_msg_t m;
    m_begin(&m, c->pointer, 5u);
    m_send(&m, c);
}

static void pointer_leave(int32_t index)
{
    if (index < 0 || !g_windows[index].used) return;
    wlc_client_t *c = g_windows[index].client;
    if (!c || !c->pointer) return;
    wlc_msg_t m;
    m_begin(&m, c->pointer, 1u);
    m_u32(&m, next_serial());
    m_u32(&m, g_windows[index].surface);
    m_send(&m, c);
    send_pointer_frame(c);
}

static void pointer_enter(int32_t index, int32_t lx, int32_t ly)
{
    if (index < 0 || !g_windows[index].used) return;
    wlc_client_t *c = g_windows[index].client;
    if (!c || !c->pointer) return;
    wlc_msg_t m;
    m_begin(&m, c->pointer, 0u);
    m_u32(&m, next_serial());
    m_u32(&m, g_windows[index].surface);
    m_fixed(&m, lx);
    m_fixed(&m, ly);
    m_send(&m, c);
    send_pointer_frame(c);
}

static void keyboard_leave(int32_t index)
{
    if (index < 0 || !g_windows[index].used) return;
    wlc_client_t *c = g_windows[index].client;
    if (!c || !c->keyboard) return;
    wlc_msg_t m;
    m_begin(&m, c->keyboard, 2u);
    m_u32(&m, next_serial());
    m_u32(&m, g_windows[index].surface);
    m_send(&m, c);
}

static void keyboard_enter(int32_t index)
{
    if (index < 0 || !g_windows[index].used) return;
    wlc_client_t *c = g_windows[index].client;
    if (!c || !c->keyboard) return;
    wlc_msg_t m;
    m_begin(&m, c->keyboard, 1u);
    m_u32(&m, next_serial());
    m_u32(&m, g_windows[index].surface);
    m_array_empty(&m);
    m_send(&m, c);
}

void wlc_seat_refresh_focus(void)
{
    int32_t want = wlc_window_focus_candidate();
    if (want == g_keyboard_focus) return;
    keyboard_leave(g_keyboard_focus);
    g_keyboard_focus = want;
    if (want >= 0) offer_clipboard(g_windows[want].client, clipboard_serial());
    keyboard_enter(g_keyboard_focus);
}

void wlc_seat_pointer_leave_all(void)
{
    pointer_leave(g_pointer_focus);
    g_pointer_focus = -1;
}

void wlc_seat_pointer_motion(int32_t x, int32_t y)
{

    if (wlc_grab_motion(x, y)) return;

    int32_t lx = 0, ly = 0;
    int32_t index = wlc_window_at(x, y, &lx, &ly);

    if (index != g_pointer_focus) {
        pointer_leave(g_pointer_focus);
        g_pointer_focus = index;
        pointer_enter(index, lx, ly);
        return;
    }
    if (index < 0) return;

    wlc_client_t *c = g_windows[index].client;
    if (!c || !c->pointer) return;
    wlc_msg_t m;
    m_begin(&m, c->pointer, 2u);
    m_u32(&m, wlc_now_ms());
    m_fixed(&m, lx);
    m_fixed(&m, ly);
    m_send(&m, c);
    send_pointer_frame(c);
}

void wlc_seat_pointer_button(uint32_t button, bool pressed)
{

    if (!pressed && wlc_grab_active()) {
        wlc_grab_end();
        wlc_seat_refresh_focus();
        return;
    }
    if (wlc_grab_active()) return;

    if (g_pointer_focus < 0 || !g_windows[g_pointer_focus].used) return;

    if (pressed && !g_windows[g_pointer_focus].popup) {
        wlc_window_raise(g_pointer_focus);
        wlc_seat_refresh_focus();
    }

    wlc_client_t *c = g_windows[g_pointer_focus].client;
    if (!c || !c->pointer) return;
    wlc_msg_t m;
    m_begin(&m, c->pointer, 3u);
    m_u32(&m, next_serial());
    m_u32(&m, wlc_now_ms());
    m_u32(&m, button);
    m_u32(&m, pressed ? 1u : 0u);
    m_send(&m, c);
    send_pointer_frame(c);
}

void wlc_seat_pointer_axis(int32_t steps)
{
    if (steps == 0 || g_pointer_focus < 0) return;
    if (!g_windows[g_pointer_focus].used) return;
    wlc_client_t *c = g_windows[g_pointer_focus].client;
    if (!c || !c->pointer) return;
    wlc_msg_t m;
    m_begin(&m, c->pointer, 4u);
    m_u32(&m, wlc_now_ms());
    m_u32(&m, 0u);
    m_fixed(&m, steps * 10);
    m_send(&m, c);
    send_pointer_frame(c);
}

#define XKB_MOD_SHIFT   (1u << 0)
#define XKB_MOD_LOCK    (1u << 1)
#define XKB_MOD_CONTROL (1u << 2)
#define XKB_MOD_MOD1    (1u << 3)

void wlc_seat_layout(keymap_layout_t layout)
{
    if (g_layout == layout) return;
    g_layout = layout;
    keymap_changed();
}

void wlc_seat_text(const char *text)
{
    while (*text != '\0') {
        uint16_t keys[TEXT_KEYS / 2u];
        uint32_t count = 0u;
        bool changed = false;
        while (*text != '\0' && count < TEXT_KEYS / 2u) {
            const uint32_t codepoint = keymap_next_codepoint(&text);
            uint32_t slot = 0u;
            while (slot < TEXT_KEYS && g_text_keys[slot] != codepoint) ++slot;
            if (slot == TEXT_KEYS) {
                slot = g_text_key_next;
                g_text_key_next = (g_text_key_next + 1u) % TEXT_KEYS;
                g_text_keys[slot] = codepoint;
                changed = true;
            }
            keys[count++] = (uint16_t)(TEXT_KEY_EVDEV_BASE + slot);
        }
        if (changed) keymap_changed();
        for (uint32_t i = 0u; i < count; ++i) {
            wlc_seat_key(keys[i], true, 0u);
            wlc_seat_key(keys[i], false, 0u);
        }
    }
}

void wlc_seat_key(uint16_t evdev_code, bool pressed, uint32_t modifiers)
{
    if (g_keyboard_focus < 0 || !g_windows[g_keyboard_focus].used) return;
    wlc_client_t *c = g_windows[g_keyboard_focus].client;
    if (!c || !c->keyboard) return;
    if (c->keymap_generation != g_keymap_generation) send_keymap(c, c->keyboard);

    uint32_t depressed = 0u;
    if (modifiers & INPUT_KBD_MOD_SHIFT) depressed |= XKB_MOD_SHIFT;
    if (modifiers & INPUT_KBD_MOD_CTRL)  depressed |= XKB_MOD_CONTROL;
    if (modifiers & INPUT_KBD_MOD_ALT)   depressed |= XKB_MOD_MOD1;
    uint32_t locked = (modifiers & INPUT_KBD_MOD_CAPS) ? XKB_MOD_LOCK : 0u;

    wlc_msg_t m;
    m_begin(&m, c->keyboard, 4u);
    m_u32(&m, next_serial());
    m_u32(&m, depressed);
    m_u32(&m, 0u);
    m_u32(&m, locked);
    m_u32(&m, 0u);
    m_send(&m, c);

    m_begin(&m, c->keyboard, 3u);
    m_u32(&m, next_serial());
    m_u32(&m, wlc_now_ms());
    m_u32(&m, evdev_code);
    m_u32(&m, pressed ? 1u : 0u);
    m_send(&m, c);
}

static bool copy_buffer_to_window(wlc_client_t *c, wlc_window_t *win,
                                  uint32_t bufid)
{
    wlc_obj_t *b = obj(c, bufid);
    if (!b || b->type != O_BUFFER || b->b_w == 0u || b->b_h == 0u) return false;
    wlc_pool_t *pool = pool_get(b->b_pool);
    if (!pool || !pool->base) return false;
    if ((uint64_t)b->b_off + (uint64_t)b->b_stride * b->b_h > pool->size) {
        return false;
    }

    uint64_t needed = (uint64_t)b->b_w * (uint64_t)b->b_h;
    if (needed > 64u * 1024u * 1024u) return false;
    if (win->pix_cap < needed) {
        uint32_t *p = (uint32_t *)malloc((size_t)needed * sizeof(uint32_t));
        if (!p) return false;
        free(win->pixels);
        win->pixels = p;
        win->pix_cap = (uint32_t)needed;
    }

    const uint8_t *src = pool->base + b->b_off;
    bool opaque = (b->b_fmt == 1u);
    for (uint32_t y = 0; y < b->b_h; y++) {
        const uint32_t *s = (const uint32_t *)(src + (size_t)y * b->b_stride);
        uint32_t *d = win->pixels + (size_t)y * b->b_w;
        if (opaque) {
            for (uint32_t x = 0; x < b->b_w; x++) d[x] = s[x] | 0xff000000u;
        } else {
            memcpy(d, s, (size_t)b->b_w * sizeof(uint32_t));
        }
    }
    win->w = b->b_w;
    win->h = b->b_h;
    return true;
}

static void req_display(wlc_client_t *c, uint16_t op, const uint8_t *a, uint32_t n)
{
    if (op == 0u) {
        if (n < 4u) return;
        uint32_t cb = r_u32(a);
        wlc_msg_t m;
        m_begin(&m, cb, 0u);
        m_u32(&m, next_serial());
        m_send(&m, c);
        wl_delete_id(c, cb);
    } else if (op == 1u) {
        if (n < 4u) return;
        uint32_t reg = r_u32(a);
        obj_set(c, reg, O_REGISTRY);
        for (uint32_t i = 0; i < NGLOBAL; i++) {
            wlc_msg_t m;
            m_begin(&m, reg, 0u);
            m_u32(&m, G[i].name);
            m_str(&m, G[i].iface);
            m_u32(&m, G[i].version);
            m_send(&m, c);
        }
    }
}

static void req_registry(wlc_client_t *c, uint16_t op, const uint8_t *a, uint32_t n)
{
    if (op != 0u || n < 16u) return;
    uint32_t ilen = r_u32(a + 4);
    uint32_t ipad = (ilen + 3u) & ~3u;
    if (8u + ipad + 8u > n || ilen == 0u) return;
    const char *iface = (const char *)(a + 8);
    if (iface[ilen - 1u] != '\0') return;
    uint32_t version = r_u32(a + 8 + ipad);
    uint32_t newid = r_u32(a + 8 + ipad + 4);

    if (!strcmp(iface, "wl_compositor")) {
        obj_set(c, newid, O_COMPOSITOR);
    } else if (!strcmp(iface, "wl_shm")) {
        obj_set(c, newid, O_SHM);
        send_shm_formats(c, newid);
    } else if (!strcmp(iface, "wl_subcompositor")) {
        obj_set(c, newid, O_SUBCOMPOSITOR);
    } else if (!strcmp(iface, "xdg_wm_base")) {
        obj_set(c, newid, O_XDG_WM_BASE);
    } else if (!strcmp(iface, "wl_seat")) {
        obj_set(c, newid, O_SEAT);
        c->seat_version = version;
        wlc_msg_t m;
        m_begin(&m, newid, 0u);
        m_u32(&m, 1u | 2u);
        m_send(&m, c);
        m_begin(&m, newid, 1u);
        m_str(&m, "seat0");
        m_send(&m, c);
    } else if (!strcmp(iface, "wl_output")) {
        obj_set(c, newid, O_OUTPUT);
        c->output = newid;
        send_output_info(c, newid);
    } else if (!strcmp(iface, "wl_data_device_manager")) {
        obj_set(c, newid, O_DDM);
    } else {
        return;
    }
}

static void req_compositor(wlc_client_t *c, uint16_t op, const uint8_t *a, uint32_t n)
{
    if (n < 4u) return;
    uint32_t nid = r_u32(a);
    if (op == 0u)      obj_set(c, nid, O_SURFACE);
    else if (op == 1u) obj_set(c, nid, O_REGION);
}

static void req_shm(wlc_client_t *c, uint16_t op, const uint8_t *a, uint32_t n)
{

    if (op != 0u || n < 8u) return;
    uint32_t nid = r_u32(a);
    uint32_t size = r_u32(a + 4);

    const int32_t fd = take_passed_fd(c);

    wlc_obj_t *o = obj_set(c, nid, O_SHM_POOL);
    if (!o) return;
    if (fd < 0) return;

    int32_t h = os_memfd_shm_handle(fd);
    uint8_t *base = (h >= 0) ? (uint8_t *)os_shared_memory_map(h) : NULL;

    (void)file_close(fd);

    if (h < 0) return;
    if (!base) return;

    o->pool_index = pool_alloc(c, h, base, size);
    if (o->pool_index < 0) {
        (void)os_shared_memory_unmap(h, base);
    }
}

static void req_shm_pool(wlc_client_t *c, uint32_t id, uint16_t op,
                         const uint8_t *a, uint32_t n)
{
    if (op == 0u) {
        if (n < 24u) return;
        wlc_obj_t *pool = obj(c, id);
        uint32_t nid = r_u32(a);
        wlc_obj_t *b = obj_set(c, nid, O_BUFFER);
        if (!b || !pool) return;
        b->b_pool   = pool->pool_index;
        b->b_off    = r_u32(a + 4);
        b->b_w      = r_u32(a + 8);
        b->b_h      = r_u32(a + 12);
        b->b_stride = r_u32(a + 16);
        b->b_fmt    = r_u32(a + 20);
        pool_ref(b->b_pool);
    } else if (op == 1u) {
        wlc_obj_t *o = obj(c, id);
        if (o) pool_unref(o->pool_index);
        obj_destroy(c, id);
    } else if (op == 2u && n >= 4u) {

        wlc_obj_t *o = obj(c, id);
        wlc_pool_t *pool = o ? pool_get(o->pool_index) : NULL;
        uint32_t want = r_u32(a);
        if (pool != NULL && want > pool->size) {
            uint32_t capacity = os_shared_memory_size(pool->handle);
            if (want <= capacity) pool->size = want;
        }
    }
}

static void req_surface(wlc_client_t *c, uint32_t id, uint16_t op,
                        const uint8_t *a, uint32_t n)
{
    wlc_obj_t *s = obj(c, id);
    if (!s) return;

    switch (op) {
    case 0:
        if (s->s_window >= 0) wlc_window_free(s->s_window);
        obj_destroy(c, id);
        break;

    case 1:
        if (n >= 4u) s->s_pending_buf = r_u32(a);
        break;

    case 3: {
        if (n < 4u) return;
        uint32_t cb = r_u32(a);

        if (s->s_frame_cb) {
            wlc_msg_t m;
            m_begin(&m, s->s_frame_cb, 0u);
            m_u32(&m, wlc_now_ms());
            m_send(&m, c);
            wl_delete_id(c, s->s_frame_cb);
        }
        s->s_frame_cb = cb;
        break;
    }

    case 6: {
        int32_t index = s->s_window;
        if (s->s_pending_buf) {
            s->s_current_buf = s->s_pending_buf;
            s->s_pending_buf = 0u;

            if (index >= 0 && g_windows[index].used &&
                copy_buffer_to_window(c, &g_windows[index], s->s_current_buf)) {
                if (!g_windows[index].mapped) {
                    g_windows[index].mapped = true;
                    wlc_window_place(index);
                    wlc_window_raise(index);
                    wlc_seat_refresh_focus();

                    if (c->output) {
                        wlc_msg_t em;
                        m_begin(&em, id, 0u);
                        m_u32(&em, c->output);
                        m_send(&em, c);
                    }
                }
                g_dirty = true;
            }

            wlc_msg_t m;
            m_begin(&m, s->s_current_buf, 0u);
            m_send(&m, c);
        }

        if (s->s_frame_cb && (index < 0 || !g_windows[index].used)) {
            wlc_msg_t m;
            m_begin(&m, s->s_frame_cb, 0u);
            m_u32(&m, wlc_now_ms());
            m_send(&m, c);
            wl_delete_id(c, s->s_frame_cb);
            s->s_frame_cb = 0u;
        }
        break;
    }

    default:

        break;
    }
}

static void req_xdg_wm_base(wlc_client_t *c, uint32_t id, uint16_t op,
                            const uint8_t *a, uint32_t n)
{
    switch (op) {
    case 0:
        obj_destroy(c, id);
        break;
    case 1:
        if (n >= 4u) obj_set(c, r_u32(a), O_POSITIONER);
        break;
    case 2: {
        if (n < 8u) return;
        uint32_t nid = r_u32(a), surf = r_u32(a + 4);
        wlc_obj_t *xs = obj_set(c, nid, O_XDG_SURFACE);
        wlc_obj_t *s = obj(c, surf);
        if (!xs || !s || s->type != O_SURFACE) return;
        xs->x_surface = surf;
        s->s_xdg = nid;
        break;
    }
    default:
        break;
    }
}

static void send_xdg_configure(wlc_client_t *c, uint32_t xdg_surface)
{
    wlc_msg_t m;
    m_begin(&m, xdg_surface, 0u);
    m_u32(&m, next_serial());
    m_send(&m, c);
}

static void place_popup(wlc_client_t *c, int32_t index, uint32_t positioner)
{
    wlc_obj_t *p = obj(c, positioner);
    wlc_window_t *w = &g_windows[index];
    int32_t px = 0, py = 0;

    for (uint32_t i = 0; i < WLC_MAX_WINDOWS; i++) {
        if (g_windows[i].used && g_windows[i].surface == w->parent_surface &&
            g_windows[i].client == c) {
            px = g_windows[i].x;
            py = g_windows[i].y;
            break;
        }
    }

    int32_t rx = 0, ry = 0;
    uint32_t rw = 0, rh = 0;
    if (p && p->type == O_POSITIONER) {
        rx = p->p_ax + p->p_ox;
        ry = p->p_ay + (int32_t)p->p_ah + p->p_oy;
        rw = p->p_w;
        rh = p->p_h;
    }

    w->x = px + rx;
    w->y = py + ry;
    if (rw) w->w = rw;
    if (rh) w->h = rh;

    if (w->w && w->x + (int32_t)w->w > (int32_t)g_out.w)
        w->x = (int32_t)g_out.w - (int32_t)w->w;
    if (w->h && w->y + (int32_t)w->h > (int32_t)g_out.h)
        w->y = (int32_t)g_out.h - (int32_t)w->h;
    if (w->x < 0) w->x = 0;
    if (w->y < 0) w->y = 0;

    wlc_msg_t m;
    m_begin(&m, w->role, 0u);
    m_i32(&m, rx);
    m_i32(&m, ry);
    m_i32(&m, (int32_t)(rw ? rw : 1u));
    m_i32(&m, (int32_t)(rh ? rh : 1u));
    m_send(&m, c);
}

static void req_xdg_surface(wlc_client_t *c, uint32_t id, uint16_t op,
                            const uint8_t *a, uint32_t n)
{
    wlc_obj_t *xs = obj(c, id);
    if (!xs) return;

    switch (op) {
    case 0:
        obj_destroy(c, id);
        break;

    case 1: {
        if (n < 4u) return;
        uint32_t nid = r_u32(a);
        wlc_obj_t *t = obj_set(c, nid, O_XDG_TOPLEVEL);
        if (!t) return;
        t->r_xdg = id;
        xs->x_role = nid;

        int32_t index = wlc_window_alloc(c, xs->x_surface, id);
        if (index < 0) return;
        g_windows[index].role = nid;
        g_windows[index].popup = false;
        wlc_obj_t *s = obj(c, xs->x_surface);
        if (s) s->s_window = index;

        wlc_msg_t m;
        m_begin(&m, nid, 0u);
        m_i32(&m, 0);
        m_i32(&m, 0);
        m_array_empty(&m);
        m_send(&m, c);
        send_xdg_configure(c, id);
        break;
    }

    case 2: {
        if (n < 12u) return;
        uint32_t nid = r_u32(a);
        uint32_t parent_xdg = r_u32(a + 4);
        uint32_t positioner = r_u32(a + 8);
        wlc_obj_t *pobj = obj_set(c, nid, O_XDG_POPUP);
        if (!pobj) return;
        pobj->r_xdg = id;
        xs->x_role = nid;

        int32_t index = wlc_window_alloc(c, xs->x_surface, id);
        if (index < 0) return;
        g_windows[index].role = nid;
        g_windows[index].popup = true;
        wlc_obj_t *parent = obj(c, parent_xdg);
        g_windows[index].parent_surface =
            (parent && parent->type == O_XDG_SURFACE) ? parent->x_surface : 0u;
        wlc_obj_t *s = obj(c, xs->x_surface);
        if (s) s->s_window = index;

        place_popup(c, index, positioner);
        send_xdg_configure(c, id);
        break;
    }

    default:
        break;
    }
}

static void req_xdg_toplevel(wlc_client_t *c, uint32_t id, uint16_t op,
                             const uint8_t *a, uint32_t n)
{
    (void)a; (void)n;
    wlc_obj_t *t = obj(c, id);
    if (!t) return;

    int32_t index = -1;
    {
        wlc_obj_t *xs = obj(c, t->r_xdg);
        wlc_obj_t *s = xs ? obj(c, xs->x_surface) : NULL;
        if (s) index = s->s_window;
    }

    switch (op) {
    case 0:
        if (index >= 0) {
            wlc_obj_t *xs = obj(c, t->r_xdg);
            wlc_obj_t *s = xs ? obj(c, xs->x_surface) : NULL;
            wlc_window_free(index);
            if (s) s->s_window = -1;
        }
        obj_destroy(c, id);
        break;

    case 2: {
        if (index < 0 || n < 4u) break;
        uint32_t len = r_u32(a);
        if (len == 0u || len > n - 4u) break;
        if (len > sizeof(g_windows[index].title))
            len = (uint32_t)sizeof(g_windows[index].title);
        memcpy(g_windows[index].title, a + 4, len);
        g_windows[index].title[sizeof(g_windows[index].title) - 1u] = '\0';
        break;
    }

    case 5:
        if (index >= 0) wlc_grab_begin(WLC_GRAB_MOVE, index, 0u);
        break;

    case 6: {
        if (index < 0 || n < 12u) break;
        wlc_grab_begin(WLC_GRAB_RESIZE, index, r_u32(a + 8));
        break;
    }

    default:

        break;
    }
}

void wlc_toplevel_request_size(int32_t index, uint32_t w, uint32_t h)
{
    if (index < 0 || (uint32_t)index >= WLC_MAX_WINDOWS) return;
    wlc_window_t *win = &g_windows[index];
    if (!win->used || !win->mapped || win->popup) return;
    wlc_client_t *c = win->client;
    if (!c || c->fd < 0) return;

    wlc_msg_t m;
    m_begin(&m, win->role, 0u);
    m_i32(&m, (int32_t)w);
    m_i32(&m, (int32_t)h);
    m_array_empty(&m);
    m_send(&m, c);
    send_xdg_configure(c, win->xdg_surface);
}

static void req_xdg_popup(wlc_client_t *c, uint32_t id, uint16_t op,
                          const uint8_t *a, uint32_t n)
{
    (void)a; (void)n;
    wlc_obj_t *p = obj(c, id);
    if (!p) return;

    if (op == 0u) {
        wlc_obj_t *xs = obj(c, p->r_xdg);
        if (xs) {
            wlc_obj_t *s = obj(c, xs->x_surface);
            if (s && s->s_window >= 0) {
                wlc_window_free(s->s_window);
                s->s_window = -1;
            }
        }
        obj_destroy(c, id);
    }

}

static void req_positioner(wlc_client_t *c, uint32_t id, uint16_t op,
                           const uint8_t *a, uint32_t n)
{
    wlc_obj_t *p = obj(c, id);
    if (!p) return;

    switch (op) {
    case 0:
        obj_destroy(c, id);
        break;
    case 1:
        if (n >= 8u) { p->p_w = r_u32(a); p->p_h = r_u32(a + 4); }
        break;
    case 2:
        if (n >= 16u) {
            p->p_ax = (int32_t)r_u32(a);
            p->p_ay = (int32_t)r_u32(a + 4);
            p->p_aw = r_u32(a + 8);
            p->p_ah = r_u32(a + 12);
        }
        break;
    case 3:
        if (n >= 4u) p->p_anchor = r_u32(a);
        break;
    case 4:
        if (n >= 4u) p->p_gravity = r_u32(a);
        break;
    case 6:
        if (n >= 8u) {
            p->p_ox = (int32_t)r_u32(a);
            p->p_oy = (int32_t)r_u32(a + 4);
        }
        break;
    default:
        break;
    }
}

static void req_seat(wlc_client_t *c, uint32_t id, uint16_t op,
                     const uint8_t *a, uint32_t n)
{
    if (op == 3u) { obj_destroy(c, id); return; }
    if (n < 4u) return;
    uint32_t nid = r_u32(a);
    if (op == 0u) {
        obj_set(c, nid, O_POINTER);
        c->pointer = nid;
    } else if (op == 1u) {
        obj_set(c, nid, O_KEYBOARD);
        c->keyboard = nid;
        send_keymap(c, nid);

        if (g_keyboard_focus >= 0 && g_windows[g_keyboard_focus].client == c) {
            keyboard_enter(g_keyboard_focus);
        }
    } else if (op == 2u) {
        obj_set(c, nid, O_NONE);
    }
}

static void req_pointer(wlc_client_t *c, uint32_t id, uint16_t op,
                        const uint8_t *a, uint32_t n)
{
    (void)a; (void)n;
    if (op == 1u) {
        if (c->pointer == id) c->pointer = 0u;
        obj_destroy(c, id);
    }

}

static void req_keyboard(wlc_client_t *c, uint32_t id, uint16_t op,
                         const uint8_t *a, uint32_t n)
{
    (void)a; (void)n;
    if (op == 0u) {
        if (c->keyboard == id) c->keyboard = 0u;
        obj_destroy(c, id);
    }
}

static void req_subcompositor(wlc_client_t *c, uint32_t id, uint16_t op,
                              const uint8_t *a, uint32_t n)
{
    if (op == 0u) { obj_destroy(c, id); return; }
    if (op == 1u && n >= 4u) obj_set(c, r_u32(a), O_SUBSURFACE);
}

static void req_ddm(wlc_client_t *c, uint32_t id, uint16_t op,
                    const uint8_t *a, uint32_t n)
{
    (void)id;
    if (n < 4u) return;
    uint32_t nid = r_u32(a);
    if (op == 0u)      obj_set(c, nid, O_DATA_SOURCE);
    else if (op == 1u && obj_set(c, nid, O_DATA_DEVICE)) {
        c->data_device = nid;
        c->offer_serial = 0u;
    }
}

static void dispatch(wlc_client_t *c, uint32_t id, uint16_t op,
                     const uint8_t *args, uint32_t alen)
{
    if (id == 1u) {
        req_display(c, op, args, alen);
        return;
    }

    if (id >= WLC_FIRST_SERVER_ID) {
        req_offer(c, op);
        return;
    }

    wlc_obj_t *o = obj(c, id);
    if (!o || o->type == O_NONE) {
        return;
    }

    switch (o->type) {
    case O_REGISTRY:      req_registry(c, op, args, alen); break;
    case O_COMPOSITOR:    req_compositor(c, op, args, alen); break;
    case O_SHM:           req_shm(c, op, args, alen); break;
    case O_SHM_POOL:      req_shm_pool(c, id, op, args, alen); break;
    case O_BUFFER:
        if (op == 0u) { pool_unref(o->b_pool); obj_destroy(c, id); }
        break;
    case O_REGION:        if (op == 0u) obj_destroy(c, id); break;
    case O_SURFACE:       req_surface(c, id, op, args, alen); break;
    case O_XDG_WM_BASE:   req_xdg_wm_base(c, id, op, args, alen); break;
    case O_XDG_SURFACE:   req_xdg_surface(c, id, op, args, alen); break;
    case O_XDG_TOPLEVEL:  req_xdg_toplevel(c, id, op, args, alen); break;
    case O_XDG_POPUP:     req_xdg_popup(c, id, op, args, alen); break;
    case O_POSITIONER:    req_positioner(c, id, op, args, alen); break;
    case O_SEAT:          req_seat(c, id, op, args, alen); break;
    case O_POINTER:       req_pointer(c, id, op, args, alen); break;
    case O_KEYBOARD:      req_keyboard(c, id, op, args, alen); break;
    case O_OUTPUT:        if (op == 0u) { c->output = 0u; obj_destroy(c, id); } break;
    case O_SUBCOMPOSITOR: req_subcompositor(c, id, op, args, alen); break;
    case O_SUBSURFACE:    if (op == 0u) obj_destroy(c, id); break;
    case O_DDM:           req_ddm(c, id, op, args, alen); break;
    case O_DATA_DEVICE:   req_data_device(c, id, op, args, alen); break;
    case O_DATA_SOURCE:   req_data_source(c, id, op, args, alen); break;
    default: break;
    }
}

bool wlc_frames_done(void)
{
    bool any = false;
    for (uint32_t i = 0; i < WLC_MAX_WINDOWS; i++) {
        wlc_window_t *w = &g_windows[i];
        if (!w->used || !w->client) continue;
        wlc_obj_t *s = obj(w->client, w->surface);
        if (!s || s->type != O_SURFACE || !s->s_frame_cb) continue;
        wlc_msg_t m;
        m_begin(&m, s->s_frame_cb, 0u);
        m_u32(&m, wlc_now_ms());
        m_send(&m, w->client);
        wl_delete_id(w->client, s->s_frame_cb);
        s->s_frame_cb = 0u;
        any = true;
    }
    return any;
}

static int32_t pump_read(wlc_client_t *c)
{
    if (c->rxlen >= WLC_RX_CAP) return -11;

    struct iovec_k iov = { (uint64_t)(uintptr_t)(c->rx + c->rxlen),
                           WLC_RX_CAP - c->rxlen };
    uint8_t cbuf[64];
    struct msghdr_k msg;
    memset(&msg, 0, sizeof(msg));
    msg.iov = (uint64_t)(uintptr_t)&iov;
    msg.iovlen = 1;
    msg.control = (uint64_t)(uintptr_t)cbuf;
    msg.controllen = sizeof(cbuf);

    int64_t r = (int64_t)syscall2(SYS_UNIX_RECVMSG, (uint64_t)c->fd,
                                  (uint64_t)(uintptr_t)&msg);
    if (r <= 0) return (int32_t)r;
    c->rxlen += (uint32_t)r;

    if (msg.controllen >= sizeof(struct cmsghdr_k)) {
        struct cmsghdr_k *cm = (struct cmsghdr_k *)cbuf;
        if (cm->level == 1 && cm->type == 1 &&
            cm->len >= (uint32_t)sizeof(*cm)) {
            uint32_t nf = (cm->len - (uint32_t)sizeof(*cm)) / 4u;
            int32_t *fds = (int32_t *)(cbuf + sizeof(*cm));
            for (uint32_t i = 0; i < nf; i++) {
                uint32_t next = (c->fd_head + 1u) % WLC_MAX_RX_FDS;
                if (next != c->fd_tail) {
                    c->rx_fds[c->fd_head] = fds[i];
                    c->fd_head = next;
                }
            }
        }
    }
    return (int32_t)r;
}

static void process_rx(wlc_client_t *c)
{
    uint32_t off = 0;
    while (c->rxlen - off >= 8u) {
        const uint8_t *m = c->rx + off;
        uint32_t id = r_u32(m);
        uint32_t w1 = r_u32(m + 4);
        uint16_t op = (uint16_t)(w1 & 0xffffu);
        uint32_t size = w1 >> 16;
        if (size < 8u || size > WLC_RX_CAP) {
            wlc_client_drop(c);
            return;
        }
        if (c->rxlen - off < size) break;
        dispatch(c, id, op, m + 8, size - 8u);
        if (c->fd < 0) return;
        off += size;
    }
    if (off > 0u) {
        memmove(c->rx, c->rx + off, c->rxlen - off);
        c->rxlen -= off;
    }
}

bool wlc_client_pump(wlc_client_t *c)
{
    if (!c || c->fd < 0) return false;
    if (c->broken) { wlc_client_drop(c); return true; }

    bool any = false;
    for (uint32_t i = 0u; i < 64u; i++) {
        int32_t r = pump_read(c);
        if (r == 0) { wlc_client_drop(c); return true; }
        if (r < 0) break;
        any = true;
        process_rx(c);
        if (c->fd < 0) return true;
    }
    if (c->broken) { wlc_client_drop(c); return true; }
    return any;
}

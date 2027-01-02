#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <sys/syscalls.h>
#include <sys/hal_syscall.h>
#include "Syscalls.h"
#include "../API/Source/File.h"
#include "../API/Source/WM_Protocol.h"
#include "../API/Source/Process.h"
#include "../API/Source/IPC.h"
#include "../API/Source/Graphics.h"
#include "../API/Source/Input.h"
#include "../API/Source/Window.h"
#include "../API/Source/Serial.h"
#include "../API/Source/SystemInfo.h"
#include "../API/Source/PciNames.h"
#include "../API/Source/Audio.h"
#include "../API/Source/Socket.h"
#include "../API/Source/PnP.h"
#include "../API/Source/WiFi.h"
#include "../API/Source/Network.h"
#include "../API/Source/Firewall.h"
#include "../API/Source/Volume.h"

static uint32_t g_wm_request_id = 0;

static void window_release_backing_store(window_id_t wid);
static int32_t g_cached_wm_pid = -1;

#define MAX_INPUT_QUEUE             64
#define MAX_DEFERRED_IPC_QUEUE      64
#define IPC_DRAIN_MAX               4
#define WM_RPC_TIMEOUT_MS         5000ULL
#define WM_SEND_RETRY_TIMEOUT_MS  1000ULL

static input_keyboard_event_t g_kbd_queue[MAX_INPUT_QUEUE];
static window_id_t g_kbd_wid[MAX_INPUT_QUEUE];
static uint32_t g_kbd_head = 0, g_kbd_tail = 0, g_kbd_count = 0;

static input_mouse_event_t g_mouse_queue[MAX_INPUT_QUEUE];
static window_id_t g_mouse_wid[MAX_INPUT_QUEUE];
static uint32_t g_mouse_head = 0, g_mouse_tail = 0, g_mouse_count = 0;

static ipc_message_t g_deferred_ipc[MAX_DEFERRED_IPC_QUEUE];
static uint32_t g_deferred_head;
static uint32_t g_deferred_tail;
static uint32_t g_deferred_count;

typedef struct {
    window_id_t window_id;
    int32_t handle;
    uint32_t *address;
    uint32_t size_bytes;
} window_backing_mapping_t;

static window_backing_mapping_t g_window_backing_mappings[256];

#define MAX_PENDING_RESIZES 32u
static struct {
    window_id_t window_id;
    uint32_t    width;
    uint32_t    height;
    bool        pending;
} g_resizes[MAX_PENDING_RESIZES];

#define MAX_PENDING_CLOSES 32u
static window_id_t g_close_queue[MAX_PENDING_CLOSES];
static uint32_t g_close_count;

#define MAX_PENDING_TEXTS 16u
static wm_text_input_t g_text_queue[MAX_PENDING_TEXTS];
static uint32_t g_text_head;
static uint32_t g_text_count;
static bool g_settings_changed;

extern uint64_t syscall0(uint64_t num);
extern uint64_t syscall1(uint64_t num, uint64_t arg1);
extern uint64_t syscall2(uint64_t num, uint64_t arg1, uint64_t arg2);
extern uint64_t syscall3(uint64_t num, uint64_t arg1, uint64_t arg2, uint64_t arg3);
extern uint64_t syscall4(uint64_t num, uint64_t arg1, uint64_t arg2, uint64_t arg3, uint64_t arg4);
extern uint64_t syscall5(uint64_t num, uint64_t arg1, uint64_t arg2, uint64_t arg3, uint64_t arg4, uint64_t arg5);

static int32_t os_errno_from_i32_status(int32_t value);

static int32_t ipc_receive_raw(ipc_message_t *out_message)
{
    return os_errno_from_i32_status((int32_t)syscall1(
        SYSCALL_IPC_RECEIVE_MESSAGE, (uint64_t)out_message));
}

static int32_t deferred_ipc_push(const ipc_message_t *message)
{
    if (message == NULL || g_deferred_count >= MAX_DEFERRED_IPC_QUEUE) {
        os_set_errno(message == NULL ? EINVAL : ENOBUFS);
        return -1;
    }
    g_deferred_ipc[g_deferred_head] = *message;
    g_deferred_head = (g_deferred_head + 1u) % MAX_DEFERRED_IPC_QUEUE;
    ++g_deferred_count;
    return 0;
}

static int32_t deferred_ipc_pop(ipc_message_t *out_message)
{
    if (out_message == NULL || g_deferred_count == 0u) return -1;
    *out_message = g_deferred_ipc[g_deferred_tail];
    g_deferred_tail = (g_deferred_tail + 1u) % MAX_DEFERRED_IPC_QUEUE;
    --g_deferred_count;
    return 0;
}

static bool handle_input_message(const ipc_message_t *msg)
{
    if (msg == NULL || msg->size < sizeof(wm_msg_header_t)) return false;
    const wm_msg_header_t *hdr = (const wm_msg_header_t *)msg->data;
    if (hdr->type == WM_KEYBOARD_EVENT) {
        if (msg->size < sizeof(wm_msg_header_t) + sizeof(input_keyboard_event_t))
            return true;
        if (g_kbd_count < MAX_INPUT_QUEUE) {
            memcpy(&g_kbd_queue[g_kbd_head],
                   msg->data + sizeof(wm_msg_header_t),
                   sizeof(input_keyboard_event_t));
            g_kbd_wid[g_kbd_head] = hdr->window_id;
            g_kbd_head = (g_kbd_head + 1u) % MAX_INPUT_QUEUE;
            ++g_kbd_count;
        }
        return true;
    }
    if (hdr->type == WM_MOUSE_EVENT) {
        if (msg->size < sizeof(wm_msg_header_t) + sizeof(input_mouse_event_t))
            return true;
        if (g_mouse_count < MAX_INPUT_QUEUE) {
            memcpy(&g_mouse_queue[g_mouse_head],
                   msg->data + sizeof(wm_msg_header_t),
                   sizeof(input_mouse_event_t));
            g_mouse_wid[g_mouse_head] = hdr->window_id;
            g_mouse_head = (g_mouse_head + 1u) % MAX_INPUT_QUEUE;
            ++g_mouse_count;
        }
        return true;
    }
    if (hdr->type == WM_WINDOW_RESIZED) {
        if (msg->size < sizeof(wm_window_resized_t)) return true;
        const wm_window_resized_t *event =
            (const wm_window_resized_t *)(const void *)msg->data;
        uint32_t slot = MAX_PENDING_RESIZES;
        for (uint32_t i = 0u; i < MAX_PENDING_RESIZES; ++i) {
            if (g_resizes[i].pending &&
                g_resizes[i].window_id == event->header.window_id) {
                slot = i;
                break;
            }
            if (!g_resizes[i].pending && slot == MAX_PENDING_RESIZES) slot = i;
        }
        if (slot < MAX_PENDING_RESIZES) {
            g_resizes[slot].window_id = event->header.window_id;
            g_resizes[slot].width     = event->width;
            g_resizes[slot].height    = event->height;
            g_resizes[slot].pending   = true;
        }
        return true;
    }
    if (hdr->type == WM_CLOSE_REQUESTED) {
        if (g_close_count < MAX_PENDING_CLOSES) {
            g_close_queue[g_close_count++] = hdr->window_id;
        }
        return true;
    }
    if (hdr->type == WM_TEXT_INPUT) {
        if (msg->size >= sizeof(wm_text_input_t) && g_text_count < MAX_PENDING_TEXTS) {
            memcpy(&g_text_queue[(g_text_head + g_text_count) % MAX_PENDING_TEXTS],
                   msg->data, sizeof(wm_text_input_t));
            ++g_text_count;
        }
        return true;
    }
    if (hdr->type == WM_SETTINGS_CHANGED) {
        g_settings_changed = true;
        return true;
    }
    if (hdr->type == WM_WINDOW_DESTROYED) {
        return true;
    }
    return false;
}

static void preserve_unhandled_message(const ipc_message_t *message)
{
    if (!handle_input_message(message)) (void)deferred_ipc_push(message);
}

static bool deadline_expired(uint64_t deadline_ms)
{
    return get_uptime_ms() >= deadline_ms;
}

int os_get_errno(void)
{
    return os_errno;
}

void os_set_errno(int value)
{
    os_errno = (value < 0) ? -value : value;
}

void os_clear_errno(void)
{
    os_errno = 0;
}

int os_status_is_error(int64_t status_code)
{
    return status_code < 0;
}

int os_status_to_errno(int64_t status_code)
{
    if (status_code >= 0) {
        return 0;
    }

    switch (status_code) {
        case OS_STATUS_INVALID_ARG:
            return EINVAL;
        case OS_STATUS_NOT_FOUND:
            return ENOENT;
        case OS_STATUS_ACCESS_DENIED:
            return EACCES;
        case OS_STATUS_LIMIT_REACHED:
            return EMFILE;
        case OS_STATUS_IO_ERROR:
            return EIO;
        case OS_STATUS_FAULT:
            return EFAULT;
        case OS_STATUS_NOT_SUPPORTED:
            return ENOTSUP;
        case OS_STATUS_INTERNAL:
            return 255;
        default:
            if (status_code <= -4096LL) {
                return 255;
            }
            return (int)(-status_code);
    }
}

static int32_t os_errno_from_i32_status(int32_t value)
{
    if (os_status_is_error((int64_t)value)) {
        os_set_errno(os_status_to_errno((int64_t)value));
    } else {
        os_clear_errno();
    }
    return value;
}

static int64_t os_errno_from_i64_status(int64_t value)
{
    if (os_status_is_error(value)) {
        os_set_errno(os_status_to_errno(value));
    } else {
        os_clear_errno();
    }
    return value;
}

size_t os_strnlen(const char *str, size_t max_len)
{
    return strnlen(str, max_len);
}

int os_strcpy_s(char *dst, size_t dst_size, const char *src)
{
    if (dst == NULL || src == NULL || dst_size == 0) {
        return -1;
    }
    if (strlcpy(dst, src, dst_size) >= dst_size) {
        dst[0] = '\0';
        return -1;
    }
    return 0;
}

int os_strcat_s(char *dst, size_t dst_size, const char *src)
{
    if (dst == NULL || src == NULL || dst_size == 0) {
        return -1;
    }

    return strlcat(dst, src, dst_size) < dst_size ? 0 : -1;
}

__attribute__((unused)) int32_t file_open(const char *path, uint64_t flags)
{
    return os_errno_from_i32_status((int32_t)syscall2(SYSCALL_FILE_OPEN, (uint64_t)path, flags));
}

__attribute__((unused)) int32_t file_creat(const char *path)
{
    return os_errno_from_i32_status((int32_t)syscall1(SYSCALL_FILE_CREAT, (uint64_t)path));
}

__attribute__((unused)) int64_t file_read(int32_t fd, void *buffer, uint64_t len)
{
    return os_errno_from_i64_status((int64_t)syscall3(SYSCALL_FILE_READ, (uint64_t)fd, (uint64_t)buffer, len));
}

__attribute__((unused)) int64_t file_write(int32_t fd, const void *buffer, uint64_t len)
{
    return os_errno_from_i64_status((int64_t)syscall3(SYSCALL_FILE_WRITE, (uint64_t)fd, (uint64_t)buffer, len));
}

__attribute__((unused)) int32_t file_close(int32_t fd)
{
    return os_errno_from_i32_status((int32_t)syscall1(SYSCALL_FILE_CLOSE, (uint64_t)fd));
}

__attribute__((unused)) int32_t file_truncate(int32_t fd, uint64_t length)
{
    return os_errno_from_i32_status((int32_t)syscall2(SYSCALL_FTRUNCATE,
                                                      (uint64_t)fd, length));
}

__attribute__((unused)) int32_t file_mkdir(const char *path)
{
    return os_errno_from_i32_status((int32_t)syscall1(SYSCALL_FILE_MKDIR, (uint64_t)path));
}

__attribute__((unused)) int32_t file_opendir(const char *path)
{
    return os_errno_from_i32_status((int32_t)syscall1(SYSCALL_FILE_OPENDIR, (uint64_t)path));
}

__attribute__((unused)) int32_t file_readdir(int32_t dir_handle, file_dirent_t *out_entry)
{
    return os_errno_from_i32_status((int32_t)syscall2(SYSCALL_FILE_READDIR, (uint64_t)dir_handle, (uint64_t)out_entry));
}

__attribute__((unused)) int32_t file_closedir(int32_t dir_handle)
{
    return os_errno_from_i32_status((int32_t)syscall1(SYSCALL_FILE_CLOSEDIR, (uint64_t)dir_handle));
}

__attribute__((unused)) int32_t file_unlink(const char *path)
{
    return os_errno_from_i32_status((int32_t)syscall1(SYSCALL_FILE_UNLINK, (uint64_t)path));
}

__attribute__((unused)) int32_t file_rename(const char *old_path,
                                             const char *new_path)
{
    return os_errno_from_i32_status((int32_t)syscall2(
        SYSCALL_RENAME, (uint64_t)old_path, (uint64_t)new_path));
}

void *os_mmap(uint64_t length, uint64_t flags)
{
    int64_t raw = (int64_t)syscall2(SYSCALL_USER_MMAP, length, flags);
    if (raw <= 0 && length != 0ULL) {
        os_set_errno(raw < 0 ? os_status_to_errno(raw) : ENOMEM);
        return NULL;
    }
    os_clear_errno();
    return (void *)(uintptr_t)(uint64_t)raw;
}

int32_t os_shared_memory_create(uint32_t size)
{
    return os_errno_from_i32_status(
        (int32_t)syscall1(SYSCALL_SHM_CREATE, size));
}

int32_t os_shared_memory_grant(int32_t handle, int32_t pid)
{
    return os_errno_from_i32_status(
        (int32_t)syscall2(SYSCALL_SHM_GRANT,
                          (uint64_t)(int64_t)handle,
                          (uint64_t)(int64_t)pid));
}

void *os_shared_memory_map(int32_t handle)
{
    void *address = (void *)(uintptr_t)syscall1(
        SYSCALL_SHM_MAP, (uint64_t)(int64_t)handle);
    if (!address) os_set_errno(ENOMEM);
    else os_clear_errno();
    return address;
}

int32_t os_shared_memory_unmap(int32_t handle, void *address)
{
    return os_errno_from_i32_status(
        (int32_t)syscall2(SYSCALL_SHM_UNMAP,
                          (uint64_t)(int64_t)handle,
                          (uint64_t)(uintptr_t)address));
}

int32_t os_shared_memory_close(int32_t handle)
{
    return os_errno_from_i32_status(
        (int32_t)syscall1(SYSCALL_SHM_CLOSE,
                          (uint64_t)(int64_t)handle));
}

int32_t os_memfd_shm_handle(int32_t fd)
{
    return (int32_t)syscall1(SYSCALL_MEMFD_SHM_HANDLE,
                             (uint64_t)(int64_t)fd);
}

int32_t os_memfd_from_shm(int32_t handle)
{
    return (int32_t)syscall1(SYSCALL_MEMFD_FROM_SHM,
                             (uint64_t)(int64_t)handle);
}

uint32_t os_shared_memory_size(int32_t handle)
{
    return (uint32_t)syscall1(SYSCALL_SHARED_MEMORY_SIZE,
                              (uint64_t)(int64_t)handle);
}

int32_t unix_socket_is_listening(const char *path)
{
    if (path == NULL) return 0;
    return (int32_t)syscall1(SYSCALL_UNIX_LISTENING,
                             (uint64_t)(uintptr_t)path);
}

#define UNIX_STREAM 1u

int32_t unix_socket_open(void)
{
    return (int32_t)syscall1(SYSCALL_UNIX_SOCKET, UNIX_STREAM);
}

int32_t unix_socket_bind(int32_t fd, const char *path)
{
    return (int32_t)syscall2(SYSCALL_UNIX_BIND, (uint64_t)(int64_t)fd, (uint64_t)(uintptr_t)path);
}

int32_t unix_socket_listen(int32_t fd, int32_t backlog)
{
    return (int32_t)syscall2(SYSCALL_UNIX_LISTEN, (uint64_t)(int64_t)fd,
                             (uint64_t)(int64_t)backlog);
}

int32_t unix_socket_accept(int32_t fd)
{
    return (int32_t)syscall1(SYSCALL_UNIX_ACCEPT, (uint64_t)(int64_t)fd);
}

int32_t unix_socket_connect(int32_t fd, const char *path)
{
    return (int32_t)syscall2(SYSCALL_UNIX_CONNECT, (uint64_t)(int64_t)fd,
                             (uint64_t)(uintptr_t)path);
}

int32_t unix_socket_send(int32_t fd, const void *data, uint32_t size)
{
    return (int32_t)syscall3(SYSCALL_UNIX_SEND, (uint64_t)(int64_t)fd,
                             (uint64_t)(uintptr_t)data, size);
}

int32_t unix_socket_recv(int32_t fd, void *data, uint32_t size)
{
    return (int32_t)syscall3(SYSCALL_UNIX_RECV, (uint64_t)(int64_t)fd,
                             (uint64_t)(uintptr_t)data, size);
}

int32_t unix_socket_close(int32_t fd)
{
    return (int32_t)syscall1(SYSCALL_UNIX_CLOSE, (uint64_t)(int64_t)fd);
}

int64_t unix_socket_peer_uid(int32_t fd)
{
    return (int64_t)syscall1(SYSCALL_UNIX_PEER_UID, (uint64_t)(int64_t)fd);
}

int32_t display_kms_set_mirror(void *pixels, uint32_t width, uint32_t height)
{
    return (int32_t)syscall3(SYSCALL_DISPLAY_KMS_MIRROR,
                             (uint64_t)(uintptr_t)pixels,
                             (uint64_t)width, (uint64_t)height);
}

int32_t process_set_credentials(uint32_t uid, uint32_t gid)
{
    return (int32_t)syscall2(SYSCALL_SET_CREDENTIALS, (uint64_t)uid,
                             (uint64_t)gid);
}

int32_t input_evdev_inject(uint32_t device, uint16_t type, uint16_t code,
                           int32_t value)
{
    return (int32_t)hal_syscall4(SYSCALL_EVDEV_INJECT, (uint64_t)device,
                                 (uint64_t)type, (uint64_t)code,
                                 (uint64_t)(uint32_t)value);
}

int32_t display_kms_mirror_take_dirty(void)
{
    return (int32_t)syscall0(SYSCALL_DISPLAY_KMS_MIRROR_DIRTY);
}

signal_handler_t os_signal(int32_t signum, signal_handler_t handler)
{
    uint64_t raw = syscall2(SYSCALL_PROCESS_SIGNAL,
                            (uint64_t)signum,
                            (uint64_t)(uintptr_t)handler);
    if (os_status_is_error((int64_t)raw)) {
        os_set_errno(os_status_to_errno((int64_t)raw));
        return (signal_handler_t)0;
    }
    os_clear_errno();
    return (signal_handler_t)(uintptr_t)raw;
}

__attribute__((unused)) int64_t file_seek(int32_t fd, int64_t offset, int32_t whence)
{
    return os_errno_from_i64_status((int64_t)syscall3(SYSCALL_FILE_SEEK,
                                                      (uint64_t)fd,
                                                      (uint64_t)offset,
                                                      (uint64_t)whence));
}

void serial_write_char(char c)
{
    (void)syscall1(SYSCALL_SERIAL_PUTCHAR, (uint64_t)(uint8_t)c);
}

void serial_write_string(const char *str)
{
    (void)syscall1(SYSCALL_SERIAL_PUTS, (uint64_t)str);
}

void serial_write_uint64(uint64_t value)
{
    (void)syscall1(SYSCALL_SERIAL_WRITE_U64, (uint64_t)value);
}

void serial_write_uint32(uint32_t value)
{
    (void)syscall1(SYSCALL_SERIAL_WRITE_U32, (uint64_t)value);
}

void serial_write_uint16(uint16_t value)
{
    (void)syscall1(SYSCALL_SERIAL_WRITE_U16, (uint64_t)value);
}

void process_yield(void)
{
    (void)syscall0(SYSCALL_PROCESS_YIELD);
}

int32_t input_read_keyboard(input_keyboard_event_t *event_out)
{
    return os_errno_from_i32_status((int32_t)syscall1(SYSCALL_INPUT_READ_KEYBOARD, (uint64_t)event_out));
}

int32_t input_read_mouse(input_mouse_event_t *event_out)
{
    return os_errno_from_i32_status((int32_t)syscall1(SYSCALL_INPUT_READ_MOUSE, (uint64_t)event_out));
}

int32_t ipc_send_message(int32_t target_pid, const void *message, uint32_t size)
{
    if (size > IPC_MESSAGE_MAX_SIZE) {
        os_set_errno(EINVAL);
        return -1;
    }
    return os_errno_from_i32_status((int32_t)syscall3(SYSCALL_IPC_SEND_MESSAGE,
                                                      (uint64_t)target_pid,
                                                      (uint64_t)message,
                                                      (uint64_t)size));
}

int32_t ipc_receive_message(ipc_message_t *out_message)
{
    if (out_message == NULL) {
        os_set_errno(EINVAL);
        return -1;
    }
    if (deferred_ipc_pop(out_message) == 0) {
        os_clear_errno();
        return 0;
    }
    return ipc_receive_raw(out_message);
}

static int32_t pnp_send_request(uint16_t opcode)
{
    pnp_request_t request;
    pnp_request_init(&request, opcode);
    return ipc_send_message(PNP_NOTIFICATION_ENDPOINT_PID,
                            &request,
                            (uint32_t)sizeof(request));
}

int32_t pnp_subscribe(void)
{
    return pnp_send_request(PNP_OP_SUBSCRIBE);
}

int32_t pnp_unsubscribe(void)
{
    return pnp_send_request(PNP_OP_UNSUBSCRIBE);
}

int32_t pnp_drain(void)
{
    return pnp_send_request(PNP_OP_DRAIN);
}

int32_t process_get_current_pid(void)
{
    return os_errno_from_i32_status((int32_t)syscall0(SYSCALL_PROCESS_GET_PID));
}

int32_t process_spawn(const char *path)
{
    return os_errno_from_i32_status((int32_t)syscall1(SYSCALL_PROCESS_SPAWN_ELF, (uint64_t)path));
}

int32_t process_spawn_with_arg(const char *path, const char *argument)
{
    if (!path || !argument) {
        os_set_errno(EINVAL);
        return -1;
    }
    return os_errno_from_i32_status((int32_t)syscall2(
        SYSCALL_PROCESS_SPAWN_ELF_ARG, (uint64_t)path,
        (uint64_t)argument));
}

int32_t process_spawn_with_env(const char *path, const char *argument,
                               const char *const *envp)
{
    if (!path) {
        os_set_errno(EINVAL);
        return -1;
    }
    return os_errno_from_i32_status((int32_t)syscall3(
        SYSCALL_PROCESS_SPAWN_ELF_ENV, (uint64_t)path,
        (uint64_t)((argument != NULL) ? argument : ""), (uint64_t)envp));
}

int32_t process_spawn_with_stdio(const char *path, const char *argument,
                                 const char *const *envp,
                                 const int32_t stdio[3])
{
    if (!path || !stdio) {
        os_set_errno(EINVAL);
        return -1;
    }
    return os_errno_from_i32_status((int32_t)syscall4(
        SYSCALL_PROCESS_SPAWN_ELF_STDIO, (uint64_t)path,
        (uint64_t)((argument != NULL) ? argument : ""), (uint64_t)envp,
        (uint64_t)stdio));
}

int32_t process_get_launch_argument(char *buffer, uint32_t capacity)
{
    if (!buffer || capacity == 0u) {
        os_set_errno(EINVAL);
        return -1;
    }
    return os_errno_from_i32_status((int32_t)syscall2(
        SYSCALL_PROCESS_GET_LAUNCH_ARG, (uint64_t)buffer,
        (uint64_t)capacity));
}

int32_t window_register_service(void)
{
    int32_t result = os_errno_from_i32_status(
        (int32_t)syscall0(SYSCALL_WINDOW_REGISTER_SERVICE));
    if (result == 0) g_cached_wm_pid = process_get_current_pid();
    return result;
}

int32_t window_get_wm_pid(void)
{
    int32_t pid = (int32_t)syscall0(SYSCALL_WINDOW_GET_WM_PID);
    if (pid < 0) {
        g_cached_wm_pid = -1;
        os_set_errno(EFAULT);
        return -1;
    }
    g_cached_wm_pid = pid;
    os_clear_errno();
    return pid;
}

window_id_t window_create(uint32_t width, uint32_t height, const char *title)
{
    return window_create_ex(100, 100, width, height, 0xFF000000, title);
}

window_id_t window_create_ex(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                             uint32_t bg_color, const char *title)
{
    struct {
        wm_msg_header_t hdr;
        uint32_t width, height;
        uint32_t x, y;
        uint32_t bg_color;
        char title[64];
    } __attribute__((aligned(16))) cmd;

    memset(&cmd, 0, sizeof(cmd));
    cmd.hdr.type = WM_CREATE_WINDOW;
    cmd.hdr.request_id = ++g_wm_request_id;
    cmd.width = width;
    cmd.height = height;
    cmd.x = x;
    cmd.y = y;
    cmd.bg_color = bg_color;

    if (title) {
        os_strcpy_s(cmd.title, sizeof(cmd.title), title);
    }

    int32_t wm_pid = window_get_wm_pid();
    if (ipc_send_message(wm_pid, &cmd, sizeof(cmd)) < 0) {
        return 0;
    }

    ipc_message_t resp __attribute__((aligned(16)));
    uint64_t deadline = get_uptime_ms() + WM_RPC_TIMEOUT_MS;
    while (!deadline_expired(deadline)) {
        if (ipc_receive_raw(&resp) == 0) {
            wm_msg_header_t *hdr = (wm_msg_header_t *)resp.data;
            if (resp.size >= sizeof(*hdr) &&
                hdr->type == WM_WINDOW_CREATED &&
                hdr->request_id == cmd.hdr.request_id) {
                return hdr->window_id;
            }
            preserve_unhandled_message(&resp);
        }
        process_yield();
    }
    os_set_errno(ETIMEDOUT);
    return 0;
}

void window_destroy(window_id_t wid)
{
    window_release_backing_store(wid);
    wm_msg_header_t hdr;
    hdr.type = WM_DESTROY_WINDOW;
    hdr.window_id = wid;
    ipc_send_message(window_get_wm_pid(), &hdr, sizeof(hdr));
}

void window_set_rect(window_id_t wid, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    struct {
        wm_msg_header_t hdr;
        uint32_t x, y, w, h;
    } cmd;
    cmd.hdr.type = WM_SET_WINDOW_RECT;
    cmd.hdr.window_id = wid;
    cmd.x = x; cmd.y = y; cmd.w = w; cmd.h = h;
    ipc_send_message(window_get_wm_pid(), &cmd, sizeof(cmd));
}

void window_show(window_id_t wid)
{
    wm_msg_header_t hdr;
    hdr.type = WM_SHOW_WINDOW;
    hdr.window_id = wid;
    ipc_send_message(window_get_wm_pid(), &hdr, sizeof(hdr));
}

void window_raise(window_id_t wid)
{
    wm_msg_header_t hdr;
    hdr.type = WM_RAISE_WINDOW;
    hdr.window_id = wid;
    ipc_send_message(window_get_wm_pid(), &hdr, sizeof(hdr));
}

void window_set_focus(window_id_t wid)
{
    wm_msg_header_t hdr;
    hdr.type = WM_SET_FOCUS;
    hdr.window_id = wid;
    ipc_send_message(window_get_wm_pid(), &hdr, sizeof(hdr));
}

int32_t window_get_rect(window_id_t wid, uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h)
{
    if (wid == 0 || x == NULL || y == NULL || w == NULL || h == NULL) {
        os_set_errno(EINVAL);
        return WM_STATUS_INVALID_ARG;
    }

    struct {
        wm_msg_header_t hdr;
    } cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.hdr.type = WM_GET_WINDOW_RECT;
    cmd.hdr.request_id = ++g_wm_request_id;
    cmd.hdr.window_id = wid;

    int32_t wm_pid = window_get_wm_pid();
    if (wm_pid < 0) {
        return -1;
    }
    if (ipc_send_message(wm_pid, &cmd, sizeof(cmd)) < 0) {
        return -1;
    }

    ipc_message_t resp __attribute__((aligned(16)));
    uint64_t deadline = get_uptime_ms() + WM_RPC_TIMEOUT_MS;
    while (!deadline_expired(deadline)) {
        if (ipc_receive_raw(&resp) == 0) {
            if (resp.size >= sizeof(wm_msg_header_t) + sizeof(int32_t) + (sizeof(uint32_t) * 4U)) {
                struct {
                    wm_msg_header_t hdr;
                    int32_t status;
                    uint32_t x, y, w, h;
                } *reply = (void *)resp.data;

                if (reply->hdr.type == WM_GET_WINDOW_RECT &&
                    reply->hdr.request_id == cmd.hdr.request_id) {
                    if (reply->status != WM_STATUS_OK) {
                        return os_errno_from_i32_status(reply->status);
                    }
                    *x = reply->x;
                    *y = reply->y;
                    *w = reply->w;
                    *h = reply->h;
                    os_clear_errno();
                    return WM_STATUS_OK;
                }
            }
            preserve_unhandled_message(&resp);
        }
        process_yield();
    }
    os_set_errno(ETIMEDOUT);
    return -1;
}

int32_t window_get_content_rect(window_id_t wid, uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h)
{
    if (wid == 0 || x == NULL || y == NULL || w == NULL || h == NULL) {
        os_set_errno(EINVAL);
        return WM_STATUS_INVALID_ARG;
    }

    struct {
        wm_msg_header_t hdr;
    } cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.hdr.type = WM_GET_CONTENT_RECT;
    cmd.hdr.request_id = ++g_wm_request_id;
    cmd.hdr.window_id = wid;

    int32_t wm_pid = window_get_wm_pid();
    if (wm_pid < 0) {
        return -1;
    }
    if (ipc_send_message(wm_pid, &cmd, sizeof(cmd)) < 0) {
        return -1;
    }

    ipc_message_t resp __attribute__((aligned(16)));
    uint64_t deadline = get_uptime_ms() + WM_RPC_TIMEOUT_MS;
    while (!deadline_expired(deadline)) {
        if (ipc_receive_raw(&resp) == 0) {
            if (resp.size >= sizeof(wm_msg_header_t) + sizeof(int32_t) + (sizeof(uint32_t) * 4U)) {
                struct {
                    wm_msg_header_t hdr;
                    int32_t status;
                    uint32_t x, y, w, h;
                } *reply = (void *)resp.data;

                if (reply->hdr.type == WM_GET_CONTENT_RECT &&
                    reply->hdr.request_id == cmd.hdr.request_id) {
                    if (reply->status != WM_STATUS_OK) {
                        return os_errno_from_i32_status(reply->status);
                    }
                    *x = reply->x;
                    *y = reply->y;
                    *w = reply->w;
                    *h = reply->h;
                    os_clear_errno();
                    return WM_STATUS_OK;
                }
            }
            preserve_unhandled_message(&resp);
        }
        process_yield();
    }
    os_set_errno(ETIMEDOUT);
    return -1;
}

int32_t window_subscribe_keyboard(window_id_t wid)
{
    struct {
        wm_msg_header_t hdr;
        uint32_t input_types;
    } cmd;
    cmd.hdr.type = WM_SUBSCRIBE_INPUT;
    cmd.hdr.window_id = wid;
    cmd.input_types = 1;
    return ipc_send_message(window_get_wm_pid(), &cmd, sizeof(cmd));
}

int32_t window_subscribe_mouse(window_id_t wid)
{
    struct {
        wm_msg_header_t hdr;
        uint32_t input_types;
    } cmd;
    cmd.hdr.type = WM_SUBSCRIBE_INPUT;
    cmd.hdr.window_id = wid;
    cmd.input_types = 2;
    return ipc_send_message(window_get_wm_pid(), &cmd, sizeof(cmd));
}

void window_set_system(window_id_t wid, bool is_system)
{
    struct {
        wm_msg_header_t hdr;
        bool is_system_flag;
    } cmd;
    cmd.hdr.type = WM_SET_WINDOW_SYSTEM;
    cmd.hdr.window_id = wid;
    cmd.is_system_flag = is_system;
    ipc_send_message(window_get_wm_pid(), &cmd, sizeof(cmd));
}

void draw_pixel(uint32_t x, uint32_t y, uint32_t color)
{
    (void)syscall3(SYSCALL_DISPLAY_DRAW_PIXEL, (uint64_t)x, (uint64_t)y,
                   (uint64_t)color);
}

void draw_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color)
{
    (void)syscall5(SYSCALL_DISPLAY_FILL_RECT, (uint64_t)x, (uint64_t)y,
                   (uint64_t)w, (uint64_t)h, (uint64_t)color);
}

uint32_t get_pixel(uint32_t x, uint32_t y)
{
    return (uint32_t)syscall2(SYSCALL_DISPLAY_GET_PIXEL, (uint64_t)x, (uint64_t)y);
}

void draw_present(void)
{
    (void)syscall0(SYSCALL_DISPLAY_PRESENT);
}

void draw_present_rects(const display_rect_t *rects, uint32_t count)
{
    if (rects != NULL && count != 0u)
        (void)syscall2(SYSCALL_DISPLAY_PRESENT_RECTS, (uint64_t)(uintptr_t)rects,
                       (uint64_t)count);
    else
        (void)syscall0(SYSCALL_DISPLAY_PRESENT);
}

uint32_t get_display_width(void)
{
    return (uint32_t)syscall0(SYSCALL_GET_DISPLAY_WIDTH);
}

uint32_t get_display_height(void)
{
    return (uint32_t)syscall0(SYSCALL_GET_DISPLAY_HEIGHT);
}

uint32_t get_display_stride(void)
{
    const uint32_t width = get_display_width();
    display_mode_info_t mode;
    memset(&mode, 0, sizeof(mode));
    if (display_get_monitor_mode_info(0u, 0u, &mode) >= 0 &&
        mode.width == width && mode.stride > width) {
        return mode.stride;
    }
    return width;
}

void *sys_get_display_framebuffer(void)
{
    return (void *)(uintptr_t)syscall0(SYSCALL_GET_DISPLAY_FRAMEBUFFER);
}

int64_t display_get_topology(display_topology_t *out_topology)
{
    if (out_topology == NULL) {
        return -22;
    }
    return os_errno_from_i64_status((int64_t)syscall1(
        SYSCALL_DISPLAY_GET_TOPOLOGY,
        (uint64_t)(uintptr_t)out_topology));
}

int64_t display_get_monitor_info(uint32_t monitor_index,
                                 display_monitor_info_t *out_info)
{
    if (out_info == NULL) {
        return -22;
    }
    return os_errno_from_i64_status((int64_t)syscall2(
        SYSCALL_DISPLAY_GET_MONITOR_INFO,
        (uint64_t)monitor_index,
        (uint64_t)(uintptr_t)out_info));
}

int64_t display_get_monitor_mode_info(uint32_t monitor_index,
                                      uint32_t mode_index,
                                      display_mode_info_t *out_info)
{
    if (out_info == NULL) {
        return -22;
    }
    return os_errno_from_i64_status((int64_t)syscall3(
        SYSCALL_DISPLAY_GET_MONITOR_MODE_INFO,
        (uint64_t)monitor_index,
        (uint64_t)mode_index,
        (uint64_t)(uintptr_t)out_info));
}

int64_t display_set_monitor_mode(uint32_t monitor_index, uint32_t mode_index)
{
    return os_errno_from_i64_status((int64_t)syscall2(
        SYSCALL_DISPLAY_SET_MONITOR_MODE,
        (uint64_t)monitor_index,
        (uint64_t)mode_index));
}

int32_t window_input_keyboard_poll(input_keyboard_event_t *out)
{
    if (out == NULL) {
        os_set_errno(EINVAL);
        return -1;
    }
    ipc_message_t msg;
    uint32_t drain_count = 0;
    while (drain_count < IPC_DRAIN_MAX && ipc_receive_raw(&msg) == 0) {
        preserve_unhandled_message(&msg);
        ++drain_count;
    }

    if (g_kbd_count > 0) {
        *out = g_kbd_queue[g_kbd_tail];
        g_kbd_tail = (g_kbd_tail + 1) % MAX_INPUT_QUEUE;
        g_kbd_count--;
        return 1;
    }
    return 0;
}

int32_t window_input_keyboard_poll_from(input_keyboard_event_t *out,
                                        window_id_t *out_wid)
{
    if (out == NULL) {
        os_set_errno(EINVAL);
        return -1;
    }
    ipc_message_t msg;
    uint32_t drain_count = 0;
    while (drain_count < IPC_DRAIN_MAX && ipc_receive_raw(&msg) == 0) {
        preserve_unhandled_message(&msg);
        ++drain_count;
    }
    if (g_kbd_count == 0) return 0;
    *out = g_kbd_queue[g_kbd_tail];
    if (out_wid) *out_wid = g_kbd_wid[g_kbd_tail];
    g_kbd_tail = (g_kbd_tail + 1) % MAX_INPUT_QUEUE;
    g_kbd_count--;
    return 1;
}

int32_t window_input_text_poll(char *out, uint32_t capacity,
                               window_id_t *out_wid)
{
    if (out == NULL || capacity == 0u) {
        os_set_errno(EINVAL);
        return -1;
    }
    ipc_message_t msg;
    for (uint32_t i = 0u; i < IPC_DRAIN_MAX && ipc_receive_raw(&msg) == 0; ++i) {
        preserve_unhandled_message(&msg);
    }
    if (g_text_count == 0u) return 0;
    const wm_text_input_t *entry = &g_text_queue[g_text_head];
    uint32_t length = entry->length < WM_TEXT_INPUT_MAX ? entry->length
                                                        : WM_TEXT_INPUT_MAX;
    if (length > capacity - 1u) length = capacity - 1u;
    memcpy(out, entry->text, length);
    out[length] = '\0';
    if (out_wid) *out_wid = entry->header.window_id;
    g_text_head = (g_text_head + 1u) % MAX_PENDING_TEXTS;
    --g_text_count;
    return (int32_t)length;
}

bool window_settings_changed(void)
{
    const bool changed = g_settings_changed;
    g_settings_changed = false;
    return changed;
}

void window_set_text_cursor(window_id_t wid, int32_t x, int32_t y,
                            uint32_t height)
{
    const int32_t wm = window_get_wm_pid();
    if (wm <= 0) return;
    wm_text_cursor_t message;
    memset(&message, 0, sizeof(message));
    message.header.type = WM_SET_TEXT_CURSOR;
    message.header.window_id = wid;
    message.x = x;
    message.y = y;
    message.height = height;
    (void)ipc_send_message(wm, &message, sizeof(message));
}

int32_t window_input_mouse_poll(input_mouse_event_t *out)
{
    if (out == NULL) {
        os_set_errno(EINVAL);
        return -1;
    }
    ipc_message_t msg;
    uint32_t drain_count = 0;
    while (drain_count < IPC_DRAIN_MAX && ipc_receive_raw(&msg) == 0) {
        preserve_unhandled_message(&msg);
        ++drain_count;
    }

    if (g_mouse_count > 0) {
        *out = g_mouse_queue[g_mouse_tail];
        g_mouse_tail = (g_mouse_tail + 1) % MAX_INPUT_QUEUE;
        g_mouse_count--;
        return 1;
    }
    return 0;
}

int32_t window_input_mouse_poll_from(input_mouse_event_t *out,
                                     window_id_t *out_wid)
{
    if (out == NULL) {
        os_set_errno(EINVAL);
        return -1;
    }
    ipc_message_t msg;
    uint32_t drain_count = 0;
    while (drain_count < IPC_DRAIN_MAX && ipc_receive_raw(&msg) == 0) {
        preserve_unhandled_message(&msg);
        ++drain_count;
    }
    if (g_mouse_count == 0) return 0;
    *out = g_mouse_queue[g_mouse_tail];
    if (out_wid) *out_wid = g_mouse_wid[g_mouse_tail];
    g_mouse_tail = (g_mouse_tail + 1) % MAX_INPUT_QUEUE;
    g_mouse_count--;
    return 1;
}

void window_show_notification(const char *title, const char *message)
{
    struct {
        wm_msg_header_t hdr;
        char title[64];
        char message[128];
    } cmd;

    if (!title || !message) return;

    cmd.hdr.type = WM_SHOW_NOTIFICATION;
    cmd.hdr.window_id = 0;
    os_strcpy_s(cmd.title, sizeof(cmd.title), title);
    os_strcpy_s(cmd.message, sizeof(cmd.message), message);

    ipc_send_message(window_get_wm_pid(), &cmd, sizeof(cmd));
}

static uint32_t *window_get_backing_store_internal(window_id_t wid, uint32_t *out_w, uint32_t *out_h, int32_t wm_pid)
{
    wm_msg_header_t request;
    memset(&request, 0, sizeof(request));
    request.type = WM_GET_BACKING_STORE;
    request.request_id = ++g_wm_request_id;
    request.window_id = wid;

    if (wm_pid < 0 ||
        ipc_send_message(wm_pid, &request, sizeof(request)) < 0) {
        return NULL;
    }

    ipc_message_t incoming __attribute__((aligned(16)));
    uint64_t deadline = get_uptime_ms() + WM_RPC_TIMEOUT_MS;
    while (!deadline_expired(deadline)) {
        if (ipc_receive_raw(&incoming) == 0) {
            if (incoming.size >= sizeof(wm_backing_store_response_t)) {
                const wm_backing_store_response_t *response =
                    (const void *)incoming.data;
                if (response->header.type == WM_BACKING_STORE_READY &&
                    response->header.request_id == request.request_id) {
                    if (response->status != WM_STATUS_OK ||
                        response->shared_memory_handle <= 0 ||
                        response->width == 0u || response->height == 0u ||
                        response->size_bytes <
                            (uint64_t)response->width * response->height *
                            sizeof(uint32_t)) {
                        if (response->status != WM_STATUS_OK)
                            (void)os_errno_from_i32_status(response->status);
                        else
                            os_set_errno(EINVAL);
                        return NULL;
                    }

                    window_backing_mapping_t *slot = NULL;
                    window_backing_mapping_t *stale = NULL;
                    for (uint32_t i = 0u;
                         i < sizeof(g_window_backing_mappings) /
                             sizeof(g_window_backing_mappings[0]);
                         ++i) {
                        window_backing_mapping_t *mapping =
                            &g_window_backing_mappings[i];
                        if (mapping->window_id == wid) {
                            if (mapping->handle ==
                                response->shared_memory_handle) {
                                if (out_w) *out_w = response->width;
                                if (out_h) *out_h = response->height;
                                os_clear_errno();
                                return mapping->address;
                            }
                            stale = mapping;
                            slot = mapping;
                            break;
                        }
                        if (!slot && mapping->window_id == 0u)
                            slot = mapping;
                    }
                    if (!slot) {
                        os_set_errno(ENOBUFS);
                        return NULL;
                    }

                    uint32_t *address = (uint32_t *)os_shared_memory_map(
                        response->shared_memory_handle);
                    if (!address) return NULL;
                    if (stale) {
                        (void)os_shared_memory_unmap(stale->handle,
                                                     stale->address);
                    }
                    slot->window_id = wid;
                    slot->handle = response->shared_memory_handle;
                    slot->address = address;
                    slot->size_bytes = response->size_bytes;
                    if (out_w) *out_w = response->width;
                    if (out_h) *out_h = response->height;
                    os_clear_errno();
                    return address;
                }
            }
            preserve_unhandled_message(&incoming);
        }
        process_yield();
    }
    os_set_errno(ETIMEDOUT);
    return NULL;
}

uint32_t *window_get_backing_store(window_id_t wid, uint32_t *out_w, uint32_t *out_h)
{
    if (out_w) *out_w = 0u;
    if (out_h) *out_h = 0u;
    if (wid == 0u) {
        os_set_errno(EINVAL);
        return NULL;
    }

    int32_t wm_pid = window_get_wm_pid();
    if (wm_pid < 0) {
        return NULL;
    }

    for (int attempt = 0; attempt < 3; attempt++) {
        uint32_t *pixels = window_get_backing_store_internal(wid, out_w, out_h, wm_pid);
        if (pixels) return pixels;

        if (os_get_errno() != ETIMEDOUT) {
            break;
        }
    }

    return NULL;
}

int32_t window_poll_resize(window_id_t wid, uint32_t *out_w, uint32_t *out_h)
{
    ipc_message_t message;
    uint32_t drain_count = 0u;
    while (drain_count < IPC_DRAIN_MAX && ipc_receive_raw(&message) == 0) {
        preserve_unhandled_message(&message);
        ++drain_count;
    }

    for (uint32_t i = 0u; i < MAX_PENDING_RESIZES; ++i) {
        if (!g_resizes[i].pending) continue;
        if (wid != 0u && g_resizes[i].window_id != wid) continue;
        g_resizes[i].pending = false;
        if (out_w) *out_w = g_resizes[i].width;
        if (out_h) *out_h = g_resizes[i].height;
        return 1;
    }
    return 0;
}

int32_t window_poll_close(window_id_t *out_wid)
{
    ipc_message_t message;
    uint32_t drain_count = 0u;
    while (drain_count < IPC_DRAIN_MAX && ipc_receive_raw(&message) == 0) {
        preserve_unhandled_message(&message);
        ++drain_count;
    }
    if (g_close_count == 0u) return 0;
    if (out_wid) *out_wid = g_close_queue[0];
    for (uint32_t i = 1u; i < g_close_count; ++i) {
        g_close_queue[i - 1u] = g_close_queue[i];
    }
    --g_close_count;
    return 1;
}

int32_t window_set_title(window_id_t wid, const char *title)
{
    if (wid == 0u || title == NULL) return WM_STATUS_INVALID_ARG;
    wm_set_title_t command;
    memset(&command, 0, sizeof(command));
    command.header.type = WM_SET_WINDOW_TITLE;
    command.header.window_id = wid;
    strncpy(command.title, title, sizeof(command.title) - 1u);
    return ipc_send_message(window_get_wm_pid(), &command, sizeof(command));
}

int32_t window_set_close_policy(window_id_t wid, bool owner_handles)
{
    if (wid == 0u) return WM_STATUS_INVALID_ARG;
    struct {
        wm_msg_header_t header;
        bool owner_handles;
    } command;
    memset(&command, 0, sizeof(command));
    command.header.type = WM_SET_WINDOW_CLOSE_POLICY;
    command.header.window_id = wid;
    command.owner_handles = owner_handles;
    return ipc_send_message(window_get_wm_pid(), &command, sizeof(command));
}

_Static_assert(WINDOW_PARENT_MODAL == WM_PARENT_MODAL,
               "Window.h and WM_Protocol.h disagree on WINDOW_PARENT_MODAL");
_Static_assert(WINDOW_PARENT_FIXED_SIZE == WM_PARENT_FIXED_SIZE,
               "Window.h and WM_Protocol.h disagree on WINDOW_PARENT_FIXED_SIZE");

int32_t window_set_parent(window_id_t wid, window_id_t parent, uint32_t flags)
{
    if (wid == 0u || wid == parent) return WM_STATUS_INVALID_ARG;
    wm_set_parent_t command;
    memset(&command, 0, sizeof(command));
    command.header.type = WM_SET_WINDOW_PARENT;
    command.header.window_id = wid;
    command.parent_id = parent;
    command.flags = flags;
    return ipc_send_message(window_get_wm_pid(), &command, sizeof(command));
}

static void window_release_backing_store(window_id_t wid)
{
    if (wid == 0u) return;
    for (uint32_t i = 0u;
         i < sizeof(g_window_backing_mappings) /
             sizeof(g_window_backing_mappings[0]);
         ++i) {
        window_backing_mapping_t *mapping = &g_window_backing_mappings[i];
        if (mapping->window_id != wid) continue;
        (void)os_shared_memory_unmap(mapping->handle, mapping->address);
        memset(mapping, 0, sizeof(*mapping));
        return;
    }
}

void window_damage(window_id_t wid, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    struct {
        wm_msg_header_t header;
        uint32_t x, y, w, h;
    } command;
    memset(&command, 0, sizeof(command));
    command.header.type = WM_DAMAGE;
    command.header.window_id = wid;
    command.x = x;
    command.y = y;
    command.w = w;
    command.h = h;
    (void)ipc_send_message(window_get_wm_pid(), &command, sizeof(command));
}

int32_t window_set_surface_opaque(window_id_t wid, bool opaque)
{
    if (wid == 0u) return WM_STATUS_INVALID_ARG;
    struct {
        wm_msg_header_t header;
        bool opaque;
    } command;
    memset(&command, 0, sizeof(command));
    command.header.type = WM_SET_WINDOW_SURFACE_OPAQUE;
    command.header.window_id = wid;
    command.opaque = opaque;
    return ipc_send_message(window_get_wm_pid(), &command, sizeof(command));
}
bool udp_send(uint32_t dst_ipv4_addr,
              uint16_t src_port,
              uint16_t dst_port,
              const void *payload,
              uint16_t payload_len)
{
    uint64_t arg2 = ((uint64_t)src_port << 16) | dst_port;
    uint64_t result = syscall4(SYSCALL_UDP_SEND,
                               (uint64_t)dst_ipv4_addr,
                               arg2,
                               (uint64_t)(uintptr_t)payload,
                               (uint64_t)payload_len);
    return result != 0;
}

int32_t udp_bind_port(uint16_t port)
{
    return (int32_t)syscall1(SYSCALL_UDP_BIND, (uint64_t)port);
}

int32_t udp_unbind_port(uint16_t port)
{
    return (int32_t)syscall1(SYSCALL_UDP_UNBIND, (uint64_t)port);
}

int32_t udp_recv(uint16_t port, void *buf, uint32_t buf_len)
{
    return (int32_t)syscall3(SYSCALL_UDP_RECV,
                             (uint64_t)port,
                             (uint64_t)(uintptr_t)buf,
                             (uint64_t)buf_len);
}

bool wifi_scan_start(void)
{
    return syscall0(SYSCALL_WIFI_SCAN_START) != 0u;
}

uint32_t wifi_get_scan_results(wifi_scan_result_t *out, uint32_t max_count)
{
    if (max_count > WIFI_MAX_SCAN_RESULTS) {
        max_count = WIFI_MAX_SCAN_RESULTS;
    }
    return (uint32_t)syscall2(SYSCALL_WIFI_GET_SCAN_RESULTS,
                              (uint64_t)(uintptr_t)out,
                              (uint64_t)max_count);
}

bool wifi_connect(const char *ssid, const char *psk)
{
    return syscall2(SYSCALL_WIFI_CONNECT,
                    (uint64_t)(uintptr_t)ssid,
                    (uint64_t)(uintptr_t)psk) != 0u;
}

void wifi_disconnect(void)
{
    (void)syscall0(SYSCALL_WIFI_DISCONNECT);
}

void wifi_get_status(wifi_status_t *out_status)
{
    (void)syscall1(SYSCALL_WIFI_GET_STATUS, (uint64_t)(uintptr_t)out_status);
}

static bool net_parse_ipv4(const char *s, const char *end, uint32_t *out)
{
    uint32_t addr = 0u;
    for (int part = 0; part < 4; ++part) {
        uint32_t v = 0u;
        int digits = 0;
        while (s < end && *s >= '0' && *s <= '9' && digits < 3) {
            v = v * 10u + (uint32_t)(*s - '0');
            ++s;
            ++digits;
        }
        if (digits == 0 || v > 255u) return false;
        addr = (addr << 8) | v;
        if (part < 3) {
            if (s >= end || *s != '.') return false;
            ++s;
        }
    }
    *out = addr;
    return true;
}

uint32_t net_get_dhcp_dns_server(void)
{
    int32_t fd = file_open(NET_DHCP_LEASE_PATH, 0);
    if (fd < 0) return 0u;
    char buf[256];
    int64_t n = file_read(fd, buf, sizeof(buf) - 1u);
    file_close(fd);
    if (n <= 0) return 0u;
    buf[n] = '\0';
    for (const char *line = buf; line != NULL && *line != '\0';) {
        const char *eol = strchr(line, '\n');
        const char *end = eol != NULL ? eol : line + strlen(line);
        uint32_t dns = 0u;
        if (strncmp(line, "dns=", 4) == 0 &&
            net_parse_ipv4(line + 4, end, &dns)) {
            return dns;
        }
        line = eol != NULL ? eol + 1 : NULL;
    }
    return 0u;
}

bool udp_send_from(uint32_t interface,
                   uint32_t src_ipv4_addr,
                   uint32_t dst_ipv4_addr,
                   uint16_t src_port,
                   uint16_t dst_port,
                   const void *payload,
                   uint16_t payload_len)
{
    uint64_t ports = ((uint64_t)interface << 32) | ((uint64_t)src_port << 16) | dst_port;
    return syscall5(SYSCALL_UDP_SEND_FROM, (uint64_t)src_ipv4_addr,
                    (uint64_t)dst_ipv4_addr, ports,
                    (uint64_t)(uintptr_t)payload,
                    (uint64_t)payload_len) != 0u;
}

int32_t net_get_link(uint32_t card, net_link_info_t *out)
{
    return (int32_t)syscall2(SYSCALL_NET_GET_LINK, (uint64_t)(uintptr_t)out, (uint64_t)card);
}

int32_t net_set_ipv4(uint32_t interface, uint32_t address, uint32_t netmask,
                     uint32_t gateway)
{
    return (int32_t)syscall4(SYSCALL_NET_SET_IPV4, (uint64_t)address,
                             (uint64_t)netmask, (uint64_t)gateway, (uint64_t)interface);
}

int32_t tcp_connect(uint32_t remote_ip, uint16_t remote_port, uint16_t local_port)
{
    uint64_t arg2 = ((uint64_t)remote_port << 16) | (uint64_t)local_port;
    return (int32_t)syscall2(SYSCALL_TCP_CONNECT, (uint64_t)remote_ip, arg2);
}

int32_t tcp_listen(uint16_t port)
{
    return (int32_t)syscall1(SYSCALL_TCP_LISTEN, (uint64_t)port);
}

int32_t tcp_accept(int32_t listen_conn_id)
{
    return (int32_t)syscall1(SYSCALL_TCP_ACCEPT, (uint64_t)(int64_t)listen_conn_id);
}

int32_t tcp_send(int32_t conn_id, const void *data, uint16_t len)
{
    return (int32_t)syscall3(SYSCALL_TCP_SEND,
                             (uint64_t)(int64_t)conn_id,
                             (uint64_t)(uintptr_t)data,
                             (uint64_t)len);
}

int32_t tcp_recv(int32_t conn_id, void *buf, uint16_t buf_len)
{
    return (int32_t)syscall3(SYSCALL_TCP_RECV,
                             (uint64_t)(int64_t)conn_id,
                             (uint64_t)(uintptr_t)buf,
                             (uint64_t)buf_len);
}

int32_t tcp_close(int32_t conn_id)
{
    return (int32_t)syscall1(SYSCALL_TCP_CLOSE, (uint64_t)(int64_t)conn_id);
}

int32_t tcp_get_state(int32_t conn_id)
{
    return (int32_t)syscall1(SYSCALL_TCP_GET_STATE, (uint64_t)(int64_t)conn_id);
}

#define SYSCALL_PROCESS_WAITPID    110ULL
#define SYSCALL_PROCESS_GETPPID    111ULL
#define SYSCALL_PROCESS_EXIT_STATUS 112ULL
#define SYSCALL_SLEEP_MS           113ULL
#define SYSCALL_FILE_STAT_NUM      114ULL
#define SYSCALL_GET_UPTIME_MS_NUM  119ULL
#define SYSCALL_GET_PROC_COUNT_NUM 121ULL
#define SYSCALL_GET_PROC_INFO_NUM  122ULL
#define SYSCALL_GET_PROC_PERF_INFO_NUM 125ULL
#define SYSCALL_GET_BOOT_PROFILE_COUNT_NUM 126ULL
#define SYSCALL_GET_BOOT_PROFILE_ENTRY_NUM 127ULL
#define SYSCALL_GET_RTC_TIME       140ULL
#define SYSCALL_GET_TOTAL_MEMORY_NUM 253ULL
#define SYSCALL_GET_USED_MEMORY_NUM  254ULL
#define SYSCALL_TKILL_NUM            186ULL

int32_t process_kill(int32_t pid)
{

    return (int32_t)syscall2(SYSCALL_TKILL_NUM, (uint64_t)(int64_t)pid,
                             9ULL  );
}

int32_t process_send_signal(int32_t pid, int32_t signum)
{
    return (int32_t)syscall2(SYSCALL_TKILL_NUM, (uint64_t)(int64_t)pid,
                             (uint64_t)(int64_t)signum);
}

#define SYSCALL_SET_PROCESS_PRIORITY_NUM 236ULL

int32_t process_set_priority(int32_t pid, uint32_t priority)
{
    return (int32_t)syscall2(SYSCALL_SET_PROCESS_PRIORITY_NUM,
                             (uint64_t)(int64_t)pid,
                             (uint64_t)priority);
}

uint64_t get_total_memory(void)
{
    return syscall0(SYSCALL_GET_TOTAL_MEMORY_NUM);
}

uint64_t get_used_memory(void)
{
    return syscall0(SYSCALL_GET_USED_MEMORY_NUM);
}

int32_t sys_get_rtc_time(rtc_time_t *time)
{
    return (int32_t)syscall1(SYSCALL_GET_RTC_TIME, (uint64_t)time);
}

int32_t process_waitpid(int32_t pid, int32_t *status_out, int32_t options)
{
    return (int32_t)syscall3(SYSCALL_PROCESS_WAITPID,
                             (uint64_t)(int64_t)pid,
                             (uint64_t)(uintptr_t)status_out,
                             (uint64_t)(int64_t)options);
}

int32_t process_getppid(void)
{
    return (int32_t)syscall0(SYSCALL_PROCESS_GETPPID);
}

void process_exit(int32_t status)
{
    (void)syscall1(SYSCALL_PROCESS_EXIT_STATUS, (uint64_t)(int64_t)status);
    while (1) { sleep_ms(1000u); }
}

void system_shutdown(void)
{
    (void)syscall0(SYSCALL_SYSTEM_SHUTDOWN);
    while (1) { sleep_ms(1000u); }
}

void system_shutdown_broadcast(void)
{
    (void)syscall0(SYSCALL_SYSTEM_SHUTDOWN_BROADCAST);
}

void system_reboot(void)
{
    (void)syscall0(SYSCALL_SYSTEM_REBOOT);
    while (1) { sleep_ms(1000u); }
}

void sleep_ms(uint64_t ms)
{
    (void)syscall1(SYSCALL_SLEEP_MS, ms);
}

uint64_t get_uptime_ms(void)
{
    return syscall0(SYSCALL_GET_UPTIME_MS_NUM);
}

int32_t file_stat(const char *path, file_stat_t *stat_out)
{
    return os_errno_from_i32_status(
        (int32_t)syscall2(SYSCALL_FILE_STAT_NUM,
                          (uint64_t)(uintptr_t)path,
                          (uint64_t)(uintptr_t)stat_out));
}

#define SYSCALL_FILE_GET_INFO_NUM 281ULL
#define SYSCALL_FILE_SET_OWNER 285ULL

int32_t file_get_info(const char *path, file_info_t *out, uint32_t want)
{
    return os_errno_from_i32_status(
        (int32_t)syscall3(SYSCALL_FILE_GET_INFO_NUM,
                          (uint64_t)(uintptr_t)path,
                          (uint64_t)(uintptr_t)out, (uint64_t)want));
}

int32_t file_set_owner(const char *path, uint32_t uid, uint32_t gid, uint32_t mode)
{
    return os_errno_from_i32_status(
        (int32_t)syscall4(SYSCALL_FILE_SET_OWNER, (uint64_t)(uintptr_t)path,
                          (uint64_t)uid, (uint64_t)gid, (uint64_t)mode));
}

#define SYSCALL_VOLUME_LIST    290ULL
#define SYSCALL_VOLUME_CONTROL 291ULL
#define VOLUME_CONTROL_MOUNT   1ULL
#define VOLUME_CONTROL_UNMOUNT 2ULL
#define VOLUME_CONTROL_FORMAT  3ULL
#define VOLUME_CONTROL_RESCAN  4ULL
#define VOLUME_CONTROL_UNLOCK  5ULL
#define VOLUME_CONTROL_LOCK    6ULL
#define VOLUME_CONTROL_ENCLOSING 7ULL
#define VOLUME_CONTROL_MAKE_ROOT 8ULL
#define VOLUME_CONTROL_SNAPSHOT 9ULL
#define VOLUME_CONTROL_SNAPSHOT_REMOVE 10ULL
#define VOLUME_CONTROL_SNAPSHOT_RESTORE 11ULL
#define VOLUME_CONTROL_SNAPSHOT_ORIGIN 12ULL
#define VOLUME_CONTROL_MAKE_GROUP 13ULL

int32_t volume_list(volume_info_t *out, uint32_t max)
{
    return (int32_t)syscall2(SYSCALL_VOLUME_LIST, (uint64_t)(uintptr_t)out, (uint64_t)max);
}

int32_t volume_mount(uint32_t id)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_MOUNT, (uint64_t)id, 0u, 0u);
}

int32_t volume_unmount(uint32_t id)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_UNMOUNT, (uint64_t)id, 0u, 0u);
}

int32_t volume_unlock(uint32_t id, const volume_key_t *key)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_UNLOCK, (uint64_t)id,
                             (uint64_t)(uintptr_t)key, 0u);
}

int32_t volume_lock(uint32_t id)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_LOCK, (uint64_t)id, 0u, 0u);
}

int32_t volume_enclosing(uint32_t id)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_ENCLOSING, (uint64_t)id, 0u,
                             0u);
}

int32_t volume_make_root(uint32_t id)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_MAKE_ROOT, (uint64_t)id, 0u,
                             0u);
}

int32_t volume_snapshot(uint32_t id, const char *name)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_SNAPSHOT, (uint64_t)id,
                             (uint64_t)(uintptr_t)name, 0u);
}

int32_t volume_snapshot_remove(uint32_t id)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_SNAPSHOT_REMOVE, (uint64_t)id,
                             0u, 0u);
}

int32_t volume_snapshot_restore(uint32_t id)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_SNAPSHOT_RESTORE, (uint64_t)id,
                             0u, 0u);
}

int32_t volume_snapshot_origin(uint32_t id)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_SNAPSHOT_ORIGIN, (uint64_t)id,
                             0u, 0u);
}

int32_t volume_make_group(uint32_t id, uint32_t kept_percent)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_MAKE_GROUP, (uint64_t)id,
                             (uint64_t)kept_percent, 0u);
}

int32_t volume_format(uint32_t id, const char *fs_type, const char *label)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_FORMAT, (uint64_t)id,
                             (uint64_t)(uintptr_t)fs_type, (uint64_t)(uintptr_t)label);
}

#define SYSCALL_FIREWALL_GET 292ULL
#define SYSCALL_FIREWALL_SET 293ULL
#define SYSCALL_SYSTEM_SLEEP 294ULL
#define SYSCALL_DISPLAY_POWER 295ULL
#define SYSCALL_DESKTOP_SHOW 296ULL
#define SYSCALL_DESKTOP_SHOWN 297ULL
#define SYSCALL_PROCESS_GET_UID 298ULL
#define SYSCALL_DISPLAY_RELEASE 299ULL
#define SYSCALL_FOLDER_SERVE 300ULL

int32_t system_sleep(void)
{
    return (int32_t)syscall0(SYSCALL_SYSTEM_SLEEP);
}

int32_t display_set_power(bool on)
{
    return (int32_t)syscall1(SYSCALL_DISPLAY_POWER, on ? 1u : 0u);
}

int32_t desktop_show(int32_t pid)
{
    return (int32_t)syscall1(SYSCALL_DESKTOP_SHOW, (uint64_t)(int64_t)pid);
}

int32_t desktop_shown(void)
{
    return (int32_t)syscall0(SYSCALL_DESKTOP_SHOWN);
}

uint32_t process_get_uid(int32_t pid)
{
    return (uint32_t)syscall1(SYSCALL_PROCESS_GET_UID, (uint64_t)(int64_t)pid);
}

int32_t folder_serve(int32_t device, const char *target, const char *source)
{
    return (int32_t)syscall3(SYSCALL_FOLDER_SERVE, (uint64_t)(int64_t)device,
                             (uint64_t)(uintptr_t)target, (uint64_t)(uintptr_t)source);
}

void display_release_framebuffer(void)
{
    (void)syscall0(SYSCALL_DISPLAY_RELEASE);
}

int32_t firewall_get(firewall_state_t *out)
{
    return (int32_t)syscall1(SYSCALL_FIREWALL_GET, (uint64_t)(uintptr_t)out);
}

int32_t firewall_set(const firewall_state_t *state)
{
    return (int32_t)syscall1(SYSCALL_FIREWALL_SET, (uint64_t)(uintptr_t)state);
}

int32_t volume_rescan(uint32_t mount_new)
{
    return (int32_t)syscall4(SYSCALL_VOLUME_CONTROL, VOLUME_CONTROL_RESCAN,
                             (uint64_t)mount_new, 0u, 0u);
}

int32_t get_process_count(void)
{
    return (int32_t)syscall0(SYSCALL_GET_PROC_COUNT_NUM);
}

int32_t get_process_info(int32_t pid, process_info_t *info_out)
{
    return os_errno_from_i32_status(
        (int32_t)syscall2(SYSCALL_GET_PROC_INFO_NUM,
                          (uint64_t)(int64_t)pid,
                          (uint64_t)(uintptr_t)info_out));
}

int32_t get_process_perf_info(int32_t pid, process_perf_info_t *info_out)
{
    return os_errno_from_i32_status(
        (int32_t)syscall2(SYSCALL_GET_PROC_PERF_INFO_NUM,
                          (uint64_t)(int64_t)pid,
                          (uint64_t)(uintptr_t)info_out));
}

int32_t get_boot_profile_count(void)
{
    return (int32_t)syscall0(SYSCALL_GET_BOOT_PROFILE_COUNT_NUM);
}

int32_t get_boot_profile_entry(int32_t index, boot_profile_entry_t *entry_out)
{
    return os_errno_from_i32_status(
        (int32_t)syscall2(SYSCALL_GET_BOOT_PROFILE_ENTRY_NUM,
                          (uint64_t)(int64_t)index,
                          (uint64_t)(uintptr_t)entry_out));
}

#define SYSCALL_FILE_PIPE_NUM  115ULL
#define SYSCALL_FILE_DUP_NUM   116ULL
#define SYSCALL_FILE_DUP2_NUM  117ULL

int32_t file_pipe(int32_t fds[2])
{
    return os_errno_from_i32_status(
        (int32_t)syscall1(SYSCALL_FILE_PIPE_NUM,
                          (uint64_t)(uintptr_t)fds));
}

int32_t file_dup(int32_t oldfd)
{
    return (int32_t)syscall1(SYSCALL_FILE_DUP_NUM, (uint64_t)(int64_t)oldfd);
}

int32_t file_dup2(int32_t oldfd, int32_t newfd)
{
    return (int32_t)syscall2(SYSCALL_FILE_DUP2_NUM,
                             (uint64_t)(int64_t)oldfd,
                             (uint64_t)(int64_t)newfd);
}

int32_t socket_create(int32_t type)
{
    return (int32_t)syscall1(SYSCALL_SOCKET_CREATE, (uint64_t)(int64_t)type);
}

int32_t socket_connect(int32_t sockfd, uint32_t ip, uint16_t port)
{
    return (int32_t)syscall3(SYSCALL_SOCKET_CONNECT,
                             (uint64_t)(int64_t)sockfd,
                             (uint64_t)ip,
                             (uint64_t)port);
}

int32_t socket_bind(int32_t sockfd, uint16_t port)
{
    return (int32_t)syscall2(SYSCALL_SOCKET_BIND,
                             (uint64_t)(int64_t)sockfd, (uint64_t)port);
}

int32_t socket_listen(int32_t sockfd)
{
    return (int32_t)syscall1(SYSCALL_SOCKET_LISTEN, (uint64_t)(int64_t)sockfd);
}

int32_t socket_listen_with_backlog(int32_t sockfd, int32_t backlog)
{
    return (int32_t)syscall2(SYSCALL_SOCKET_LISTEN_EX,
                             (uint64_t)(int64_t)sockfd,
                             (uint64_t)(int64_t)backlog);
}

int32_t socket_accept(int32_t sockfd)
{
    return (int32_t)syscall1(SYSCALL_SOCKET_ACCEPT, (uint64_t)(int64_t)sockfd);
}

int32_t socket_send(int32_t sockfd, const void *data, uint32_t len)
{
    return (int32_t)syscall3(SYSCALL_SOCKET_SEND,
                             (uint64_t)(int64_t)sockfd,
                             (uint64_t)(uintptr_t)data,
                             (uint64_t)len);
}

int32_t socket_recv(int32_t sockfd, void *buf, uint32_t buf_len)
{
    return (int32_t)syscall3(SYSCALL_SOCKET_RECV,
                             (uint64_t)(int64_t)sockfd,
                             (uint64_t)(uintptr_t)buf,
                             (uint64_t)buf_len);
}

int32_t socket_close(int32_t sockfd)
{
    return (int32_t)syscall1(SYSCALL_SOCKET_CLOSE, (uint64_t)(int64_t)sockfd);
}

int32_t socket_get_info(int32_t sockfd, socket_info_t *info_out)
{
    return (int32_t)syscall2(SYSCALL_SOCKET_GET_INFO,
                             (uint64_t)(int64_t)sockfd,
                             (uint64_t)(uintptr_t)info_out);
}

int32_t socket_set_option(int32_t sockfd, int32_t level,
                          int32_t option, int32_t value)
{
    return (int32_t)syscall4(SYSCALL_SOCKET_SET_OPTION,
                             (uint64_t)(int64_t)sockfd,
                             (uint64_t)(int64_t)level,
                             (uint64_t)(int64_t)option,
                             (uint64_t)(int64_t)value);
}

int32_t socket_get_option(int32_t sockfd, int32_t level,
                          int32_t option, int32_t *value_out)
{
    return (int32_t)syscall4(SYSCALL_SOCKET_GET_OPTION,
                             (uint64_t)(int64_t)sockfd,
                             (uint64_t)(int64_t)level,
                             (uint64_t)(int64_t)option,
                             (uint64_t)(uintptr_t)value_out);
}

int32_t socket_shutdown(int32_t sockfd, int32_t how)
{
    return (int32_t)syscall2(SYSCALL_SOCKET_SHUTDOWN,
                             (uint64_t)(int64_t)sockfd,
                             (uint64_t)(int64_t)how);
}

#define SYSCALL_GET_CPU_INFO       200ULL
#define SYSCALL_GET_MEMORY_INFO   201ULL
#define SYSCALL_GET_VMEM_INFO     202ULL
#define SYSCALL_GET_DISK_INFO     203ULL
#define SYSCALL_GET_DEVICE_INFO   204ULL
#define SYSCALL_GET_GRAPHICS_INFO 205ULL
#define SYSCALL_GET_ARCH_INFO     206ULL
#define SYSCALL_GET_SYSTEM_INFO   207ULL
#define SYSCALL_GET_DISK_COUNT    216ULL
#define SYSCALL_RAW_BLOCK_READ    217ULL
#define SYSCALL_RAW_BLOCK_WRITE   218ULL
#define SYSCALL_GET_BOOT_FONT     219ULL
#define SYSCALL_GET_CPU_USAGE     235ULL
#define SYSCALL_GET_DISK_STATS    279ULL
#define SYSCALL_GET_GPU_USAGE     280ULL

int64_t os_get_cpu_info(system_cpu_info_t *out_info)
{
    if (out_info == NULL) {
        return -22;
    }
    return syscall1(SYSCALL_GET_CPU_INFO, (uint64_t)(uintptr_t)out_info);
}

int64_t os_get_cpu_usage(system_cpu_usage_t *out_usage)
{
    if (out_usage == NULL) {
        return -22;
    }
    return syscall1(SYSCALL_GET_CPU_USAGE, (uint64_t)(uintptr_t)out_usage);
}

int64_t os_get_memory_info(system_memory_info_t *out_info)
{
    if (out_info == NULL) {
        return -22;
    }
    return syscall1(SYSCALL_GET_MEMORY_INFO, (uint64_t)(uintptr_t)out_info);
}

int64_t os_get_vmem_info(system_vmem_info_t *out_info)
{
    if (out_info == NULL) {
        return -22;
    }
    return syscall1(SYSCALL_GET_VMEM_INFO, (uint64_t)(uintptr_t)out_info);
}

int64_t os_get_disk_count(uint32_t *out_count)
{
    if (out_count == NULL) {
        return -22;
    }
    return syscall1(SYSCALL_GET_DISK_COUNT, (uint64_t)(uintptr_t)out_count);
}

int64_t os_get_disk_info(uint32_t index, system_disk_info_t *out_info)
{
    if (out_info == NULL) {
        return -22;
    }
    return syscall2(SYSCALL_GET_DISK_INFO, (uint64_t)index, (uint64_t)(uintptr_t)out_info);
}

int64_t os_get_disk_stats(uint32_t index, system_disk_stats_t *out_stats)
{
    if (out_stats == NULL) {
        return -22;
    }
    return syscall2(SYSCALL_GET_DISK_STATS, (uint64_t)index,
                    (uint64_t)(uintptr_t)out_stats);
}

int64_t os_get_gpu_usage(system_gpu_usage_t *out_usage)
{
    if (out_usage == NULL) {
        return -22;
    }
    return syscall1(SYSCALL_GET_GPU_USAGE, (uint64_t)(uintptr_t)out_usage);
}

int64_t os_raw_block_read(uint32_t disk_index, uint64_t lba, void *buffer, uint32_t sectors)
{
    if (buffer == NULL && sectors != 0) {
        return -22;
    }
    return syscall4(SYSCALL_RAW_BLOCK_READ,
                    (uint64_t)disk_index,
                    (uint64_t)lba,
                    (uint64_t)(uintptr_t)buffer,
                    (uint64_t)sectors);
}

int64_t os_raw_block_write(uint32_t disk_index, uint64_t lba, const void *buffer, uint32_t sectors)
{
    if (buffer == NULL && sectors != 0) {
        return -22;
    }
    return syscall4(SYSCALL_RAW_BLOCK_WRITE,
                    (uint64_t)disk_index,
                    (uint64_t)lba,
                    (uint64_t)(uintptr_t)buffer,
                    (uint64_t)sectors);
}

int64_t os_get_boot_font(void *buffer, uint64_t capacity)
{
    return syscall2(SYSCALL_GET_BOOT_FONT,
                    (uint64_t)(uintptr_t)buffer,
                    capacity);
}

int64_t os_get_device_count(uint32_t *out_count)
{
    if (out_count == NULL) {
        return -22;
    }

    int64_t result = syscall1(SYSCALL_GET_DEVICE_INFO, 0xFFFFFFFF);
    *out_count = (uint32_t)result;
    return 0;
}

static void sysinfo_set_name(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    for (; i + 1u < cap && src[i] != '\0'; ++i) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

int64_t os_get_device_info(uint32_t index, system_device_t *out_info)
{
    if (out_info == NULL) {
        return -22;
    }
    int64_t result = syscall2(SYSCALL_GET_DEVICE_INFO, (uint64_t)index,
                              (uint64_t)(uintptr_t)out_info);
    if (result >= 0) {
        if (out_info->vendor_name[0] == '\0') {
            sysinfo_set_name(out_info->vendor_name, sizeof(out_info->vendor_name),
                             pci_vendor_name(out_info->vendor_id));
        }
        if (out_info->device_name[0] == '\0') {
            sysinfo_set_name(out_info->device_name, sizeof(out_info->device_name),
                             pci_device_name(out_info->vendor_id,
                                             out_info->device_id));
        }
    }
    return result;
}

int64_t os_get_graphics_info(system_graphics_info_t *out_info)
{
    if (out_info == NULL) {
        return -22;
    }
    int64_t result = syscall1(SYSCALL_GET_GRAPHICS_INFO,
                              (uint64_t)(uintptr_t)out_info);
    if (result >= 0) {

        const int no_pci = out_info->vendor_id == 0u && out_info->device_id == 0u;
        if (out_info->vendor[0] == '\0') {
            sysinfo_set_name(out_info->vendor, sizeof(out_info->vendor),
                             no_pci ? PCI_NAME_UNKNOWN_VENDOR
                                    : pci_vendor_name(out_info->vendor_id));
        }
        if (out_info->model[0] == '\0') {
            sysinfo_set_name(out_info->model, sizeof(out_info->model),
                             no_pci ? "Framebuffer"
                                    : pci_device_name(out_info->vendor_id,
                                                      out_info->device_id));
        }
    }
    return result;
}

int64_t os_get_arch_info(system_arch_info_t *out_info)
{
    if (out_info == NULL) {
        return -22;
    }
    return syscall1(SYSCALL_GET_ARCH_INFO, (uint64_t)(uintptr_t)out_info);
}

int64_t os_get_system_info(system_info_t *out_info)
{
    if (out_info == NULL) {
        return -22;
    }
    return syscall1(SYSCALL_GET_SYSTEM_INFO, (uint64_t)(uintptr_t)out_info);
}

int32_t os_audio_open(void)
{
    return os_errno_from_i32_status((int32_t)syscall0(SYSCALL_AUDIO_OPEN));
}

int32_t os_audio_get_info(os_audio_info_t *out_info)
{
    if (out_info == NULL) return -22;
    return os_errno_from_i32_status((int32_t)syscall1(
        SYSCALL_AUDIO_GET_INFO, (uint64_t)(uintptr_t)out_info));
}

int64_t os_audio_write(const void *pcm, uint64_t bytes)
{
    if (pcm == NULL || bytes == 0u || (bytes & 3u) != 0u) return -22;
    return os_errno_from_i64_status((int64_t)syscall2(
        SYSCALL_AUDIO_WRITE, (uint64_t)(uintptr_t)pcm, bytes));
}

int32_t os_audio_drain(uint32_t timeout_ms)
{
    return os_errno_from_i32_status((int32_t)syscall1(
        SYSCALL_AUDIO_DRAIN, timeout_ms));
}

int32_t os_audio_close(void)
{
    return os_errno_from_i32_status((int32_t)syscall0(SYSCALL_AUDIO_CLOSE));
}


int32_t os_audio_set_volume(uint32_t percent, int muted)
{
    return os_errno_from_i32_status((int32_t)syscall2(
        SYSCALL_AUDIO_SET_VOLUME, percent, muted != 0 ? 1u : 0u));
}

int32_t os_audio_get_volume(uint32_t *percent, int *muted)
{
    if (percent == NULL || muted == NULL) return -22;
    const int64_t packed = (int64_t)syscall0(SYSCALL_AUDIO_GET_VOLUME);
    if (packed < 0) return os_errno_from_i32_status((int32_t)packed);
    *percent = (uint32_t)packed & 0xFFu;
    *muted = (packed & 0x100) != 0;
    return 0;
}

int32_t get_process_debug_info(int32_t pid, process_debug_info_t *info_out)
{
    return os_errno_from_i32_status(
        (int32_t)syscall2(SYSCALL_GET_PROC_DEBUG_INFO,
                          (uint64_t)(int64_t)pid,
                          (uint64_t)(uintptr_t)info_out));
}

int32_t get_os_debug_info(os_debug_info_t *info_out)
{
    return os_errno_from_i32_status(
        (int32_t)syscall1(SYSCALL_GET_OS_DEBUG_INFO,
                          (uint64_t)(uintptr_t)info_out));
}

int32_t read_kernel_log(char *buf, uint32_t buf_size)
{
    if (buf == NULL || buf_size == 0u) {
        return -1;
    }
    return os_errno_from_i32_status(
        (int32_t)syscall2(SYSCALL_READ_KERNEL_LOG,
                          (uint64_t)(uintptr_t)buf,
                          (uint64_t)buf_size));
}

int64_t file_ioctl(int32_t fd, uint64_t request, void *arg)
{
    return (int64_t)syscall3(SYSCALL_IOCTL_EX, (uint64_t)(int64_t)fd,
                             request, (uint64_t)(uintptr_t)arg);
}

void *file_dev_mmap(int32_t fd, uint64_t offset, uint64_t length)
{
    int64_t address = (int64_t)syscall3(SYSCALL_FILE_DEV_MMAP,
                                        (uint64_t)(int64_t)fd, offset, length);
    if (address <= 0) return NULL;
    return (void *)(uintptr_t)address;
}

int64_t os_munmap(void *address, uint64_t length)
{
    return (int64_t)syscall2(SYSCALL_MUNMAP, (uint64_t)(uintptr_t)address,
                             length);
}

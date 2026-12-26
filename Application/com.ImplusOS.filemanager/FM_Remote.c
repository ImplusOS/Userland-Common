#include "FM.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../API/Source/LinuxEnv.h"
#include "../../API/Source/Session.h"
#include "Language.h"
#include "Process.h"

#define TOOL_PATH     "/usr/bin/remote-tool"
#define TOOL_SHELL    "/bin/busybox"
#define WAIT_NO_HANG  1
#define TOOL_BUSY     4
#define TEXT_MAX      8192u
#define USER_MAX      64u
#define HOST_MAX      128u
#define PORT_DEFAULT  22u
#define NAME_TRIES    10u
#define LEAVE_WAIT_MS 5000u

typedef struct {
    char     user[USER_MAX];
    char     host[HOST_MAX];
    char     path[FM_PATH_MAX];
    uint32_t port;
} address_t;

static struct {
    int32_t pid;
    char    target[FM_PATH_MAX];
    char    address[FM_EDIT_MAX];
} s = {.pid = -1};

bool fm_remote_available(void)
{
    return fm_path_exists(TOOL_PATH, NULL);
}

bool fm_remote_is_connecting(void)
{
    return s.pid >= 0;
}

static bool folder(char *out, size_t cap)
{
    char runtime[SESSION_PATH_MAX];
    if (!session_runtime_path("net", runtime, sizeof(runtime))) return false;
    return snprintf(out, cap, "%s", runtime) < (int)cap;
}

static bool is_plain(const char *text, const char *extra)
{
    if (text[0] == '\0' || text[0] == '-') return false;
    for (const char *p = text; *p != '\0'; ++p) {
        const bool known = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                           (*p >= '0' && *p <= '9') || strchr(extra, *p) != NULL;
        if (!known) return false;
    }
    return true;
}

static bool take(char *out, size_t cap, const char *from, size_t length)
{
    if (length >= cap) return false;
    memcpy(out, from, length);
    out[length] = '\0';
    return true;
}

static bool parse(const char *text, address_t *out)
{
    static const char *const schemes[] = {"sftp://", "ssh://"};
    memset(out, 0, sizeof(*out));
    out->port = PORT_DEFAULT;
    while (*text == ' ') ++text;
    for (size_t i = 0; i < sizeof(schemes) / sizeof(schemes[0]); ++i) {
        const size_t length = strlen(schemes[i]);
        if (strncmp(text, schemes[i], length) == 0) text += length;
    }
    size_t end = strcspn(text, "/");
    if (!take(out->path, sizeof(out->path), text + end, strlen(text + end))) return false;
    const char *at = memchr(text, '@', end);
    if (at != NULL) {
        if (!take(out->user, sizeof(out->user), text, (size_t)(at - text))) return false;
        end -= (size_t)(at - text) + 1u;
        text = at + 1;
    } else {
        session_t user;
        if (!session_get(&user)) return false;
        snprintf(out->user, sizeof(out->user), "%s", user.user);
    }
    const char *close = text[0] == '[' ? memchr(text, ']', end) : NULL;
    if (text[0] == '[' && close == NULL) return false;
    const char *from = close != NULL ? close : text;
    const char *colon = memchr(from, ':', end - (size_t)(from - text));
    const size_t host = colon != NULL ? (size_t)(colon - text) : end;
    if (!take(out->host, sizeof(out->host), text, host)) return false;
    if (colon != NULL) {
        char *stop = NULL;
        out->port = (uint32_t)strtoul(colon + 1, &stop, 10);
        if (stop == colon + 1 || stop != text + end || out->port == 0u || out->port > 65535u) {
            return false;
        }
    }
    return is_plain(out->user, "._-") && is_plain(out->host, close != NULL ? ".:[]%-" : ".-_");
}

static bool choose_target(const address_t *address, char *out, size_t cap)
{
    char base[FM_PATH_MAX];
    if (!folder(base, sizeof(base))) return false;
    for (uint32_t n = 1u; n < NAME_TRIES; ++n) {
        char copy[8] = "";
        if (n > 1u) snprintf(copy, sizeof(copy), "-%u", (unsigned)n);
        if (snprintf(out, cap, "%s/%s@%s%s", base, address->user, address->host, copy) >= (int)cap) {
            return false;
        }
        if (!fm_path_exists(out, NULL)) return true;
    }
    return false;
}

static int32_t start(const char *task, const char *const *extra, int32_t input)
{
    static linux_env_t env;
    char command[64];
    const int32_t stdio[3] = {input, -1, -1};
    snprintf(command, sizeof(command), "sh " TOOL_PATH " %s", task);
    linux_env_init(&env);
    (void)linux_env_add_session(&env);
    linux_env_add_entries(&env, extra);
    return process_spawn_with_stdio(TOOL_SHELL, command, linux_env_entries(&env), stdio);
}

fm_remote_result_t fm_remote_connect(const char *text, const char *password)
{
    address_t address;
    if (fm_remote_is_connecting()) return REMOTE_BUSY;
    if (!parse(text, &address)) return REMOTE_BAD_ADDRESS;
    if (!choose_target(&address, s.target, sizeof(s.target))) return REMOTE_FAILED;

    char remote[USER_MAX + HOST_MAX + FM_PATH_MAX + 16u];
    char port[16], target[FM_PATH_MAX + 8u], ask[8];
    snprintf(remote, sizeof(remote), "REMOTE=%s@%s:%s", address.user, address.host, address.path);
    snprintf(port, sizeof(port), "PORT=%u", (unsigned)address.port);
    snprintf(target, sizeof(target), "TARGET=%s", s.target);
    snprintf(ask, sizeof(ask), "ASK=%u", password[0] != '\0' ? 1u : 0u);
    const char *const extra[] = {remote, port, target, ask, NULL};

    int32_t secret[2] = {-1, -1};
    if (file_pipe(secret) != 0) return REMOTE_FAILED;
    (void)file_write(secret[1], password, strlen(password));
    (void)file_write(secret[1], "\n", 1u);
    (void)file_close(secret[1]);
    s.pid = start("connect", extra, secret[0]);
    (void)file_close(secret[0]);
    snprintf(s.address, sizeof(s.address), "%s", text);
    return s.pid >= 0 ? REMOTE_CONNECTING : REMOTE_FAILED;
}

static char *read_small(const char *path)
{
    char *text = malloc(TEXT_MAX);
    const int32_t fd = text != NULL ? file_open(path, 0u) : -1;
    if (fd < 0) {
        free(text);
        return NULL;
    }
    size_t used = 0u;
    int64_t n;
    while (used + 1u < TEXT_MAX && (n = file_read(fd, text + used, TEXT_MAX - 1u - used)) > 0) {
        used += (size_t)n;
    }
    (void)file_close(fd);
    text[used] = '\0';
    return text;
}

static fm_remote_result_t why_refused(void)
{
    static const struct {
        const char        *words;
        fm_remote_result_t result;
    } known[] = {
        {"HOST IDENTIFICATION HAS CHANGED", REMOTE_KEY_CHANGED},
        {"Host key verification failed", REMOTE_KEY_CHANGED},
        {"Permission denied", REMOTE_REFUSED},
        {"Could not resolve", REMOTE_NOT_FOUND},
        {"timed out", REMOTE_NO_ANSWER},
        {"refused", REMOTE_NO_ANSWER},
        {"No route", REMOTE_NO_ANSWER},
        {"unreachable", REMOTE_NO_ANSWER},
        {"No such file", REMOTE_NO_FOLDER},
    };
    char path[FM_PATH_MAX + 8u];
    snprintf(path, sizeof(path), "%s.log", s.target);
    char *text = read_small(path);
    fm_remote_result_t result = REMOTE_FAILED;
    for (size_t i = sizeof(known) / sizeof(known[0]); text != NULL && i != 0u; --i) {
        if (strstr(text, known[i - 1u].words) != NULL) result = known[i - 1u].result;
    }
    free(text);
    (void)file_unlink(path);
    return result;
}

fm_remote_result_t fm_remote_poll(char *target, size_t cap)
{
    int32_t status = 0;
    if (s.pid < 0) return REMOTE_IDLE;
    if (process_waitpid(s.pid, &status, WAIT_NO_HANG) != s.pid) return REMOTE_CONNECTING;
    s.pid = -1;
    snprintf(target, cap, "%s", s.target);
    return status == 0 ? REMOTE_CONNECTED : why_refused();
}

const char *fm_remote_address(void)
{
    return s.address;
}

fm_remote_result_t fm_remote_disconnect(const char *target)
{
    char variable[FM_PATH_MAX + 8u];
    snprintf(variable, sizeof(variable), "TARGET=%s", target);
    const char *const extra[] = {variable, NULL};
    const int32_t pid = start("disconnect", extra, -1);
    const uint64_t until = get_uptime_ms() + LEAVE_WAIT_MS;
    int32_t status = 0;
    if (pid < 0) return REMOTE_FAILED;
    while (process_waitpid(pid, &status, WAIT_NO_HANG) != pid) {
        if (get_uptime_ms() > until) return REMOTE_FAILED;
        sleep_ms(10);
    }
    return status == 0 ? REMOTE_IDLE : status == TOOL_BUSY ? REMOTE_BUSY : REMOTE_FAILED;
}

void fm_remote_each(void (*found)(const char *target))
{
    char base[FM_PATH_MAX];
    if (!folder(base, sizeof(base))) return;
    const size_t length = strlen(base);
    char *text = read_small("/proc/mounts");
    char *line = text;
    while (line != NULL && *line != '\0') {
        char *next = strchr(line, '\n');
        if (next != NULL) *next++ = '\0';
        char *target = strchr(line, ' ');
        char *end = target != NULL ? strchr(target + 1, ' ') : NULL;
        if (end != NULL) {
            *end = '\0';
            ++target;
            if (strncmp(target, base, length) == 0 && target[length] == '/') found(target);
        }
        line = next;
    }
    free(text);
}

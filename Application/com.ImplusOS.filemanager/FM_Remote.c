#include "FM.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../API/Source/LinuxEnv.h"
#include "../../API/Source/Session.h"
#include "Language.h"
#include "Process.h"

#define TOOL_PATH     "/usr/bin/remote-tool"
#define VAULT_PROGRAM "/usr/bin/gocryptfs"
#define VAULT_FILE    "gocryptfs.conf"
#define VAULT_NOTES   ".vault"
#define VAULT_NAME    64u
#define TOOL_SHELL    "/bin/busybox"
#define WAIT_NO_HANG  1
#define TOOL_BUSY     4
#define TEXT_MAX      8192u
#define USER_MAX      64u
#define HOST_MAX      128u
#define PORT_DEFAULT  22u
#define SMB_PORT      445u
#define SMB_SETTINGS  ".smb"
#define SMB_GUEST     "guest"
#define NFS_PROGRAM   "/Userland/com.ImplusOS.nfs/com.ImplusOS.nfs.elf"
#define NFS_WISH_MAX  512u
#define ID_DIGITS     10u
#define NAME_TRIES    10u
#define LEAVE_WAIT_MS 5000u

typedef enum {
    FILE_KIND_SSH,
    FILE_KIND_SMB,
    FILE_KIND_NFS,
} kind_t;

typedef struct {
    char     user[USER_MAX];
    char     host[HOST_MAX];
    char     path[FM_PATH_MAX];
    uint32_t port;
    kind_t   kind;
    bool     user_given;
} address_t;

static struct {
    int32_t pid;
    char    target[FM_PATH_MAX];
    char    address[FM_EDIT_MAX];
    bool    vault;
    bool    nfs;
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

bool fm_remote_holds(const char *path)
{
    char base[FM_PATH_MAX];
    return folder(base, sizeof(base)) && fm_is_inside(path, base);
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

static bool is_share_path(char *path)
{
    size_t length = strlen(path);
    while (length != 0u && path[length - 1u] == '/') path[--length] = '\0';
    for (const char *p = path; *p != '\0'; ++p) {
        if ((unsigned char)*p < 0x20u || *p == '\\' || *p == '"') return false;
    }
    return strstr(path, "/..") == NULL;
}

static void describe(const address_t *address, char *out, size_t cap)
{
    char share[USER_MAX] = "";
    if (address->kind == FILE_KIND_SSH) {
        snprintf(out, cap, "%s@%s", address->user, address->host);
        return;
    }
    if (address->kind == FILE_KIND_NFS) {
        const char *last = fm_basename(address->path);
        (void)take(share, sizeof(share), last, strlen(last));
    } else if (address->path[0] == '/') {
        const size_t length = strcspn(address->path + 1, "/");
        (void)take(share, sizeof(share), address->path + 1, length);
    }
    if (is_plain(share, "._-")) snprintf(out, cap, "%s@%s", share, address->host);
    else snprintf(out, cap, "%s", address->host);
}

static bool take_id(const char **text, char *out)
{
    const size_t digits = strspn(*text, "0123456789");
    if (digits == 0u || digits > ID_DIGITS || strtoull(*text, NULL, 10) > UINT32_MAX) return false;
    memcpy(out, *text, digits);
    out[digits] = '\0';
    *text += digits;
    return true;
}

static bool split_ids(const char *user, char uid[ID_DIGITS + 1u], char gid[ID_DIGITS + 1u])
{
    uid[0] = gid[0] = '\0';
    if (user[0] == '\0') return true;
    if (!take_id(&user, uid)) return false;
    if (*user == '\0') return true;
    ++user;
    return user[-1] == '.' && take_id(&user, gid) && *user == '\0';
}

static bool parse(const char *text, address_t *out)
{
    static const struct {
        const char *words;
        kind_t      kind;
        uint32_t    port;
    } schemes[] = {
        {"sftp://", FILE_KIND_SSH, PORT_DEFAULT},
        {"ssh://", FILE_KIND_SSH, PORT_DEFAULT},
        {"smb://", FILE_KIND_SMB, SMB_PORT},
        {"nfs://", FILE_KIND_NFS, 0u},
    };
    memset(out, 0, sizeof(*out));
    while (*text == ' ') ++text;
    out->port = PORT_DEFAULT;
    for (size_t i = 0; i < sizeof(schemes) / sizeof(schemes[0]); ++i) {
        const size_t length = strlen(schemes[i].words);
        if (strncmp(text, schemes[i].words, length) != 0) continue;
        out->kind = schemes[i].kind;
        out->port = schemes[i].port;
        text += length;
        break;
    }
    size_t end = strcspn(text, "/");
    if (!take(out->path, sizeof(out->path), text + end, strlen(text + end))) return false;
    const char *at = memchr(text, '@', end);
    if (at != NULL) {
        if (!take(out->user, sizeof(out->user), text, (size_t)(at - text))) return false;
        out->user_given = true;
        end -= (size_t)(at - text) + 1u;
        text = at + 1;
    } else if (out->kind != FILE_KIND_NFS) {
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
    if (out->kind == FILE_KIND_SMB && out->port != SMB_PORT) return false;
    if (out->kind != FILE_KIND_SSH && !is_share_path(out->path)) return false;
    if (out->kind == FILE_KIND_NFS) {
        char uid[ID_DIGITS + 1u], gid[ID_DIGITS + 1u];
        return split_ids(out->user, uid, gid) && is_plain(out->host, ".-_");
    }
    return is_plain(out->user, "._-") && is_plain(out->host, close != NULL ? ".:[]%-" : ".-_");
}

static bool free_name(const char *base, const char *name, char *out, size_t cap)
{
    for (uint32_t n = 1u; n < NAME_TRIES; ++n) {
        char copy[8] = "";
        if (n > 1u) snprintf(copy, sizeof(copy), "-%u", (unsigned)n);
        if (snprintf(out, cap, "%s/%s%s", base, name, copy) >= (int)cap) {
            return false;
        }
        if (!fm_path_exists(out, NULL)) return true;
    }
    return false;
}

static bool choose_target(const address_t *address, char *out, size_t cap)
{
    char base[FM_PATH_MAX], name[USER_MAX + HOST_MAX + 2u];
    if (!folder(base, sizeof(base))) return false;
    describe(address, name, sizeof(name));
    return free_name(base, name, out, cap);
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

static fm_remote_result_t begin(const char *task, const char *const *extra, const char *password)
{
    int32_t secret[2] = {-1, -1};
    if (file_pipe(secret) != 0) return REMOTE_FAILED;
    (void)file_write(secret[1], password, strlen(password));
    (void)file_write(secret[1], "\n", 1u);
    (void)file_close(secret[1]);
    s.pid = start(task, extra, secret[0]);
    (void)file_close(secret[0]);
    return s.pid >= 0 ? REMOTE_CONNECTING : REMOTE_FAILED;
}

static fm_remote_result_t begin_nfs(const address_t *address)
{
    char wish[NFS_WISH_MAX], uid[ID_DIGITS + 1u], gid[ID_DIGITS + 1u], port[8] = "";
    char parent[FM_PATH_MAX];
    if (address->port != 0u) snprintf(port, sizeof(port), "%u", (unsigned)address->port);
    if (!split_ids(address->user, uid, gid) || !folder(parent, sizeof(parent))) {
        return REMOTE_BAD_ADDRESS;
    }
    const int wrote = snprintf(wish, sizeof(wish), "%s\n%s\n%s\n%s\n%s\n%s\n", address->host, port,
                               uid, gid, address->path[0] != '\0' ? address->path : "/", s.target);
    if (wrote < 0 || wrote >= (int)sizeof(wish)) return REMOTE_BAD_ADDRESS;
    (void)file_mkdir(parent);
    s.pid = process_spawn_with_arg(NFS_PROGRAM, wish);
    return s.pid >= 0 ? REMOTE_CONNECTING : REMOTE_FAILED;
}

fm_remote_result_t fm_remote_connect(const char *text, const char *password)
{
    address_t address;
    if (fm_remote_is_connecting()) return REMOTE_BUSY;
    if (!parse(text, &address)) return REMOTE_BAD_ADDRESS;
    if (!choose_target(&address, s.target, sizeof(s.target))) return REMOTE_FAILED;
    s.vault = false;
    s.nfs = address.kind == FILE_KIND_NFS;
    snprintf(s.address, sizeof(s.address), "%s", text);
    if (s.nfs) return begin_nfs(&address);

    char remote[USER_MAX + HOST_MAX + FM_PATH_MAX + 16u];
    char port[16], target[FM_PATH_MAX + 8u], ask[8];
    snprintf(remote, sizeof(remote), "REMOTE=%s@%s:%s", address.user, address.host, address.path);
    snprintf(port, sizeof(port), "PORT=%u", (unsigned)address.port);
    snprintf(target, sizeof(target), "TARGET=%s", s.target);
    snprintf(ask, sizeof(ask), "ASK=%u", password[0] != '\0' ? 1u : 0u);
    char host[HOST_MAX + 8u], login[USER_MAX + 8u], path[FM_PATH_MAX + 8u];
    snprintf(host, sizeof(host), "HOST=%s", address.host);
    const bool named = address.user_given || password[0] != '\0';
    snprintf(login, sizeof(login), "LOGIN=%s", named ? address.user : SMB_GUEST);
    snprintf(path, sizeof(path), "FOLDER=%s", address.path);
    const char *const ssh[] = {"KIND=ssh", remote, port, target, ask, NULL};
    const char *const smb[] = {"KIND=smb", host, login, path, target,
                               named ? "PLAIN=" : "PLAIN=1", NULL};

    return begin("connect", address.kind == FILE_KIND_SMB ? smb : ssh, password);
}

bool fm_vault_available(void)
{
    return fm_remote_available() && fm_path_exists(VAULT_PROGRAM, NULL);
}

bool fm_vault_is(const char *path)
{
    char file[FM_PATH_MAX];
    fm_join(path, VAULT_FILE, file, sizeof(file));
    return fm_vault_available() && fm_path_exists(file, NULL);
}

fm_remote_result_t fm_vault_open(const char *path, const char *password, bool create)
{
    char base[FM_PATH_MAX], name[VAULT_NAME], vault[FM_PATH_MAX + 8u], target[FM_PATH_MAX + 8u];
    if (fm_remote_is_connecting()) return REMOTE_BUSY;
    if (!folder(base, sizeof(base))) return REMOTE_FAILED;
    snprintf(name, sizeof(name), "%s", fm_basename(path));
    for (char *p = name; *p != '\0'; ++p) {
        if ((unsigned char)*p <= 0x20u || *p == '\\') *p = '_';
    }
    if (!free_name(base, name, s.target, sizeof(s.target))) return REMOTE_FAILED;
    snprintf(vault, sizeof(vault), "VAULT=%s", path);
    snprintf(target, sizeof(target), "TARGET=%s", s.target);
    const char *const extra[] = {vault, target, NULL};
    s.vault = true;
    s.nfs = false;
    snprintf(s.address, sizeof(s.address), "%s", path);
    return begin(create ? "vault-create" : "vault-open", extra, password);
}

bool fm_remote_is_vault(void)
{
    return s.vault;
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

static char *read_note(const char *target, const char *inside, const char *file)
{
    char path[FM_PATH_MAX + 32u];
    const char *name = strrchr(target, '/');
    if (name == NULL) return NULL;
    snprintf(path, sizeof(path), "%.*s/%s%s%s", (int)(name - target), target, inside, name, file);
    return read_small(path);
}

static bool is_mounted(const char *target)
{
    char words[FM_PATH_MAX + 4u];
    snprintf(words, sizeof(words), " %s ", target);
    char *text = read_small("/proc/mounts");
    const bool found = text != NULL && strstr(text, words) != NULL;
    free(text);
    return found;
}

static bool start_folder(const char *target, char *out, size_t cap)
{
    char *inner = read_note(target, SMB_SETTINGS, "/folder");
    const int wrote = inner != NULL && inner[0] != '\0'
                          ? snprintf(out, cap, "%s/%s", target, inner)
                          : snprintf(out, cap, "%s", target);
    free(inner);
    return wrote > 0 && wrote < (int)cap;
}

fm_remote_result_t fm_remote_poll(char *target, size_t cap)
{
    int32_t status = 0;
    if (s.pid < 0) return REMOTE_IDLE;
    const bool ended = process_waitpid(s.pid, &status, WAIT_NO_HANG) == s.pid;
    if (!ended && !(s.nfs && is_mounted(s.target))) return REMOTE_CONNECTING;
    s.pid = -1;
    if (ended && (s.nfs || status != 0)) {
        const fm_remote_result_t why = why_refused();
        return s.nfs && why == REMOTE_REFUSED ? REMOTE_NOT_SHARED : why;
    }
    return start_folder(s.target, target, cap) ? REMOTE_CONNECTED : REMOTE_FAILED;
}

const char *fm_remote_address(void)
{
    return s.address;
}

fm_remote_result_t fm_remote_disconnect(const char *path)
{
    char variable[FM_PATH_MAX + 8u], base[FM_PATH_MAX];
    if (!folder(base, sizeof(base)) || strncmp(path, base, strlen(base)) != 0 ||
        path[strlen(base)] != '/') return REMOTE_FAILED;
    const size_t start_of_name = strlen(base) + 1u;
    snprintf(variable, sizeof(variable), "TARGET=%.*s",
             (int)(start_of_name + strcspn(path + start_of_name, "/")), path);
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

void fm_remote_each(void (*found)(const char *name, const char *path, const char *vault))
{
    char base[FM_PATH_MAX], path[FM_PATH_MAX];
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
            if (strncmp(target, base, length) == 0 && target[length] == '/' &&
                start_folder(target, path, sizeof(path))) {
                char *vault = read_note(target, VAULT_NOTES, "");
                found(target + length + 1u, path, vault);
                free(vault);
            }
        }
        line = next;
    }
    free(text);
}

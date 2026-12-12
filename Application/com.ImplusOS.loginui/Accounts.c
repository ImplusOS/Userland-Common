#include "Accounts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "File.h"
#include "Session.h"

#include "Crypto/Crypto.h"

/* See Accounts.h. */

#define DB_MAX_BYTES   (256u * 1024u)
#define ETC_MAX_BYTES  (64u * 1024u)

/* ------------------------------------------------------------ files */

/* The whole of a small file, NUL-terminated (free() it), or NULL. */
static char *read_text(const char *path, uint32_t max_bytes, uint32_t *len_out)
{
    if (len_out) *len_out = 0u;
    file_stat_t st;
    if (file_stat(path, &st) < 0 || !st.exists || st.is_dir || st.size > max_bytes)
        return NULL;
    int32_t fd = file_open(path, 0);
    if (fd < 0) return NULL;
    char *buf = malloc((size_t)st.size + 1u);
    if (!buf) {
        (void)file_close(fd);
        return NULL;
    }
    uint32_t got = 0u;
    while (got < st.size) {
        int64_t n = file_read(fd, buf + got, st.size - got);
        if (n <= 0) break;
        got += (uint32_t)n;
    }
    (void)file_close(fd);
    if (got != st.size) {
        free(buf);
        return NULL;
    }
    buf[got] = '\0';
    if (len_out) *len_out = got;
    return buf;
}

/* Replace `path` whole: write a sibling, then rename it over the old one,
 * so a reader -- or a power cut -- never sees half a store. */
static bool write_text_atomic(const char *path, const char *text, size_t len)
{
    char tmp[SESSION_PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.new", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return false;
    (void)file_unlink(tmp);
    int32_t fd = file_creat(tmp);
    if (fd < 0) return false;
    int64_t written = file_write(fd, text, (uint64_t)len);
    (void)file_close(fd);
    if (written != (int64_t)len || file_rename(tmp, path) < 0) {
        (void)file_unlink(tmp);
        return false;
    }
    return true;
}

/* A one-line /run file. */
static void write_value(const char *path, const char *value)
{
    (void)write_text_atomic(path, value, strlen(value));
}

/* ------------------------------------------------------------ the store */

/* The store's text: the disk's, or this boot's when the disk has none. */
static char *db_read(void)
{
    char *text = read_text(ACCOUNTS_DB_FILE, DB_MAX_BYTES, NULL);
    if (!text) text = read_text(ACCOUNTS_DB_FILE_VOLATILE, DB_MAX_BYTES, NULL);
    return text;
}

/* Split one record into its three fields. */
static bool parse_record(const char *line, char *name, size_t name_sz,
                         char *salt, size_t salt_sz, char *hash, size_t hash_sz)
{
    const char *c1 = strchr(line, ':');
    if (!c1) return false;
    const char *c2 = strchr(c1 + 1, ':');
    if (!c2) return false;
    size_t nl = (size_t)(c1 - line);
    size_t sl = (size_t)(c2 - c1 - 1);
    size_t hl = strlen(c2 + 1);
    while (hl > 0u && (c2[hl] == '\r' || c2[hl] == ' ')) hl--;
    if (nl == 0u || nl >= name_sz || sl >= salt_sz || hl >= hash_sz) return false;
    memcpy(name, line, nl);
    name[nl] = '\0';
    memcpy(salt, c1 + 1, sl);
    salt[sl] = '\0';
    memcpy(hash, c2 + 1, hl);
    hash[hl] = '\0';
    return true;
}

/* Call `fn` for each record in order; stops when it returns true. */
typedef bool (*record_fn)(void *ctx, uint32_t index, const char *name,
                          const char *salt, const char *hash);

static void db_each(record_fn fn, void *ctx)
{
    char *text = db_read();
    if (!text) return;
    uint32_t index = 0u;
    char *line = text;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char name[64], salt[96], hash[96];
        if (line[0] && line[0] != '#' &&
            parse_record(line, name, sizeof(name), salt, sizeof(salt),
                         hash, sizeof(hash))) {
            if (fn(ctx, index, name, salt, hash)) break;
            ++index;
        }
        if (!nl) break;
        line = nl + 1;
    }
    free(text);
}

typedef struct {
    account_t *out;
    uint32_t   cap;
    uint32_t   count;
} load_ctx_t;

static bool load_one(void *ctx, uint32_t index, const char *name,
                     const char *salt, const char *hash)
{
    (void)salt;
    (void)hash;
    load_ctx_t *c = ctx;
    if (c->count >= c->cap) return true;
    if (strlen(name) > ACCOUNT_NAME_MAX) return false;   /* not ours */
    account_t *a = &c->out[c->count++];
    memset(a, 0, sizeof(*a));
    strcpy(a->name, name);
    a->uid = ACCOUNT_UID_FIRST + index;
    return false;
}

uint32_t accounts_load(account_t *out, uint32_t cap)
{
    load_ctx_t ctx = { out, cap, 0u };
    if (out && cap) db_each(load_one, &ctx);
    return ctx.count;
}

/* ------------------------------------------------------------ names */

static char lower_ascii(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool same_name(const char *a, const char *b)
{
    while (*a && *b) {
        if (lower_ascii(*a) != lower_ascii(*b)) return false;
        ++a;
        ++b;
    }
    return *a == *b;
}

/* Whether /etc/passwd already names `name` -- root, nobody, and whatever
 * else the image ships -- with a uid outside the accounts' range. */
static bool is_system_account(const char *name)
{
    static const char *const fixed[] = {
        "root", "daemon", "bin", "sys", "sync", "nobody", "nogroup",
        "messagebus", "systemd", "home", "tmp",
    };
    for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); ++i)
        if (same_name(name, fixed[i])) return true;

    char *text = read_text("/etc/passwd", ETC_MAX_BYTES, NULL);
    if (!text) return false;
    bool found = false;
    size_t nlen = strlen(name);
    for (char *line = text; *line && !found;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        const char *colon = strchr(line, ':');
        if (colon && (size_t)(colon - line) == nlen &&
            strncmp(line, name, nlen) == 0) {
            /* name:x:uid:... */
            const char *p = strchr(colon + 1, ':');
            uint32_t uid = p ? (uint32_t)strtoul(p + 1, NULL, 10) : 0u;
            found = uid < ACCOUNT_UID_FIRST || uid >= 60000u;
        }
        if (!nl) break;
        line = nl + 1;
    }
    free(text);
    return found;
}

const char *accounts_check_name(const char *name,
                                const account_t *list, uint32_t count)
{
    size_t len = name ? strlen(name) : 0u;
    if (len == 0u) return "ユーザー名を入力してください。";
    if (len > ACCOUNT_NAME_MAX) return "ユーザー名は 32 文字までです。";
    if (!((name[0] >= 'a' && name[0] <= 'z') || name[0] == '_'))
        return "ユーザー名は英小文字か _ で始めてください。";
    for (size_t i = 0; i < len; ++i) {
        char c = name[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '_' || c == '-';
        if (!ok) return "使える文字は英小文字・数字・_・- だけです。";
    }
    for (uint32_t i = 0; i < count; ++i)
        if (same_name(name, list[i].name)) return "そのユーザーはすでにあります。";
    if (is_system_account(name)) return "その名前はシステムが使っています。";
    if (count >= ACCOUNTS_MAX) return "これ以上ユーザーを作成できません。";
    return NULL;
}

/* ------------------------------------------------------------ passwords */

static bool hash_eq_ct(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la != lb) return false;
    uint8_t d = 0u;
    for (size_t i = 0; i < la; ++i) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0u;
}

typedef struct {
    const char *name;
    char        salt[96];
    char        hash[96];
    bool        found;
} lookup_ctx_t;

static bool lookup_one(void *ctx, uint32_t index, const char *name,
                       const char *salt, const char *hash)
{
    (void)index;
    lookup_ctx_t *c = ctx;
    if (strcmp(name, c->name) != 0) return false;
    strcpy(c->salt, salt);
    strcpy(c->hash, hash);
    c->found = true;
    return true;
}

bool accounts_verify(const char *name, const char *password)
{
    if (!name || !password) return false;
    lookup_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.name = name;
    db_each(lookup_one, &ctx);
    if (!ctx.found) return false;
    char calc[96];
    bool ok = crypto_hash_password_hex(password, ctx.salt, calc) == 0 &&
              hash_eq_ct(ctx.hash, calc);
    if (!ok && crypto_hash_password_hex_legacy(password, ctx.salt, calc) == 0 &&
        hash_eq_ct(ctx.hash, calc))
        ok = true;
    memset(calc, 0, sizeof(calc));
    return ok;
}

/* The store with `line` added, saved where it lasts if it can be. */
static bool db_append(const char *line)
{
    uint32_t old_len = 0u;
    char *old = read_text(ACCOUNTS_DB_FILE, DB_MAX_BYTES, &old_len);
    if (!old) old = read_text(ACCOUNTS_DB_FILE_VOLATILE, DB_MAX_BYTES, &old_len);
    size_t add = strlen(line);
    bool need_nl = old_len > 0u && old[old_len - 1u] != '\n';
    size_t total = old_len + (need_nl ? 1u : 0u) + add;
    char *text = malloc(total + 1u);
    if (!text) {
        free(old);
        return false;
    }
    size_t at = 0u;
    if (old_len) {
        memcpy(text, old, old_len);
        at = old_len;
    }
    if (need_nl) text[at++] = '\n';
    memcpy(text + at, line, add);
    text[total] = '\0';
    free(old);

    bool ok = session_make_dirs(SESSION_HOME_ROOT) &&
              write_text_atomic(ACCOUNTS_DB_FILE, text, total);
    if (!ok) {
        (void)session_make_dirs("/var/System");
        ok = write_text_atomic(ACCOUNTS_DB_FILE_VOLATILE, text, total);
    }
    free(text);
    return ok;
}

bool accounts_create(const char *name, const char *password)
{
    uint8_t salt_bytes[16];
    char salt_hex[33], hash_hex[65], line[192];
    crypto_generate_salt_bytes(salt_bytes, sizeof(salt_bytes));
    crypto_hex_encode(salt_bytes, sizeof(salt_bytes), salt_hex);
    if (crypto_hash_password_hex(password, salt_hex, hash_hex) < 0) return false;
    int n = snprintf(line, sizeof(line), "%s:%s:%s\n", name, salt_hex, hash_hex);
    if (n <= 0 || (size_t)n >= sizeof(line)) return false;
    return db_append(line);
}

/* ------------------------------------------------------------ the session */

/* The folders a desktop user expects, and the XDG base directories Linux
 * programs keep their settings in. */
static const char *const k_home_dirs[] = {
    "Desktop", "Documents", "Downloads", "Music", "Pictures", "Videos",
    ".config", ".cache", ".local/share", ".local/state",
};

/* xdg-user-dirs' map of the same folders, which GTK's file chooser and
 * g_get_user_special_dir() read. Written once; the user may edit it. */
static const char k_user_dirs[] =
    "# Written by com.ImplusOS.loginui when this folder was made.\n"
    "XDG_DESKTOP_DIR=\"$HOME/Desktop\"\n"
    "XDG_DOCUMENTS_DIR=\"$HOME/Documents\"\n"
    "XDG_DOWNLOAD_DIR=\"$HOME/Downloads\"\n"
    "XDG_MUSIC_DIR=\"$HOME/Music\"\n"
    "XDG_PICTURES_DIR=\"$HOME/Pictures\"\n"
    "XDG_VIDEOS_DIR=\"$HOME/Videos\"\n"
    "XDG_TEMPLATES_DIR=\"$HOME\"\n"
    "XDG_PUBLICSHARE_DIR=\"$HOME\"\n";

static bool make_home(const char *home)
{
    if (!session_make_dirs(home)) return false;
    char path[SESSION_PATH_MAX];
    for (size_t i = 0; i < sizeof(k_home_dirs) / sizeof(k_home_dirs[0]); ++i) {
        int n = snprintf(path, sizeof(path), "%s/%s", home, k_home_dirs[i]);
        if (n > 0 && (size_t)n < sizeof(path)) (void)session_make_dirs(path);
    }
    int n = snprintf(path, sizeof(path), "%s/.config/user-dirs.dirs", home);
    file_stat_t st;
    if (n > 0 && (size_t)n < sizeof(path) &&
        !(file_stat(path, &st) == 0 && st.exists))
        (void)write_text_atomic(path, k_user_dirs, sizeof(k_user_dirs) - 1u);
    return true;
}

/* The third field of a passwd/group line ("name:x:id:..."). */
static uint32_t line_id(const char *line)
{
    const char *p = strchr(line, ':');
    if (p) p = strchr(p + 1, ':');
    return p ? (uint32_t)strtoul(p + 1, NULL, 10) : 0u;
}

/* /etc/passwd or /etc/group (the tmpfs layer over the image's): the
 * system lines kept, the image's placeholder account (uid 1000, "implus")
 * and any other regular one replaced by `list`. */
static void write_etc(const char *path, bool passwd,
                      const account_t *list, uint32_t count)
{
    char *old = read_text(path, ETC_MAX_BYTES, NULL);
    size_t cap = (old ? strlen(old) : 0u) + 2u + (size_t)count * 160u;
    char *text = malloc(cap);
    if (!text) {
        free(old);
        return;
    }
    size_t at = 0u;
    for (char *line = old; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        uint32_t id = line_id(line);
        if (line[0] && (id < ACCOUNT_UID_FIRST || id >= 60000u)) {
            int n = snprintf(text + at, cap - at, "%s\n", line);
            if (n > 0 && (size_t)n < cap - at) at += (size_t)n;
        }
        if (!nl) break;
        line = nl + 1;
    }
    for (uint32_t i = 0; i < count; ++i) {
        int n = passwd
            ? snprintf(text + at, cap - at, "%s:x:%u:%u:%s:%s/%s:/bin/sh\n",
                       list[i].name, list[i].uid, list[i].uid, list[i].name,
                       SESSION_HOME_ROOT, list[i].name)
            : snprintf(text + at, cap - at, "%s:x:%u:\n",
                       list[i].name, list[i].uid);
        if (n > 0 && (size_t)n < cap - at) at += (size_t)n;
    }
    (void)write_text_atomic(path, text, at);
    free(text);
    free(old);
}

void accounts_begin_session(const account_t *account,
                            const account_t *list, uint32_t count)
{
    char home[SESSION_PATH_MAX];
    int n = snprintf(home, sizeof(home), "%s/%s", SESSION_HOME_ROOT, account->name);
    if (n <= 0 || (size_t)n >= sizeof(home) || !make_home(home))
        strcpy(home, "/tmp");

    write_etc("/etc/passwd", true, list, count);
    write_etc("/etc/group", false, list, count);

    char uid[16];
    snprintf(uid, sizeof(uid), "%u", account->uid);
    (void)session_make_dirs("/run");
    /* The user and uid before the home: session_get() wants all three, and
     * the home is what it checks last. */
    write_value(SESSION_USER_FILE, account->name);
    write_value(SESSION_UID_FILE, uid);
    write_value(SESSION_HOME_FILE, home);

    /* /run/user/<uid> (Session.h, SESSION_RUNTIME_ROOT). */
    char runtime[SESSION_PATH_MAX];
    n = snprintf(runtime, sizeof(runtime), "%s/%u", SESSION_RUNTIME_ROOT, account->uid);
    if (n > 0 && (size_t)n < sizeof(runtime)) (void)session_make_dirs(runtime);
}

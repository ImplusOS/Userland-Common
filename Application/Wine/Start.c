#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "File.h"
#include "Process.h"
#include "Session.h"
#include "XSession.h"

/* The launcher provides a visible, deterministic Wine smoke test. To run a
 * Windows program instead, place its command line in
 * /Userland/Wine/Resource/launch.args; the first token is passed to wine as
 * the program name and the remaining tokens as its arguments. The file is
 * optional so the image remains useful without shipping proprietary PE
 * software. A desktop entry can also name the program after the launcher's
 * path -- PuTTY's does, with the Unix path of the putty.exe staged under
 * /Userland/Wine/Programs/, which wine maps through its Z: drive.
 *
 * A program that has to be installed before it runs -- Steam: only its
 * installer is staged, and what it installs goes into the signed-in user's
 * prefix -- is named by a description file instead
 * ("Exec=/Userland/Wine/Wine.ELF /Userland/Wine/Programs/Steam/Steam.program",
 * format below at wine_program_t). The launcher runs the installer first
 * when the installed program is not in the prefix yet, then the program. */
#define WINE_DEFAULT_ARGS "winecfg.exe"
#define WINE_LOADER_PATH "/usr/lib/wine/wine64"
#define WINE_ARGS_FILE "/Userland/Wine/Resource/launch.args"
#define WINE_PROGRAM_SUFFIX ".program"
/* Exit status of wine64 when it ran without a usable prefix ("could not
 * load kernel32.dll"), and how many times to wait for wineboot again. */
#define WINE_STATUS_PREFIX_NOT_READY 53
#define WINE_PREFIX_RETRIES 4u

#define WINE_ARGS_MAX 512u
#define WINE_PATH_MAX 512u

static uint32_t text_length(const char *text)
{
    uint32_t n = 0u;
    while (text[n] != '\0') ++n;
    return n;
}

static void copy_args(char *out, uint32_t capacity, const char *in,
                      uint32_t length)
{
    uint32_t at = 0u;
    for (uint32_t i = 0u; i < length && at + 1u < capacity; ++i) {
        char c = in[i];
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        out[at++] = c;
    }
    while (at != 0u && out[at - 1u] == ' ') --at;
    out[at] = '\0';
}

static const char *wine_args(void)
{
    static char args[WINE_ARGS_MAX];
    char file_args[sizeof(args) - 1u];
    /* A desktop entry may name the Windows program after the launcher's
     * path ("Exec=/Userland/Wine/Wine.ELF explorer.exe"); that wins over
     * the image-wide launch.args file, so several Start-menu rows can share
     * this launcher. */
    if (process_get_launch_argument(file_args, (uint32_t)sizeof(file_args)) >= 0) {
        copy_args(args, (uint32_t)sizeof(args), file_args, text_length(file_args));
        if (args[0] != '\0') return args;
    }
    int32_t fd = file_open(WINE_ARGS_FILE, 0);
    if (fd >= 0) {
        int64_t got = file_read(fd, file_args, sizeof(file_args));
        (void)file_close(fd);
        if (got > 0) {
            copy_args(args, (uint32_t)sizeof(args), file_args, (uint32_t)got);
            if (args[0] != '\0') return args;
        }
    }
    copy_args(args, (uint32_t)sizeof(args), WINE_DEFAULT_ARGS,
              text_length(WINE_DEFAULT_ARGS));
    return args;
}

/* ------------------------------------------------- installed programs ---
 *
 * A description file, "Key=Value" per line, '#' starts a comment:
 *
 *     Name=Steam
 *     Program=C:\Program Files (x86)\Steam\steam.exe
 *     Arguments=-no-cef-sandbox
 *     Setup=SteamSetup.exe /S
 *
 * Program  the installed program, as a Windows path on drive C:, which is
 *          the prefix's drive_c. It is started by that path (not through
 *          Z:), so it finds itself where its installer put it.
 * Arguments  what the program is started with (optional).
 * Setup    the installer and its arguments, run when Program is not in the
 *          prefix yet. A relative path is relative to the description
 *          file's directory, where the build stages the installer.
 * Name     names windows that have no title of their own (optional). */
typedef struct {
    char name[64];
    char program[WINE_PATH_MAX];
    char arguments[WINE_ARGS_MAX];
    char setup[WINE_ARGS_MAX];
    char dir[WINE_PATH_MAX];
} wine_program_t;

static int has_suffix(const char *text, const char *suffix)
{
    uint32_t n = text_length(text), m = text_length(suffix);
    return n >= m && strcmp(text + n - m, suffix) == 0;
}

static void copy_bounded(char *out, uint32_t capacity, const char *in,
                         uint32_t length)
{
    if (length + 1u > capacity) length = capacity - 1u;
    memcpy(out, in, length);
    out[length] = '\0';
}

static int wine_program_load(const char *path, wine_program_t *out)
{
    static char text[4096];
    memset(out, 0, sizeof(*out));
    int32_t fd = file_open(path, 0);
    if (fd < 0) return -1;
    int64_t got = file_read(fd, text, sizeof(text) - 1u);
    (void)file_close(fd);
    if (got <= 0) return -1;
    text[got] = '\0';

    const char *slash = strrchr(path, '/');
    copy_bounded(out->dir, (uint32_t)sizeof(out->dir), path,
                 slash != NULL ? (uint32_t)(slash - path) : 0u);

    char *line = text;
    while (*line != '\0') {
        char *end = line;
        while (*end != '\0' && *end != '\n') ++end;
        char *next = (*end == '\n') ? end + 1 : end;
        *end = '\0';
        while (end > line && (end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t'))
            *--end = '\0';
        while (*line == ' ' || *line == '\t') ++line;
        char *eq = strchr(line, '=');
        if (line[0] != '#' && eq != NULL) {
            *eq = '\0';
            const char *value = eq + 1;
            uint32_t length = text_length(value);
            if (strcmp(line, "Name") == 0)
                copy_bounded(out->name, (uint32_t)sizeof(out->name), value, length);
            else if (strcmp(line, "Program") == 0)
                copy_bounded(out->program, (uint32_t)sizeof(out->program), value, length);
            else if (strcmp(line, "Arguments") == 0)
                copy_bounded(out->arguments, (uint32_t)sizeof(out->arguments), value, length);
            else if (strcmp(line, "Setup") == 0)
                copy_bounded(out->setup, (uint32_t)sizeof(out->setup), value, length);
        }
        line = next;
    }
    return out->program[0] != '\0' ? 0 : -1;
}

/* The prefix wine64 will use: $HOME/.wine (wine64.env sets no WINEPREFIX),
 * HOME being the session's -- or the /tmp one `env` hands over. */
static int wine_prefix_dir(const char *const *env, char *out, uint32_t capacity)
{
    const char *home = NULL;
    session_t session;
    if (env != NULL) {
        for (uint32_t i = 0u; env[i] != NULL; ++i) {
            if (strncmp(env[i], "HOME=", 5u) == 0) home = env[i] + 5;
        }
    } else if (session_get(&session)) {
        home = session.home;
    }
    if (home == NULL || home[0] == '\0') home = "/tmp";
    int n = snprintf(out, capacity, "%s/.wine", home);
    return (n > 0 && (uint32_t)n < capacity) ? 0 : -1;
}

/* Whether the Windows path `program` (C:\...) is a file in `prefix`.
 * Windows names are case-insensitive and the prefix may be on tmpfs, which
 * is not, so every component under drive_c is matched without case. */
static int wine_program_installed(const char *prefix, const char *program)
{
    if (!((program[0] == 'C' || program[0] == 'c') && program[1] == ':'))
        return 0;
    char path[WINE_PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/drive_c", prefix);
    if (n <= 0 || (uint32_t)n >= sizeof(path)) return 0;
    uint32_t at = (uint32_t)n;

    const char *rest = program + 2;
    while (*rest != '\0') {
        while (*rest == '\\' || *rest == '/') ++rest;
        if (*rest == '\0') break;
        const char *stop = rest;
        while (*stop != '\0' && *stop != '\\' && *stop != '/') ++stop;
        uint32_t length = (uint32_t)(stop - rest);
        char want[256];
        if (length >= sizeof(want)) return 0;
        memcpy(want, rest, length);
        want[length] = '\0';

        int32_t dir = file_opendir(path);
        if (dir < 0) return 0;
        file_dirent_t entry;
        int found = 0, is_dir = 0;
        while (file_readdir(dir, &entry) > 0) {
            if (strcasecmp(entry.name, want) == 0) {
                found = 1;
                is_dir = entry.is_dir != 0u;
                length = text_length(entry.name);
                if (at + 1u + length >= sizeof(path)) found = 0;
                else {
                    path[at++] = '/';
                    memcpy(path + at, entry.name, length);
                    at += length;
                    path[at] = '\0';
                }
                break;
            }
        }
        (void)file_closedir(dir);
        if (!found) return 0;
        rest = stop;
        while (*rest == '\\' || *rest == '/') ++rest;
        if (*rest == '\0') return !is_dir;
        if (!is_dir) return 0;
    }
    return 0;
}

/* `word` as one argument of the launch string: in double quotes when it has
 * a space in it (the kernel's split takes a wholly quoted word as one). */
static uint32_t append_word(char *out, uint32_t capacity, uint32_t at,
                            const char *word, uint32_t length)
{
    int quote = 0;
    for (uint32_t i = 0u; i < length; ++i) {
        if (word[i] == ' ') quote = 1;
    }
    if (at != 0u && at + 1u < capacity) out[at++] = ' ';
    if (quote && at + 1u < capacity) out[at++] = '"';
    for (uint32_t i = 0u; i < length && at + 1u < capacity; ++i) out[at++] = word[i];
    if (quote && at + 1u < capacity) out[at++] = '"';
    out[at] = '\0';
    return at;
}

/* wine64's arguments for the description's installer: its path (made
 * absolute from the description's directory) and the rest of Setup=. */
static void wine_program_setup_args(const wine_program_t *program, char *out,
                                    uint32_t capacity)
{
    const char *setup = program->setup;
    const char *space = strchr(setup, ' ');
    uint32_t exe_length = space != NULL ? (uint32_t)(space - setup)
                                        : text_length(setup);
    char exe[WINE_PATH_MAX];
    if (setup[0] == '/') {
        copy_bounded(exe, (uint32_t)sizeof(exe), setup, exe_length);
    } else {
        char name[WINE_PATH_MAX];
        copy_bounded(name, (uint32_t)sizeof(name), setup, exe_length);
        (void)snprintf(exe, sizeof(exe), "%s/%s", program->dir, name);
    }
    out[0] = '\0';
    uint32_t at = append_word(out, capacity, 0u, exe, text_length(exe));
    if (space != NULL) {
        while (*space == ' ') ++space;
        if (*space != '\0' && at + 2u < capacity) {
            out[at++] = ' ';
            copy_bounded(out + at, capacity - at, space, text_length(space));
        }
    }
}

static void wine_program_run_args(const wine_program_t *program, char *out,
                                  uint32_t capacity)
{
    out[0] = '\0';
    uint32_t at = append_word(out, capacity, 0u, program->program,
                              text_length(program->program));
    if (program->arguments[0] != '\0' && at + 2u < capacity) {
        out[at++] = ' ';
        copy_bounded(out + at, capacity - at, program->arguments,
                     text_length(program->arguments));
    }
}

static int32_t wine_run(xsession_t *session, const char *args,
                        const char *const *env)
{
    int32_t status = xsession_run_env(session, WINE_LOADER_PATH, args, env);
    /* The first start in a fresh prefix runs wineboot to build it, and
     * Wine's initial process gives that only five minutes before carrying on
     * without a prefix -- it then exits with "could not load kernel32.dll"
     * (status 53) while wineboot keeps working in the background. Copying
     * the ~700 MB of builtin DLLs into the prefix takes about 80 s on a
     * FAT32 home under QEMU HVF, but took over ten minutes before the disk
     * writes were fixed (VFS_and_FileSystems.md §11), and a slow disk can
     * still get there. Starting again simply waits on the same wineboot (its
     * __wineboot_event) and then runs the program in the finished prefix. */
    for (uint32_t retry = 0u; status == WINE_STATUS_PREFIX_NOT_READY &&
                              retry < WINE_PREFIX_RETRIES; ++retry) {
        status = xsession_run_env(session, WINE_LOADER_PATH, args, env);
    }
    return status;
}

void _start(void)
{
    /* /usr/bin/wine is Debian's POSIX shell wrapper. ImplusOS launches ELF
     * files directly, so enter through Wine's actual Unix ELF loader. */
    const char *args = wine_args();

    /* The prefix is $HOME/.wine: the signed-in user's, whose drive
     * letters (dosdevices/c: -> ../drive_c) are symlinks -- or one in /tmp
     * for this boot when the home cannot hold them (session_profile_env()). */
    const char *const *env = session_profile_env();

    static wine_program_t program;
    int described = has_suffix(args, WINE_PROGRAM_SUFFIX) &&
                    strchr(args, ' ') == NULL &&
                    wine_program_load(args, &program) == 0;

    xsession_t session;
    if (xsession_open(&session, (described && program.name[0] != '\0')
                                    ? program.name : "Wine",
                      1024u, 680u) < 0) {
        process_exit(1);
    }

    /* A Windows program may keep running with no window at all -- Steam in
     * the notification area, or its client, which takes minutes to show
     * its first window on a first start here: the session stays while
     * Wine's desktop process is connected, which is while any Windows
     * program runs. */
    session.windowless_max_ms = 0u;

    /* After the X server is up (it keeps running as root), before wine64 is
     * spawned, as the browsers' launchers do: Wine runs as the signed-in
     * user, so the prefix's files are theirs and wineserver's socket
     * directory is /run/user/<uid>/wine (Session.h, SESSION_RUNTIME_ROOT) --
     * not a /tmp one named in the prefix, which a prefix on FAT32 cannot
     * keep track of. */
    (void)process_set_credentials(session_uid(), session_uid());

    int32_t status;
    if (!described) {
        status = wine_run(&session, args, env);
    } else {
        static char run_args[WINE_ARGS_MAX];
        char prefix[WINE_PATH_MAX];
        status = 0;
        if (wine_prefix_dir(env, prefix, (uint32_t)sizeof(prefix)) < 0) {
            status = 1;
        } else if (!wine_program_installed(prefix, program.program)) {
            if (program.setup[0] == '\0') {
                status = 1;
            } else {
                /* The installer's own exit status is not trusted: whether
                 * the program is there afterwards is what counts. */
                wine_program_setup_args(&program, run_args,
                                        (uint32_t)sizeof(run_args));
                (void)wine_run(&session, run_args, env);
                if (!wine_program_installed(prefix, program.program)) {
                    /* A prefix whose first build outlasted that five-minute
                     * wait once came out with its 32-bit half unfinished:
                     * setupapi stopped before the registry part of
                     * Wow64Install, so the 32-bit "ProgramFilesDir" stayed
                     * shell32's unexpanded "%SystemDrive%\Program Files
                     * (x86)" and Steam's installer, finding no valid
                     * destination, gave up (exit 2). "wineboot -u" redoes
                     * the install sections; then the installer gets one
                     * more go. */
                    (void)wine_run(&session, "wineboot -u", env);
                    (void)wine_run(&session, run_args, env);
                    if (!wine_program_installed(prefix, program.program)) status = 1;
                }
            }
        }
        if (status == 0) {
            wine_program_run_args(&program, run_args, (uint32_t)sizeof(run_args));
            status = wine_run(&session, run_args, env);
        }
    }
    xsession_close(&session);
    process_exit(status < 0 ? 1 : status);
}

#include <stdint.h>
#include <stddef.h>

#include "File.h"
#include "Graphics.h"
#include "Process.h"
#include "XSession.h"

/*
 * Discord launcher (the same "Method A" X hosting path as Chromium and
 * FireFox: Docs/Others/TODO_Doom_Xorg_MethodA.md section 10).
 *
 * Resource/ is the unmodified upstream Linux Discord tarball (Discord.tar.gz,
 * `make -C Userland/Application/Discord fetch` puts it there). Nothing in it
 * is patched, wrapped or pre-installed: this starts its `discord` exactly as
 * /usr/bin/discord would be started on a Linux desktop, and everything after
 * that is Discord's own doing.
 *
 * WHAT THE TARBALL DOES
 *
 *   discord            a small launcher. It reads launcher.conf beside its
 *                      own /proc/self/exe, looks for an installed Discord in
 *                      $XDG_CONFIG_HOME/discord, and execs it -- or, when
 *                      there is none yet (first start) or it is unusable,
 *                      first runs:
 *   updater_bootstrap  an X11 (or Wayland) progress window that downloads
 *                      the Discord application from updates.discord.com
 *                      (Electron ~95 MB, plus its modules) over HTTPS and
 *                      installs it into $XDG_CONFIG_HOME/discord.
 *
 * The installed application is an Electron program (Chromium inside), so it
 * needs what Chromium needs here: an X server to talk to (XSession), a
 * non-root uid for its sandbox, and the glibc/GTK/NSS closure that
 * Vendor/LinuxRuntime stages for Chromium anyway. The bootstrap window
 * dlopens libxkbcommon-x11 and Electron dlopens libnotify, so those two are
 * staged as well (Vendor/LinuxRuntime/stage.sh).
 *
 * WHERE IT INSTALLS
 *
 * $XDG_CONFIG_HOME/discord holds both the downloaded application and the
 * user's login state, so it goes where Chromium's profile goes: below
 * /home/implus on a root that keeps it across reboots (so the ~200 MB
 * download happens once) and can hold symlinks -- Electron's profile lock is
 * Chromium's, three symlinks, and it aborts without them -- and otherwise in
 * the tmpfs /tmp, where it is fetched again on every boot. A FAT32 root (the
 * boot disk, installed or live) holds no symlinks.
 *
 * process_spawn_with_arg() takes one argument string that the kernel splits
 * on whitespace into argv[1..] (no quoting -- see LINUX_ARGV_MAX in
 * ProcessManager_Create.c).
 */
#define DISCORD_PATH "/Userland/Discord/Resource/discord"

/* Discord's main window opens at 1280x720 on a first start (and never below
 * 940x500); the X screen it is given is this window, so give it room for
 * that. */
#define DISCORD_WINDOW_W 1280u
#define DISCORD_WINDOW_H 760u

/* Leave the taskbar and a margin visible, as com.ImplusOS.linuxapp does. */
#define SCREEN_MARGIN_W 40u
#define SCREEN_MARGIN_H 120u

/* The uid/gid Discord runs as (the "implus" account in /etc/passwd), same as
 * Chromium: Electron refuses to start its sandbox as root. The X server this
 * spawns keeps running as root -- only the client is dropped. */
#define DISCORD_UID 1000u
#define DISCORD_GID 1000u

#define DISCORD_PERSISTENT_HOME "/home/implus"

/* Optional: when this file exists its contents (switches, whitespace
 * separated, newlines allowed) are passed to `discord`, which hands them on
 * to the application. Not shipped by default. */
#define DISCORD_LAUNCH_ARGS_FILE "/Userland/Discord/Resource/launch.args"

static char g_args[512]; /* process_t.launch_argument */

static uint32_t append(uint32_t at, const char *text, uint32_t len)
{
    for (uint32_t i = 0; i < len && at + 1u < sizeof(g_args); ++i) {
        char c = text[i];
        if (c == '\n' || c == '\r' || c == '\t') {
            c = ' ';
        }
        g_args[at++] = c;
    }
    g_args[at] = '\0';
    return at;
}

static const char *build_args(void)
{
    char extra[400];
    int64_t got = -1;
    int32_t fd = file_open(DISCORD_LAUNCH_ARGS_FILE, 0);
    if (fd >= 0) {
        got = file_read(fd, extra, sizeof(extra) - 1u);
        (void)file_close(fd);
    }
    if (got <= 0) {
        return NULL;
    }
    (void)append(0, extra, (uint32_t)got);
    return g_args;
}

/* mkdir(2) does not distinguish an existing directory in this small native
 * API.  Treat an existing directory as success, but never treat an existing
 * regular file as one. */
static int32_t ensure_directory(const char *path)
{
    if (file_mkdir(path) == 0) {
        return 1;
    }
    file_stat_t st = {0};
    return file_stat(path, &st) == 0 && st.exists != 0u && st.is_dir != 0u;
}

/* Whether symlinks can be made in `dir` (see WHERE IT INSTALLS). */
static int32_t dir_takes_symlinks(const char *dir)
{
    file_info_t info = {0};
    (void)file_get_info(dir, &info, FILE_INFO_WANT_LINKS);
    return (info.flags & FILE_INFO_LINKS) != 0u;
}

/* The launcher runs before dropping to uid 1000, so this also works on a
 * newly installed volume which does not yet contain /home. A root that
 * cannot hold the profile -- read-only, or without symlinks -- fails here,
 * before anything is created on it. */
static int32_t persistent_home_available(void)
{
    return dir_takes_symlinks("/") &&
           ensure_directory("/home") &&
           dir_takes_symlinks("/home") &&
           ensure_directory(DISCORD_PERSISTENT_HOME) &&
           ensure_directory(DISCORD_PERSISTENT_HOME "/.config") &&
           ensure_directory(DISCORD_PERSISTENT_HOME "/.cache") &&
           ensure_directory(DISCORD_PERSISTENT_HOME "/.local") &&
           ensure_directory(DISCORD_PERSISTENT_HOME "/.local/share") &&
           ensure_directory(DISCORD_PERSISTENT_HOME "/.local/state");
}

static uint32_t clamp(uint32_t value, uint32_t limit)
{
    return value > limit ? limit : value;
}

void _start(void)
{
    static const char *const persistent_env[] = {
        "HOME=/home/implus",
        "USER=implus",
        "LOGNAME=implus",
        "XDG_CACHE_HOME=/home/implus/.cache",
        "XDG_CONFIG_HOME=/home/implus/.config",
        "XDG_DATA_HOME=/home/implus/.local/share",
        "XDG_STATE_HOME=/home/implus/.local/state",
        NULL,
    };
    static const char *const session_env[] = {
        "HOME=/tmp",
        "USER=implus",
        "LOGNAME=implus",
        "XDG_CACHE_HOME=/tmp/.cache",
        "XDG_CONFIG_HOME=/tmp/.config",
        "XDG_DATA_HOME=/tmp/.local/share",
        "XDG_STATE_HOME=/tmp/.local/state",
        NULL,
    };
    const int32_t persistent = persistent_home_available();

    uint32_t width = DISCORD_WINDOW_W;
    uint32_t height = DISCORD_WINDOW_H;
    uint32_t screen_w = get_display_width();
    uint32_t screen_h = get_display_height();
    if (screen_w > SCREEN_MARGIN_W) width = clamp(width, screen_w - SCREEN_MARGIN_W);
    if (screen_h > SCREEN_MARGIN_H) height = clamp(height, screen_h - SCREEN_MARGIN_H);

    xsession_t session;
    if (xsession_open(&session, "Discord", width, height) < 0) {
        process_exit(1);
    }

    /* After the X server is up (it keeps running as root), before Discord is
     * spawned: everything Discord starts inherits this. */
    (void)process_set_credentials(DISCORD_UID, DISCORD_GID);

    int32_t status = xsession_run_env(&session, DISCORD_PATH, build_args(),
                                      persistent ? persistent_env : session_env);

    xsession_close(&session);
    process_exit(status < 0 ? 1 : status);
}

#include "FM.h"

#include <stdio.h>
#include <string.h>

#include "Language.h"
#include "Process.h"
#include "Session.h"
#include "Settings.h"
#include "Window.h"

#define TICK_MS 8u

static void prepare(void)
{
    char home[SESSION_PATH_MAX];
    desktop_settings_t settings;
    (void)settings_load(&settings);
    language_set(settings.language);
    fm_load_settings();
    snprintf(g.cwd, sizeof(g.cwd), "\x01");
    g.focus_index = -1;
    g.anchor_index = -1;
    g.show_hidden = true;
    if (session_user_dir("", home, sizeof(home))) fm_trash_init(home);
}

static bool finish_job(void)
{
    while (fm_job_active()) {
        fm_job_tick();
        sleep_ms(TICK_MS);
    }
    return fm_job_status()->verb != NULL && fm_job_status()->errors == 0u;
}

static bool move_to_trash(const char *path)
{
    char parent[FM_PATH_MAX];
    fm_parent(path, parent, sizeof(parent));
    if (!fm_load(parent)) return false;
    const int32_t index = fm_find_view_index(fm_basename(path));
    if (index < 0) return false;
    fm_select_only(index);
    return fm_delete_selection(false) && finish_job();
}

static bool paste_into(const char *folder)
{
    if (!fm_load(folder)) return false;
    fm_paste();
    return finish_job();
}

bool fm_run_task(const char *argument)
{
    static const struct {
        const char *option;
        bool (*run)(const char *path);
        const char *failure;
    } tasks[] = {
        { FM_TASK_TRASH, move_to_trash, "ごみ箱に入れられませんでした" },
        { FM_TASK_PASTE, paste_into, "貼り付けられませんでした" },
    };
    for (uint32_t i = 0u; i < sizeof(tasks) / sizeof(tasks[0]); ++i) {
        const size_t length = strlen(tasks[i].option);
        if (strncmp(argument, tasks[i].option, length) != 0) continue;
        prepare();
        if (!tasks[i].run(argument + length))
            window_show_notification(TR(tasks[i].failure), g.message);
        return true;
    }
    return false;
}

#include "Language.h"
#include "Settings_App.h"
#include "Network_Page.h"
#include "Storage_Page.h"

#include "Accounts.h"
#include "Broker.h"
#include "Audio.h"
#include "File.h"
#include "Graphics.h"
#include "Power.h"
#include "Process.h"
#include "Session.h"
#include "SystemInfo.h"
#include "Time.h"
#include "TimeZone.h"

#include <stdio.h>
#include <string.h>

#define MODES_MAX       32u
#define PICTURES_MAX    32u
#define KEEP_SECONDS    15u
#define VOLUME_SAVE_MS  400u
#define CLOCK_TICK_MS   500u
#define REMOVE_NOBODY   (-1)

static struct {
    uint32_t monitor;
    display_mode_info_t modes[MODES_MAX];
    uint32_t mode_count;
    uint32_t current;
    uint32_t previous;
    uint64_t keep_until_ms;

    char pictures[PICTURES_MAX][SETTINGS_PATH_MAX];
    uint32_t picture_count;

    uint64_t volume_saved_at_ms;
    uint64_t clock_at_ms;

    account_t accounts[ACCOUNTS_MAX];
    uint32_t account_count;
    session_t session;
    text_field_t old_password, new_password, again;
    text_field_t new_name, name_password, name_again;
    int32_t removing;
    char message[MESSAGE_MAX];
    bool message_error;
    bool message_for_users;
} p = {
    .old_password = {.secret = true}, .new_password = {.secret = true},
    .again = {.secret = true},        .name_password = {.secret = true},
    .name_again = {.secret = true},   .removing = REMOVE_NOBODY,
};

const char *page_title(page_id_t page)
{
    static const char *const titles[PAGE_COUNT] = {
        "ディスプレイ", "外観", "サウンド", "キーボードと入力",
        "日付と時刻", "アクセシビリティ", "アカウント", "ネットワーク", "ストレージ",
        "電源",
        "このコンピューター",
    };
    return TR(titles[page]);
}

static void say(const char *text, bool error)
{
    snprintf(p.message, sizeof(p.message), "%s", text);
    p.message_error = error;
    p.message_for_users = false;
}

static void say_about_users(const char *text, bool error)
{
    say(text, error);
    p.message_for_users = true;
}

static void read_modes(void)
{
    display_topology_t topology;
    display_monitor_info_t monitor;
    p.mode_count = 0u;
    if (display_get_topology(&topology) < 0 ||
        display_get_monitor_info(topology.primary_monitor, &monitor) < 0) return;
    p.monitor = topology.primary_monitor;
    p.current = monitor.current_mode;
    for (uint32_t i = 0u; i < monitor.mode_count && p.mode_count < MODES_MAX; ++i) {
        if (display_get_monitor_mode_info(p.monitor, i, &p.modes[p.mode_count]) >= 0) {
            ++p.mode_count;
        }
    }
}

static const display_mode_info_t *mode_numbered(uint32_t index)
{
    for (uint32_t i = 0u; i < p.mode_count; ++i) {
        if (p.modes[i].mode_index == index) return &p.modes[i];
    }
    return NULL;
}

static void choose_mode(int32_t index)
{
    if (p.keep_until_ms != 0u || (uint32_t)index == p.current) return;
    p.previous = p.current;
    if (display_set_monitor_mode(p.monitor, (uint32_t)index) < 0) {
        say(TR("この解像度には切り替えられませんでした。"), true);
        return;
    }
    say("", false);
    read_modes();
    p.keep_until_ms = get_uptime_ms() + KEEP_SECONDS * 1000u;
}

static void keep_mode(int32_t index)
{
    (void)index;
    const display_mode_info_t *mode = mode_numbered(p.current);
    p.keep_until_ms = 0u;
    if (mode == NULL) return;
    snprintf(g_settings.display, sizeof(g_settings.display), "%ux%u",
             (unsigned)mode->width, (unsigned)mode->height);
    settings_changed();
}

static void revert_mode(int32_t index)
{
    (void)index;
    p.keep_until_ms = 0u;
    (void)display_set_monitor_mode(p.monitor, p.previous);
    read_modes();
    ui_redraw();
}

static void choose_scale(int32_t percent)
{
    g_settings.scale = (uint32_t)percent;
    settings_changed();
}

static void draw_scale(void)
{
    static const int32_t steps[] = { 100, 125, 150, 175, 200, 250, 300 };
    row_heading(TR("文字と部品の大きさ"));
    row_note(TR("一部の Linux のアプリは、次に起動したときから変わります。"), false);
    for (uint32_t i = 0u; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        char label[16];
        snprintf(label, sizeof(label), "%d %%", (int)steps[i]);
        row_choice(label, steps[i] == 100 ? TR("標準") : NULL,
                   g_settings.scale == (uint32_t)steps[i], choose_scale, steps[i]);
    }
}

static void draw_display(void)
{
    if (p.keep_until_ms != 0u) {
        const uint64_t now = get_uptime_ms();
        const uint64_t left = p.keep_until_ms > now ? (p.keep_until_ms - now + 999u) / 1000u : 0u;
        char text[64];
        snprintf(text, sizeof(text), TR("%u 秒後に元の解像度へ戻ります"), (unsigned)left);
        row_heading(TR("この解像度を使いますか?"));
        row_button(text, TR("元に戻す"), revert_mode, 0);
        row_button(TR("表示に問題がなければ"), TR("この解像度を使う"), keep_mode, 0);
    }
    row_heading(TR("解像度"));
    row_note(p.message, p.message_error);
    for (uint32_t i = 0u; i < p.mode_count; ++i) {
        const display_mode_info_t *mode = &p.modes[i];
        char label[48];
        snprintf(label, sizeof(label), "%u × %u", (unsigned)mode->width, (unsigned)mode->height);
        row_choice(label,
                   (mode->flags & DISPLAY_MODE_FLAG_PREFERRED) != 0u ? TR("推奨") : NULL,
                   mode->mode_index == p.current, choose_mode, (int32_t)mode->mode_index);
    }
    if (p.mode_count <= 1u) row_note(TR("この画面は解像度を変更できません。"), false);
    draw_scale();
}

static bool has_suffix(const char *name, const char *suffix)
{
    const size_t n = strlen(name);
    const size_t s = strlen(suffix);
    if (n <= s) return false;
    for (size_t i = 0u; i < s; ++i) {
        char c = name[n - s + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != suffix[i]) return false;
    }
    return true;
}

static void read_pictures(void)
{
    char dir[SESSION_PATH_MAX];
    p.picture_count = 0u;
    if (!session_user_dir("Pictures", dir, sizeof(dir))) return;
    const int32_t handle = file_opendir(dir);
    if (handle < 0) return;
    file_dirent_t entry;
    while (p.picture_count < PICTURES_MAX && file_readdir(handle, &entry) > 0) {
        if (entry.is_dir != 0u || (!has_suffix(entry.name, ".png") &&
            !has_suffix(entry.name, ".jpg") && !has_suffix(entry.name, ".jpeg"))) continue;
        const int n = snprintf(p.pictures[p.picture_count], SETTINGS_PATH_MAX, "%s/%s",
                               dir, entry.name);
        if (n > 0 && (uint32_t)n < SETTINGS_PATH_MAX) ++p.picture_count;
    }
    (void)file_closedir(handle);
}

static void choose_theme_mode(int32_t index)
{
    g_settings.mode = (settings_mode_t)index;
    settings_changed();
}

static void choose_picture(int32_t index)
{
    snprintf(g_settings.wallpaper, sizeof(g_settings.wallpaper), "%s",
             index < 0 ? "" : p.pictures[index]);
    settings_changed();
}

static void draw_look(void)
{
    const bool dark = theme_now()->dark;
    row_heading(TR("モード"));
    row_choice(TR("ライト"), NULL, !dark, choose_theme_mode, (int32_t)SETTINGS_MODE_LIGHT);
    row_choice(TR("ダーク"), NULL, dark, choose_theme_mode, (int32_t)SETTINGS_MODE_DARK);
    row_heading(TR("壁紙"));
    row_choice(TR("標準の壁紙"), NULL, g_settings.wallpaper[0] == '\0', choose_picture, -1);
    for (uint32_t i = 0u; i < p.picture_count; ++i) {
        const char *name = strrchr(p.pictures[i], '/') + 1;
        row_choice(name, NULL, strcmp(g_settings.wallpaper, p.pictures[i]) == 0,
                   choose_picture, (int32_t)i);
    }
    row_note(TR("「ピクチャ」フォルダーにある PNG と JPEG を選べます。"), false);
}

static void set_volume(int32_t value)
{
    g_settings.volume = (uint32_t)value;
    g_settings.muted = false;
    (void)os_audio_set_volume(g_settings.volume, 0);
    p.volume_saved_at_ms = get_uptime_ms() + VOLUME_SAVE_MS;
}

static void toggle_mute(int32_t index)
{
    (void)index;
    g_settings.muted = !g_settings.muted;
    settings_changed();
}

static void draw_sound(void)
{
    row_heading(TR("出力"));
    row_slider(TR("音量"), g_settings.volume, set_volume);
    row_switch(TR("消音"), NULL, g_settings.muted, toggle_mute);
}

static void choose_keyboard(int32_t index)
{
    g_settings.keyboard = (keymap_layout_t)index;
    settings_changed();
}

static void toggle_ime(int32_t index)
{
    (void)index;
    g_settings.ime_on = !g_settings.ime_on;
    settings_changed();
}

static void choose_language(int32_t index)
{
    g_settings.language = (settings_language_t)index;
    language_set(g_settings.language);
    settings_changed();
}

static void draw_input(void)
{
    row_heading(TR("言語"));
    row_choice("日本語", NULL, g_settings.language == SETTINGS_LANGUAGE_JAPANESE,
               choose_language, (int32_t)SETTINGS_LANGUAGE_JAPANESE);
    row_choice("English", NULL, g_settings.language == SETTINGS_LANGUAGE_ENGLISH,
               choose_language, (int32_t)SETTINGS_LANGUAGE_ENGLISH);
    row_heading(TR("キーボードの配列"));
    for (int32_t i = 0; i < (int32_t)KEYMAP_COUNT; ++i) {
        row_choice(keymap_label((keymap_layout_t)i), NULL,
                   g_settings.keyboard == (keymap_layout_t)i, choose_keyboard, i);
    }
    row_note(TR("サインイン画面でも同じ配列を使います。"), false);
    row_heading(TR("日本語入力"));
    row_switch(TR("日本語入力"), TR("半角/全角 または Alt+` で切り替え"), g_settings.ime_on, toggle_ime);
}

static void choose_zone(int32_t index)
{
    uint32_t count = 0u;
    const timezone_entry_t *zones = timezone_entries(&count);
    snprintf(g_settings.timezone, sizeof(g_settings.timezone), "%s", zones[index].name);
    settings_changed();
}

static void draw_time(void)
{
    struct timespec now;
    struct tm local;
    if (clock_gettime(CLOCK_REALTIME, &now) == 0 &&
        timezone_local(settings_timezone_rule(&g_settings), now.tv_sec, &local)) {
        char text[40];
        snprintf(text, sizeof(text), "%04d/%02d/%02d %02d:%02d:%02d", local.tm_year + 1900,
                 local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
        row_text(TR("現在の日時"), text);
        row_note(TR("時刻はネットワークから自動で合わせます。"), false);
    }
    row_heading(TR("タイムゾーン"));
    uint32_t count = 0u;
    const timezone_entry_t *zones = timezone_entries(&count);
    for (uint32_t i = 0u; i < count; ++i) {
        row_choice(TR(zones[i].label), zones[i].name, strcmp(zones[i].name, g_settings.timezone) == 0,
                   choose_zone, (int32_t)i);
    }
}

static void toggle_motion(int32_t index)
{
    (void)index;
    g_settings.reduce_motion = !g_settings.reduce_motion;
    settings_changed();
}

static void toggle_sticky_keys(int32_t index)
{
    (void)index;
    g_settings.sticky_keys = !g_settings.sticky_keys;
    settings_changed();
}

static void draw_access(void)
{
    row_heading(TR("画面の拡大"));
    row_note(TR("Meta キーと + で拡大、- で縮小、0 で元に戻します。"), false);
    row_heading(TR("表示"));
    row_switch(TR("動きを減らす"), TR("窓の開閉と壁紙の動きを止めます"), g_settings.reduce_motion,
               toggle_motion);
    row_heading(TR("キーボード"));
    row_switch(TR("固定キー"), TR("Ctrl や Shift を、次のキーと同時に押さなくても使えます"),
               g_settings.sticky_keys, toggle_sticky_keys);
    row_note(TR("1回押すと次のキーにだけ、2回押すともう一度押すまで効きます。"), false);
}

static void read_accounts(void)
{
    p.account_count = accounts_list(p.accounts, ACCOUNTS_MAX);
    if (!session_get(&p.session)) memset(&p.session, 0, sizeof(p.session));
}

static void change_password(int32_t index)
{
    (void)index;
    if (p.new_password.length == 0u || strcmp(p.new_password.text, p.again.text) != 0) {
        say(p.new_password.length == 0u ? TR("新しいパスワードを入力してください。")
                                        : TR("新しいパスワードが一致しません。"), true);
        clear_field(&p.again);
        return;
    }
    const broker_result_t result = broker_set_password(p.old_password.text, p.new_password.text);
    if (result == BROKER_WRONG_PASSWORD || result == BROKER_TRY_LATER) {
        say(result == BROKER_TRY_LATER ? TR("しばらく待ってからやり直してください。")
                                       : TR("現在のパスワードが違います。"), true);
        clear_field(&p.old_password);
        focus_field(&p.old_password);
        return;
    }
    const bool done = result == BROKER_DONE;
    say(done ? TR("パスワードを変更しました。") : TR("パスワードを保存できませんでした。"), !done);
    clear_field(&p.old_password);
    clear_field(&p.new_password);
    clear_field(&p.again);
}

static void add_account(int32_t index)
{
    (void)index;
    const char *why = accounts_check_name(p.new_name.text, p.accounts, p.account_count);
    if (why == NULL && p.name_password.length == 0u) why = TR("パスワードを入力してください。");
    if (why == NULL && strcmp(p.name_password.text, p.name_again.text) != 0) {
        why = TR("パスワードが一致しません。");
    }
    if (why != NULL) {
        say_about_users(why, true);
        return;
    }
    const bool done = broker_add_account(p.new_name.text, p.name_password.text) == BROKER_DONE;
    say_about_users(done ? TR("ユーザーを追加しました。") : TR("ユーザーを保存できませんでした。"), !done);
    clear_field(&p.new_name);
    clear_field(&p.name_password);
    clear_field(&p.name_again);
    read_accounts();
}

static void ask_remove(int32_t index)
{
    p.removing = index;
    clear_field(&p.old_password);
    say("", false);
    focus_field(&p.old_password);
}

static void cancel_remove(int32_t index)
{
    (void)index;
    p.removing = REMOVE_NOBODY;
    clear_field(&p.old_password);
}

static void remove_account(int32_t with_files)
{
    if (p.removing < 0 || (uint32_t)p.removing >= p.account_count) return;
    const broker_result_t result = broker_remove_account(
        p.old_password.text, p.accounts[p.removing].name, with_files != 0);
    if (result == BROKER_WRONG_PASSWORD || result == BROKER_TRY_LATER) {
        say_about_users(result == BROKER_TRY_LATER ? TR("しばらく待ってからやり直してください。")
                                                   : TR("あなたのパスワードが違います。"), true);
        clear_field(&p.old_password);
        return;
    }
    if (result == BROKER_BUSY) {
        say_about_users(TR("このユーザーはサインインしたままです。先にサインアウトしてください。"), true);
        clear_field(&p.old_password);
        return;
    }
    if (result != BROKER_DONE && result != BROKER_FILES_LEFT) {
        say_about_users(TR("ユーザーを削除できませんでした。"), true);
    } else if (result == BROKER_FILES_LEFT) {
        say_about_users(TR("ユーザーは削除しましたが、一部のファイルが残っています。"), true);
    } else {
        say_about_users(TR("ユーザーを削除しました。"), false);
    }
    cancel_remove(0);
    read_accounts();
}

static void choose_lock(int32_t minutes)
{
    g_settings.lock_after_minutes = (uint32_t)minutes;
    settings_changed();
}

static void draw_accounts(void)
{
    if (p.removing >= 0 && (uint32_t)p.removing < p.account_count) {
        char text[96];
        snprintf(text, sizeof(text), TR("%s を削除しますか?"), p.accounts[p.removing].name);
        row_heading(text);
        row_note(p.message, p.message_error);
        row_field(TR("あなたのパスワード"), &p.old_password);
        row_button(TR("ファイルは /home に残します"), TR("削除"), remove_account, 0);
        row_button(TR("ファイルもすべて消します。元に戻せません"), TR("ファイルごと削除"),
                   remove_account, 1);
        row_button("", TR("キャンセル"), cancel_remove, 0);
        return;
    }
    char heading[96];
    snprintf(heading, sizeof(heading), TR("パスワードの変更(%s)"), p.session.user);
    row_heading(heading);
    if (!p.message_for_users) row_note(p.message, p.message_error);
    row_field(TR("現在のパスワード"), &p.old_password);
    row_field(TR("新しいパスワード"), &p.new_password);
    row_field(TR("新しいパスワード(確認)"), &p.again);
    row_button("", TR("変更"), change_password, 0);

    row_heading(TR("自動ロック"));
    static const struct { uint32_t minutes; const char *label; } waits[] = {
        {0u, "しない"}, {1u, "1 分後"}, {5u, "5 分後"}, {15u, "15 分後"}, {60u, "1 時間後"},
    };
    for (uint32_t i = 0u; i < sizeof(waits) / sizeof(waits[0]); ++i) {
        row_choice(TR(waits[i].label), NULL, g_settings.lock_after_minutes == waits[i].minutes,
                   choose_lock, (int32_t)waits[i].minutes);
    }

    row_heading(TR("ほかのユーザー"));
    if (p.message_for_users) row_note(p.message, p.message_error);
    for (uint32_t i = 0u; i < p.account_count; ++i) {
        if (strcmp(p.accounts[i].name, p.session.user) == 0) continue;
        row_button(p.accounts[i].name, TR("削除…"), ask_remove, (int32_t)i);
    }
    row_field(TR("新しいユーザー名"), &p.new_name);
    row_field(TR("パスワード"), &p.name_password);
    row_field(TR("パスワード(確認)"), &p.name_again);
    row_button("", TR("追加"), add_account, 0);
}

static void choose_display_off(int32_t minutes)
{
    g_settings.display_off_minutes = (uint32_t)minutes;
    settings_changed();
}

static void choose_power_button(int32_t index)
{
    g_settings.power_button = (settings_power_button_t)index;
    settings_changed();
}

static void draw_power(void)
{
    power_battery_t battery;
    if (power_battery_read(&battery)) {
        char text[64];
        snprintf(text, sizeof(text), battery.charging      ? TR("%u%% (充電中)")
                                     : battery.discharging ? TR("%u%% (バッテリーで動作中)")
                                                           : "%u%%",
                 (unsigned)battery.percent);
        row_text(TR("バッテリー"), text);
    }
    row_heading(TR("画面を消すまでの時間"));
    static const struct { uint32_t minutes; const char *label; } waits[] = {
        {0u, "しない"}, {1u, "1 分後"}, {5u, "5 分後"}, {15u, "15 分後"}, {60u, "1 時間後"},
    };
    for (uint32_t i = 0u; i < sizeof(waits) / sizeof(waits[0]); ++i) {
        row_choice(TR(waits[i].label), NULL, g_settings.display_off_minutes == waits[i].minutes,
                   choose_display_off, (int32_t)waits[i].minutes);
    }
    row_heading(TR("電源ボタンを押したとき"));
    static const char *const actions[] = {"電源を切る", "スリープ", "何もしない"};
    for (int32_t i = 0; i < (int32_t)(sizeof(actions) / sizeof(actions[0])); ++i) {
        row_choice(TR(actions[i]), NULL, (int32_t)g_settings.power_button == i,
                   choose_power_button, i);
    }
}

static void draw_about(void)
{
    char text[128];
    row_heading("ImplusOS");
    system_cpu_info_t cpu;
    if (os_get_cpu_info(&cpu) >= 0) {
        cpu.brand[sizeof(cpu.brand) - 1u] = '\0';
        row_text(TR("プロセッサ"), cpu.brand);
        snprintf(text, sizeof(text), "%u", (unsigned)cpu.logical_cores);
        row_text(TR("コア数"), text);
    }
    system_memory_info_t memory;
    if (os_get_memory_info(&memory) >= 0) {
        snprintf(text, sizeof(text), TR("%llu MB 中 %llu MB を使用"),
                 (unsigned long long)(memory.total_bytes >> 20),
                 (unsigned long long)(memory.used_bytes >> 20));
        row_text(TR("メモリ"), text);
    }
    uint32_t disks = 0u;
    if (os_get_disk_count(&disks) >= 0) {
        for (uint32_t i = 0u; i < disks; ++i) {
            system_disk_info_t disk;
            if (os_get_disk_info(i, &disk) < 0) continue;
            disk.disk_name[sizeof(disk.disk_name) - 1u] = '\0';
            snprintf(text, sizeof(text), "%s  %llu MB", disk.disk_name,
                     (unsigned long long)(disk.total_bytes >> 20));
            row_text(TR("ディスク"), text);
        }
    }
    const uint64_t minutes = get_uptime_ms() / 60000u;
    snprintf(text, sizeof(text), TR("%llu 時間 %llu 分"), (unsigned long long)(minutes / 60u),
             (unsigned long long)(minutes % 60u));
    row_text(TR("起動してからの時間"), text);
}

static page_id_t g_shown;

void page_draw(page_id_t page)
{
    static void (*const draw[PAGE_COUNT])(void) = {
        draw_display, draw_look, draw_sound, draw_input, draw_time, draw_access,
        draw_accounts, network_draw, storage_draw, draw_power,
        draw_about,
    };
    draw[page]();
}

void page_opened(page_id_t page)
{
    g_shown = page;
    say("", false);
    (void)settings_load(&g_settings);
    if (page == PAGE_DISPLAY) read_modes();
    if (page == PAGE_LOOK) read_pictures();
    if (page == PAGE_NETWORK) network_opened();
    if (page == PAGE_STORAGE) storage_opened();
    if (page == PAGE_ACCOUNTS) {
        text_field_t *const fields[] = {
            &p.old_password, &p.new_password, &p.again,
            &p.new_name, &p.name_password, &p.name_again,
        };
        for (uint32_t i = 0u; i < sizeof(fields) / sizeof(fields[0]); ++i) clear_field(fields[i]);
        p.removing = REMOVE_NOBODY;
        read_accounts();
    }
}

void pages_tick(void)
{
    const uint64_t now = get_uptime_ms();
    if (p.keep_until_ms != 0u && now >= p.keep_until_ms) revert_mode(0);
    if (p.volume_saved_at_ms != 0u && now >= p.volume_saved_at_ms) {
        const uint32_t volume = g_settings.volume;
        p.volume_saved_at_ms = 0u;
        (void)settings_load(&g_settings);
        g_settings.volume = volume;
        g_settings.muted = false;
        settings_changed();
    }
    if (g_shown == PAGE_NETWORK) network_tick();
    if (g_shown == PAGE_STORAGE) storage_tick();
    if (now >= p.clock_at_ms) {
        p.clock_at_ms = now + CLOCK_TICK_MS;
        ui_redraw();
    }
}

#include "Broker.h"
#include "Volume.h"
#include "Language.h"
#include "FM.h"
#include "FM_Archive.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Process.h"
#include "Serial.h"
#include "Session.h"
#include "Window.h"
#include "Input.h"

#include "../../../Kernel/Source/Include/Kernel/KeyCodes.h"

fm_state_t g;

#define RELIST_MS        1500u
#define DOUBLE_CLICK_MS  500u
#define TYPEAHEAD_MS     1000u
#define FOLDER_SCAN_MAX  5000u

#define PLACES_MAX       32u
#define PLACES_FIXED_MAX 10u
#define VOLUMES_MS       3000u

static fm_place_t g_places[PLACES_MAX];
static uint32_t   g_place_count;
static uint32_t   g_fixed_places;
static char       g_home[FM_PATH_MAX] = "/tmp";
static char       g_desktop[FM_PATH_MAX], g_downloads[FM_PATH_MAX] = "/tmp/Downloads";
static char       g_wine_c[FM_PATH_MAX] = "/tmp/.wine/drive_c";

uint32_t fm_place_count(void) { return g_place_count; }
const fm_place_t *fm_place(uint32_t i) { return i < g_place_count ? &g_places[i] : NULL; }

static void add_place(const char *label, ui_icon_t icon, uint32_t color, const char *path, bool rule)
{
    if (g_place_count >= sizeof(g_places) / sizeof(g_places[0])) return;
    fm_place_t *p = &g_places[g_place_count++];
    snprintf(p->label, sizeof(p->label), "%s", label);
    p->icon = icon;
    p->color = color;
    snprintf(p->path, sizeof(p->path), "%s", path);
    p->rule = rule;
    p->removable = false;
}

static void add_server(const char *name, const char *path, const char *vault)
{
    if (g_place_count >= PLACES_MAX) return;
    add_place(vault != NULL ? fm_basename(vault) : name,
              vault != NULL ? UI_ICON_FOLDER_OPEN : UI_ICON_COMPUTER, fm_theme()->text_dim, path,
              g_place_count == g_fixed_places);
    fm_place_t *p = &g_places[g_place_count - 1u];
    p->removable = true;
    p->connected = true;
    p->remote = true;
    if (vault != NULL) snprintf(p->vault, sizeof(p->vault), "%s", vault);
}

static bool read_volumes(void)
{
    static volume_info_t volumes[VOLUME_LIST_MAX];
    static fm_place_t before[PLACES_MAX];
    const uint32_t count_before = g_place_count;
    memcpy(before, g_places, sizeof(before));
    memset(&g_places[g_fixed_places], 0, sizeof(g_places) - g_fixed_places * sizeof(g_places[0]));
    g_place_count = g_fixed_places;
    const int32_t count = volume_list(volumes, VOLUME_LIST_MAX);
    for (int32_t i = 0; i < count && g_place_count < PLACES_MAX; ++i) {
        const volume_info_t *v = &volumes[i];
        const bool locked = (v->flags & (VOLUME_FLAG_NEEDS_KEY | VOLUME_FLAG_UNLOCKED)) ==
                            VOLUME_FLAG_NEEDS_KEY;
        if ((v->flags & (VOLUME_FLAG_SYSTEM | VOLUME_FLAG_EFI)) != 0u ||
            ((v->flags & (VOLUME_FLAG_MOUNTED | VOLUME_FLAG_CAN_MOUNT)) == 0u && !locked)) continue;
        char path[FM_PATH_MAX];
        snprintf(path, sizeof(path), VOLUME_ROOT "%s", v->name);
        add_place(v->name, UI_ICON_DRIVE, fm_theme()->text_dim, path, g_place_count == g_fixed_places);
        fm_place_t *p = &g_places[g_place_count - 1u];
        p->removable = true;
        p->connected = (v->flags & VOLUME_FLAG_MOUNTED) != 0u;
        p->volume = v->id;
        p->locked = locked;
        p->encrypted = (v->flags & VOLUME_FLAG_ENCRYPTED) != 0u;
    }
    fm_remote_each(add_server);
    return count_before != g_place_count || memcmp(before, g_places, sizeof(before)) != 0;
}

bool fm_on_encrypted_volume(const char *path)
{
    for (uint32_t i = g_fixed_places; i < g_place_count; ++i) {
        if (g_places[i].encrypted && fm_is_inside(path, g_places[i].path)) return true;
    }
    return false;
}

static void init_places(void)
{
    session_t user;
    if (session_get(&user)) {
        char home[SESSION_PATH_MAX];
        if (session_user_dir("", home, sizeof(home))) snprintf(g_home, sizeof(g_home), "%s", home);
    }
    fm_trash_init(g_home);
    fm_join(g_home, "Downloads", g_downloads, sizeof(g_downloads));
    const char *wine_home = session_profile_env() == NULL ? g_home : session_tmp_home();
    snprintf(g_wine_c, sizeof(g_wine_c), "%s/.wine/drive_c", wine_home);
    uint32_t text = fm_theme()->text_dim;
    add_place(TR("ホーム"), UI_ICON_HOME, text, g_home, false);
    fm_join(g_home, "Desktop", g_desktop, sizeof(g_desktop));
    add_place(TR("デスクトップ"), UI_ICON_PROGRAM, text, g_desktop, false);
    add_place(TR("ダウンロード"), UI_ICON_DOWNLOAD, text, g_downloads, false);
    add_place("Wine (C:)", UI_ICON_DRIVE, text, g_wine_c, false);
    add_place("PC", UI_ICON_COMPUTER, text, "/", true);
    add_place(TR("アプリケーション"), UI_ICON_APPS, text, "/Userland", false);
    if (strcmp(g_home, "/tmp") != 0) add_place(TR("一時ファイル (/tmp)"), UI_ICON_FOLDER, text, "/tmp", false);
    add_place(TR("Linux プログラム"), UI_ICON_TERMINAL, text, "/usr/bin", false);
    add_place(TR("ごみ箱"), UI_ICON_TRASH, text, fm_trash_folder(), true);
    g_fixed_places = g_place_count;
    (void)read_volumes();
}

const char *fm_folder_display_name(const char *path)
{
    for (uint32_t i = 0; i < g_place_count; ++i)
        if (strcmp(g_places[i].path, path) == 0) return g_places[i].label;
    if (strcmp(path, "/") == 0) return "PC";
    return fm_basename(path);
}

void fm_status(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g.message, sizeof(g.message), fmt, ap);
    va_end(ap);
    g.message_ms = get_uptime_ms();
    ui_redraw();
}

static bool navigate(const char *path, bool push);

static void eject_place(uint32_t index)
{
    const fm_place_t *place = fm_place(index);
    if (place == NULL || !place->removable) return;
    const size_t length = strlen(place->path);
    if (strncmp(g.cwd, place->path, length) == 0 &&
        (g.cwd[length] == '/' || g.cwd[length] == '\0')) (void)navigate(g_home, true);
    if (place->remote) {
        const fm_remote_result_t left = fm_remote_disconnect(place->path);
        const bool vault = place->vault[0] != '\0';
        fm_status(left == REMOTE_IDLE ? (vault ? TR("%s を閉じました。")
                                               : TR("%s との接続を切りました。"))
                  : left == REMOTE_BUSY ? TR("%s のファイルをほかのアプリが使用中です。")
                                        : TR("%s との接続を切れませんでした。"), place->label);
        (void)read_volumes();
        return;
    }
    const broker_result_t result = broker_eject_volume(place->volume);
    if (result == BROKER_DONE) {
        fm_status(TR("%s を安全に取り外せます。"), place->label);
    } else {
        fm_status(result == BROKER_BUSY ? TR("%s のファイルをほかのアプリが使用中です。")
                                        : TR("%s を取り出せませんでした。"), place->label);
    }
    (void)read_volumes();
}

static void ask_disk_key(uint32_t volume, const char *name, const char *problem);

static bool connect_place(const fm_place_t *place)
{
    const uint32_t volume = place->volume;
    if (place->locked) {
        ask_disk_key(volume, place->label, NULL);
        return false;
    }
    if (place->connected || broker_mount_volume(volume) == BROKER_DONE) {
        (void)read_volumes();
        for (uint32_t i = g_fixed_places; i < g_place_count; ++i) {
            if (g_places[i].volume == volume) return g_places[i].connected;
        }
        return false;
    }
    fm_status(TR("%s に接続できませんでした。"), place->label);
    return false;
}

static void dialog_answer(bool confirm);

static void dialog_begin(fm_dialog_t kind)
{
    if (g.dlg.window) ui_dialog_close(g.dlg.window);
    memset(&g.dlg, 0, sizeof(g.dlg));
    g.dlg.kind = kind;
    g.dlg.press = -1;
}

static void dialog_pointer(ui_widget_t *w, const ui_pointer_t *p)
{
    (void)w;
    g.dlg.px = p->x;
    g.dlg.py = p->y;
    g.dlg.pin = p->inside;
    if (p->pressed & INPUT_MOUSE_BTN_LEFT) {
        const fm_hot_t *h = fm_dialog_hot_at(p->x, p->y);
        g.dlg.press = h ? h->a : -1;
    }
    if (p->released & INPUT_MOUSE_BTN_LEFT) {
        const fm_hot_t *h = fm_dialog_hot_at(p->x, p->y);
        int32_t pressed = g.dlg.press;
        g.dlg.press = -1;
        if (h && pressed >= FM_DLG_FIELD_BASE) {
            g.dlg.active = (uint32_t)(pressed - FM_DLG_FIELD_BASE);
        } else if (h && pressed >= 0 && h->a == pressed) {
            dialog_answer(pressed == 0);
            return;
        }
    }
    ui_redraw();
}

static bool dialog_on_key(ui_dialog_t *d, const input_keyboard_event_t *ev)
{
    (void)d;
    bool enter = ev->keycode == KEY_ENTER || ev->ascii == '\r' || ev->ascii == '\n';
    if (enter) dialog_answer(true);
    else if (ev->keycode == KEY_ESC) dialog_answer(false);
    else if (g.dlg.fields != 0u && ev->keycode == KEY_TAB) {
        g.dlg.active = (g.dlg.active + 1u) % g.dlg.fields;
    } else if (g.dlg.fields != 0u) {
        (void)fm_edit_key(&g.dlg.field[g.dlg.active], ev);
    }
    if (g.dlg.fields != 0u) ui_redraw();
    return true;
}

static void dialog_on_cancel(ui_dialog_t *d)
{
    (void)d;
    dialog_answer(false);
}

static void dialog_present(void)
{
    uint32_t w = 0, h = 0;
    fm_dialog_size(&w, &h);
    ui_dialog_t *d = ui_dialog_open(w, h, g.dlg.window_title[0] ? g.dlg.window_title
                                                               : TR("ファイル"));
    if (!d) {

        g.dlg.kind = DLG_NONE;
        fm_status(TR("ダイアログを開けませんでした: %s"), g.dlg.title);
        return;
    }
    d->on_key = dialog_on_key;
    d->on_cancel = dialog_on_cancel;
    (void)ui_canvas(d->root, fm_paint_dialog, dialog_pointer, NULL);
    g.dlg.window = d;
    ui_redraw();
}

static void show_message(const char *title, const char *l1, const char *l2, ui_icon_t icon,
                         uint32_t icon_color)
{
    dialog_begin(DLG_MESSAGE);
    snprintf(g.dlg.title, sizeof(g.dlg.title), "%s", title);
    if (l1) snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), "%s", l1);
    if (l2) snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), "%s", l2);
    snprintf(g.dlg.confirm, sizeof(g.dlg.confirm), "OK");
    g.dlg.icon = icon;
    g.dlg.icon_color = icon_color;
    dialog_present();
}

static void update_title(void)
{
    char t[FM_NAME_MAX + 32];
    snprintf(t, sizeof(t), TR("%s - ファイル"), fm_folder_display_name(g.cwd));
    (void)window_set_title(g.app->window, t);
}

static bool navigate(const char *path, bool push)
{
    char clean[FM_PATH_MAX];
    fm_clean_path(path, clean, sizeof(clean));
    bool is_dir = false;
    if (strcmp(clean, "/") != 0 && (!fm_path_exists(clean, &is_dir) || !is_dir)) {
        fm_status(TR("フォルダーが見つかりません: %s"), clean);
        return false;
    }
    bool same = strcmp(clean, g.cwd) == 0;
    if (!same) {
        fm_edit_set(&g.search, "");
        if (g.focus == FOCUS_RENAME) g.focus = FOCUS_LIST;
    }
    if (!fm_load(clean)) {
        fm_status(TR("フォルダーを開けません: %s"), clean);
        return false;
    }
    if (push && !same) {
        g.hist_n = g.hist_i + 1;
        if (g.hist_n >= FM_HIST_MAX) {
            memmove(&g.hist[0], &g.hist[1], sizeof(g.hist[0]) * (FM_HIST_MAX - 1));
            g.hist_n = FM_HIST_MAX - 1;
            g.hist_i = g.hist_n - 1;
        }
        snprintf(g.hist[g.hist_n], FM_PATH_MAX, "%s", clean);
        g.hist_i = g.hist_n;
        ++g.hist_n;
    }
    g.relist_ms = get_uptime_ms();
    g.message[0] = '\0';
    update_title();
    ui_redraw();
    return true;
}

static void go_back(void)
{
    if (g.hist_i > 0 && navigate(g.hist[g.hist_i - 1], false)) --g.hist_i;
}

static void go_forward(void)
{
    if (g.hist_i + 1 < g.hist_n && navigate(g.hist[g.hist_i + 1], false)) ++g.hist_i;
}

static void go_up(void)
{
    if (strcmp(g.cwd, "/") == 0) return;
    char child[FM_NAME_MAX];
    snprintf(child, sizeof(child), "%s", fm_basename(g.cwd));
    char parent[FM_PATH_MAX];
    fm_parent(g.cwd, parent, sizeof(parent));
    if (navigate(parent, true)) {

        int32_t v = fm_find_view_index(child);
        if (v >= 0) fm_select_only(v);
    }
}

static bool needs_quotes(const char *s)
{
    for (; *s; ++s) if (*s == ' ' || *s == '\t') return true;
    return false;
}

static void launch_wine(const char *path, const char *prefix)
{
    if (!fm_path_exists(FM_WINE_LAUNCHER, NULL)) {
        show_message(TR("Wine がありません"), TR("このイメージには Wine が含まれていません。"), NULL,
                     UI_ICON_ERROR, fm_theme()->danger);
        return;
    }
    char arg[FM_PATH_MAX + 64];
    const char *q = needs_quotes(path) ? "\"" : "";
    snprintf(arg, sizeof(arg), "%s%s%s%s%s", prefix ? prefix : "", prefix ? " " : "", q, path, q);
    int32_t pid = process_spawn_with_arg(FM_WINE_LAUNCHER, arg);
    if (pid < 0) {
        fm_status(TR("Wine を起動できませんでした"));
        return;
    }
    serial_write_string("[filemanager] wine: ");
    serial_write_string(arg);
    serial_write_string("\n");
    fm_status(TR("Wine で %s を起動しています… (初回は Wine の準備に数分かかります)"), fm_basename(path));
}

static void show_in_preview(fm_entry_t *e)
{
    (void)e;
    if (!g.show_preview) g.show_preview = true;
    fm_status(TR("プレビュー ウィンドウに表示しています (このファイルを編集するアプリはありません)"));
}

static void ask_server(const char *address, const char *problem)
{
    dialog_begin(DLG_CONNECT);
    snprintf(g.dlg.window_title, sizeof(g.dlg.window_title), "%s", TR("サーバーへ接続"));
    snprintf(g.dlg.title, sizeof(g.dlg.title), "%s", TR("サーバーへ接続"));
    snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), "%s",
             problem != NULL ? problem : TR("ほかのコンピューターのフォルダーを開きます (SMB、SSH、NFS)。"));
    snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), "%s",
             TR("例: smb://user@nas/share、sftp://user@nas/folder、nfs://nas/export"));
    g.dlg.field_label[0] = TR("アドレス");
    g.dlg.field_label[1] = TR("パスワード");
    g.dlg.field_secret[1] = true;
    g.dlg.fields = 2u;
    g.dlg.active = address[0] != '\0' ? 1u : 0u;
    fm_edit_set(&g.dlg.field[0], address);
    snprintf(g.dlg.confirm, sizeof(g.dlg.confirm), "%s", TR("接続"));
    snprintf(g.dlg.cancel, sizeof(g.dlg.cancel), "%s", TR("キャンセル"));
    g.dlg.icon = problem != NULL ? UI_ICON_ERROR : UI_ICON_COMPUTER;
    g.dlg.icon_color = problem != NULL ? fm_theme()->danger : fm_theme()->text;
    dialog_present();
}

static void ask_download(const char *address, const char *problem)
{
    dialog_begin(DLG_DOWNLOAD);
    snprintf(g.dlg.window_title, sizeof(g.dlg.window_title), "%s", TR("アドレスからダウンロード"));
    snprintf(g.dlg.title, sizeof(g.dlg.title), "%s", TR("アドレスからダウンロード"));
    snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), "%s",
             problem != NULL ? problem : TR("ファイルをこのフォルダーに保存します。"));
    g.dlg.field_label[0] = TR("アドレス");
    g.dlg.fields = 1u;
    fm_edit_set(&g.dlg.field[0], address);
    snprintf(g.dlg.confirm, sizeof(g.dlg.confirm), "%s", TR("ダウンロードする"));
    snprintf(g.dlg.cancel, sizeof(g.dlg.cancel), "%s", TR("キャンセル"));
    g.dlg.icon = problem != NULL ? UI_ICON_ERROR : UI_ICON_FILE;
    g.dlg.icon_color = problem != NULL ? fm_theme()->danger : fm_theme()->text;
    dialog_present();
}

static const char *server_problem(fm_remote_result_t result)
{
    switch (result) {
    case REMOTE_BUSY:        return TR("別の接続を処理しています。");
    case REMOTE_BAD_ADDRESS: return TR("アドレスの書き方が正しくありません。");
    case REMOTE_KEY_CHANGED: return TR("相手の鍵が前回と違います。正しい相手か確かめてください。");
    case REMOTE_REFUSED:     return TR("ユーザー名かパスワードが違います。");
    case REMOTE_NOT_SHARED:  return TR("このコンピューターには公開されていません。");
    case REMOTE_NOT_FOUND:   return TR("サーバーが見つかりません。");
    case REMOTE_NO_ANSWER:   return TR("サーバーから応答がありません。");
    case REMOTE_NO_FOLDER:   return TR("サーバーにそのフォルダーがありません。");
    default:                 return TR("サーバーに接続できませんでした。");
    }
}

static void connect_server(const char *address, const char *password)
{
    const fm_remote_result_t result = fm_remote_connect(address, password);
    if (result == REMOTE_CONNECTING) fm_status(TR("%s に接続しています…"), address);
    else ask_server(address, server_problem(result));
}

static void ask_vault(const char *path, bool create, const char *problem)
{
    const char *title = create ? TR("新しい暗号化フォルダー") : TR("暗号化フォルダーを開く");
    dialog_begin(create ? DLG_VAULT_CREATE : DLG_VAULT_OPEN);
    snprintf(g.dlg.path, sizeof(g.dlg.path), "%s", path);
    snprintf(g.dlg.window_title, sizeof(g.dlg.window_title), "%s", title);
    snprintf(g.dlg.title, sizeof(g.dlg.title), "%s", create ? title : fm_basename(path));
    snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), "%s",
             problem != NULL ? problem
             : create ? TR("中のファイルと名前を暗号化して保存します。")
                      : TR("このフォルダーを開くにはパスワードが必要です。"));
    if (create) {
        snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), "%s",
                 TR("パスワードを忘れると、二度と開けません。"));
        g.dlg.field_label[g.dlg.fields++] = TR("名前");
        fm_edit_set(&g.dlg.field[0], TR("暗号化フォルダー"));
    }
    g.dlg.field_secret[g.dlg.fields] = true;
    g.dlg.field_label[g.dlg.fields++] = TR("パスワード");
    if (create) {
        g.dlg.field_secret[g.dlg.fields] = true;
        g.dlg.field_label[g.dlg.fields++] = TR("もう一度入力");
    }
    snprintf(g.dlg.confirm, sizeof(g.dlg.confirm), "%s", create ? TR("作成") : TR("開く"));
    snprintf(g.dlg.cancel, sizeof(g.dlg.cancel), "%s", TR("キャンセル"));
    g.dlg.icon = problem != NULL ? UI_ICON_ERROR : UI_ICON_FOLDER;
    g.dlg.icon_color = problem != NULL ? fm_theme()->danger : fm_theme()->text;
    dialog_present();
}

static void create_vault(const char *parent, const char *name, const char *password,
                         const char *again)
{
    char full[FM_PATH_MAX];
    fm_join(parent, name, full, sizeof(full));
    const char *problem = name[0] == '\0' || name[0] == '.' || strchr(name, '/') != NULL
                              ? TR("この名前は使えません。")
                          : fm_path_exists(full, NULL) ? TR("同じ名前の項目があります。")
                          : password[0] == '\0'        ? TR("パスワードを入力してください。")
                          : strcmp(password, again) != 0 ? TR("パスワードが一致しません。")
                                                         : NULL;
    if (problem == NULL && fm_vault_open(full, password, true) != REMOTE_CONNECTING) {
        problem = TR("暗号化フォルダーを作成できませんでした。");
    }
    if (problem != NULL) {
        ask_vault(parent, true, problem);
        fm_edit_set(&g.dlg.field[0], name);
    } else fm_status(TR("%s を作成しています…"), name);
}

static void open_vault(const char *path, const char *password)
{
    if (password[0] == '\0') ask_vault(path, false, TR("パスワードを入力してください。"));
    else if (fm_vault_open(path, password, false) != REMOTE_CONNECTING) {
        fm_status("%s", TR("暗号化フォルダーを開けませんでした。"));
    }
}

static bool enter_vault(const char *path)
{
    if (!fm_vault_is(path)) return false;
    (void)read_volumes();
    for (uint32_t i = 0; i < g_place_count; ++i) {
        if (strcmp(g_places[i].vault, path) == 0) return navigate(g_places[i].path, true);
    }
    ask_vault(path, false, NULL);
    return true;
}

static struct {
    bool     running;
    int32_t  request;
    uint32_t volume;
    char     name[64];
    uint32_t before[PLACES_MAX];
    uint32_t before_count;
} g_unlock;

static bool has_recovery_key(uint32_t id)
{
    static volume_info_t volumes[VOLUME_LIST_MAX];
    const int32_t count = volume_list(volumes, VOLUME_LIST_MAX);
    for (int32_t i = 0; i < count; ++i) {
        if (volumes[i].id == id) return strcmp(volumes[i].fs_type, VOLUME_BITLOCKER) == 0;
    }
    return false;
}

static void ask_disk_key(uint32_t volume, const char *name, const char *problem)
{
    char label[sizeof(g_unlock.name)];
    snprintf(label, sizeof(label), "%s", name);
    if (g_unlock.running) {
        fm_status(TR("%s を開いています…"), g_unlock.name);
        return;
    }
    dialog_begin(DLG_DISK_OPEN);
    g_unlock.volume = volume;
    snprintf(g_unlock.name, sizeof(g_unlock.name), "%s", label);
    snprintf(g.dlg.window_title, sizeof(g.dlg.window_title), "%s", TR("暗号化ディスクを開く"));
    snprintf(g.dlg.title, sizeof(g.dlg.title), "%s", label);
    snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), "%s",
             problem != NULL ? problem : TR("このディスクを開くにはパスフレーズが必要です。"));
    if (has_recovery_key(volume)) {
        snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), "%s",
                 TR("BitLocker の回復キー (48 桁) でも開けます。"));
    }
    g.dlg.field_secret[g.dlg.fields] = true;
    g.dlg.field_label[g.dlg.fields++] = TR("パスフレーズ");
    snprintf(g.dlg.confirm, sizeof(g.dlg.confirm), "%s", TR("開く"));
    snprintf(g.dlg.cancel, sizeof(g.dlg.cancel), "%s", TR("キャンセル"));
    g.dlg.icon = problem != NULL ? UI_ICON_ERROR : UI_ICON_DRIVE;
    g.dlg.icon_color = problem != NULL ? fm_theme()->danger : fm_theme()->text;
    dialog_present();
}

static void open_disk(const char *passphrase)
{
    const broker_storage_t change = {
        .operation = BROKER_VOLUME_UNLOCK, .target = g_unlock.volume, .fs_type = "", .label = "",
        .passphrase = passphrase,
    };
    if (passphrase[0] == '\0') {
        ask_disk_key(g_unlock.volume, g_unlock.name, TR("パスフレーズを入力してください。"));
        return;
    }
    (void)read_volumes();
    g_unlock.before_count = 0u;
    for (uint32_t i = g_fixed_places; i < g_place_count; ++i) {
        if (g_places[i].connected && !g_places[i].remote) {
            g_unlock.before[g_unlock.before_count++] = g_places[i].volume;
        }
    }
    g_unlock.request = broker_begin_storage("", &change);
    g_unlock.running = true;
    fm_status(TR("%s を開いています…"), g_unlock.name);
}

static void enter_opened_disk(void)
{
    (void)read_volumes();
    for (uint32_t i = g_fixed_places; i < g_place_count; ++i) {
        bool known = !g_places[i].connected || g_places[i].remote;
        for (uint32_t k = 0u; k < g_unlock.before_count && !known; ++k) {
            known = g_unlock.before[k] == g_places[i].volume;
        }
        if (!known) {
            (void)navigate(g_places[i].path, true);
            return;
        }
    }
    fm_status(TR("%s を開きましたが、読めるボリュームがありません。"), g_unlock.name);
}

static void watch_disk(void)
{
    if (!g_unlock.running) return;
    const broker_result_t result = broker_poll_storage(&g_unlock.request);
    if (result == BROKER_WORKING) return;
    g_unlock.running = false;
    if (result == BROKER_DONE) {
        enter_opened_disk();
    } else if (result == BROKER_WRONG_KEY && g.dlg.kind == DLG_NONE) {
        ask_disk_key(g_unlock.volume, g_unlock.name, TR("パスフレーズが違います。"));
    } else {
        (void)read_volumes();
        fm_status(result == BROKER_WRONG_KEY     ? TR("パスフレーズが違います。")
                  : result == BROKER_UNSUPPORTED ? TR("%s の暗号化方式には対応していません。")
                                                 : TR("%s を開けませんでした。"), g_unlock.name);
    }
}

static void watch_server(void)
{
    char target[FM_PATH_MAX];
    if (!fm_remote_is_connecting()) return;
    const fm_remote_result_t result = fm_remote_poll(target, sizeof(target));
    if (result == REMOTE_CONNECTING) return;
    if (result == REMOTE_CONNECTED) {
        (void)read_volumes();
        (void)navigate(target, true);
    } else if (fm_remote_is_vault()) {
        const char *path = fm_remote_address();
        if (result == REMOTE_REFUSED && g.dlg.kind == DLG_NONE) {
            ask_vault(path, false, TR("パスワードが違います。"));
        } else {
            fm_status("%s", TR("暗号化フォルダーを開けませんでした。"));
        }
    } else if (g.dlg.kind == DLG_NONE) {
        ask_server(fm_remote_address(), server_problem(result));
    } else {
        fm_status("%s", server_problem(result));
    }
}

static void ask_win32(const char *path)
{
    dialog_begin(DLG_WIN32);
    snprintf(g.dlg.window_title, sizeof(g.dlg.window_title), TR("Windows プログラムの実行"));
    snprintf(g.dlg.path, sizeof(g.dlg.path), "%s", path);
    snprintf(g.dlg.title, sizeof(g.dlg.title), TR("32 ビットの Windows プログラムです"));
    snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), TR("%s は x86 (32 ビット) 用です。"),
             fm_basename(path));
    snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]),
             TR("Wine の WoW64 で実行します。64 ビットのプログラムより"));
    snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]),
             TR("起動と動作が遅く、動かないプログラムもあります。"));
    snprintf(g.dlg.confirm, sizeof(g.dlg.confirm), TR("実行"));
    snprintf(g.dlg.cancel, sizeof(g.dlg.cancel), TR("キャンセル"));
    g.dlg.icon = UI_ICON_INFO;
    g.dlg.icon_color = fm_theme()->text;
    dialog_present();
}

static void open_entry(fm_entry_t *e, bool force_wine)
{
    char full[FM_PATH_MAX];
    fm_join(g.cwd, e->name, full, sizeof(full));
    if (e->is_dir) {
        if (!enter_vault(full)) (void)navigate(full, true);
        return;
    }
    switch ((file_kind_t)e->kind) {
    case FILE_KIND_WIN_EXE: {
        fm_pe_info_t pe;
        if (!force_wine && fm_read_pe(full, &pe) && pe.machine == 0x014c) { ask_win32(full); return; }
        launch_wine(full, NULL);
        return;
    }
    case FILE_KIND_WIN_MSI:   launch_wine(full, "msiexec.exe /i"); return;
    case FILE_KIND_WIN_BATCH: launch_wine(full, "cmd.exe /c"); return;
    case FILE_KIND_NATIVE_APP:
        if (process_spawn(full) < 0) fm_status(TR("%s を起動できませんでした"), e->name);
        else fm_status(TR("%s を起動しました"), e->name);
        return;
    case FILE_KIND_TEXT:
    case FILE_KIND_DESKTOP:
    case FILE_KIND_IMAGE:
        show_in_preview(e);
        return;
    case FILE_KIND_ARCHIVE:
        if (!force_wine && fm_ends_with_ci(e->name, ".zip")) { fm_extract(full); return; }
        break;
    default:
        break;
    }
    if (force_wine) { launch_wine(full, NULL); return; }
    if (fm_is_elf(full)) {
        if (needs_quotes(full)) { fm_status(TR("スペースを含むパスの Linux プログラムは起動できません")); return; }
        if (process_spawn_with_arg(FM_LINUX_HOST, full) < 0) fm_status(TR("%s を起動できませんでした"), e->name);
        else fm_status(TR("%s を Linux プログラムとして起動しました"), e->name);
        return;
    }
    if (!strchr(e->name, '.')) { show_in_preview(e); return; }
    fm_status(TR("%s を開くアプリがありません"), e->name);
}

static void open_selection(bool force_wine)
{
    fm_entry_t *one = fm_single_selection();
    if (!one) one = fm_view_entry(g.focus_index);
    uint32_t n = fm_selected_count(NULL);
    if (n <= 1) { if (one) open_entry(one, force_wine); return; }

    for (uint32_t v = 0; v < g.view_count; ++v) {
        fm_entry_t *e = &g.entries[g.view[v]];
        if (!e->selected) continue;
        if (e->is_dir) {
            char full[FM_PATH_MAX];
            fm_join(g.cwd, e->name, full, sizeof(full));
            (void)process_spawn_with_arg(FM_SELF, full);
        } else {
            open_entry(e, force_wine);
        }
    }
}

static void begin_rename(fm_entry_t *e)
{
    if (!e || !g.cwd_writable) {
        if (e) fm_status(TR("このフォルダーは読み取り専用です"));
        return;
    }
    snprintf(g.rename_from, sizeof(g.rename_from), "%s", e->name);
    const char *name = fm_basename(e->name);
    fm_edit_set(&g.rename, name);

    const char *dot = e->is_dir ? NULL : strrchr(name, '.');
    g.rename.anchor = 0;
    g.rename.caret = (dot && dot != name) ? (uint32_t)(dot - name) : g.rename.len;
    g.focus = FOCUS_RENAME;
    g.ensure_visible = true;
}

static void cancel_rename(void)
{
    if (g.focus == FOCUS_RENAME) g.focus = FOCUS_LIST;
}

static void commit_rename(void)
{
    if (g.focus != FOCUS_RENAME) return;
    g.focus = FOCUS_LIST;
    char name[FM_NAME_MAX];
    const char *s = g.rename.buf;
    while (*s == ' ') ++s;
    snprintf(name, sizeof(name), "%s", s);
    size_t n = strlen(name);
    while (n > 0 && name[n - 1] == ' ') name[--n] = '\0';
    if (strcmp(name, fm_basename(g.rename_from)) == 0) return;
    if (!name[0] || strchr(name, '/') || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        show_message(TR("名前を変更できません"), TR("ファイル名に / は使えません。空の名前、\".\"、\"..\" も使えません。"),
                     NULL, UI_ICON_ERROR, fm_theme()->danger);
        return;
    }
    int32_t v = fm_find_view_index(g.rename_from);
    fm_entry_t *e = fm_view_entry(v);
    if (!e) return;
    char src[FM_PATH_MAX], dst[FM_PATH_MAX], parent[FM_PATH_MAX];
    fm_join(g.cwd, g.rename_from, src, sizeof(src));
    fm_parent(src, parent, sizeof(parent));
    fm_join(parent, name, dst, sizeof(dst));
    if (fm_path_exists(dst, NULL) && strcasecmp(src, dst) != 0) {
        show_message(TR("名前を変更できません"), TR("同じ名前のファイルまたはフォルダーが既にあります。"), name,
                     UI_ICON_ERROR, fm_theme()->danger);
        return;
    }
    (void)fm_move_one(src, dst, e->is_dir != 0);
}

static void new_item(bool folder)
{
    if (!g.cwd_writable) { fm_status(TR("このフォルダーには作成できません (読み取り専用)")); return; }
    const char *base = folder ? TR("新しいフォルダー") : TR("新しいテキスト ドキュメント.txt");
    char name[FM_NAME_MAX], full[FM_PATH_MAX];
    if (!fm_unique_name(g.cwd, base, false, name, sizeof(name))) return;
    fm_join(g.cwd, name, full, sizeof(full));
    if (folder) {
        if (file_mkdir(full) < 0) { fm_status(TR("フォルダーを作成できませんでした")); return; }
    } else {
        int32_t fd = file_creat(full);
        if (fd < 0) { fm_status(TR("ファイルを作成できませんでした")); return; }
        file_close(fd);
    }
    fm_remember_created(full);
    fm_edit_set(&g.search, "");
    (void)fm_relist(true);
    int32_t v = fm_find_view_index(name);
    if (v >= 0) {
        fm_select_only(v);
        begin_rename(fm_view_entry(v));
    }
}

static void ask_empty_trash(void)
{
    dialog_begin(DLG_EMPTY_TRASH);
    snprintf(g.dlg.window_title, sizeof(g.dlg.window_title), TR("ごみ箱を空にする"));
    snprintf(g.dlg.title, sizeof(g.dlg.title), TR("ごみ箱の中の項目をすべて完全に削除しますか？"));
    snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), TR("削除した項目は元に戻せません。"));
    snprintf(g.dlg.confirm, sizeof(g.dlg.confirm), TR("削除"));
    snprintf(g.dlg.cancel, sizeof(g.dlg.cancel), TR("キャンセル"));
    g.dlg.danger = true;
    g.dlg.icon = UI_ICON_TRASH;
    g.dlg.icon_color = fm_theme()->danger;
    dialog_present();
}

static void ask_delete(void)
{
    uint64_t bytes = 0;
    uint32_t n = fm_selected_count(&bytes);
    if (n == 0) return;
    if (!g.cwd_writable) { fm_status(TR("このフォルダーからは削除できません (読み取り専用)")); return; }
    dialog_begin(DLG_DELETE);
    fm_entry_t *one = fm_single_selection();
    if (n == 1 && one) {
        snprintf(g.dlg.window_title, sizeof(g.dlg.window_title), "%s",
                 one->is_dir ? TR("フォルダーの削除") : TR("ファイルの削除"));
        snprintf(g.dlg.title, sizeof(g.dlg.title), TR("%s を完全に削除しますか？"),
                 one->is_dir ? TR("このフォルダー") : TR("このファイル"));
        snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]), "%s", fm_basename(one->name));
    } else {
        snprintf(g.dlg.window_title, sizeof(g.dlg.window_title), TR("複数の項目の削除"));
        snprintf(g.dlg.title, sizeof(g.dlg.title), TR("%u 個の項目を完全に削除しますか？"), n);
    }
    snprintf(g.dlg.line[g.dlg.lines++], sizeof(g.dlg.line[0]),
             TR("ごみ箱には入りません。削除した項目は元に戻せません。"));
    snprintf(g.dlg.confirm, sizeof(g.dlg.confirm), TR("削除"));
    snprintf(g.dlg.cancel, sizeof(g.dlg.cancel), TR("キャンセル"));
    g.dlg.danger = true;
    g.dlg.icon = UI_ICON_TRASH;
    g.dlg.icon_color = fm_theme()->danger;
    dialog_present();
}

static void folder_totals(const char *dir, uint32_t depth, uint32_t *files, uint32_t *dirs,
                          uint64_t *bytes, uint32_t *seen)
{
    if (depth > 32 || *seen >= FOLDER_SCAN_MAX) return;
    int32_t d = file_opendir(dir);
    if (d < 0) return;
    file_dirent_t de;
    while (file_readdir(d, &de) > 0 && *seen < FOLDER_SCAN_MAX) {
        de.name[sizeof(de.name) - 1] = '\0';
        if (!de.name[0] || strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0) continue;
        ++*seen;
        if (de.is_dir) {
            ++*dirs;
            char sub[FM_PATH_MAX];
            fm_join(dir, de.name, sub, sizeof(sub));
            folder_totals(sub, depth + 1, files, dirs, bytes, seen);
        } else {
            ++*files;
            *bytes += de.size;
        }
    }
    file_closedir(d);
}

static void prop(const char *k, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void prop(const char *k, const char *fmt, ...)
{
    if (g.dlg.lines >= FM_DLG_LINES) return;
    snprintf(g.dlg.key[g.dlg.lines], sizeof(g.dlg.key[0]), "%s", k);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g.dlg.line[g.dlg.lines], sizeof(g.dlg.line[0]), fmt, ap);
    va_end(ap);
    ++g.dlg.lines;
}

static void prop_times(const char *path)
{
    file_info_t info;
    if (file_get_info(path, &info, 0) < 0 || !(info.flags & FILE_INFO_TIMES_REAL)) return;
    char t[64];
    if (info.flags & FILE_INFO_HAS_BTIME) { fm_format_time(info.btime_sec, t, sizeof(t)); prop(TR("作成日時"), "%s", t); }
    fm_format_time(info.mtime_sec, t, sizeof(t));
    prop(TR("更新日時"), "%s", t);
    fm_format_time(info.atime_sec, t, sizeof(t));
    prop(TR("アクセス日時"), "%s", t);
    if (info.flags & FILE_INFO_HAS_MODE) {
        char m[16];
        static const char rwx[] = "rwxrwxrwx";
        for (int i = 0; i < 9; ++i) m[i] = (info.mode & (1u << (8 - i))) ? rwx[i] : '-';
        m[9] = '\0';
        prop(TR("アクセス許可"), "%s (%03o)", m, info.mode & 0777u);
    }
    if (info.flags & FILE_INFO_SYMLINK) prop(TR("リンク先"), "%s", info.link_target);
}

static void fill_properties(const char *dir, fm_entry_t *e)
{
    dialog_begin(DLG_PROPERTIES);
    snprintf(g.dlg.confirm, sizeof(g.dlg.confirm), "OK");
    char full[FM_PATH_MAX], sz[64], kb[96];
    uint64_t bytes = 0;
    uint32_t n = e ? 1u : fm_selected_count(&bytes);
    if (e == NULL && n > 1) {
        snprintf(g.dlg.title, sizeof(g.dlg.title), TR("%u 個の項目のプロパティ"), n);
        g.dlg.icon = UI_ICON_COPY;
        prop(TR("場所"), "%s", g.cwd);
        uint32_t files = 0, dirs = 0, seen = 0;
        for (uint32_t v = 0; v < g.view_count; ++v) {
            fm_entry_t *s = &g.entries[g.view[v]];
            if (!s->selected) continue;
            if (s->is_dir) {
                ++dirs;
                fm_join(g.cwd, s->name, full, sizeof(full));
                folder_totals(full, 0, &files, &dirs, &bytes, &seen);
            } else {
                ++files;
            }
        }
        fm_format_size_exact(bytes, sz, sizeof(sz));
        prop(TR("サイズ"), "%s%s", sz, seen >= FOLDER_SCAN_MAX ? TR(" 以上") : "");
        prop(TR("内容"), TR("ファイル %u 個、フォルダー %u 個"), files, dirs);
        return;
    }
    if (e == NULL) {

        snprintf(full, sizeof(full), "%s", dir);
        snprintf(g.dlg.title, sizeof(g.dlg.title), TR("%s のプロパティ"), fm_folder_display_name(dir));
        g.dlg.icon = UI_ICON_FOLDER;
        g.dlg.icon_color = fm_kind_color(FILE_KIND_FOLDER);
        prop(TR("種類"), TR("ファイル フォルダー"));
        prop(TR("場所"), "%s", full);
    } else {
        fm_join(dir, e->name, full, sizeof(full));
        snprintf(g.dlg.title, sizeof(g.dlg.title), TR("%s のプロパティ"), fm_basename(e->name));
        g.dlg.icon = fm_kind_icon((file_kind_t)e->kind);
        g.dlg.icon_color = fm_kind_color((file_kind_t)e->kind);
        prop(TR("種類"), "%s", fm_kind_label(e, kb, sizeof(kb)));
        char parent[FM_PATH_MAX];
        fm_parent(full, parent, sizeof(parent));
        prop(TR("場所"), "%s", parent);
    }
    bool is_dir = e == NULL || e->is_dir;
    if (is_dir) {
        uint32_t files = 0, dirs = 0, seen = 0;
        folder_totals(full, 0, &files, &dirs, &bytes, &seen);
        fm_format_size_exact(bytes, sz, sizeof(sz));
        prop(TR("サイズ"), "%s%s", sz, seen >= FOLDER_SCAN_MAX ? TR(" 以上") : "");
        prop(TR("内容"), TR("ファイル %u 個、フォルダー %u 個%s"), files, dirs,
             seen >= FOLDER_SCAN_MAX ? TR(" 以上") : "");
    } else {
        fm_format_size_exact(e->size, sz, sizeof(sz));
        prop(TR("サイズ"), "%s", sz);
        if (e->kind == FILE_KIND_WIN_EXE) {
            fm_pe_info_t pe;
            if (fm_read_pe(full, &pe)) {
                prop(TR("対象 CPU"), "%s%s", fm_pe_machine_label(pe.machine),
                     pe.machine == 0x014c ? TR(" — この Wine では実行不可") : "");
                if (pe.installer) prop(TR("インストーラー"), "%s", pe.installer_name);
                else if (pe.dotnet) prop(TR("ランタイム"), ".NET");
            }
        }
    }
    prop_times(full);
    bool writable = g.cwd_writable;
    prop(TR("属性"), "%s", writable ? TR("読み書き可能") : TR("読み取り専用 (書き込みできないメディア)"));
}

static void show_properties(const char *dir, fm_entry_t *e)
{
    fill_properties(dir, e);

    snprintf(g.dlg.window_title, sizeof(g.dlg.window_title), "%s", g.dlg.title);
    dialog_present();
}

static void dialog_answer(bool confirm)
{
    fm_dialog_t kind = g.dlg.kind;
    if (kind == DLG_NONE) return;
    char path[FM_PATH_MAX];
    snprintf(path, sizeof(path), "%s", g.dlg.path);
    static fm_edit_t field[FM_DLG_FIELDS];
    memcpy(field, g.dlg.field, sizeof(field));
    memset(g.dlg.field, 0, sizeof(g.dlg.field));
    g.dlg.kind = DLG_NONE;
    if (g.dlg.window) {
        ui_dialog_close(g.dlg.window);
        g.dlg.window = NULL;
    }
    ui_redraw();
    if (confirm && kind == DLG_CONNECT) connect_server(field[0].buf, field[1].buf);
    else if (confirm && kind == DLG_VAULT_OPEN) open_vault(path, field[0].buf);
    else if (confirm && kind == DLG_DISK_OPEN) open_disk(field[0].buf);
    else if (confirm && kind == DLG_VAULT_CREATE) {
        create_vault(path, field[0].buf, field[1].buf, field[2].buf);
    }
    else if (confirm && kind == DLG_DOWNLOAD && !fm_download(field[0].buf)) {
        ask_download(field[0].buf, TR("アドレスの書き方が正しくありません。"));
    }
    memset(field, 0, sizeof(field));
    if (!confirm) return;
    if (kind == DLG_DELETE) (void)fm_delete_selection(true);
    else if (kind == DLG_EMPTY_TRASH) fm_empty_trash();
    else if (kind == DLG_WIN32) launch_wine(path, NULL);
}

bool fm_command_enabled(fm_cmd_t cmd)
{
    uint32_t n = fm_selected_count(NULL);
    bool busy = fm_job_active();
    switch (cmd) {
    case CMD_COMPRESS:    return n > 0 && g.cwd_writable && !busy && !fm_in_trash();
    case CMD_EXTRACT:     return n == 1 && g.cwd_writable && !busy && !fm_in_trash();
    case CMD_UNDO:        return fm_can_undo() && !busy;
    case CMD_RESTORE:     return n > 0 && !busy && strcmp(g.cwd, fm_trash_folder()) == 0;
    case CMD_EMPTY_TRASH: return !busy && fm_in_trash() &&
                                 (g.entry_count > 0 || strcmp(g.cwd, fm_trash_folder()) != 0);
    case CMD_OPEN_LOCATION: return n == 1;
    case CMD_CUT:
    case CMD_DELETE_FOREVER:
    case CMD_DELETE:      return n > 0 && g.cwd_writable && !busy;
    case CMD_COPY:        return n > 0;
    case CMD_PASTE:       return (g.clip_count > 0 || g.clip_picture) && g.cwd_writable && !busy && !fm_in_trash();
    case CMD_RENAME:      return n == 1 && g.cwd_writable && !busy && !fm_in_trash();
    case CMD_NEW_MENU:
    case CMD_NEW_FOLDER:
    case CMD_NEW_TEXT:    return g.cwd_writable && !fm_in_trash();
    case CMD_DOWNLOAD:    return g.cwd_writable && !busy && !fm_in_trash();
    case CMD_NEW_VAULT:   return g.cwd_writable && !fm_in_trash() && fm_vault_available();
    case CMD_OPEN:
    case CMD_PROPERTIES:  return n > 0;
    case CMD_OPEN_WITH_WINE: return n == 1;
    default:              return true;
    }
}

static void menu_add(const char *label, ui_icon_t icon, fm_cmd_t cmd, bool check, bool rule)
{
    if (g.menu_count >= FM_MENU_MAX) return;
    fm_menu_item_t *m = &g.menu[g.menu_count++];
    m->label = label;
    m->icon = icon;
    m->cmd = cmd;
    m->enabled = fm_command_enabled(cmd);
    m->check = check;
    m->rule = rule;
}

void fm_open_menu(int32_t x, int32_t y, fm_cmd_t which)
{
    g.menu_count = 0;
    g.menu_x = x;
    g.menu_y = y;
    switch (which) {
    case CMD_NEW_MENU:
        menu_add(TR("フォルダー"), UI_ICON_FOLDER, CMD_NEW_FOLDER, false, false);
        menu_add(TR("テキスト ドキュメント"), UI_ICON_FILE, CMD_NEW_TEXT, false, false);
        menu_add(TR("暗号化フォルダー…"), UI_ICON_FOLDER, CMD_NEW_VAULT, false, false);
        menu_add(TR("アドレスからダウンロード…"), UI_ICON_FILE, CMD_DOWNLOAD, false, true);
        break;
    case CMD_SORT_MENU:
        menu_add(TR("名前"), UI_ICON_NONE, CMD_SORT_NAME, g.sort == SORT_NAME, false);
        menu_add(TR("更新日時"), UI_ICON_NONE, CMD_SORT_MTIME, g.sort == SORT_MTIME, false);
        menu_add(TR("種類"), UI_ICON_NONE, CMD_SORT_KIND, g.sort == SORT_KIND, false);
        menu_add(TR("サイズ"), UI_ICON_NONE, CMD_SORT_SIZE, g.sort == SORT_SIZE, false);
        menu_add(TR("昇順"), UI_ICON_NONE, CMD_SORT_ASC, !g.sort_desc, true);
        menu_add(TR("降順"), UI_ICON_NONE, CMD_SORT_DESC, g.sort_desc, false);
        break;
    case CMD_VIEW_MENU:
        menu_add(TR("詳細"), UI_ICON_MENU, CMD_VIEW_DETAILS, g.view_mode == VIEW_DETAILS, false);
        menu_add(TR("大アイコン"), UI_ICON_APPS, CMD_VIEW_ICONS, g.view_mode == VIEW_ICONS, false);
        menu_add(TR("プレビュー ウィンドウ"), UI_ICON_INFO, CMD_TOGGLE_PREVIEW, g.show_preview, true);
        menu_add(TR("隠しファイル"), UI_ICON_NONE, CMD_TOGGLE_HIDDEN, g.show_hidden, false);
        break;
    case CMD_MORE_MENU:
        menu_add(fm_undo_label(), UI_ICON_BACK, CMD_UNDO, false, false);
        menu_add(TR("すべて選択"), UI_ICON_CHECK, CMD_SELECT_ALL, false, true);
        menu_add(TR("選択解除"), UI_ICON_CLOSE, CMD_SELECT_NONE, false, false);
        menu_add(TR("選択の切り替え"), UI_ICON_NONE, CMD_INVERT_SELECTION, false, false);
        if (fm_remote_available())
            menu_add(TR("サーバーへ接続…"), UI_ICON_COMPUTER, CMD_CONNECT, false, true);
        menu_add(TR("このフォルダーのプロパティ"), UI_ICON_INFO, CMD_PROPERTIES_FOLDER, false, true);
        break;
    case CMD_OPEN: {
        fm_entry_t *one = fm_single_selection();
        bool exe = one && !one->is_dir &&
                   (one->kind == FILE_KIND_WIN_EXE || one->kind == FILE_KIND_WIN_MSI || one->kind == FILE_KIND_WIN_BATCH);
        if (fm_in_trash()) {
            menu_add(TR("元の場所に戻す"), UI_ICON_RESTART, CMD_RESTORE, false, false);
            menu_add(TR("切り取り"), UI_ICON_CUT, CMD_CUT, false, false);
            menu_add(TR("完全に削除"), UI_ICON_TRASH, CMD_DELETE_FOREVER, false, true);
            menu_add(TR("プロパティ"), UI_ICON_INFO, CMD_PROPERTIES, false, true);
            break;
        }
        menu_add(TR("開く"), UI_ICON_FOLDER_OPEN, CMD_OPEN, false, false);
        if (one && one->deep)
            menu_add(TR("ファイルの場所を開く"), UI_ICON_FOLDER, CMD_OPEN_LOCATION, false, false);
        if (one && one->is_dir)
            menu_add(TR("新しいウィンドウで開く"), UI_ICON_OPEN_EXTERNAL, CMD_OPEN_IN_NEW_WINDOW, false, false);
        if (exe || (one && !one->is_dir && one->kind == FILE_KIND_FILE))
            menu_add(TR("Wine で実行"), UI_ICON_PROGRAM, CMD_OPEN_WITH_WINE, false, false);
        menu_add(TR("切り取り"), UI_ICON_CUT, CMD_CUT, false, true);
        menu_add(TR("コピー"), UI_ICON_COPY, CMD_COPY, false, false);
        menu_add(TR("貼り付け"), UI_ICON_PASTE, CMD_PASTE, false, false);
        menu_add(TR("名前の変更"), UI_ICON_RENAME, CMD_RENAME, false, true);
        menu_add(TR("削除"), UI_ICON_TRASH, CMD_DELETE, false, false);
        if (one && !one->is_dir && fm_ends_with_ci(one->name, ".zip"))
            menu_add(TR("ここに展開"), UI_ICON_ARCHIVE, CMD_EXTRACT, false, true);
        else
            menu_add(TR("ZIP ファイルに圧縮"), UI_ICON_ARCHIVE, CMD_COMPRESS, false, true);
        menu_add(TR("プロパティ"), UI_ICON_INFO, CMD_PROPERTIES, false, true);
        break;
    }
    default:
        if (fm_in_trash())
            menu_add(TR("ごみ箱を空にする"), UI_ICON_TRASH, CMD_EMPTY_TRASH, false, false);
        menu_add(fm_undo_label(), UI_ICON_BACK, CMD_UNDO, false, false);
        menu_add(TR("表示"), UI_ICON_NONE, CMD_VIEW_MENU, false, false);
        menu_add(TR("並べ替え"), UI_ICON_SORT, CMD_SORT_MENU, false, false);
        menu_add(TR("最新の情報に更新"), UI_ICON_REFRESH, CMD_REFRESH, false, false);
        menu_add(TR("貼り付け"), UI_ICON_PASTE, CMD_PASTE, false, true);
        menu_add(TR("新しいフォルダー"), UI_ICON_NEW_FOLDER, CMD_NEW_FOLDER, false, true);
        menu_add(TR("新しいテキスト ドキュメント"), UI_ICON_FILE, CMD_NEW_TEXT, false, false);
        menu_add(TR("プロパティ"), UI_ICON_INFO, CMD_PROPERTIES_FOLDER, false, true);
        break;
    }
    g.menu_open = g.menu_count > 0;
    if (g.menu_open) g.menu_opened_ms = get_uptime_ms();
}

static void set_sort(fm_sort_t s, bool desc)
{
    g.sort = s;
    g.sort_desc = desc;
    fm_rebuild_view();
}

void fm_run_command(fm_cmd_t cmd)
{
    g.menu_open = false;
    if (cmd != CMD_RENAME && g.focus == FOCUS_RENAME) commit_rename();
    if (!fm_command_enabled(cmd)) return;
    switch (cmd) {
    case CMD_OPEN:            open_selection(false); break;
    case CMD_OPEN_WITH_WINE:  open_selection(true); break;
    case CMD_OPEN_IN_NEW_WINDOW: {
        fm_entry_t *e = fm_single_selection();
        if (e && e->is_dir) {
            char full[FM_PATH_MAX];
            fm_join(g.cwd, e->name, full, sizeof(full));
            (void)process_spawn_with_arg(FM_SELF, full);
        }
        break;
    }
    case CMD_CUT:             fm_clipboard_set(true); break;
    case CMD_COPY:            fm_clipboard_set(false); break;
    case CMD_PASTE:           fm_paste(); break;
    case CMD_RENAME:          begin_rename(fm_single_selection()); break;
    case CMD_DELETE:
        if (fm_in_trash() || !fm_delete_selection(false)) ask_delete();
        break;
    case CMD_DELETE_FOREVER:  ask_delete(); break;
    case CMD_EMPTY_TRASH:     ask_empty_trash(); break;
    case CMD_RESTORE:         fm_restore_selection(); break;
    case CMD_UNDO:            fm_undo(); break;
    case CMD_COMPRESS:        fm_compress_selection(); break;
    case CMD_EXTRACT:
    case CMD_OPEN_LOCATION: {
        const fm_entry_t *e = fm_single_selection();
        char full[FM_PATH_MAX], parent[FM_PATH_MAX], name[FM_NAME_MAX];
        if (!e) break;
        fm_join(g.cwd, e->name, full, sizeof(full));
        if (cmd == CMD_EXTRACT) { fm_extract(full); break; }
        fm_parent(full, parent, sizeof(parent));
        snprintf(name, sizeof(name), "%s", fm_basename(full));
        if (navigate(parent, true)) {
            const int32_t v = fm_find_view_index(name);
            if (v >= 0) fm_select_only(v);
        }
        break;
    }
    case CMD_CONNECT:         ask_server("", NULL); break;
    case CMD_NEW_FOLDER:      new_item(true); break;
    case CMD_NEW_TEXT:        new_item(false); break;
    case CMD_DOWNLOAD:        ask_download("", NULL); break;
    case CMD_NEW_VAULT:       ask_vault(g.cwd, true, NULL); break;
    case CMD_SORT_NAME:       set_sort(SORT_NAME, g.sort_desc); break;
    case CMD_SORT_MTIME:      set_sort(SORT_MTIME, g.sort_desc); break;
    case CMD_SORT_KIND:       set_sort(SORT_KIND, g.sort_desc); break;
    case CMD_SORT_SIZE:       set_sort(SORT_SIZE, g.sort_desc); break;
    case CMD_SORT_ASC:        set_sort(g.sort, false); break;
    case CMD_SORT_DESC:       set_sort(g.sort, true); break;
    case CMD_VIEW_DETAILS:
        g.view_mode = VIEW_DETAILS;
        g.scroll.target = 0.0f;
        g.view_changed_ms = get_uptime_ms();
        g.ensure_visible = true;
        break;
    case CMD_VIEW_ICONS:
        g.view_mode = VIEW_ICONS;
        g.scroll.target = 0.0f;
        g.view_changed_ms = get_uptime_ms();
        g.ensure_visible = true;
        break;
    case CMD_TOGGLE_PREVIEW:  g.show_preview = !g.show_preview; break;
    case CMD_TOGGLE_HIDDEN:   g.show_hidden = !g.show_hidden; fm_rebuild_view(); break;
    case CMD_SELECT_ALL:      fm_select_all(true); break;
    case CMD_SELECT_NONE:     fm_select_all(false); break;
    case CMD_INVERT_SELECTION:
        for (uint32_t v = 0; v < g.view_count; ++v) {
            fm_entry_t *e = &g.entries[g.view[v]];
            e->selected = (uint8_t)!e->selected;
        }
        break;
    case CMD_REFRESH:
        (void)fm_relist(true);
        fm_clipboard_refresh(true);
        fm_preview_clear();
        break;
    case CMD_PROPERTIES: {
        fm_entry_t *one = fm_single_selection();
        show_properties(g.cwd, one);
        break;
    }
    case CMD_PROPERTIES_FOLDER: show_properties(g.cwd, NULL); break;
    default: break;
    }
    ui_redraw();
}

static void click_item(int32_t v, bool mods_ctrl, bool mods_shift)
{
    fm_entry_t *e = fm_view_entry(v);
    if (!e) return;
    if (mods_ctrl) {
        e->selected = (uint8_t)!e->selected;
        g.focus_index = v;
        g.anchor_index = v;
    } else if (mods_shift && g.anchor_index >= 0) {
        fm_select_range(g.anchor_index, v, false);
        g.focus_index = v;
    } else {
        fm_select_only(v);
    }
}

static void start_address_edit(void)
{
    if (g.focus == FOCUS_RENAME) commit_rename();
    g.focus = FOCUS_ADDRESS;
    fm_edit_set(&g.address, g.cwd);
    fm_edit_select_all(&g.address);
}

static void on_pointer(ui_widget_t *w, const ui_pointer_t *p)
{
    (void)w;
    g.px = p->x;
    g.py = p->y;
    g.pin = p->inside;
    bool ctrl = (g.app->modifiers & INPUT_KBD_MOD_CTRL) != 0u;
    bool shift = (g.app->modifiers & INPUT_KBD_MOD_SHIFT) != 0u;

    if (g.dragging_thumb) {
        if (p->buttons & INPUT_MOUSE_BTN_LEFT) {
            const float span = (float)(g.scroll_geo.track_h - g.scroll_geo.thumb_h);
            if (span > 0.0f) {
                const float v = g.drag_scroll_start +
                    (float)(p->y - g.drag_scroll_y) * (float)g.scroll_geo.max_scroll / span;
                ui_scroll_snap(&g.scroll, v, (float)g.scroll_geo.max_scroll);
            }
            ui_redraw();
            return;
        }
        g.dragging_thumb = false;
    }

    if (p->released & INPUT_MOUSE_BTN_LEFT) {
        const fm_hot_t *h = fm_hot_at(p->x, p->y);
        if (g.press.kind != HOT_NONE && h && h->kind == g.press.kind && h->a == g.press.a &&
            h->b == g.press.b) {
            fm_hot_t pressed = g.press;
            g.press.kind = HOT_NONE;
            switch (pressed.kind) {
            case HOT_BACK:      go_back(); break;
            case HOT_FORWARD:   go_forward(); break;
            case HOT_UP:        go_up(); break;
            case HOT_REFRESH:   fm_run_command(CMD_REFRESH); break;
            case HOT_SEARCH_CLEAR:
                fm_edit_set(&g.search, "");
                fm_rebuild_view();
                break;
            case HOT_CRUMB: {
                char target[FM_PATH_MAX];
                uint32_t end = (uint32_t)pressed.a;
                if (end >= sizeof(target)) end = sizeof(target) - 1u;
                memcpy(target, g.cwd, end);
                target[end] = '\0';
                if (end <= 1) snprintf(target, sizeof(target), "/");
                (void)navigate(target, true);
                break;
            }
            case HOT_EJECT: eject_place((uint32_t)pressed.a); break;
            case HOT_NAV: {
                const fm_place_t *pl = fm_place((uint32_t)pressed.a);
                if (!pl || (pl->removable && !connect_place(pl))) break;
                bool is_dir = false;
                if (strcmp(pl->path, g_downloads) == 0 && !fm_path_exists(pl->path, &is_dir))
                    (void)file_mkdir(pl->path);
                if (strcmp(pl->path, fm_trash_folder()) == 0) (void)fm_trash_prepare();
                if (strcmp(pl->path, g_wine_c) == 0 && !fm_path_exists(pl->path, &is_dir)) {
                    show_message(TR("Wine の C: ドライブはまだありません"),
                                 TR("Wine を一度起動すると作成されます (スタート メニューの「Wine 設定」など)。"),
                                 NULL, UI_ICON_INFO, fm_theme()->text);
                    break;
                }
                (void)navigate(pl->path, true);
                break;
            }
            case HOT_CMD: {
                fm_cmd_t cmd = (fm_cmd_t)pressed.a;
                if (cmd == CMD_NEW_MENU || cmd == CMD_SORT_MENU || cmd == CMD_VIEW_MENU ||
                    cmd == CMD_MORE_MENU)
                    fm_open_menu(pressed.x, pressed.y + pressed.h + 4, cmd);
                else
                    fm_run_command(cmd);
                break;
            }
            case HOT_HEADER: {
                fm_sort_t s = (fm_sort_t)pressed.a;
                set_sort(s, g.sort == s ? !g.sort_desc : (s == SORT_MTIME || s == SORT_SIZE));
                break;
            }
            case HOT_MENU_ITEM: {
                fm_cmd_t cmd = (fm_cmd_t)pressed.a;
                g.menu_open = false;
                if (cmd == CMD_SORT_MENU || cmd == CMD_VIEW_MENU)
                    fm_open_menu(g.menu_x, g.menu_y, cmd);
                else
                    fm_run_command(cmd);
                break;
            }
            case HOT_JOB_CANCEL: fm_job_cancel(); break;
            case HOT_VIEW_TOGGLE:
                fm_run_command(pressed.a == 0 ? CMD_VIEW_DETAILS : CMD_VIEW_ICONS);
                break;
            default: break;
            }
        }
        g.press.kind = HOT_NONE;
    }

    if (p->pressed & INPUT_MOUSE_BTN_LEFT) {
        const fm_hot_t *h = fm_hot_at(p->x, p->y);
        fm_hot_kind_t k = h ? h->kind : HOT_NONE;
        if (g.menu_open && k != HOT_MENU_ITEM) {
            g.menu_open = false;
            ui_redraw();
            return;
        }

        if (g.dlg.kind != DLG_NONE) { ui_redraw(); return; }
        if (g.focus == FOCUS_RENAME && k != HOT_RENAME_BOX) commit_rename();
        if (g.focus == FOCUS_ADDRESS && k != HOT_ADDRESS) g.focus = FOCUS_LIST;
        if (g.focus == FOCUS_SEARCH && k != HOT_SEARCH && k != HOT_SEARCH_CLEAR) g.focus = FOCUS_LIST;
        switch (k) {
        case HOT_ITEM: {
            int32_t v = h->a;
            uint64_t now = get_uptime_ms();
            bool dbl = v == g.last_click_index && now - g.last_click_ms < DOUBLE_CLICK_MS && !ctrl && !shift;
            g.last_click_index = v;
            g.last_click_ms = now;
            g.focus = FOCUS_LIST;
            if (dbl) {
                fm_select_only(v);
                g.last_click_index = -1;
                fm_run_command(CMD_OPEN);
            } else {
                click_item(v, ctrl, shift);
            }
            break;
        }
        case HOT_LIST_BG:
            if (!ctrl) fm_select_all(false);
            g.focus = FOCUS_LIST;
            break;
        case HOT_THUMB:
            g.dragging_thumb = true;
            g.drag_scroll_y = p->y;
            g.drag_scroll_start = g.scroll.target;
            break;
        case HOT_TRACK:
            g.scroll.target += (float)(h->b * (g.visible_rows > 1 ? g.visible_rows - 1 : 1) *
                                       fm_scroll_pitch());
            fm_clamp_scroll();
            break;
        case HOT_ADDRESS:
            if (g.focus != FOCUS_ADDRESS) start_address_edit();
            break;
        case HOT_SEARCH:
            g.focus = FOCUS_SEARCH;
            g.search.caret = g.search.anchor = g.search.len;
            break;
        case HOT_RENAME_BOX:
        case HOT_SCRIM:
            break;
        case HOT_NONE:
            break;
        default:
            g.press = *h;
            break;
        }
    }

    if (p->pressed & INPUT_MOUSE_BTN_RIGHT) {
        const fm_hot_t *h = fm_hot_at(p->x, p->y);
        if (g.menu_open) {
            g.menu_open = false;
        } else if (g.dlg.kind == DLG_NONE && h) {
            if (g.focus == FOCUS_RENAME) commit_rename();
            if (h->kind == HOT_ITEM) {
                fm_entry_t *e = fm_view_entry(h->a);
                if (e && !e->selected) fm_select_only(h->a);
                g.focus_index = h->a;
                fm_open_menu(p->x, p->y, CMD_OPEN);
            } else if (h->kind == HOT_LIST_BG) {
                fm_select_all(false);
                fm_open_menu(p->x, p->y, CMD_NONE);
            }
        }
    }

    if (p->wheel != 0 && !g.menu_open && g.dlg.kind == DLG_NONE) {
        int32_t lx, ly, lw, lh;
        fm_list_area(&lx, &ly, &lw, &lh);
        if (p->x >= lx && p->x < lx + lw) {
            g.scroll.target -= (float)p->wheel *
                (float)(g.view_mode == VIEW_ICONS ? FM_TILE_H : FM_ROW_H * 3);
            fm_clamp_scroll();
        }
    }
    ui_redraw();
}

static void move_focus(int32_t delta, bool absolute, bool extend)
{
    if (g.view_count == 0) return;
    int32_t n = (int32_t)g.view_count;
    int32_t v = g.focus_index;
    if (absolute) v = delta < 0 ? 0 : n - 1;
    else if (v < 0) v = delta > 0 ? 0 : n - 1;
    else v += delta;
    if (v < 0) v = 0;
    if (v >= n) v = n - 1;
    if (extend && g.anchor_index >= 0) {
        fm_select_range(g.anchor_index, v, false);
        g.focus_index = v;
    } else {
        fm_select_only(v);
    }
    g.ensure_visible = true;
}

static char     g_typeahead[64];
static uint64_t g_typeahead_ms;

static void typeahead(char ch)
{
    uint64_t now = get_uptime_ms();
    size_t n = strlen(g_typeahead);
    if (now - g_typeahead_ms > TYPEAHEAD_MS) n = 0;
    if (n + 1 < sizeof(g_typeahead)) { g_typeahead[n++] = ch; g_typeahead[n] = '\0'; }
    g_typeahead_ms = now;
    int32_t start = g.focus_index < 0 ? 0 : g.focus_index + (n == 1 ? 1 : 0);
    for (int32_t i = 0; i < (int32_t)g.view_count; ++i) {
        int32_t v = (start + i) % (int32_t)g.view_count;
        if (strncasecmp(fm_basename(fm_view_entry(v)->name), g_typeahead, n) == 0) { fm_select_only(v); return; }
    }
}

static void on_text(const char *text)
{
    if (g.dlg.kind != DLG_NONE || g.menu_open) return;
    if (g.focus == FOCUS_RENAME) {
        fm_edit_insert(&g.rename, text);
    } else if (g.focus == FOCUS_ADDRESS) {
        fm_edit_insert(&g.address, text);
    } else if (g.focus == FOCUS_SEARCH) {
        fm_edit_insert(&g.search, text);
        ui_scroll_reset(&g.scroll);
        fm_rebuild_view();
    }
}

static bool on_key(const input_keyboard_event_t *ev)
{
    bool ctrl = (ev->modifiers & INPUT_KBD_MOD_CTRL) != 0u;
    bool shift = (ev->modifiers & INPUT_KBD_MOD_SHIFT) != 0u;
    bool alt = (ev->modifiers & INPUT_KBD_MOD_ALT) != 0u;
    bool enter = ev->keycode == KEY_ENTER || ev->ascii == '\r' || ev->ascii == '\n';
    ui_redraw();

    if (g.dlg.kind != DLG_NONE) return true;
    if (g.menu_open) {
        if (ev->keycode == KEY_ESC) g.menu_open = false;
        return true;
    }

    if (g.focus == FOCUS_RENAME) {
        if (enter) commit_rename();
        else if (ev->keycode == KEY_ESC) cancel_rename();
        else (void)fm_edit_key(&g.rename, ev);
        return true;
    }
    if (g.focus == FOCUS_ADDRESS) {
        if (enter) {
            char target[FM_PATH_MAX];
            snprintf(target, sizeof(target), "%s", g.address.buf);
            g.focus = FOCUS_LIST;
            if (target[0] == '~') {
                char t2[FM_PATH_MAX];
                snprintf(t2, sizeof(t2), "%s%s", g_home, target + 1);
                snprintf(target, sizeof(target), "%s", t2);
            }
            bool is_dir = false;
            char clean[FM_PATH_MAX];
            fm_clean_path(target, clean, sizeof(clean));
            if (fm_path_exists(clean, &is_dir) && !is_dir) {

                char parent[FM_PATH_MAX];
                fm_parent(clean, parent, sizeof(parent));
                if (navigate(parent, true)) {
                    int32_t v = fm_find_view_index(fm_basename(clean));
                    if (v >= 0) fm_select_only(v);
                }
            } else {
                (void)navigate(clean, true);
            }
        } else if (ev->keycode == KEY_ESC) {
            g.focus = FOCUS_LIST;
        } else {
            (void)fm_edit_key(&g.address, ev);
        }
        return true;
    }
    if (g.focus == FOCUS_SEARCH) {
        if (ev->keycode == KEY_ESC) {
            if (g.search.len) { fm_edit_set(&g.search, ""); fm_rebuild_view(); }
            else g.focus = FOCUS_LIST;
            return true;
        }
        if (enter || ev->keycode == KEY_DOWN || ev->keycode == KEY_TAB) {
            g.focus = FOCUS_LIST;
            if (g.view_count && g.focus_index < 0) fm_select_only(0);
            return true;
        }
        char before[FM_EDIT_MAX];
        snprintf(before, sizeof(before), "%s", g.search.buf);
        if (fm_edit_key(&g.search, ev)) {
            if (strcmp(before, g.search.buf) != 0) {
                ui_scroll_reset(&g.scroll);
                fm_rebuild_view();
            }
            return true;
        }
    }

    if (alt) {
        if (ev->keycode == KEY_LEFT) { go_back(); return true; }
        if (ev->keycode == KEY_RIGHT) { go_forward(); return true; }
        if (ev->keycode == KEY_UP) { go_up(); return true; }
        if (ev->keycode == KEY_D) { start_address_edit(); return true; }
        if (enter) { fm_run_command(CMD_PROPERTIES); return true; }
        if (ev->keycode == KEY_P) { fm_run_command(CMD_TOGGLE_PREVIEW); return true; }
    }
    if (ctrl) {
        switch (ev->keycode) {
        case KEY_A: fm_run_command(CMD_SELECT_ALL); return true;
        case KEY_C: fm_run_command(CMD_COPY); return true;
        case KEY_X: fm_run_command(CMD_CUT); return true;
        case KEY_V: fm_run_command(CMD_PASTE); return true;
        case KEY_Z: fm_run_command(CMD_UNDO); return true;
        case KEY_N:
            if (shift) fm_run_command(CMD_NEW_FOLDER);
            else (void)process_spawn_with_arg(FM_SELF, g.cwd);
            return true;
        case KEY_F:
        case KEY_E:
            g.focus = FOCUS_SEARCH;
            fm_edit_select_all(&g.search);
            return true;
        case KEY_L: start_address_edit(); return true;
        case KEY_W: ui_quit(); return true;
        case KEY_R: fm_run_command(CMD_REFRESH); return true;
        default: break;
        }
    }
    int32_t page = g.visible_rows > 1 ? g.visible_rows - 1 : 1;
    int32_t row = g.view_mode == VIEW_ICONS && g.tiles_per_row > 0 ? g.tiles_per_row : 1;
    switch (ev->keycode) {
    case KEY_F2:        fm_run_command(CMD_RENAME); return true;
    case KEY_F3:        g.focus = FOCUS_SEARCH; return true;
    case KEY_F4:        start_address_edit(); return true;
    case KEY_F5:        fm_run_command(CMD_REFRESH); return true;
    case KEY_DELETE:    fm_run_command(shift ? CMD_DELETE_FOREVER : CMD_DELETE); return true;
    case KEY_BACKSPACE: go_back(); return true;
    case KEY_UP:        move_focus(-row, false, shift); return true;
    case KEY_DOWN:      move_focus(row, false, shift); return true;
    case KEY_LEFT:      if (g.view_mode == VIEW_ICONS) move_focus(-1, false, shift); return true;
    case KEY_RIGHT:     if (g.view_mode == VIEW_ICONS) move_focus(1, false, shift); return true;
    case KEY_PAGEUP:    move_focus(-page * row, false, shift); return true;
    case KEY_PAGEDOWN:  move_focus(page * row, false, shift); return true;
    case KEY_HOME:      move_focus(-1, true, shift); return true;
    case KEY_END:       move_focus(1, true, shift); return true;
    case KEY_ESC:       fm_select_all(false); return true;
    default: break;
    }
    if (enter) { fm_run_command(CMD_OPEN); return true; }
    if (!ctrl && !alt && ev->ascii > 32u && ev->ascii < 127u) { typeahead((char)ev->ascii); return true; }
    return false;
}

static void on_tick(void)
{
    uint64_t now = get_uptime_ms();
    if (ui_scroll_step(&g.scroll, now)) ui_redraw();
    if (ui_anim_progress(g.view_changed_ms, 200u) < 1.0f) ui_redraw();
    if (g.menu_open && ui_anim_progress(g.menu_opened_ms, 160u) < 1.0f) ui_redraw();
    fm_job_tick();
    watch_server();
    watch_disk();
    fm_search_tick();
    if (!fm_job_active() && g.cwd_writable && g.focus != FOCUS_RENAME &&
        now - g.relist_ms >= RELIST_MS) {
        g.relist_ms = now;
        if (fm_relist(false)) ui_redraw();
    }
    static uint64_t volumes_ms;
    if (now - volumes_ms >= VOLUMES_MS) {
        volumes_ms = now;
        if (read_volumes()) ui_redraw();
    }
    uint32_t clip_before = g.clip_count;
    bool cut_before = g.clip_cut;
    bool picture_before = g.clip_picture;
    fm_clipboard_refresh(false);
    if (clip_before != g.clip_count || cut_before != g.clip_cut ||
        picture_before != g.clip_picture) ui_redraw();

    char preview_before[FM_PATH_MAX];
    snprintf(preview_before, sizeof(preview_before), "%s", g.preview.path);
    fm_preview_update();
    if (strcmp(preview_before, g.preview.path) != 0) ui_redraw();

    static uint64_t blink_ms;
    if ((g.focus == FOCUS_ADDRESS || g.focus == FOCUS_SEARCH || g.focus == FOCUS_RENAME) &&
        now - blink_ms >= 265u) {
        blink_ms = now;
        ui_redraw();
    }
    static bool had_message;
    bool has_message = g.message[0] && now - g.message_ms < 8000u;
    if (had_message != has_message) ui_redraw();
    had_message = has_message;
}

int _start(void);
int _start(void)
{
    char argument[FM_PATH_MAX];
    if (process_get_launch_argument(argument, sizeof(argument)) > 0) {
        if (strncmp(argument, ARCHIVE_OPTION, sizeof(ARCHIVE_OPTION) - 1u) == 0)
            process_exit(archive_helper(argument + sizeof(ARCHIVE_OPTION) - 1u));
        if (fm_run_task(argument)) process_exit(0);
    }
    serial_write_string("[filemanager] start\n");
    g.app = ui_create(1100, 680, TR("ファイル"));
    if (!g.app) {
        serial_write_string("[filemanager] no window\n");
        process_exit(1);
        for (;;) {}
    }

    g.focus_index = -1;
    g.anchor_index = -1;
    g.last_click_index = -1;
    g.show_preview = true;
    snprintf(g.cwd, sizeof(g.cwd), "\x01");
    init_places();

    ui_canvas(g.app->root, fm_paint, on_pointer, NULL);
    g.app->on_tick = on_tick;
    g.app->on_key = on_key;
    g.app->on_text = on_text;
    g.app->on_settings = fm_load_settings;
    fm_load_settings();

    char start[FM_PATH_MAX];
    bool opened = false;
    if (process_get_launch_argument(start, sizeof(start)) > 0 && start[0] == '/') {
        char clean[FM_PATH_MAX];
        fm_clean_path(start, clean, sizeof(clean));
        bool is_dir = false;
        if (fm_path_exists(clean, &is_dir)) {
            if (is_dir) {
                opened = navigate(clean, true);
            } else {
                char parent[FM_PATH_MAX];
                fm_parent(clean, parent, sizeof(parent));
                if ((opened = navigate(parent, true))) {
                    int32_t v = fm_find_view_index(fm_basename(clean));
                    if (v >= 0) fm_select_only(v);
                }
            }
        }
    }
    if (!opened) {
        bool is_dir = false;
        if (!fm_path_exists(g_downloads, &is_dir)) (void)file_mkdir(g_downloads);
        if (!navigate(g_home, true)) (void)navigate("/", true);
    }
    fm_clipboard_refresh(true);
    ui_run();
}

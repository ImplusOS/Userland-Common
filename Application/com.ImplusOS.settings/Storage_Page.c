#include "Storage_Page.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "Broker.h"
#include "Language.h"
#include "Process.h"
#include "Settings_App.h"
#include "SystemInfo.h"
#include "UI.h"
#include "Volume.h"

#define DISKS_MAX       16u
#define REFRESH_MS      2000u
#define GAP_ALIGNMENT   2048u
#define GAP_MIN_SECTORS (64u * 2048u)
#define TABLE_RESERVE   34u
#define KERNEL_TYPES    2u
#define PROTOCOL_NONE   0u
#define KEY_LENGTH_MIN  8u
#define TOOL_PATH       "/usr/bin/volume-tool"

typedef struct {
    uint64_t sectors;
    bool     holds_system;
    bool     writable;
    bool     whole;
    uint32_t volumes;
    uint64_t gap;
    char     combined[80];
} disk_view_t;

static struct {
    volume_info_t volumes[VOLUME_LIST_MAX];
    uint32_t volume_count;
    disk_view_t disks[DISKS_MAX];
    uint32_t disk_count;
    uint64_t read_at_ms;
    broker_result_t opens_itself;

    broker_operation_t asking;
    uint32_t target;
    char subject[96];
    int32_t type;
    text_field_t label, size, password, passphrase, again, old_passphrase;
    char message[MESSAGE_MAX];
    bool message_error;
    bool has_tools;
    bool working;
    int32_t request;
    const char *done;
} s = {
    .password = {.secret = true},
    .passphrase = {.secret = true},
    .old_passphrase = {.secret = true},
    .again = {.secret = true},
};

static const struct {
    const char *id;
    const char *label;
    const char *detail;
} g_types[] = {
    {"exfat", "exFAT", "Windows・macOS でも使えます。大きなファイルを置けます"},
    {"fat32", "FAT32", "古い機器でも使えます。1 つのファイルは 4 GB までです"},
    {"ntfs", "NTFS", "Windows 用の形式です"},
    {"ext4", "ext4", "Linux 用の形式です。ファイルの持ち主と権限を保存できます"},
    {VOLUME_WITH_SNAPSHOTS, "スナップショットを使える ext4",
     "後からその時点の状態へ戻せます (LVM)。容量の 20% を空けておきます"},
    {VOLUME_ENCRYPTED, "暗号化した ext4", "中身を暗号化します (LUKS)。Linux でも開けます"},
};

static void tell(const char *text, bool error)
{
    snprintf(s.message, sizeof(s.message), "%s", text);
    s.message_error = error;
}

static void size_text(uint64_t bytes, char *out, size_t cap)
{
    const uint64_t tenths = bytes / ((1u << 30) / 10u);
    if (tenths >= 10u) {
        snprintf(out, cap, "%llu.%llu GB", (unsigned long long)(tenths / 10u),
                 (unsigned long long)(tenths % 10u));
    } else {
        snprintf(out, cap, "%llu MB", (unsigned long long)(bytes >> 20));
    }
}

static uint64_t gap_from(uint32_t disk, uint64_t start, uint64_t end)
{
    for (uint32_t i = 0u; i < s.volume_count; ++i) {
        const volume_info_t *v = &s.volumes[i];
        if (v->disk != disk) continue;
        if (v->first_sector <= start && start < v->first_sector + v->sector_count) return 0u;
        if (v->first_sector > start && v->first_sector < end) end = v->first_sector;
    }
    return end > start ? end - start : 0u;
}

static uint64_t largest_gap(uint32_t disk, uint64_t sectors)
{
    if (sectors <= GAP_ALIGNMENT + TABLE_RESERVE) return 0u;
    const uint64_t end = sectors - TABLE_RESERVE;
    uint64_t best = gap_from(disk, GAP_ALIGNMENT, end);
    for (uint32_t i = 0u; i < s.volume_count; ++i) {
        const volume_info_t *v = &s.volumes[i];
        if (v->disk != disk) continue;
        const uint64_t after = (v->first_sector + v->sector_count + GAP_ALIGNMENT - 1u) /
                               GAP_ALIGNMENT * GAP_ALIGNMENT;
        const uint64_t gap = gap_from(disk, after, end);
        if (gap > best) best = gap;
    }
    return best;
}

static bool is_system_lock(const volume_info_t *v)
{
    return (v->flags & (VOLUME_FLAG_SYSTEM | VOLUME_FLAG_DISK_WRITABLE)) ==
               (VOLUME_FLAG_SYSTEM | VOLUME_FLAG_DISK_WRITABLE) &&
           strcmp(v->fs_type, VOLUME_ENCRYPTED) == 0;
}

static void refresh_automatic(void)
{
    s.opens_itself = BROKER_UNSUPPORTED;
    for (uint32_t i = 0u; i < s.volume_count; ++i) {
        if (is_system_lock(&s.volumes[i])) {
            s.opens_itself = broker_volume_opens_itself(s.volumes[i].id);
        }
    }
}

static void refresh(void)
{
    const int32_t count = volume_list(s.volumes, VOLUME_LIST_MAX);
    s.volume_count = count > 0 ? (uint32_t)count : 0u;
    uint32_t disks = 0u;
    s.disk_count = os_get_disk_count(&disks) < 0 ? 0u : disks < DISKS_MAX ? disks : DISKS_MAX;
    for (uint32_t d = 0u; d < s.disk_count; ++d) {
        system_disk_info_t info;
        disk_view_t *disk = &s.disks[d];
        memset(disk, 0, sizeof(*disk));
        if (os_get_disk_info(d, &info) < 0) continue;
        disk->sectors = info.total_bytes / VOLUME_SECTOR;
        for (uint32_t i = 0u; i < s.volume_count; ++i) {
            const uint32_t flags = s.volumes[i].flags;
            if (s.volumes[i].disk != d) continue;
            ++disk->volumes;
            disk->holds_system = disk->holds_system || (flags & VOLUME_FLAG_SYSTEM) != 0u;
            disk->writable = disk->writable || (flags & VOLUME_FLAG_DISK_WRITABLE) != 0u;
            disk->whole = disk->whole || (flags & VOLUME_FLAG_WHOLE_DISK) != 0u;
        }
        if (info.protocol == PROTOCOL_NONE) {
            snprintf(disk->combined, sizeof(disk->combined), "%s (%s", info.disk_name, info.model);
        }
        disk->writable = disk->writable || disk->volumes == 0u;
        disk->gap = disk->whole || disk->combined[0] != '\0' ? 0u : largest_gap(d, disk->sectors);
    }
    s.read_at_ms = get_uptime_ms();
}

static const volume_info_t *volume_at(int32_t index)
{
    return index >= 0 && (uint32_t)index < s.volume_count ? &s.volumes[index] : NULL;
}

static void report(broker_result_t result, const char *done)
{
    switch (result) {
    case BROKER_DONE:           tell(done, false); break;
    case BROKER_REPAIRED:       tell(TR("壊れていた箇所を直しました。"), false); break;
    case BROKER_WRONG_PASSWORD: tell(TR("あなたのパスワードが違います。"), true); break;
    case BROKER_TRY_LATER:      tell(TR("しばらく待ってからやり直してください。"), true); break;
    case BROKER_WRONG_KEY:      tell(TR("パスフレーズが違います。"), true); break;
    case BROKER_UNSUPPORTED:    tell(TR("この暗号化方式には対応していません。"), true); break;
    case BROKER_BUSY:
        tell(TR("使用中のファイルがあります。アプリを閉じてからやり直してください。"), true);
        break;
    case BROKER_NO_ROOM:
        tell(TR("スナップショットを置く空きがありません。古いものを削除してください。"), true);
        break;
    default:                    tell(TR("ストレージを変更できませんでした。"), true); break;
    }
}

static void connect_volume(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v == NULL) return;
    report(broker_mount_volume(v->id), TR("接続しました。"));
    refresh();
}

static void eject_volume(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v == NULL) return;
    report(broker_eject_volume(v->id), TR("安全に取り外せます。"));
    refresh();
}

static void clear_secrets(void)
{
    clear_field(&s.password);
    clear_field(&s.passphrase);
    clear_field(&s.again);
    clear_field(&s.old_passphrase);
}

static void ask_about(broker_operation_t operation, uint32_t target, const char *subject)
{
    s.asking = operation;
    s.target = target;
    s.type = 0;
    snprintf(s.subject, sizeof(s.subject), "%s", subject);
    clear_field(&s.label);
    clear_field(&s.size);
    clear_secrets();
    tell("", false);
    select_page_top();
}

static void ask_format(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v != NULL) ask_about(BROKER_VOLUME_FORMAT, v->id, v->name);
}

static void ask_open(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v != NULL) ask_about(BROKER_VOLUME_UNLOCK, v->id, v->name);
}

static void ask_change_key(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v != NULL) ask_about(BROKER_VOLUME_CHANGE_KEY, v->id, v->name);
}

static void ask_automatic(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v == NULL) return;
    ask_about(s.opens_itself == BROKER_DONE ? BROKER_VOLUME_AUTO_OFF : BROKER_VOLUME_AUTO_ON, v->id,
              v->name);
}

static void ask_remove_partition(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v != NULL) ask_about(BROKER_PARTITION_REMOVE, v->id, v->name);
}

static void ask_restore(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v != NULL) ask_about(BROKER_SNAPSHOT_RESTORE, v->id, v->name);
}

static void ask_remove_snapshot(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v != NULL) ask_about(BROKER_SNAPSHOT_REMOVE, v->id, v->name);
}

static void ask_disk(broker_operation_t operation, int32_t disk)
{
    char name[32];
    snprintf(name, sizeof(name), TR("ディスク %u"), (unsigned)disk + 1u);
    ask_about(operation, (uint32_t)disk, name);
}

static void ask_erase(int32_t disk)
{
    ask_disk(BROKER_DISK_ERASE, disk);
}

static void ask_add(int32_t disk)
{
    ask_disk(BROKER_PARTITION_ADD, disk);
}

static void stop_asking(int32_t index)
{
    (void)index;
    s.asking = (broker_operation_t)0;
    clear_secrets();
    select_page_top();
}

static void cancel(int32_t index)
{
    stop_asking(index);
    tell("", false);
}

static void choose_type(int32_t index)
{
    s.type = index;
}

static bool read_size(uint64_t *megabytes)
{
    uint64_t value = 0u;
    for (uint32_t i = 0u; i < s.size.length; ++i) {
        const char c = s.size.text[i];
        if (c < '0' || c > '9' || value > UINT32_MAX) return false;
        value = value * 10u + (uint64_t)(c - '0');
    }
    *megabytes = value;
    return s.size.length == 0u || value != 0u;
}

static void begin(const char *password, const broker_storage_t *change, const char *done)
{
    s.request = broker_begin_storage(password, change);
    s.done = done;
    s.working = true;
    tell(TR("処理しています。取り外さないでください…"), false);
}

static void check_volume(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v == NULL || s.working) return;
    const broker_storage_t change = {
        .operation = BROKER_VOLUME_CHECK, .target = v->id, .fs_type = "", .label = "",
    };
    begin("", &change, TR("問題は見つかりませんでした。"));
    select_page_top();
}

static void add_snapshot(int32_t index)
{
    const volume_info_t *v = volume_at(index);
    if (v == NULL || s.working) return;
    const broker_storage_t change = {
        .operation = BROKER_SNAPSHOT_ADD, .target = v->id, .fs_type = "", .label = "",
    };
    begin("", &change, TR("スナップショットを作りました。"));
    select_page_top();
}

static bool is_about_snapshot(void)
{
    return s.asking == BROKER_SNAPSHOT_RESTORE || s.asking == BROKER_SNAPSHOT_REMOVE;
}

static bool switches_automatic(void)
{
    return s.asking == BROKER_VOLUME_AUTO_ON || s.asking == BROKER_VOLUME_AUTO_OFF;
}

static bool makes_encrypted(void)
{
    return !switches_automatic() && !is_about_snapshot() && s.asking != BROKER_VOLUME_UNLOCK && s.asking != BROKER_PARTITION_REMOVE &&
           s.asking != BROKER_VOLUME_CHANGE_KEY &&
           strcmp(g_types[s.type].id, VOLUME_ENCRYPTED) == 0;
}

static const char *passphrase_problem(void)
{
    const bool opens = s.asking == BROKER_VOLUME_UNLOCK || switches_automatic();
    const bool changes = s.asking == BROKER_VOLUME_CHANGE_KEY;
    if (!opens && !changes && !makes_encrypted()) return NULL;
    if (changes && s.old_passphrase.length == 0u) return TR("パスフレーズを入力してください。");
    if (changes && s.passphrase.length < KEY_LENGTH_MIN) {
        return TR("新しいパスフレーズは 8 文字以上にしてください。");
    }
    if (s.passphrase.length == 0u) return TR("パスフレーズを入力してください。");
    return !opens && strcmp(s.passphrase.text, s.again.text) != 0
               ? TR("パスフレーズが一致しません。") : NULL;
}

static void go_ahead(int32_t index)
{
    (void)index;
    broker_storage_t change = {
        .operation = s.asking, .target = s.target, .fs_type = g_types[s.type].id,
        .label = s.label.text, .passphrase = s.passphrase.text,
        .old_passphrase = s.old_passphrase.text,
    };
    const char *problem = passphrase_problem();
    if (problem != NULL) {
        tell(problem, true);
        return;
    }
    if (s.asking == BROKER_PARTITION_ADD && !read_size(&change.megabytes)) {
        tell(TR("大きさは MB 単位の数字で入力してください。"), true);
        return;
    }
    if (s.working) return;
    begin(s.password.text, &change,
          s.asking == BROKER_VOLUME_UNLOCK       ? TR("暗号化ディスクを開きました。")
          : s.asking == BROKER_VOLUME_CHANGE_KEY ? TR("パスフレーズを変更しました。")
          : s.asking == BROKER_SNAPSHOT_RESTORE  ? TR("スナップショットの時点に戻しました。")
          : s.asking == BROKER_SNAPSHOT_REMOVE   ? TR("スナップショットを削除しました。")
          : s.asking == BROKER_VOLUME_AUTO_ON    ? TR("次の起動から自動で開きます。")
          : s.asking == BROKER_VOLUME_AUTO_OFF   ? TR("次の起動からパスフレーズを聞きます。")
                                                 : TR("ストレージを変更しました。"));
    clear_secrets();
}

static void take_answer(void)
{
    const broker_result_t result = broker_poll_storage(&s.request);
    if (result == BROKER_WORKING) return;
    s.working = false;
    report(result, s.done);
    if (s.asking != 0 && (result == BROKER_WRONG_PASSWORD || result == BROKER_TRY_LATER)) {
        focus_field(&s.password);
    } else if ((s.asking == BROKER_VOLUME_UNLOCK || switches_automatic()) &&
               result == BROKER_WRONG_KEY) {
        focus_field(&s.passphrase);
    } else if (s.asking == BROKER_VOLUME_CHANGE_KEY && result == BROKER_WRONG_KEY) {
        focus_field(&s.old_passphrase);
    } else {
        stop_asking(0);
        refresh();
        refresh_automatic();
    }
    ui_redraw();
}

static void draw_open_question(void)
{
    char heading[160];
    snprintf(heading, sizeof(heading), TR("%s を開く"), s.subject);
    row_heading(heading);
    row_note(s.message, s.message_error);
    for (uint32_t i = 0u; i < s.volume_count; ++i) {
        if (s.volumes[i].id == s.target && strcmp(s.volumes[i].fs_type, VOLUME_BITLOCKER) == 0) {
            row_note(TR("BitLocker の回復キー (48 桁) でも開けます。"), false);
        }
    }
    row_field(TR("パスフレーズ"), &s.passphrase);
    row_button("", TR("開く"), go_ahead, 0);
    row_button("", TR("キャンセル"), cancel, 0);
}

static void draw_key_question(void)
{
    char heading[160];
    snprintf(heading, sizeof(heading), TR("%s のパスフレーズを変更"), s.subject);
    row_heading(heading);
    row_note(TR("パスフレーズを忘れると、二度と開けません。"), true);
    row_note(s.message, s.message_error);
    row_field(TR("今のパスフレーズ"), &s.old_passphrase);
    row_field(TR("新しいパスフレーズ"), &s.passphrase);
    row_field(TR("もう一度入力"), &s.again);
    row_button("", TR("変更"), go_ahead, 0);
    row_button("", TR("キャンセル"), cancel, 0);
}

static void draw_automatic_question(void)
{
    const bool on = s.asking == BROKER_VOLUME_AUTO_ON;
    row_heading(on ? TR("起動時に自動で開きますか?") : TR("自動で開くのをやめますか?"));
    if (on) {
        row_note(TR("このコンピューターの TPM が鍵を守ります。起動ファイルが変わると、"
                    "もう一度パスフレーズを聞きます。"), false);
        row_note(TR("このコンピューターごと盗まれたときは、ログインのパスワードだけが頼りです。"),
                 true);
    }
    row_note(s.message, s.message_error);
    row_field(TR("パスフレーズ"), &s.passphrase);
    row_button("", on ? TR("自動で開く") : TR("やめる"), go_ahead, 0);
    row_button("", TR("キャンセル"), cancel, 0);
}

static void draw_snapshot_question(void)
{
    const bool restores = s.asking == BROKER_SNAPSHOT_RESTORE;
    char heading[160];
    snprintf(heading, sizeof(heading), restores ? TR("%s の時点に戻しますか?")
                                                : TR("スナップショット %s を削除しますか?"), s.subject);
    row_heading(heading);
    if (restores) {
        row_note(TR("この後に作ったり変えたりしたファイルは失われます。"), true);
    } else {
        row_note(TR("今のファイルは変わりません。この時点には戻せなくなります。"), false);
    }
    row_note(s.message, s.message_error);
    row_field(TR("あなたのパスワード"), &s.password);
    row_button("", restores ? TR("戻す") : TR("削除"), go_ahead, 0);
    row_button("", TR("キャンセル"), cancel, 0);
}

static void draw_question(void)
{
    if (is_about_snapshot()) {
        draw_snapshot_question();
        return;
    }
    if (switches_automatic()) {
        draw_automatic_question();
        return;
    }
    if (s.asking == BROKER_VOLUME_CHANGE_KEY) {
        draw_key_question();
        return;
    }
    if (s.asking == BROKER_VOLUME_UNLOCK) {
        draw_open_question();
        return;
    }
    const bool removes = s.asking == BROKER_PARTITION_REMOVE;
    const bool adds = s.asking == BROKER_PARTITION_ADD;
    const char *format = removes ? TR("%s の区画を削除しますか?")
                         : adds  ? TR("%s に区画を追加")
                         : s.asking == BROKER_DISK_ERASE ? TR("%s 全体を消去しますか?")
                                                         : TR("%s をフォーマットしますか?");
    char heading[160];
    snprintf(heading, sizeof(heading), format, s.subject);
    row_heading(heading);
    if (!adds) row_note(TR("中のファイルはすべて消えます。元に戻せません。"), true);
    row_note(s.message, s.message_error);
    if (!removes) {
        const uint32_t types = s.has_tools ? (uint32_t)(sizeof(g_types) / sizeof(g_types[0]))
                                           : KERNEL_TYPES;
        for (uint32_t i = 0u; i < types; ++i) {
            row_choice(TR(g_types[i].label), TR(g_types[i].detail), s.type == (int32_t)i,
                       choose_type, (int32_t)i);
        }
        row_field(TR("名前"), &s.label);
    }
    if (makes_encrypted()) {
        row_note(TR("パスフレーズを忘れると、二度と開けません。"), true);
        row_field(TR("新しいパスフレーズ"), &s.passphrase);
        row_field(TR("もう一度入力"), &s.again);
    }
    if (adds) row_field(TR("大きさ (MB)。空なら残り全部"), &s.size);
    row_field(TR("あなたのパスワード"), &s.password);
    row_button("", removes ? TR("削除") : adds ? TR("追加") : TR("消去してフォーマット"),
               go_ahead, 0);
    row_button("", TR("キャンセル"), cancel, 0);
}

static bool can_check(const volume_info_t *v)
{
    static const char *const types[] = {
        "fat12", "fat16", "fat32", "exfat", "ext2", "ext3", "ext4", "ntfs", "btrfs",
    };
    bool known = false;
    for (uint32_t i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) {
        known = known || strcmp(v->fs_type, types[i]) == 0;
    }
    return known && s.has_tools && (v->flags & VOLUME_FLAG_DISK_WRITABLE) != 0u;
}

static void draw_snapshot(uint32_t index)
{
    const volume_info_t *v = &s.volumes[index];
    const bool mounted = (v->flags & VOLUME_FLAG_MOUNTED) != 0u;
    const bool spoiled = (v->flags & VOLUME_FLAG_SPOILED) != 0u;
    row_action_t actions[ROW_ACTIONS_MAX];
    uint32_t count = 0u;
    if (mounted) {
        actions[count++] = (row_action_t){TR("取り出す"), eject_volume};
    } else if (!spoiled && (v->flags & VOLUME_FLAG_CAN_MOUNT) != 0u) {
        actions[count++] = (row_action_t){TR("接続"), connect_volume};
    }
    if (!spoiled) actions[count++] = (row_action_t){TR("この時点に戻す…"), ask_restore};
    actions[count++] = (row_action_t){TR("削除…"), ask_remove_snapshot};
    row_actions(v->name, spoiled ? TR("置き場所が足りず、使えなくなったスナップショット")
                                 : TR("スナップショット・読み取り専用"),
                actions, count, (int32_t)index);
}

static void draw_volume(uint32_t index)
{
    const volume_info_t *v = &s.volumes[index];
    const bool mounted = (v->flags & VOLUME_FLAG_MOUNTED) != 0u;
    const bool fixed = (v->flags & (VOLUME_FLAG_SYSTEM | VOLUME_FLAG_EFI)) != 0u;
    const bool encrypted = (v->flags & VOLUME_FLAG_NEEDS_KEY) != 0u;
    const bool ours = strcmp(v->fs_type, VOLUME_ENCRYPTED) == 0;
    const bool unlocked = (v->flags & VOLUME_FLAG_UNLOCKED) != 0u;
    char total[32], left[32], detail[160];
    size_text(v->total_bytes, total, sizeof(total));
    size_text(v->free_bytes, left, sizeof(left));
    const char *type = v->fs_type[0] == '\0'               ? TR("未フォーマット")
                       : strcmp(v->fs_type, "lvm2") == 0       ? TR("LVM の一部")
                       : strcmp(v->fs_type, "linux_raid") == 0 ? TR("RAID の一部")
                       : encrypted && !ours && unlocked        ? TR("BitLocker・開いています")
                       : encrypted && !ours                    ? "BitLocker"
                       : unlocked                              ? TR("暗号化 (LUKS)・開いています")
                       : encrypted                             ? TR("暗号化 (LUKS)") : v->fs_type;
    if ((v->flags & (VOLUME_FLAG_SYSTEM | VOLUME_FLAG_EFI)) == VOLUME_FLAG_EFI) {
        snprintf(detail, sizeof(detail), TR("%s・%s・起動用"), type, total);
    } else if (mounted || (fixed && !encrypted)) {
        snprintf(detail, sizeof(detail), TR("%s・%s 中 %s 空き%s"), type, total, left,
                 (v->flags & VOLUME_FLAG_READ_ONLY) != 0u ? TR("・読み取り専用") : "");
    } else {
        snprintf(detail, sizeof(detail), "%s・%s", type, total);
    }
    row_action_t actions[ROW_ACTIONS_MAX];
    uint32_t count = 0u;
    if (!fixed && mounted) actions[count++] = (row_action_t){TR("取り出す"), eject_volume};
    if (!fixed && !mounted && (v->flags & VOLUME_FLAG_CAN_MOUNT) != 0u) {
        actions[count++] = (row_action_t){TR("接続"), connect_volume};
    }
    if (unlocked && !fixed) actions[count++] = (row_action_t){TR("閉じる"), eject_volume};
    if (encrypted && !unlocked && s.has_tools) {
        actions[count++] = (row_action_t){TR("開く…"), ask_open};
    }
    if (ours && (v->flags & VOLUME_FLAG_DISK_WRITABLE) != 0u) {
        actions[count++] = (row_action_t){TR("パスフレーズ…"), ask_change_key};
    }
    if (is_system_lock(v) && s.opens_itself != BROKER_UNSUPPORTED) {
        actions[count++] = (row_action_t){s.opens_itself == BROKER_DONE ? TR("自動で開く: オン…")
                                                                        : TR("自動で開く: オフ…"),
                                          ask_automatic};
    }
    if (!fixed && can_check(v)) actions[count++] = (row_action_t){TR("検査"), check_volume};
    if (!fixed && (v->flags & VOLUME_FLAG_DISK_WRITABLE) != 0u) {
        actions[count++] = (row_action_t){TR("フォーマット…"), ask_format};
        if ((v->flags & VOLUME_FLAG_WHOLE_DISK) == 0u) {
            actions[count++] = (row_action_t){TR("削除…"), ask_remove_partition};
        }
    }
    if (!encrypted && (v->flags & VOLUME_FLAG_CAN_SNAPSHOT) != 0u && count < ROW_ACTIONS_MAX) {
        actions[count++] = (row_action_t){TR("スナップショット"), add_snapshot};
    }
    const bool root = (v->flags & VOLUME_FLAG_SYSTEM) != 0u;
    row_actions(root && !encrypted ? "ImplusOS" : v->name, detail, actions, count, (int32_t)index);
}

void storage_draw(void)
{
    if (s.asking != 0) {
        draw_question();
        return;
    }
    row_note(s.message, s.message_error);
    for (uint32_t d = 0u; d < s.disk_count; ++d) {
        const disk_view_t *disk = &s.disks[d];
        char size[32], text[128];
        if (disk->sectors == 0u) continue;
        size_text(disk->sectors * VOLUME_SECTOR, size, sizeof(size));
        if (disk->combined[0] != '\0') {
            snprintf(text, sizeof(text), "%s・%s)", disk->combined, size);
        } else {
            snprintf(text, sizeof(text), TR("ディスク %u (%s)"), (unsigned)d + 1u, size);
        }
        row_heading(text);
        for (uint32_t i = 0u; i < s.volume_count; ++i) {
            if (s.volumes[i].disk != d) continue;
            if ((s.volumes[i].flags & VOLUME_FLAG_SNAPSHOT) != 0u) {
                draw_snapshot(i);
            } else {
                draw_volume(i);
            }
        }
        if (disk->writable && disk->gap >= GAP_MIN_SECTORS && disk->volumes != 0u) {
            const row_action_t add = {TR("区画を追加…"), ask_add};
            size_text(disk->gap * VOLUME_SECTOR, size, sizeof(size));
            row_actions(TR("空き領域"), size, &add, 1u, (int32_t)d);
        }
        if (disk->writable && !disk->holds_system && disk->combined[0] == '\0') {
            row_button(TR("区画をすべて消して 1 つにまとめます"), TR("ディスク全体を消去…"),
                       ask_erase, (int32_t)d);
        }
    }
}

void storage_opened(void)
{
    if (s.working) return;
    stop_asking(0);
    tell("", false);
    s.has_tools = access(TOOL_PATH, F_OK) == 0;
    refresh();
    refresh_automatic();
}

void storage_tick(void)
{
    if (s.working) take_answer();
    if (s.asking == 0 && get_uptime_ms() - s.read_at_ms >= REFRESH_MS) {
        refresh();
        ui_redraw();
    }
}

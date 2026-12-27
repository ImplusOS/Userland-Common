#include "Network_Page.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "Broker.h"
#include "File.h"
#include "Firewall.h"
#include "Language.h"
#include "Network.h"
#include "Process.h"
#include "Session.h"
#include "Settings_App.h"
#include "UI.h"

#define REFRESH_MS     2000u
#define V6_SHOWN_MAX   4u
#define DNS_TEXT_MAX   160u
#define FILE_TEXT_MAX  1024u
#define V6_LINE_FIELDS 32u
#define OTHER_CARDS_MAX 7u
#define SSH_SERVER     "/usr/bin/dropbear"
#define SMB_SERVER     "/usr/bin/smbd"
#define SHARE_PASSWORD_MIN 8u

typedef enum {
    ASK_NOTHING = 0, ASK_SWITCH, ASK_ALLOW, ASK_FORGET, ASK_REMOTE, ASK_SHARE, ASK_FILES,
} question_t;

static struct {
    net_link_info_t link;
    net_link_info_t others[OTHER_CARDS_MAX];
    uint32_t other_count;
    char v6[V6_SHOWN_MAX][INET6_ADDRSTRLEN];
    uint32_t v6_count;
    char dns[DNS_TEXT_MAX];
    firewall_state_t firewall;
    bool can_remote, remote;
    bool can_share_files, shares_files;
    session_t user;
    uint64_t read_at_ms;

    question_t asking;
    uint8_t protocol;
    uint16_t port;
    text_field_t number, password, share_password, share_again;
    char message[MESSAGE_MAX];
    bool message_error;
} n = {
    .password = {.secret = true},
    .share_password = {.secret = true},
    .share_again = {.secret = true},
};

static void tell(const char *text, bool error)
{
    snprintf(n.message, sizeof(n.message), "%s", text);
    n.message_error = error;
}

static const char *protocol_name(uint8_t protocol)
{
    return protocol == FIREWALL_TCP ? "TCP" : "UDP";
}

static bool read_text(const char *path, char out[FILE_TEXT_MAX])
{
    const int32_t fd = file_open(path, 0u);
    if (fd < 0) return false;
    const int64_t size = file_read(fd, out, FILE_TEXT_MAX - 1u);
    file_close(fd);
    out[size > 0 ? size : 0] = '\0';
    return size > 0;
}

static char *next_line(char **at)
{
    char *line = *at;
    if (line == NULL || *line == '\0') return NULL;
    char *end = strchr(line, '\n');
    if (end != NULL) *end = '\0';
    *at = end != NULL ? end + 1 : NULL;
    return line;
}

static void read_v6(void)
{
    char text[FILE_TEXT_MAX];
    n.v6_count = 0u;
    if (!read_text("/proc/net/if_inet6", text)) return;
    char *at = text;
    for (char *line = next_line(&at); line != NULL; line = next_line(&at)) {
        uint8_t address[16];
        const bool shown = strlen(line) > V6_LINE_FIELDS && n.link.name[0] != '\0' &&
                           strstr(line, n.link.name) != NULL;
        for (uint32_t i = 0u; shown && i < sizeof(address); ++i) {
            const char pair[3] = {line[2u * i], line[2u * i + 1u], '\0'};
            address[i] = (uint8_t)strtoul(pair, NULL, 16);
        }
        if (shown && n.v6_count < V6_SHOWN_MAX &&
            inet_ntop(AF_INET6, address, n.v6[n.v6_count], INET6_ADDRSTRLEN) != NULL) {
            ++n.v6_count;
        }
    }
}

static void read_dns(void)
{
    char text[FILE_TEXT_MAX];
    size_t used = 0u;
    n.dns[0] = '\0';
    if (!read_text("/etc/resolv.conf", text)) return;
    char *at = text;
    for (char *line = next_line(&at); line != NULL; line = next_line(&at)) {
        if (strncmp(line, "nameserver ", 11) != 0 || used >= sizeof(n.dns)) continue;
        uint8_t address[16];
        char shown[INET6_ADDRSTRLEN];
        const char *server = line + 11;
        if (inet_pton(AF_INET6, server, address) == 1 &&
            inet_ntop(AF_INET6, address, shown, sizeof(shown)) != NULL) {
            server = shown;
        }
        used += (size_t)snprintf(n.dns + used, sizeof(n.dns) - used, "%s%s",
                                 used != 0u ? ", " : "", server);
    }
}

static void refresh(void)
{
    if (net_get_link(0u, &n.link) < 0) memset(&n.link, 0, sizeof(n.link));
    n.other_count = 0u;
    while (n.other_count < OTHER_CARDS_MAX &&
           net_get_link(n.other_count + 1u, &n.others[n.other_count]) >= 0) {
        ++n.other_count;
    }
    if (firewall_get(&n.firewall) < 0) memset(&n.firewall, 0, sizeof(n.firewall));
    n.can_remote = access(SSH_SERVER, F_OK) == 0;
    n.remote = access(REMOTE_LOGIN_FLAG, F_OK) == 0;
    char marker[sizeof(FILE_SHARE_USERS) + sizeof(n.user.user) + 1u];
    n.can_share_files = access(SMB_SERVER, F_OK) == 0 && session_get(&n.user);
    snprintf(marker, sizeof(marker), FILE_SHARE_USERS "/%s", n.user.user);
    n.shares_files = n.can_share_files && access(marker, F_OK) == 0;
    read_v6();
    read_dns();
    n.read_at_ms = get_uptime_ms();
}

static void ask(question_t question)
{
    n.asking = question;
    clear_field(&n.password);
    clear_field(&n.share_password);
    clear_field(&n.share_again);
    tell("", false);
    select_page_top();
    focus_field(&n.password);
}

static void ask_switch(int32_t index)
{
    (void)index;
    ask(ASK_SWITCH);
}

static void ask_remote(int32_t index)
{
    (void)index;
    ask(ASK_REMOTE);
}

static void ask_share(int32_t index)
{
    (void)index;
    ask(ASK_SHARE);
}

static void ask_files(int32_t index)
{
    (void)index;
    ask(ASK_FILES);
}

static void ask_forget(int32_t index)
{
    if (index < 0 || (uint32_t)index >= n.firewall.rule_count) return;
    n.protocol = n.firewall.rules[index].protocol;
    n.port = n.firewall.rules[index].first_port;
    ask(ASK_FORGET);
}

static void ask_allow(int32_t protocol)
{
    char *end = NULL;
    const unsigned long port = strtoul(n.number.text, &end, 10);
    if (n.number.length == 0u || *end != '\0' || port == 0u || port > 65535u) {
        tell(TR("1 から 65535 までの番号を入力してください。"), true);
        select_page_top();
        return;
    }
    n.protocol = (uint8_t)protocol;
    n.port = (uint16_t)port;
    ask(ASK_ALLOW);
}

static void cancel(int32_t index)
{
    (void)index;
    n.asking = ASK_NOTHING;
    clear_field(&n.password);
    clear_field(&n.share_password);
    clear_field(&n.share_again);
    tell("", false);
    select_page_top();
}

static bool share_password_is_good(void)
{
    const char *problem = NULL;
    if (n.share_password.length < SHARE_PASSWORD_MIN) {
        problem = TR("共有用のパスワードは 8 文字以上にしてください。");
    } else if (strcmp(n.share_password.text, n.share_again.text) != 0) {
        problem = TR("共有用のパスワードが一致しません。");
    } else if (strcmp(n.share_password.text, n.password.text) == 0) {
        problem = TR("ログインのパスワードとは別のものにしてください。");
    }
    if (problem != NULL) tell(problem, true);
    return problem == NULL;
}

static void go_ahead(int32_t index)
{
    const bool files = n.asking == ASK_FILES;
    if (files && !n.shares_files && !share_password_is_good()) return;
    const bool remote = n.asking == ASK_REMOTE;
    const bool share = n.asking == ASK_SHARE;
    const broker_result_t result =
        files ? broker_switch_file_share(n.password.text, n.share_password.text)
        : share ? broker_switch_sharing(n.password.text, n.firewall.shared[0] == '\0')
        : remote ? broker_switch_remote_login(n.password.text, !n.remote)
        : n.asking == ASK_SWITCH
            ? broker_switch_firewall(n.password.text, n.firewall.enabled == 0u)
            : broker_change_port(n.password.text, n.protocol, n.port, n.asking == ASK_ALLOW);
    clear_field(&n.password);
    if (result == BROKER_WRONG_PASSWORD || result == BROKER_TRY_LATER) {
        tell(result == BROKER_WRONG_PASSWORD ? TR("あなたのパスワードが違います。")
                                             : TR("しばらく待ってからやり直してください。"), true);
        focus_field(&n.password);
        return;
    }
    cancel(index);
    if (result == BROKER_DONE) clear_field(&n.number);
    const char *done = files ? TR("ファイル共有を変更しました。")
                       : share ? TR("インターネット共有を変更しました。")
                       : remote ? TR("リモートログインを変更しました。")
                              : TR("ファイアウォールを変更しました。");
    const char *failed = files ? TR("ファイル共有を変更できませんでした。")
                         : share ? TR("インターネット共有を変更できませんでした。")
                         : remote ? TR("リモートログインを変更できませんでした。")
                                : TR("ファイアウォールを変更できませんでした。");
    tell(result == BROKER_DONE ? done : failed, result != BROKER_DONE);
    refresh();
}

static void draw_question(void)
{
    char heading[128];
    if (n.asking == ASK_REMOTE) {
        snprintf(heading, sizeof(heading), "%s",
                 n.remote ? TR("リモートログインを切りますか?")
                          : TR("リモートログインを入れますか?"));
    } else if (n.asking == ASK_FILES) {
        snprintf(heading, sizeof(heading), "%s",
                 n.shares_files ? TR("ファイル共有を切りますか?") : TR("ファイル共有を入れますか?"));
    } else if (n.asking == ASK_SHARE) {
        snprintf(heading, sizeof(heading), "%s",
                 n.firewall.shared[0] != '\0' ? TR("インターネット共有を切りますか?")
                                              : TR("インターネット共有を入れますか?"));
    } else if (n.asking == ASK_SWITCH) {
        snprintf(heading, sizeof(heading), "%s",
                 n.firewall.enabled != 0u ? TR("ファイアウォールを切りますか?")
                                          : TR("ファイアウォールを入れますか?"));
    } else {
        snprintf(heading, sizeof(heading),
                 n.asking == ASK_ALLOW ? TR("ポート %u (%s) を許可しますか?")
                                       : TR("ポート %u (%s) の許可をやめますか?"),
                 (unsigned)n.port, protocol_name(n.protocol));
    }
    row_heading(heading);
    row_note(n.message, n.message_error);
    row_field(TR("あなたのパスワード"), &n.password);
    if (n.asking == ASK_FILES && !n.shares_files) {
        row_field(TR("共有用のパスワード (新しく決めます)"), &n.share_password);
        row_field(TR("共有用のパスワード (もう一度)"), &n.share_again);
        row_note(TR("ほかのコンピューターから入るときに使います。ログインのパスワードとは別のものにしてください。"),
                 false);
    }
    row_button("", TR("変更"), go_ahead, 0);
    row_button("", TR("キャンセル"), cancel, 0);
}

static void draw_v4(const char *label, uint32_t address)
{
    const struct in_addr raw = {.s_addr = htonl(address)};
    char text[INET_ADDRSTRLEN];
    row_text(label, address != 0u ? inet_ntop(AF_INET, &raw, text, sizeof(text)) : TR("なし"));
}

static void draw_connection(void)
{
    row_heading(TR("接続"));
    row_text(TR("接続の状態"), n.link.up != 0u ? TR("接続しています") : TR("接続していません"));
    draw_v4(TR("IPv4 アドレス"), n.link.ipv4);
    for (uint32_t i = 0u; i < n.v6_count; ++i) row_text(TR("IPv6 アドレス"), n.v6[i]);
    draw_v4(TR("ルーター"), n.link.gateway);
    row_text(TR("DNS サーバー"), n.dns[0] != '\0' ? n.dns : TR("なし"));
    char mac[24];
    const uint8_t *m = n.link.mac;
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", (unsigned)m[0], (unsigned)m[1],
             (unsigned)m[2], (unsigned)m[3], (unsigned)m[4], (unsigned)m[5]);
    row_text(TR("MAC アドレス"), mac);
    if (n.other_count != 0u) row_heading(TR("ほかのネットワークカード"));
    for (uint32_t i = 0u; i < n.other_count; ++i) {
        const net_link_info_t *card = &n.others[i];
        if (card->up != 0u) {
            draw_v4(card->name, card->ipv4);
        } else {
            row_text(card->name, TR("接続していません"));
        }
    }
}

static void draw_remote(void)
{
    row_heading(TR("リモートログイン"));
    row_switch(TR("SSH でのログインを許可"),
               TR("自分の ~/.ssh/authorized_keys に公開鍵を置いた人だけが入れます"),
               n.remote, ask_remote);
    session_t user;
    if (n.remote && n.link.ipv4 != 0u && session_get(&user)) {
        const struct in_addr raw = {.s_addr = htonl(n.link.ipv4)};
        char address[INET_ADDRSTRLEN], text[128];
        snprintf(text, sizeof(text), "ssh %s@%s", user.user,
                 inet_ntop(AF_INET, &raw, address, sizeof(address)));
        row_text(TR("入り方"), text);
    }
}

static void draw_files(void)
{
    row_heading(TR("ファイル共有"));
    row_switch(TR("自分のホームフォルダーを共有"),
               TR("同じネットワークのほかのコンピューターから、共有用のパスワードで開けます (SMB)"),
               n.shares_files, ask_files);
    if (n.shares_files && n.link.ipv4 != 0u) {
        const struct in_addr raw = {.s_addr = htonl(n.link.ipv4)};
        char address[INET_ADDRSTRLEN], text[128];
        snprintf(text, sizeof(text), "smb://%s/%s",
                 inet_ntop(AF_INET, &raw, address, sizeof(address)), n.user.user);
        row_text(TR("アドレス"), text);
        row_text(TR("ユーザー名"), n.user.user);
    }
}

static void draw_ports(void)
{
    uint32_t plain = 0u;
    row_heading(TR("外からの接続を許可するポート"));
    for (uint32_t i = 0u; i < n.firewall.rule_count; ++i) {
        const firewall_rule_t *rule = &n.firewall.rules[i];
        if (!firewall_is_plain_port(rule)) continue;
        char label[48];
        snprintf(label, sizeof(label), TR("ポート %u (%s)"), (unsigned)rule->first_port,
                 protocol_name(rule->protocol));
        row_button(label, TR("許可をやめる…"), ask_forget, (int32_t)i);
        ++plain;
    }
    if (plain == 0u) row_note(TR("許可しているポートはありません。"), false);
    if (plain != n.firewall.rule_count) {
        char text[96];
        snprintf(text, sizeof(text), TR("ほかの規則 (%u 件) は /home/.firewall.conf にあります。"),
                 (unsigned)(n.firewall.rule_count - plain));
        row_note(text, false);
    }
    row_field(TR("ポート番号"), &n.number);
    row_button(TR("ポートを許可"), TR("TCP を許可…"), ask_allow, FIREWALL_TCP);
    row_button(TR("ポートを許可"), TR("UDP を許可…"), ask_allow, FIREWALL_UDP);
}

void network_draw(void)
{
    if (n.asking != ASK_NOTHING) {
        draw_question();
        return;
    }
    row_note(n.message, n.message_error);
    draw_connection();
    if (n.can_remote) draw_remote();
    if (n.can_share_files) draw_files();
    row_heading(TR("インターネット共有"));
    row_switch(TR("ほかの機器にインターネット接続を分ける"),
               TR("ほかのカードや仮想ネットワークの機器は、このコンピューターを通して外へ出られます"),
               n.firewall.shared[0] != '\0', ask_share);
    row_heading(TR("ファイアウォール"));
    row_switch(TR("外からの接続を止める"),
               TR("このコンピューターから始めた通信と、下で許可したポートだけを通します"),
               n.firewall.enabled != 0u, ask_switch);
    char blocked[64];
    snprintf(blocked, sizeof(blocked), TR("起動してから %llu 件を止めました。"),
             (unsigned long long)n.firewall.blocked);
    row_note(blocked, false);
    if (n.firewall.enabled != 0u) draw_ports();
}

void network_opened(void)
{
    n.asking = ASK_NOTHING;
    clear_field(&n.number);
    clear_field(&n.password);
    clear_field(&n.share_password);
    clear_field(&n.share_again);
    tell("", false);
    refresh();
}

void network_tick(void)
{
    if (n.asking == ASK_NOTHING && get_uptime_ms() - n.read_at_ms >= REFRESH_MS) {
        refresh();
        ui_redraw();
    }
}

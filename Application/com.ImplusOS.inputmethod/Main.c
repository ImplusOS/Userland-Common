#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "File.h"
#include "IPC.h"
#include "LinuxEnv.h"
#include "Process.h"
#include "Serial.h"
#include "Session.h"
#include "SExpression.h"
#include "Window.h"
#include "WM_Protocol.h"
#include "../../../Kernel/Source/Include/Kernel/KeyCodes.h"

#define FIONBIO 0x5421u
#define HELPER_PATH        "/usr/bin/mozc_emacs_helper"
#define REPLY_MAX          65536u
#define STATE_MAX          4096u
#define REPLY_TIMEOUT_MS   5000u
#define START_TIMEOUT_MS   60000u
#define START_ATTEMPTS_MAX 3u
#define IDLE_SLEEP_MS      4u
#define ORPHAN_CHECK_MS    1000u
#define READ_AGAIN         (-11)

typedef struct {
    int32_t  pid;
    int32_t  to_helper;
    int32_t  from_helper;
    uint32_t event_id;
    char     session[16];
    uint32_t attempts;
    uint32_t used;
    char     reply[REPLY_MAX];
} engine_t;

typedef struct {
    char     text[STATE_MAX];
    uint32_t used;
} state_text_t;

static engine_t g_engine = { .to_helper = -1, .from_helper = -1 };
static sexp_pool_t g_pool;
static linux_env_t g_env;

static void engine_stop(void)
{
    if (g_engine.to_helper >= 0) (void)file_close(g_engine.to_helper);
    if (g_engine.from_helper >= 0) (void)file_close(g_engine.from_helper);
    g_engine.to_helper = -1;
    g_engine.from_helper = -1;
    g_engine.pid = -1;
    g_engine.used = 0u;
    g_engine.session[0] = '\0';
}

static bool helper_exited(void)
{
    int32_t status = 0;
    return process_waitpid(g_engine.pid, &status, 1) == g_engine.pid;
}

static const char *engine_read_line(uint32_t timeout_ms)
{
    const uint64_t deadline = get_uptime_ms() + timeout_ms;
    static char line[REPLY_MAX];
    for (;;) {
        char *end = memchr(g_engine.reply, '\n', g_engine.used);
        if (end != NULL) {
            const uint32_t length = (uint32_t)(end - g_engine.reply);
            memcpy(line, g_engine.reply, length);
            line[length] = '\0';
            g_engine.used -= length + 1u;
            memmove(g_engine.reply, end + 1, g_engine.used);
            return line;
        }
        if (g_engine.used >= sizeof(g_engine.reply) || get_uptime_ms() >= deadline) {
            return NULL;
        }
        const int64_t got = file_read(g_engine.from_helper,
                                      g_engine.reply + g_engine.used,
                                      sizeof(g_engine.reply) - g_engine.used);
        if (got > 0) {
            g_engine.used += (uint32_t)got;
        } else if (got == 0 || helper_exited()) {
            return NULL;
        } else {
            sleep_ms(1u);
        }
    }
}

static const sexp_t *engine_call(const char *command, uint32_t timeout_ms)
{
    char request[128];
    const uint32_t id = ++g_engine.event_id;
    const int n = snprintf(request, sizeof(request), "(%u %s)\n", (unsigned)id, command);
    if (n <= 0 || (uint32_t)n >= sizeof(request) ||
        file_write(g_engine.to_helper, request, (uint64_t)n) != n) {
        return NULL;
    }
    for (;;) {
        const char *line = engine_read_line(timeout_ms);
        if (line == NULL) return NULL;
        const sexp_t *reply = sexp_parse(&g_pool, line);
        const char *answered = sexp_text(sexp_lookup(reply, "emacs-event-id"));
        if (answered != NULL && strtoul(answered, NULL, 10) == id) return reply;
        if (sexp_lookup(reply, "error") != NULL) return NULL;
    }
}

static bool engine_spawn(void)
{
    int32_t requests[2] = {-1, -1};
    int32_t replies[2] = {-1, -1};
    if (file_pipe(requests) != 0) return false;
    if (file_pipe(replies) != 0) {
        (void)file_close(requests[0]);
        (void)file_close(requests[1]);
        return false;
    }
    linux_env_init(&g_env);
    (void)linux_env_add_session(&g_env);
    (void)linux_env_load_for_program(&g_env, HELPER_PATH);
    const int32_t stdio[3] = { requests[0], replies[1], -1 };
    g_engine.pid = process_spawn_with_stdio(HELPER_PATH, "",
                                            linux_env_entries(&g_env), stdio);
    (void)file_close(requests[0]);
    (void)file_close(replies[1]);
    g_engine.to_helper = requests[1];
    g_engine.from_helper = replies[0];
    int32_t nonblocking = 1;
    (void)file_ioctl(replies[0], FIONBIO, &nonblocking);
    g_engine.used = 0u;
    return g_engine.pid > 0;
}

static bool engine_start(void)
{
    if (g_engine.session[0] != '\0') return true;
    if (g_engine.attempts >= START_ATTEMPTS_MAX) return false;
    ++g_engine.attempts;
    const uint64_t began = get_uptime_ms();
    const char *greeting = engine_spawn() ? engine_read_line(START_TIMEOUT_MS) : NULL;
    const sexp_t *reply = greeting != NULL
                              ? engine_call("CreateSession", START_TIMEOUT_MS) : NULL;
    const char *session = sexp_text(sexp_lookup(reply, "emacs-session-id"));
    if (session == NULL || strlen(session) >= sizeof(g_engine.session)) {
        serial_write_string("[ime] the conversion engine did not start\n");
        engine_stop();
        return false;
    }
    snprintf(g_engine.session, sizeof(g_engine.session), "%s", session);
    char command[64];
    snprintf(command, sizeof(command), "SendKey %s on", g_engine.session);
    if (engine_call(command, START_TIMEOUT_MS) == NULL) {
        serial_write_string("[ime] the conversion engine does not answer\n");
        engine_stop();
        return false;
    }
    char line[80];
    snprintf(line, sizeof(line), "[ime] conversion engine ready after %u ms\n",
             (unsigned)(get_uptime_ms() - began));
    serial_write_string(line);
    return true;
}

static void add_line(state_text_t *out, char kind, const char *text)
{
    const uint32_t length = (uint32_t)strlen(text);
    if (out->used + length + 2u >= sizeof(out->text)) return;
    out->text[out->used++] = kind;
    memcpy(out->text + out->used, text, length);
    out->used += length;
    out->text[out->used++] = '\n';
}

static void send_state(int32_t wm, uint32_t request, const state_text_t *state)
{
    const uint32_t parts = state->used / WM_IME_STATE_PART_MAX + 1u;
    for (uint32_t part = 0u; part < parts; ++part) {
        wm_ime_state_t message;
        memset(&message, 0, sizeof(message));
        message.header.type = WM_IME_STATE;
        message.header.request_id = request;
        message.part = (uint16_t)part;
        message.parts = (uint16_t)parts;
        const uint32_t from = part * WM_IME_STATE_PART_MAX;
        const uint32_t left = state->used - from;
        message.length = left < WM_IME_STATE_PART_MAX ? left : WM_IME_STATE_PART_MAX;
        memcpy(message.text, state->text + from, message.length);
        while (ipc_send_message(wm, &message, sizeof(message)) != 0) {
            if (window_get_wm_pid() != wm) return;
            sleep_ms(1u);
        }
    }
}

static void describe_preedit(state_text_t *out, const sexp_t *preedit)
{
    const char *cursor = sexp_text(sexp_lookup(preedit, "cursor"));
    if (cursor != NULL) add_line(out, WM_IME_LINE_CURSOR, cursor);
    const sexp_t *segments = sexp_entry(preedit, "segment");
    for (const sexp_t *s = sexp_rest(segments); s != NULL; s = s->next) {
        const char *value = sexp_text(sexp_lookup(s, "value"));
        const char *look = sexp_text(sexp_lookup(s, "annotation"));
        if (value == NULL) continue;
        const bool chosen = look != NULL && strcmp(look, "highlight") == 0;
        add_line(out, chosen ? WM_IME_LINE_CHOSEN : WM_IME_LINE_SEGMENT, value);
    }
}

static void describe_candidates(state_text_t *out, const sexp_t *candidates)
{
    const char *focused = sexp_text(sexp_lookup(candidates, "focused-index"));
    const sexp_t *list = sexp_entry(candidates, "candidate");
    for (const sexp_t *c = sexp_rest(list); c != NULL; c = c->next) {
        const char *value = sexp_text(sexp_lookup(c, "value"));
        const char *index = sexp_text(sexp_lookup(c, "index"));
        const sexp_t *notes = sexp_lookup(c, "annotation");
        const char *shortcut = sexp_text(sexp_lookup(notes, "shortcut"));
        const char *about = sexp_text(sexp_lookup(notes, "description"));
        if (value == NULL) continue;
        char line[384];
        snprintf(line, sizeof(line), "%s\t%s\t%s", shortcut != NULL ? shortcut : "",
                 value, about != NULL ? about : "");
        const bool chosen = focused != NULL && index != NULL && strcmp(focused, index) == 0;
        add_line(out, chosen ? WM_IME_LINE_CANDIDATE_CHOSEN : WM_IME_LINE_CANDIDATE, line);
    }
}

static const char *key_name(const input_keyboard_event_t *event, char *number,
                            size_t capacity)
{
    static const struct { uint16_t code; const char *name; } names[] = {
        { KEY_ENTER, "enter" },     { KEY_BACKSPACE, "backspace" },
        { KEY_ESC, "escape" },      { KEY_TAB, "tab" },
        { KEY_LEFT, "left" },       { KEY_RIGHT, "right" },
        { KEY_UP, "up" },           { KEY_DOWN, "down" },
        { KEY_HOME, "home" },       { KEY_END, "end" },
        { KEY_DELETE, "delete" },   { KEY_PAGEUP, "pageup" },
        { KEY_PAGEDOWN, "pagedown" }, { KEY_SPACE, "space" },
        { KEY_HENKAN, "henkan" },   { KEY_MUHENKAN, "muhenkan" },
        { KEY_F6, "f6" }, { KEY_F7, "f7" }, { KEY_F8, "f8" },
        { KEY_F9, "f9" }, { KEY_F10, "f10" },
    };
    for (size_t i = 0u; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (names[i].code == event->keycode) return names[i].name;
    }
    if (event->ascii > 32u && event->ascii < 127u) {
        snprintf(number, capacity, "%u", (unsigned)event->ascii);
        return number;
    }
    return NULL;
}

static void handle_key(int32_t wm, uint32_t request, const input_keyboard_event_t *event)
{
    static state_text_t state;
    state.used = 0u;
    char number[8];
    const char *name = key_name(event, number, sizeof(number));
    if (name == NULL || !engine_start()) {
        send_state(wm, request, &state);
        return;
    }
    const bool shifted = name != number && (event->modifiers & INPUT_KBD_MOD_SHIFT) != 0u;
    char command[64];
    snprintf(command, sizeof(command), "SendKey %s %s%s", g_engine.session,
             shifted ? "shift " : "", name);
    const sexp_t *reply = engine_call(command, REPLY_TIMEOUT_MS);
    if (reply == NULL) {
        engine_stop();
        send_state(wm, request, &state);
        return;
    }
    g_engine.attempts = 0u;
    const sexp_t *output = sexp_lookup(reply, "output");
    const char *consumed = sexp_text(sexp_lookup(output, "consumed"));
    if (consumed != NULL && strcmp(consumed, "t") == 0) {
        add_line(&state, WM_IME_LINE_CONSUMED, "");
    }
    const char *result = sexp_text(sexp_lookup(sexp_lookup(output, "result"), "value"));
    if (result != NULL) add_line(&state, WM_IME_LINE_RESULT, result);
    describe_preedit(&state, sexp_lookup(output, "preedit"));
    describe_candidates(&state, sexp_lookup(output, "candidates"));
    send_state(wm, request, &state);
}

static void announce(int32_t wm, bool ready)
{
    state_text_t state = { .used = 0u };
    add_line(&state, ready ? WM_IME_LINE_READY : WM_IME_LINE_FAILED, "");
    send_state(wm, 0u, &state);
}

void _start(void)
{
    const int32_t wm = window_get_wm_pid();
    if (wm <= 0 || process_getppid() != wm) process_exit(1);
    session_t session;
    if (session_get(&session)) {
        (void)process_set_credentials(session.uid, session.gid);
    }
    const bool ready = engine_start();
    announce(wm, ready);
    if (!ready) process_exit(1);

    uint64_t next_check = 0u;
    for (;;) {
        ipc_message_t message;
        if (ipc_receive_message(&message) != 0) {
            const uint64_t now = get_uptime_ms();
            if (now >= next_check) {
                next_check = now + ORPHAN_CHECK_MS;
                if (window_get_wm_pid() != wm) break;
            }
            sleep_ms(IDLE_SLEEP_MS);
            continue;
        }
        if (message.sender_pid != wm || message.size < sizeof(wm_ime_key_t)) continue;
        wm_ime_key_t key;
        memcpy(&key, message.data, sizeof(key));
        if (key.header.type == WM_IME_KEY) {
            handle_key(wm, key.header.request_id, &key.event);
        }
    }
    engine_stop();
    process_exit(0);
}

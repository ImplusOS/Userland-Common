#include "Rpc.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "Process.h"

#define PORT_TRUSTED_LAST  1023u
#define PORT_TRUSTED_FIRST 600u
#define RETRY_PAUSE_MS     500u
#define ANSWER_WAIT_MS     15000u
#define LAST_FRAGMENT      0x80000000u
#define MARK_SIZE          4u
#define MESSAGE_CALL       0u
#define MESSAGE_REPLY      1u
#define RPC_VERSION        2u
#define AUTH_NONE          0u
#define AUTH_SYSTEM        1u
#define AUTH_BODY_MAX      400u
#define MACHINE_NAME       "implusos"

static uint32_t padded(uint32_t size)
{
    return (size + 3u) & ~3u;
}

static uint8_t *take(xdr_t *x, uint32_t size)
{
    if (x->bad || size > x->size - x->at) {
        x->bad = true;
        return NULL;
    }
    uint8_t *at = x->data + x->at;
    x->at += size;
    return at;
}

void xdr_put(xdr_t *x, uint32_t value)
{
    uint8_t *at = take(x, sizeof(value));
    const uint32_t wire = htonl(value);
    if (at != NULL) memcpy(at, &wire, sizeof(wire));
}

void xdr_put_long(xdr_t *x, uint64_t value)
{
    xdr_put(x, (uint32_t)(value >> 32));
    xdr_put(x, (uint32_t)value);
}

void xdr_put_bytes(xdr_t *x, const void *data, uint32_t size)
{
    xdr_put(x, size);
    if (size > x->size) {
        x->bad = true;
        return;
    }
    uint8_t *at = take(x, padded(size));
    if (at == NULL) return;
    memcpy(at, data, size);
    memset(at + size, 0, padded(size) - size);
}

uint32_t xdr_get(xdr_t *x)
{
    uint32_t wire = 0u;
    const uint8_t *at = take(x, sizeof(wire));
    if (at != NULL) memcpy(&wire, at, sizeof(wire));
    return ntohl(wire);
}

uint64_t xdr_get_long(xdr_t *x)
{
    const uint64_t high = xdr_get(x);
    return (high << 32) | xdr_get(x);
}

const uint8_t *xdr_get_bytes(xdr_t *x, uint32_t most, uint32_t *size)
{
    *size = xdr_get(x);
    if (*size > most || *size > x->size) x->bad = true;
    const uint8_t *at = x->bad ? NULL : take(x, padded(*size));
    if (at == NULL) *size = 0u;
    return at;
}

void xdr_skip(xdr_t *x, uint32_t size)
{
    (void)take(x, size);
}

static bool wait_for(int fd, short events, uint32_t patience_ms)
{
    struct pollfd p = {.fd = fd, .events = events, .revents = 0};
    return poll(&p, 1u, (int)patience_ms) > 0;
}

static int open_trusted(void)
{
    static uint16_t next = PORT_TRUSTED_LAST;
    for (uint32_t tries = PORT_TRUSTED_FIRST; tries <= PORT_TRUSTED_LAST; ++tries) {
        const int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        const struct sockaddr_in own = {.sin_family = AF_INET, .sin_port = htons(next)};
        next = next > PORT_TRUSTED_FIRST ? (uint16_t)(next - 1u) : PORT_TRUSTED_LAST;
        if (bind(fd, (const struct sockaddr *)&own, sizeof(own)) == 0) return fd;
        (void)close(fd);
    }
    return -1;
}

static bool connect_once(rpc_t *rpc)
{
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(rpc->port)};
    to.sin_addr.s_addr = rpc->address;
    rpc->socket = open_trusted();
    if (rpc->socket < 0) return false;
    if (connect(rpc->socket, (const struct sockaddr *)&to, sizeof(to)) == 0 &&
        fcntl(rpc->socket, F_SETFL, O_NONBLOCK) == 0) {
        return true;
    }
    rpc_close(rpc);
    return false;
}

bool rpc_open(rpc_t *rpc)
{
    memset(rpc, 0, sizeof(*rpc));
    rpc->socket = -1;
    rpc->next_id = (uint32_t)get_uptime_ms() * 2654435761u ^ (uint32_t)getpid();
    rpc->call.data = malloc(RPC_MESSAGE_MAX);
    rpc->reply.data = malloc(RPC_MESSAGE_MAX);
    return rpc->call.data != NULL && rpc->reply.data != NULL;
}

void rpc_close(rpc_t *rpc)
{
    if (rpc->socket >= 0) (void)close(rpc->socket);
    rpc->socket = -1;
}

void rpc_aim(rpc_t *rpc, uint16_t port, uint32_t program, uint32_t version)
{
    rpc_close(rpc);
    rpc->port = port;
    rpc->program = program;
    rpc->version = version;
}

xdr_t *rpc_begin(rpc_t *rpc, uint32_t procedure)
{
    xdr_t *x = &rpc->call;
    x->at = MARK_SIZE;
    x->size = RPC_MESSAGE_MAX;
    x->bad = false;
    xdr_put(x, ++rpc->next_id);
    xdr_put(x, MESSAGE_CALL);
    xdr_put(x, RPC_VERSION);
    xdr_put(x, rpc->program);
    xdr_put(x, rpc->version);
    xdr_put(x, procedure);
    const uint32_t name = (uint32_t)sizeof(MACHINE_NAME) - 1u;
    xdr_put(x, AUTH_SYSTEM);
    xdr_put(x, 5u * (uint32_t)sizeof(uint32_t) + padded(name));
    xdr_put(x, 0u);
    xdr_put_bytes(x, MACHINE_NAME, name);
    xdr_put(x, rpc->uid);
    xdr_put(x, rpc->gid);
    xdr_put(x, 0u);
    xdr_put(x, AUTH_NONE);
    xdr_put(x, 0u);
    return x;
}

static bool send_whole(int fd, const uint8_t *data, uint32_t size)
{
    while (size != 0u) {
        const ssize_t sent = send(fd, data, size, 0);
        if (sent > 0) {
            data += sent;
            size -= (uint32_t)sent;
        } else if ((errno != EAGAIN && errno != EINTR) ||
                   !wait_for(fd, POLLOUT, ANSWER_WAIT_MS)) {
            return false;
        }
    }
    return true;
}

static bool receive_whole(int fd, uint8_t *data, uint32_t size)
{
    while (size != 0u) {
        const ssize_t got = recv(fd, data, size, 0);
        if (got > 0) {
            data += got;
            size -= (uint32_t)got;
        } else if (got == 0 || (errno != EAGAIN && errno != EINTR) ||
                   !wait_for(fd, POLLIN, ANSWER_WAIT_MS)) {
            return false;
        }
    }
    return true;
}

static bool receive_message(rpc_t *rpc)
{
    uint32_t used = 0u;
    uint32_t mark;
    do {
        uint32_t wire;
        if (!receive_whole(rpc->socket, (uint8_t *)&wire, sizeof(wire))) return false;
        mark = ntohl(wire);
        const uint32_t size = mark & ~LAST_FRAGMENT;
        if (size > RPC_MESSAGE_MAX - used ||
            !receive_whole(rpc->socket, rpc->reply.data + used, size)) {
            return false;
        }
        used += size;
    } while ((mark & LAST_FRAGMENT) == 0u);
    rpc->reply.at = 0u;
    rpc->reply.size = used;
    rpc->reply.bad = false;
    return true;
}

static bool exchange(rpc_t *rpc)
{
    if (rpc->socket < 0 && !connect_once(rpc)) return false;
    if (!send_whole(rpc->socket, rpc->call.data, rpc->call.at)) return false;
    do {
        if (!receive_message(rpc)) return false;
    } while (xdr_get(&rpc->reply) != rpc->next_id);
    return true;
}

static int32_t check_reply(xdr_t *x)
{
    uint32_t size;
    if (xdr_get(x) != MESSAGE_REPLY) return RPC_BROKEN;
    if (xdr_get(x) != 0u) return RPC_REFUSED;
    (void)xdr_get(x);
    (void)xdr_get_bytes(x, AUTH_BODY_MAX, &size);
    const uint32_t state = xdr_get(x);
    if (x->bad) return RPC_BROKEN;
    return state == 0u ? RPC_ANSWERED : state <= 3u ? RPC_NO_SERVICE : RPC_BROKEN;
}

int32_t rpc_finish(rpc_t *rpc)
{
    if (rpc->call.bad) return RPC_BROKEN;
    const uint32_t mark = htonl(LAST_FRAGMENT | (rpc->call.at - MARK_SIZE));
    memcpy(rpc->call.data, &mark, sizeof(mark));
    const uint64_t until = get_uptime_ms() + rpc->patience_ms;
    while (!exchange(rpc)) {
        rpc_close(rpc);
        if (get_uptime_ms() >= until) return RPC_UNREACHED;
        sleep_ms(RETRY_PAUSE_MS);
    }
    return check_reply(&rpc->reply);
}

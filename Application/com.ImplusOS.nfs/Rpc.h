#pragma once

#include <stdbool.h>
#include <stdint.h>

#define RPC_MESSAGE_MAX (256u * 1024u)
#define RPC_HOST_MAX    128u

#define RPC_ANSWERED   0
#define RPC_UNREACHED  (-110)
#define RPC_REFUSED    (-13)
#define RPC_BROKEN     (-5)
#define RPC_NO_SERVICE (-93)

typedef struct {
    uint8_t *data;
    uint32_t at;
    uint32_t size;
    bool     bad;
} xdr_t;

typedef struct {
    int      socket;
    uint32_t address;
    uint16_t port;
    uint32_t program;
    uint32_t version;
    uint32_t uid;
    uint32_t gid;
    uint32_t next_id;
    uint32_t patience_ms;
    xdr_t    call;
    xdr_t    reply;
} rpc_t;

void xdr_put(xdr_t *x, uint32_t value);
void xdr_put_long(xdr_t *x, uint64_t value);
void xdr_put_bytes(xdr_t *x, const void *data, uint32_t size);
uint32_t xdr_get(xdr_t *x);
uint64_t xdr_get_long(xdr_t *x);
const uint8_t *xdr_get_bytes(xdr_t *x, uint32_t most, uint32_t *size);
void xdr_skip(xdr_t *x, uint32_t size);

bool rpc_open(rpc_t *rpc);
void rpc_close(rpc_t *rpc);
void rpc_aim(rpc_t *rpc, uint16_t port, uint32_t program, uint32_t version);
xdr_t *rpc_begin(rpc_t *rpc, uint32_t procedure);
int32_t rpc_finish(rpc_t *rpc);

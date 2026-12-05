/*
 * com.ImplusOS.dhcpclient -- the system's DHCP client (RFC 2131).
 *
 * Address configuration is policy, not kernel work: the kernel's network
 * stack starts on the static OS_CONFIG_NET_IPV4_* address and offers the
 * primitives (SYSCALL_NET_GET_LINK, SYSCALL_NET_SET_IPV4, a UDP send from
 * 0.0.0.0 to the limited broadcast); this service, which init starts before
 * the login screen, does the rest:
 *
 *   - a fresh lease whenever the active NIC comes up (the link generation
 *     moves: a cable, a completed Wi-Fi association), so a lease from one
 *     network is never kept on another;
 *   - DISCOVER / OFFER / REQUEST / ACK, retried every two seconds until a
 *     server answers, restarted on NAK;
 *   - the lease applied with net_set_ipv4() and published for everybody
 *     else: /etc/resolv.conf (what glibc and I_libc's resolver read),
 *     /etc/hosts, and NET_DHCP_LEASE_PATH;
 *   - renewal at T1 (unicast REQUEST to the server), and a fresh DISCOVER
 *     if the lease runs out first.
 *
 * Logs one "[DHCP] lease ..." line to the serial console per lease.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "File.h"
#include "Network.h"
#include "Process.h"
#include "Serial.h"

#define DHCP_SERVER_PORT 67u
#define DHCP_CLIENT_PORT 68u
#define IPV4_BROADCAST   0xFFFFFFFFu

#define DHCP_MAGIC_COOKIE 0x63825363u

#define DHCP_MSG_DISCOVER 1u
#define DHCP_MSG_OFFER    2u
#define DHCP_MSG_REQUEST  3u
#define DHCP_MSG_ACK      5u
#define DHCP_MSG_NAK      6u

#define DHCP_OPTION_PAD            0u
#define DHCP_OPTION_SUBNET_MASK    1u
#define DHCP_OPTION_ROUTER         3u
#define DHCP_OPTION_DNS            6u
#define DHCP_OPTION_HOST_NAME      12u
#define DHCP_OPTION_DOMAIN_NAME    15u
#define DHCP_OPTION_BROADCAST      28u
#define DHCP_OPTION_REQUESTED_IP   50u
#define DHCP_OPTION_LEASE_TIME     51u
#define DHCP_OPTION_MSG_TYPE       53u
#define DHCP_OPTION_SERVER_ID      54u
#define DHCP_OPTION_PARAM_REQUEST  55u
#define DHCP_OPTION_RENEWAL_TIME   58u
#define DHCP_OPTION_END            255u

/* BOOTP's fixed message size (RFC 951: 236-byte header + 64-byte vendor
 * area). RFC 1542 2.1 asks clients to send at least this much; servers and
 * relays built around struct bootp drop anything shorter. */
#define DHCP_MIN_MESSAGE 300u
#define DHCP_HEADER_BYTES 240u /* through the magic cookie */

#define DHCP_RETRY_MS        2000u
#define DHCP_RENEW_RETRY_MS  30000u
#define DHCP_POLL_MS         50u
#define DHCP_NO_STACK_MS     1000u
#define DHCP_DEFAULT_LEASE_S 3600u

#define UDP_RECV_HEADER_BYTES 8u /* src ip, src port, length (kernel) */

#define HOSTNAME "implusos"
#define LEASE_DIR "/run/dhcp"

/* What every DISCOVER/REQUEST asks the server for. A server only has to
 * send the options a client lists in option 55, and macOS's bootpd -- the
 * DHCP server behind vmnet "shared" networking (UTM, Virtualization.framework)
 * -- sends nothing else: without this list its OFFER/ACK carried only the
 * message type, server identifier and lease time, so the lease came with no
 * netmask, router or DNS server, and every name lookup failed. QEMU's SLIRP
 * and most routers send these unasked, which hid the bug. */
static const uint8_t g_param_request[] = {
    DHCP_OPTION_SUBNET_MASK, DHCP_OPTION_ROUTER, DHCP_OPTION_DNS,
    DHCP_OPTION_DOMAIN_NAME, DHCP_OPTION_BROADCAST,
    DHCP_OPTION_LEASE_TIME, DHCP_OPTION_RENEWAL_TIME,
};

typedef enum {
    DHCP_IDLE = 0,      /* no link */
    DHCP_SELECTING,     /* DISCOVER sent */
    DHCP_REQUESTING,    /* REQUEST for an OFFER sent */
    DHCP_BOUND,
    DHCP_RENEWING,      /* unicast REQUEST to the server sent */
} dhcp_state_t;

typedef struct {
    uint32_t address;
    uint32_t netmask;
    uint32_t router;
    uint32_t dns;
    uint32_t server;
    uint32_t lease_s;
    uint32_t renew_s;
    char     domain[64];
} dhcp_lease_t;

static dhcp_state_t g_state = DHCP_IDLE;
static uint32_t g_xid;
static uint8_t g_mac[6];
static uint32_t g_offered;          /* yiaddr of the OFFER being requested */
static uint32_t g_offer_server;
static dhcp_lease_t g_lease;        /* the bound lease */
static uint64_t g_next_send_ms;     /* retransmission deadline */
static uint64_t g_renew_at_ms;
static uint64_t g_expire_at_ms;

/* ---- helpers --------------------------------------------------------------- */

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void format_ip(uint32_t ip, char *out, size_t cap)
{
    snprintf(out, cap, "%u.%u.%u.%u", (unsigned)((ip >> 24) & 0xFFu),
             (unsigned)((ip >> 16) & 0xFFu), (unsigned)((ip >> 8) & 0xFFu),
             (unsigned)(ip & 0xFFu));
}

static void new_xid(void)
{
    /* Distinct per client and per exchange; no secrecy is needed. */
    uint32_t x = (uint32_t)get_uptime_ms() * 2654435761u;
    for (int i = 0; i < 6; ++i) x = (x ^ g_mac[i]) * 16777619u;
    g_xid ^= x + 0x9E3779B9u + (g_xid << 6) + (g_xid >> 2);
    if (g_xid == 0u) g_xid = 1u;
}

/* ---- publishing ------------------------------------------------------------ */

/* Replace `path` whole, so a reader never sees half a file: write a sibling
 * and rename it over the old one (on tmpfs -- /etc, /run -- a rename is
 * atomic). */
static void write_file_atomic(const char *path, const char *text)
{
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    (void)file_unlink(tmp);
    int32_t fd = file_creat(tmp);
    if (fd < 0) {
        return;
    }
    size_t len = strlen(text);
    int64_t written = file_write(fd, text, (uint64_t)len);
    file_close(fd);
    if (written != (int64_t)len || file_rename(tmp, path) < 0) {
        (void)file_unlink(tmp);
    }
}

static void publish_lease(const dhcp_lease_t *lease)
{
    char ip[16], mask[16], gw[16], dns[16], server[16];
    format_ip(lease->address, ip, sizeof(ip));
    format_ip(lease->netmask, mask, sizeof(mask));
    format_ip(lease->router, gw, sizeof(gw));
    format_ip(lease->dns, dns, sizeof(dns));
    format_ip(lease->server, server, sizeof(server));

    char text[512];
    if (lease->domain[0] != '\0') {
        snprintf(text, sizeof(text),
                 "# Written by com.ImplusOS.dhcpclient from the DHCP lease.\n"
                 "nameserver %s\nsearch %s\noptions edns0\n", dns, lease->domain);
    } else {
        snprintf(text, sizeof(text),
                 "# Written by com.ImplusOS.dhcpclient from the DHCP lease.\n"
                 "nameserver %s\noptions edns0\n", dns);
    }
    write_file_atomic("/etc/resolv.conf", text);

    snprintf(text, sizeof(text),
             "127.0.0.1\tlocalhost\n"
             "::1\t\tlocalhost ip6-localhost ip6-loopback\n"
             "%s\t" HOSTNAME "\n", ip);
    write_file_atomic("/etc/hosts", text);

    (void)file_mkdir(LEASE_DIR);
    snprintf(text, sizeof(text),
             "address=%s\nnetmask=%s\ngateway=%s\ndns=%s\nserver=%s\n"
             "lease=%u\n", ip, mask, gw, dns, server, (unsigned)lease->lease_s);
    write_file_atomic(NET_DHCP_LEASE_PATH, text);

    snprintf(text, sizeof(text),
             "[DHCP] lease %s mask %s gw %s dns %s server %s\n",
             ip, mask, gw, dns, server);
    serial_write_string(text);
}

/* ---- messages -------------------------------------------------------------- */

/* Lay out a client message in `buf` (at least DHCP_MIN_MESSAGE + 64 bytes)
 * and return its length. */
static uint16_t dhcp_build(uint8_t *buf, uint8_t msg_type, uint32_t ciaddr,
                           uint32_t requested_ip, uint32_t server_id)
{
    memset(buf, 0, DHCP_MIN_MESSAGE + 64u);
    buf[0] = 1u; /* BOOTREQUEST */
    buf[1] = 1u; /* Ethernet */
    buf[2] = 6u;
    put_be32(&buf[4], g_xid);
    /* Without an address of our own the reply has to be broadcast. */
    if (ciaddr == 0u) {
        buf[10] = 0x80u;
    }
    put_be32(&buf[12], ciaddr);
    /* chaddr identifies the client: a real server (a home router) keys the
     * lease on it, and some will not answer an all-zero one. */
    memcpy(&buf[28], g_mac, sizeof(g_mac));
    put_be32(&buf[236], DHCP_MAGIC_COOKIE);

    uint8_t *opt = buf + DHCP_HEADER_BYTES;
    *opt++ = DHCP_OPTION_MSG_TYPE; *opt++ = 1u; *opt++ = msg_type;
    *opt++ = DHCP_OPTION_PARAM_REQUEST;
    *opt++ = (uint8_t)sizeof(g_param_request);
    memcpy(opt, g_param_request, sizeof(g_param_request));
    opt += sizeof(g_param_request);
    if (requested_ip != 0u) {
        *opt++ = DHCP_OPTION_REQUESTED_IP; *opt++ = 4u;
        put_be32(opt, requested_ip); opt += 4;
    }
    if (server_id != 0u) {
        *opt++ = DHCP_OPTION_SERVER_ID; *opt++ = 4u;
        put_be32(opt, server_id); opt += 4;
    }
    *opt++ = DHCP_OPTION_HOST_NAME;
    *opt++ = (uint8_t)(sizeof(HOSTNAME) - 1u);
    memcpy(opt, HOSTNAME, sizeof(HOSTNAME) - 1u);
    opt += sizeof(HOSTNAME) - 1u;
    *opt++ = DHCP_OPTION_END;

    uint16_t len = (uint16_t)(opt - buf);
    return len < DHCP_MIN_MESSAGE ? (uint16_t)DHCP_MIN_MESSAGE : len;
}

/* Until a lease is bound the client has no address of its own, so it sends
 * from 0.0.0.0 (RFC 2131 4.1) -- not from the stack's static fallback, which
 * means nothing on any other network. */
static void send_broadcast(uint8_t msg_type, uint32_t requested_ip,
                           uint32_t server_id)
{
    uint8_t buf[DHCP_MIN_MESSAGE + 64u];
    uint16_t len = dhcp_build(buf, msg_type, 0u, requested_ip, server_id);
    (void)udp_send_from(0u, IPV4_BROADCAST, DHCP_CLIENT_PORT,
                        DHCP_SERVER_PORT, buf, len);
}

static void start_discover(uint64_t now)
{
    new_xid();
    g_offered = 0u;
    g_offer_server = 0u;
    send_broadcast(DHCP_MSG_DISCOVER, 0u, 0u);
    g_state = DHCP_SELECTING;
    g_next_send_ms = now + DHCP_RETRY_MS;
}

/* RENEWING: a unicast REQUEST to the server, from the leased address. */
static void send_renew(uint64_t now)
{
    uint8_t buf[DHCP_MIN_MESSAGE + 64u];
    uint16_t len = dhcp_build(buf, DHCP_MSG_REQUEST, g_lease.address, 0u, 0u);
    (void)udp_send_from(g_lease.address, g_lease.server, DHCP_CLIENT_PORT,
                        DHCP_SERVER_PORT, buf, len);
    g_next_send_ms = now + DHCP_RENEW_RETRY_MS;
}

typedef struct {
    uint32_t msg_type;
    dhcp_lease_t lease;
} dhcp_reply_t;

static bool parse_reply(const uint8_t *msg, uint32_t len, dhcp_reply_t *out)
{
    memset(out, 0, sizeof(*out));
    if (len < DHCP_HEADER_BYTES || msg[0] != 2u /* BOOTREPLY */ ||
        get_be32(&msg[4]) != g_xid ||
        get_be32(&msg[236]) != DHCP_MAGIC_COOKIE ||
        memcmp(&msg[28], g_mac, sizeof(g_mac)) != 0) {
        return false;
    }
    out->lease.address = get_be32(&msg[16]);
    uint32_t i = DHCP_HEADER_BYTES;
    while (i < len) {
        uint8_t code = msg[i++];
        if (code == DHCP_OPTION_END) break;
        if (code == DHCP_OPTION_PAD) continue;
        if (i >= len) break;
        uint8_t olen = msg[i++];
        if (i + olen > len) break;
        const uint8_t *v = &msg[i];
        switch (code) {
        case DHCP_OPTION_MSG_TYPE:
            if (olen == 1u) out->msg_type = v[0];
            break;
        case DHCP_OPTION_SUBNET_MASK:
            if (olen == 4u) out->lease.netmask = get_be32(v);
            break;
        case DHCP_OPTION_ROUTER:
            if (olen >= 4u) out->lease.router = get_be32(v);
            break;
        case DHCP_OPTION_DNS:
            if (olen >= 4u) out->lease.dns = get_be32(v);
            break;
        case DHCP_OPTION_SERVER_ID:
            if (olen == 4u) out->lease.server = get_be32(v);
            break;
        case DHCP_OPTION_LEASE_TIME:
            if (olen == 4u) out->lease.lease_s = get_be32(v);
            break;
        case DHCP_OPTION_RENEWAL_TIME:
            if (olen == 4u) out->lease.renew_s = get_be32(v);
            break;
        case DHCP_OPTION_DOMAIN_NAME: {
            size_t n = olen < sizeof(out->lease.domain) - 1u
                           ? olen : sizeof(out->lease.domain) - 1u;
            size_t k = 0;
            for (size_t j = 0; j < n; ++j) {
                char c = (char)v[j];
                if (c == '\0') break;
                /* resolv.conf is line-oriented: keep the name one word. */
                if (c > ' ' && c < 0x7F) out->lease.domain[k++] = c;
            }
            out->lease.domain[k] = '\0';
            break;
        }
        default:
            break;
        }
        i += olen;
    }
    return out->msg_type != 0u;
}

static void bind_lease(const dhcp_lease_t *acked, uint64_t now)
{
    dhcp_lease_t lease = *acked;
    if (lease.netmask == 0u) {
        /* No netmask: the address class's, rather than 0.0.0.0, which would
         * make every destination look on-link. */
        uint32_t ip = lease.address;
        lease.netmask = (ip >> 31) == 0u ? 0xFF000000u :
                        (ip >> 30) == 2u ? 0xFFFF0000u : 0xFFFFFF00u;
    }
    if (lease.dns == 0u && lease.router != 0u) {
        /* No DNS server named: the router usually forwards DNS (home
         * routers, macOS Internet Sharing/vmnet, SLIRP). */
        lease.dns = lease.router;
    }
    if (lease.server == 0u) {
        lease.server = g_offer_server;
    }
    if (lease.lease_s == 0u) {
        lease.lease_s = DHCP_DEFAULT_LEASE_S;
    }
    if (lease.renew_s == 0u || lease.renew_s >= lease.lease_s) {
        lease.renew_s = lease.lease_s / 2u;
    }

    bool changed = lease.address != g_lease.address ||
                   lease.netmask != g_lease.netmask ||
                   lease.router != g_lease.router ||
                   lease.dns != g_lease.dns ||
                   strcmp(lease.domain, g_lease.domain) != 0 ||
                   g_state != DHCP_RENEWING;
    g_lease = lease;
    if (changed) {
        (void)net_set_ipv4(lease.address, lease.netmask, lease.router);
        publish_lease(&lease);
    }
    g_state = DHCP_BOUND;
    g_renew_at_ms = now + (uint64_t)lease.renew_s * 1000u;
    g_expire_at_ms = now + (uint64_t)lease.lease_s * 1000u;
}

static void on_reply(const uint8_t *msg, uint32_t len, uint64_t now)
{
    dhcp_reply_t reply;
    if (!parse_reply(msg, len, &reply)) {
        return;
    }
    switch (g_state) {
    case DHCP_SELECTING:
        if (reply.msg_type == DHCP_MSG_OFFER && reply.lease.address != 0u) {
            g_offered = reply.lease.address;
            g_offer_server = reply.lease.server;
            send_broadcast(DHCP_MSG_REQUEST, g_offered, g_offer_server);
            g_state = DHCP_REQUESTING;
            g_next_send_ms = now + DHCP_RETRY_MS;
        }
        break;
    case DHCP_REQUESTING:
    case DHCP_RENEWING:
        if (reply.msg_type == DHCP_MSG_ACK && reply.lease.address != 0u) {
            bind_lease(&reply.lease, now);
        } else if (reply.msg_type == DHCP_MSG_NAK) {
            serial_write_string("[DHCP] NAK\n");
            start_discover(now);
        }
        break;
    default:
        break;
    }
}

static void drain_socket(uint64_t now)
{
    static uint8_t buf[UDP_RECV_HEADER_BYTES + 1472u];
    for (int i = 0; i < 16; ++i) {
        int32_t n = udp_recv(DHCP_CLIENT_PORT, buf, sizeof(buf));
        if (n <= (int32_t)UDP_RECV_HEADER_BYTES) {
            return;
        }
        uint16_t src_port = (uint16_t)(buf[4] | (buf[5] << 8));
        uint32_t len = (uint32_t)(buf[6] | (buf[7] << 8));
        if ((uint32_t)n - UDP_RECV_HEADER_BYTES < len) {
            len = (uint32_t)n - UDP_RECV_HEADER_BYTES;
        }
        if (src_port == DHCP_SERVER_PORT) {
            on_reply(buf + UDP_RECV_HEADER_BYTES, len, now);
        }
    }
}

void _start(void)
{
    uint32_t seen_generation = 0u;
    bool bound_port = false;

    for (;;) {
        net_link_info_t link;
        if (net_get_link(&link) < 0) {
            sleep_ms(DHCP_NO_STACK_MS);
            continue;
        }
        uint64_t now = get_uptime_ms();

        if (!bound_port) {
            bound_port = udp_bind_port(DHCP_CLIENT_PORT) == 0;
            if (!bound_port) {
                sleep_ms(DHCP_NO_STACK_MS);
                continue;
            }
        }

        if (!link.up) {
            if (g_state != DHCP_IDLE) {
                g_state = DHCP_IDLE;
            }
        } else if (link.generation != seen_generation ||
                   g_state == DHCP_IDLE) {
            /* A fresh link (a just-completed Wi-Fi association included):
             * start over, so a lease from a previous network is not reused
             * on one it was never issued on. */
            seen_generation = link.generation;
            memcpy(g_mac, link.mac, sizeof(g_mac));
            memset(&g_lease, 0, sizeof(g_lease));
            start_discover(now);
        }

        drain_socket(now);

        switch (g_state) {
        case DHCP_SELECTING:
        case DHCP_REQUESTING:
            if (now >= g_next_send_ms) {
                start_discover(now);
            }
            break;
        case DHCP_BOUND:
            if (now >= g_renew_at_ms && g_lease.server != 0u) {
                g_state = DHCP_RENEWING;
                new_xid();
                send_renew(now);
            }
            break;
        case DHCP_RENEWING:
            if (now >= g_expire_at_ms) {
                serial_write_string("[DHCP] lease expired\n");
                memset(&g_lease, 0, sizeof(g_lease));
                start_discover(now);
            } else if (now >= g_next_send_ms) {
                send_renew(now);
            }
            break;
        default:
            break;
        }

        sleep_ms(DHCP_POLL_MS);
    }
}

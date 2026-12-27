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

#define DHCP_MIN_MESSAGE 300u
#define DHCP_HEADER_BYTES 240u

#define DHCP_RETRY_MS        2000u
#define DHCP_RENEW_RETRY_MS  30000u
#define DHCP_POLL_MS         50u
#define DHCP_NO_STACK_MS     1000u
#define DHCP_DEFAULT_LEASE_S 3600u

#define UDP_RECV_HEADER_BYTES 8u

#define HOSTS_PATH "/etc/hosts"
#define HOSTS_BYTES_MAX 4096u
#define HOSTNAME "implusos"
#define LEASE_DIR "/run/dhcp"
#define CARDS_MAX 8u
#define ROUTER_DNS_PATH "/proc/net/ipv6_dns"
#define ROUTER_DNS_POLL_MS 2000u

static const uint8_t g_param_request[] = {
    DHCP_OPTION_SUBNET_MASK, DHCP_OPTION_ROUTER, DHCP_OPTION_DNS,
    DHCP_OPTION_DOMAIN_NAME, DHCP_OPTION_BROADCAST,
    DHCP_OPTION_LEASE_TIME, DHCP_OPTION_RENEWAL_TIME,
};

typedef enum {
    DHCP_IDLE = 0,
    DHCP_SELECTING,
    DHCP_REQUESTING,
    DHCP_BOUND,
    DHCP_RENEWING,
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

typedef struct {
    dhcp_state_t state;
    uint32_t     interface;
    uint32_t     generation;
    char         name[16];
    uint32_t     xid;
    uint8_t      mac[6];
    uint32_t     offered;
    uint32_t     offer_server;
    dhcp_lease_t lease;
    uint64_t     next_send_ms;
    uint64_t     renew_at_ms;
    uint64_t     expire_at_ms;
} card_t;

static card_t g_cards[CARDS_MAX];
static char g_router_dns[160];
static uint64_t g_router_dns_at_ms;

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

static void new_xid(card_t *c)
{

    uint32_t x = (uint32_t)get_uptime_ms() * 2654435761u;
    for (int i = 0; i < 6; ++i) x = (x ^ c->mac[i]) * 16777619u;
    c->xid ^= x + 0x9E3779B9u + (c->xid << 6) + (c->xid >> 2);
    if (c->xid == 0u) c->xid = 1u;
}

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

static size_t add_line(char *text, size_t used, size_t room, const char *line)
{
    if (strstr(text, line) == NULL && used + strlen(line) < room) {
        used += (size_t)snprintf(text + used, room - used, "%s", line);
    }
    return used;
}

static void publish_resolver(void)
{
    char text[1024];
    char line[96];
    size_t used = (size_t)snprintf(text, sizeof(text),
                                   "# Written by com.ImplusOS.dhcpclient from the DHCP lease"
                                   " and router advertisements.\n");
    for (uint32_t i = 0; i < CARDS_MAX; ++i) {
        if (g_cards[i].lease.dns != 0u) {
            char dns[16];
            format_ip(g_cards[i].lease.dns, dns, sizeof(dns));
            snprintf(line, sizeof(line), "nameserver %s\n", dns);
            used = add_line(text, used, sizeof(text), line);
        }
    }
    for (const char *from = g_router_dns; *from != '\0';) {
        const char *end = strchr(from, '\n');
        if (end == NULL) {
            break;
        }
        snprintf(line, sizeof(line), "nameserver %.*s\n", (int)(end - from), from);
        used = add_line(text, used, sizeof(text), line);
        from = end + 1;
    }
    bool searched = false;
    for (uint32_t i = 0; i < CARDS_MAX; ++i) {
        if (g_cards[i].lease.domain[0] != '\0') {
            used += (size_t)snprintf(text + used, sizeof(text) - used, "%s%s",
                                     searched ? " " : "search ", g_cards[i].lease.domain);
            searched = true;
        }
    }
    (void)snprintf(text + used, sizeof(text) - used, "%soptions edns0\n", searched ? "\n" : "");
    write_file_atomic("/etc/resolv.conf", text);
}

static void follow_router_dns(uint64_t now)
{
    if (now < g_router_dns_at_ms) {
        return;
    }
    g_router_dns_at_ms = now + ROUTER_DNS_POLL_MS;
    char text[sizeof(g_router_dns)] = { 0 };
    const int32_t fd = file_open(ROUTER_DNS_PATH, 0u);
    if (fd < 0) {
        return;
    }
    const int64_t got = file_read(fd, text, sizeof(text) - 1u);
    file_close(fd);
    if (got < 0 || strcmp(text, g_router_dns) == 0) {
        return;
    }
    memcpy(g_router_dns, text, sizeof(g_router_dns));
    publish_resolver();
}

static bool names_this_host(const char *line, size_t length)
{
    const size_t name = sizeof(HOSTNAME) - 1u;
    return length > name && memcmp(line + length - name, HOSTNAME, name) == 0 &&
           (line[length - name - 1u] == '\t' || line[length - name - 1u] == ' ');
}

static void publish_hosts(const char *address)
{
    static const char defaults[] = "127.0.0.1\tlocalhost\n"
                                   "::1\t\tlocalhost ip6-localhost ip6-loopback\n";
    static char old[HOSTS_BYTES_MAX];
    static char text[HOSTS_BYTES_MAX + 64u];
    const int32_t fd = file_open(HOSTS_PATH, 0u);
    const int64_t got = fd >= 0 ? file_read(fd, old, sizeof(old)) : 0;
    if (fd >= 0) {
        file_close(fd);
    }
    if (got >= (int64_t)sizeof(old)) {
        return;
    }
    old[got > 0 ? got : 0] = '\0';
    if (got <= 0) {
        memcpy(old, defaults, sizeof(defaults));
    }
    size_t used = 0u;
    for (const char *line = old; *line != '\0';) {
        const size_t length = strcspn(line, "\n");
        if (!names_this_host(line, length)) {
            memcpy(text + used, line, length);
            used += length;
            text[used++] = '\n';
        }
        line += length + (line[length] == '\n' ? 1u : 0u);
    }
    snprintf(text + used, sizeof(text) - used, "%s\t" HOSTNAME "\n", address);
    if (strcmp(text, old) != 0) {
        write_file_atomic(HOSTS_PATH, text);
    }
}

static void publish_lease(const card_t *c)
{
    const dhcp_lease_t *lease = &c->lease;
    const bool first = c == &g_cards[0];
    char path[64];
    char ip[16], mask[16], gw[16], dns[16], server[16];
    format_ip(lease->address, ip, sizeof(ip));
    format_ip(lease->netmask, mask, sizeof(mask));
    format_ip(lease->router, gw, sizeof(gw));
    format_ip(lease->dns, dns, sizeof(dns));
    format_ip(lease->server, server, sizeof(server));

    char text[512];
    publish_resolver();
    if (first) {
        publish_hosts(ip);
    }

    (void)file_mkdir(LEASE_DIR);
    snprintf(text, sizeof(text),
             "address=%s\nnetmask=%s\ngateway=%s\ndns=%s\nserver=%s\n"
             "lease=%u\n", ip, mask, gw, dns, server, (unsigned)lease->lease_s);
    snprintf(path, sizeof(path), LEASE_DIR "/%s", c->name);
    write_file_atomic(first ? NET_DHCP_LEASE_PATH : path, text);

    snprintf(text, sizeof(text),
             "[DHCP] lease %s mask %s gw %s dns %s server %s on %s\n",
             ip, mask, gw, dns, server, c->name);
    serial_write_string(text);
}

static uint16_t dhcp_build(const card_t *c, uint8_t *buf, uint8_t msg_type, uint32_t ciaddr,
                           uint32_t requested_ip, uint32_t server_id)
{
    memset(buf, 0, DHCP_MIN_MESSAGE + 64u);
    buf[0] = 1u;
    buf[1] = 1u;
    buf[2] = 6u;
    put_be32(&buf[4], c->xid);

    if (ciaddr == 0u) {
        buf[10] = 0x80u;
    }
    put_be32(&buf[12], ciaddr);

    memcpy(&buf[28], c->mac, sizeof(c->mac));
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

static void send_broadcast(const card_t *c, uint8_t msg_type, uint32_t requested_ip,
                           uint32_t server_id)
{
    uint8_t buf[DHCP_MIN_MESSAGE + 64u];
    uint16_t len = dhcp_build(c, buf, msg_type, 0u, requested_ip, server_id);
    (void)udp_send_from(c->interface, 0u, IPV4_BROADCAST, DHCP_CLIENT_PORT,
                        DHCP_SERVER_PORT, buf, len);
}

static void start_discover(card_t *c, uint64_t now)
{
    new_xid(c);
    c->offered = 0u;
    c->offer_server = 0u;
    send_broadcast(c, DHCP_MSG_DISCOVER, 0u, 0u);
    c->state = DHCP_SELECTING;
    c->next_send_ms = now + DHCP_RETRY_MS;
}

static void send_renew(card_t *c, uint64_t now)
{
    uint8_t buf[DHCP_MIN_MESSAGE + 64u];
    uint16_t len = dhcp_build(c, buf, DHCP_MSG_REQUEST, c->lease.address, 0u, 0u);
    (void)udp_send_from(c->interface, c->lease.address, c->lease.server, DHCP_CLIENT_PORT,
                        DHCP_SERVER_PORT, buf, len);
    c->next_send_ms = now + DHCP_RENEW_RETRY_MS;
}

typedef struct {
    uint32_t msg_type;
    dhcp_lease_t lease;
} dhcp_reply_t;

static bool parse_reply(const card_t *c, const uint8_t *msg, uint32_t len, dhcp_reply_t *out)
{
    memset(out, 0, sizeof(*out));
    if (len < DHCP_HEADER_BYTES || msg[0] != 2u   ||
        get_be32(&msg[4]) != c->xid ||
        get_be32(&msg[236]) != DHCP_MAGIC_COOKIE ||
        memcmp(&msg[28], c->mac, sizeof(c->mac)) != 0) {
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

static void bind_lease(card_t *c, const dhcp_lease_t *acked, uint64_t now)
{
    dhcp_lease_t lease = *acked;
    if (lease.netmask == 0u) {

        uint32_t ip = lease.address;
        lease.netmask = (ip >> 31) == 0u ? 0xFF000000u :
                        (ip >> 30) == 2u ? 0xFFFF0000u : 0xFFFFFF00u;
    }
    if (lease.dns == 0u && lease.router != 0u) {

        lease.dns = lease.router;
    }
    if (lease.server == 0u) {
        lease.server = c->offer_server;
    }
    if (lease.lease_s == 0u) {
        lease.lease_s = DHCP_DEFAULT_LEASE_S;
    }
    if (lease.renew_s == 0u || lease.renew_s >= lease.lease_s) {
        lease.renew_s = lease.lease_s / 2u;
    }

    bool changed = lease.address != c->lease.address ||
                   lease.netmask != c->lease.netmask ||
                   lease.router != c->lease.router ||
                   lease.dns != c->lease.dns ||
                   strcmp(lease.domain, c->lease.domain) != 0 ||
                   c->state != DHCP_RENEWING;
    c->lease = lease;
    if (changed) {
        (void)net_set_ipv4(c->interface, lease.address, lease.netmask, lease.router);
        publish_lease(c);
    }
    c->state = DHCP_BOUND;
    c->renew_at_ms = now + (uint64_t)lease.renew_s * 1000u;
    c->expire_at_ms = now + (uint64_t)lease.lease_s * 1000u;
}

static void on_reply(card_t *c, const uint8_t *msg, uint32_t len, uint64_t now)
{
    dhcp_reply_t reply;
    if (!parse_reply(c, msg, len, &reply)) {
        return;
    }
    switch (c->state) {
    case DHCP_SELECTING:
        if (reply.msg_type == DHCP_MSG_OFFER && reply.lease.address != 0u) {
            c->offered = reply.lease.address;
            c->offer_server = reply.lease.server;
            send_broadcast(c, DHCP_MSG_REQUEST, c->offered, c->offer_server);
            c->state = DHCP_REQUESTING;
            c->next_send_ms = now + DHCP_RETRY_MS;
        }
        break;
    case DHCP_REQUESTING:
    case DHCP_RENEWING:
        if (reply.msg_type == DHCP_MSG_ACK && reply.lease.address != 0u) {
            bind_lease(c, &reply.lease, now);
        } else if (reply.msg_type == DHCP_MSG_NAK) {
            serial_write_string("[DHCP] NAK\n");
            start_discover(c, now);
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
            for (uint32_t k = 0; k < CARDS_MAX; ++k) {
                if (g_cards[k].state != DHCP_IDLE) {
                    on_reply(&g_cards[k], buf + UDP_RECV_HEADER_BYTES, len, now);
                }
            }
        }
    }
}

static void give_up(card_t *c)
{
    const bool had = c->lease.address != 0u;
    c->state = DHCP_IDLE;
    memset(&c->lease, 0, sizeof(c->lease));
    if (had) {
        publish_resolver();
    }
}

static void follow_card(uint32_t position, uint64_t now)
{
    card_t *c = &g_cards[position];
    net_link_info_t link;
    if (net_get_link(position, &link) < 0) {
        return;
    }
    const bool bound = c->state == DHCP_BOUND || c->state == DHCP_RENEWING;
    if (!link.up) {
        c->state = DHCP_IDLE;
        return;
    }
    if (position != 0u && link.ipv4 != 0u && (!bound || link.ipv4 != c->lease.address)) {
        give_up(c);
        return;
    }
    if (link.generation != c->generation || c->state == DHCP_IDLE ||
        (position != 0u && bound && link.ipv4 == 0u)) {
        c->generation = link.generation;
        c->interface = link.interface;
        memcpy(c->name, link.name, sizeof(c->name));
        memcpy(c->mac, link.mac, sizeof(c->mac));
        memset(&c->lease, 0, sizeof(c->lease));
        start_discover(c, now);
    }

    switch (c->state) {
    case DHCP_SELECTING:
    case DHCP_REQUESTING:
        if (now >= c->next_send_ms) {
            start_discover(c, now);
        }
        break;
    case DHCP_BOUND:
        if (now >= c->renew_at_ms && c->lease.server != 0u) {
            c->state = DHCP_RENEWING;
            new_xid(c);
            send_renew(c, now);
        }
        break;
    case DHCP_RENEWING:
        if (now >= c->expire_at_ms) {
            serial_write_string("[DHCP] lease expired\n");
            memset(&c->lease, 0, sizeof(c->lease));
            if (position != 0u) {
                (void)net_set_ipv4(c->interface, 0u, 0u, 0u);
            }
            start_discover(c, now);
        } else if (now >= c->next_send_ms) {
            send_renew(c, now);
        }
        break;
    default:
        break;
    }
}

void _start(void)
{
    bool bound_port = false;

    for (;;) {
        net_link_info_t link;
        if (!bound_port) {
            bound_port = net_get_link(0u, &link) >= 0 && udp_bind_port(DHCP_CLIENT_PORT) == 0;
            if (!bound_port) {
                sleep_ms(DHCP_NO_STACK_MS);
                continue;
            }
        }
        const uint64_t now = get_uptime_ms();
        drain_socket(now);
        for (uint32_t i = 0; i < CARDS_MAX; ++i) {
            follow_card(i, now);
        }
        follow_router_dns(now);
        sleep_ms(DHCP_POLL_MS);
    }
}

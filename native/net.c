#include "platform.h"

/* Intel 82540EM (e1000) NIC and a small IPv4 stack: ARP, ICMP, UDP, DHCP, DNS. */
enum {
    E1000_CTRL = 0x0000, E1000_STATUS = 0x0008, E1000_EERD = 0x0014,
    E1000_ICR = 0x00c0, E1000_IMC = 0x00d8,
    E1000_RCTL = 0x0100, E1000_TCTL = 0x0400, E1000_TIPG = 0x0410,
    E1000_RDBAL = 0x2800, E1000_RDBAH = 0x2804, E1000_RDLEN = 0x2808,
    E1000_RDH = 0x2810, E1000_RDT = 0x2818,
    E1000_TDBAL = 0x3800, E1000_TDBAH = 0x3804, E1000_TDLEN = 0x3808,
    E1000_TDH = 0x3810, E1000_TDT = 0x3818,
    E1000_MTA = 0x5200, E1000_RAL0 = 0x5400, E1000_RAH0 = 0x5404
};
enum {
    CTRL_SLU = 1u << 6, CTRL_RST = 1u << 26,
    STATUS_LU = 1u << 1,
    RCTL_EN = 1u << 1, RCTL_SBP = 1u << 2, RCTL_UPE = 1u << 3, RCTL_MPE = 1u << 4,
    RCTL_BAM = 1u << 15, RCTL_SECRC = 1u << 26,
    TCTL_EN = 1u << 1, TCTL_PSP = 1u << 3, TCTL_CT = 0x10u << 4, TCTL_COLD = 0x40u << 12,
    TXD_EOP = 1, TXD_IFCS = 2, TXD_RS = 8, TXD_DD = 1,
    RXD_DD = 1
};
enum { RX_COUNT = 32, TX_COUNT = 16, FRAME_MAX = 2048, ARP_ENTRIES = 8 };

struct rx_desc {
    uint64_t addr;
    uint16_t length, checksum;
    uint8_t status, errors;
    uint16_t special;
} __attribute__((packed));

struct tx_desc {
    uint64_t addr;
    uint16_t length;
    uint8_t cso, cmd, status, css;
    uint16_t special;
} __attribute__((packed));

static volatile uint8_t *net_mmio;
static int net_ready, net_link, net_configured;
static uint8_t net_mac[6];
static volatile struct rx_desc *rx_ring;
static volatile struct tx_desc *tx_ring;
static uint8_t *rx_buffers, *tx_buffers;
static unsigned rx_next, tx_next;
static uint32_t net_ip, net_mask, net_gw, net_dns_server;
static uint32_t net_rx_count, net_tx_count;
static uint8_t net_frame[FRAME_MAX];
static unsigned net_frame_len;
static uint8_t net_tx[FRAME_MAX];
static struct { uint32_t ip; uint8_t mac[6]; int valid; } arp_cache[ARP_ENTRIES];
static uint16_t ip_id;
static uint32_t net_filtered, net_bad;
static uint16_t net_wait_port;
static int net_frame_allowed;
static uint64_t net_rng_state;
static uint32_t arp_pending_ip;
static const uint8_t broadcast_mac[6] = {255, 255, 255, 255, 255, 255};
static const uint8_t zero_mac[6] = {0, 0, 0, 0, 0, 0};

uint32_t net_filtered_packets(void) { return net_filtered; }
uint32_t net_bad_packets(void) { return net_bad; }

static uint32_t net_random(void) {
    uint64_t x = net_rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    net_rng_state = x;
    return (uint32_t)((x * UINT64_C(2685821657736338717)) >> 32);
}

static void net_seed_random(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t seed = ((uint64_t)hi << 32) | lo;
    seed ^= (uint64_t)rtc_seconds() << 17;
    seed ^= (uint64_t)timer_ticks() << 33;
    for (int i = 0; i < 6; ++i) seed = (seed << 8) | net_mac[i];
    if (!seed) seed = UINT64_C(0x9e3779b97f4a7c15);
    net_rng_state = seed;
    for (int i = 0; i < 8; ++i) (void)net_random();
}

static uint32_t mmio_read(uint32_t reg) { return *(volatile uint32_t *)(net_mmio + reg); }
static void mmio_write(uint32_t reg, uint32_t value) { *(volatile uint32_t *)(net_mmio + reg) = value; }

static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void put_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static uint16_t inet_checksum(const uint8_t *data, unsigned length) {
    uint32_t sum = 0;
    for (unsigned i = 0; i + 1 < length; i += 2) sum += (uint32_t)((data[i] << 8) | data[i + 1]);
    if (length & 1) sum += (uint32_t)data[length - 1] << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

static char *append(char *out, const char *text) {
    while (*text) *out++ = *text++;
    return out;
}

static char *append_number(char *out, uint64_t value) {
    char buf[21];
    return append(out, decimal(value, buf));
}

static char *append_ip(char *out, uint32_t ip) {
    for (int i = 0; i < 4; ++i) {
        out = append_number(out, (ip >> (24 - 8 * i)) & 255);
        if (i < 3) *out++ = '.';
    }
    return out;
}

static char *append_mac(char *out, const uint8_t *mac) {
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 6; ++i) {
        *out++ = digits[mac[i] >> 4];
        *out++ = digits[mac[i] & 15];
        if (i < 5) *out++ = ':';
    }
    return out;
}

static void serial_ip(uint32_t ip) {
    char buf[21];
    for (int i = 0; i < 4; ++i) {
        serial_text(decimal((ip >> (24 - 8 * i)) & 255, buf));
        if (i < 3) serial_text(".");
    }
}

static void serial_mac(const uint8_t *mac) {
    static const char digits[] = "0123456789abcdef";
    char text[3] = {0, 0, 0};
    for (int i = 0; i < 6; ++i) {
        text[0] = digits[mac[i] >> 4];
        text[1] = digits[mac[i] & 15];
        serial_text(text);
        if (i < 5) serial_text(":");
    }
}

static int parse_ip(const char *s, uint32_t *out) {
    uint32_t ip = 0;
    for (int part = 0; part < 4; ++part) {
        if (*s < '0' || *s > '9') return 0;
        unsigned value = 0, digits = 0;
        while (*s >= '0' && *s <= '9') {
            value = value * 10 + (unsigned)(*s - '0');
            ++s;
            if (++digits > 3 || value > 255) return 0;
        }
        ip = (ip << 8) | value;
        if (part < 3) {
            if (*s != '.') return 0;
            ++s;
        }
    }
    if (*s) return 0;
    *out = ip;
    return 1;
}

static uint16_t eeprom_read(uint8_t address) {
    mmio_write(E1000_EERD, 1u | ((uint32_t)address << 8));
    for (unsigned i = 0; i < 100000; ++i) {
        uint32_t value = mmio_read(E1000_EERD);
        if (value & (1u << 4)) return (uint16_t)(value >> 16);
    }
    return 0xffff;
}

static int net_send(const uint8_t *frame, unsigned length) {
    if (!net_ready || length > FRAME_MAX) return 0;
    unsigned index = tx_next % TX_COUNT;
    volatile struct tx_desc *d = &tx_ring[index];
    uint64_t deadline = timer_ticks() + 10;
    while (!(d->status & TXD_DD) && timer_ticks() < deadline) __asm__ volatile("pause");
    if (!(d->status & TXD_DD)) return 0;
    memcpy(tx_buffers + index * FRAME_MAX, frame, length);
    d->length = (uint16_t)length;
    d->cso = 0;
    d->css = 0;
    d->special = 0;
    d->cmd = TXD_EOP | TXD_IFCS | TXD_RS;
    d->status = 0;
    __asm__ volatile("" ::: "memory");
    tx_next = (index + 1) % TX_COUNT;
    mmio_write(E1000_TDT, tx_next);
    ++net_tx_count;
    deadline = timer_ticks() + 10;
    while (!(d->status & TXD_DD) && timer_ticks() < deadline) __asm__ volatile("pause");
    return (d->status & TXD_DD) != 0;
}

static int net_receive(void) {
    if (!net_ready) return 0;
    unsigned index = rx_next % RX_COUNT;
    volatile struct rx_desc *d = &rx_ring[index];
    if (!(d->status & RXD_DD)) return 0;
    unsigned length = d->length;
    if (length > FRAME_MAX) length = FRAME_MAX;
    memcpy(net_frame, rx_buffers + index * FRAME_MAX, length);
    net_frame_len = length;
    d->status = 0;
    rx_next = (index + 1) % RX_COUNT;
    mmio_write(E1000_RDT, index);
    ++net_rx_count;
    return 1;
}

static void arp_learn(uint32_t ip, const uint8_t *mac) {
    for (int i = 0; i < ARP_ENTRIES; ++i) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip) {
            memcpy(arp_cache[i].mac, mac, 6);
            return;
        }
    }
    for (int i = 0; i < ARP_ENTRIES; ++i) {
        if (!arp_cache[i].valid) {
            arp_cache[i].valid = 1;
            arp_cache[i].ip = ip;
            memcpy(arp_cache[i].mac, mac, 6);
            return;
        }
    }
    arp_cache[0].ip = ip;
    memcpy(arp_cache[0].mac, mac, 6);
}

static int arp_lookup(uint32_t ip, uint8_t *mac) {
    for (int i = 0; i < ARP_ENTRIES; ++i) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip) {
            memcpy(mac, arp_cache[i].mac, 6);
            return 1;
        }
    }
    return 0;
}

static void arp_send(uint16_t oper, const uint8_t *target_mac, uint32_t target_ip) {
    if (oper == 1) arp_pending_ip = target_ip;
    uint8_t *f = net_tx;
    memcpy(f, oper == 1 ? broadcast_mac : target_mac, 6);
    memcpy(f + 6, net_mac, 6);
    put_be16(f + 12, 0x0806);
    uint8_t *a = f + 14;
    put_be16(a, 1);
    put_be16(a + 2, 0x0800);
    a[4] = 6;
    a[5] = 4;
    put_be16(a + 6, oper);
    memcpy(a + 8, net_mac, 6);
    put_be32(a + 14, net_ip);
    memcpy(a + 18, oper == 1 ? zero_mac : target_mac, 6);
    put_be32(a + 24, target_ip);
    net_send(f, 42);
}

static void net_handle_arp(const uint8_t *f, unsigned length) {
    if (length < 42) { ++net_bad; return; }
    const uint8_t *a = f + 14;
    if (be16(a) != 1 || be16(a + 2) != 0x0800 || a[4] != 6 || a[5] != 4) { ++net_bad; return; }
    uint16_t oper = be16(a + 6);
    uint32_t spa = be32(a + 14);
    const uint8_t *sha = a + 8;
    uint32_t tpa = be32(a + 24);
    if (oper != 1 && oper != 2) { ++net_bad; return; }
    if (!net_ip || tpa != net_ip) { ++net_filtered; return; }
    /* Learn only from requests for us and replies to our pending request. */
    if (spa && (oper == 1 || spa == arp_pending_ip)) arp_learn(spa, sha);
    if (oper == 1) arp_send(2, sha, spa);
    else if (spa != arp_pending_ip) ++net_filtered;
}

static int ip_send(uint32_t dst_ip, uint8_t proto, const uint8_t *payload, unsigned length,
                   const uint8_t *mac_override) {
    if (!net_ready || length > FRAME_MAX - 34) return 0;
    uint8_t dst_mac[6];
    if (mac_override) {
        memcpy(dst_mac, mac_override, 6);
    } else {
        uint32_t hop = dst_ip;
        if (net_mask && (dst_ip & net_mask) != (net_ip & net_mask)) hop = net_gw;
        if (!arp_lookup(hop, dst_mac)) {
            uint64_t deadline = timer_ticks() + 100;
            uint64_t next = 0;
            while (timer_ticks() < deadline && !arp_lookup(hop, dst_mac)) {
                if (timer_ticks() >= next) {
                    arp_send(1, zero_mac, hop);
                    next = timer_ticks() + 30;
                }
                if (net_receive()) {
                    if (net_frame_len >= 14 && be16(net_frame + 12) == 0x0806)
                        net_handle_arp(net_frame, net_frame_len);
                }
            }
            if (!arp_lookup(hop, dst_mac)) return 0;
        }
    }
    uint8_t *f = net_tx;
    memcpy(f, dst_mac, 6);
    memcpy(f + 6, net_mac, 6);
    put_be16(f + 12, 0x0800);
    uint8_t *ip = f + 14;
    ip[0] = 0x45;
    ip[1] = 0;
    put_be16(ip + 2, (uint16_t)(20 + length));
    put_be16(ip + 4, ++ip_id);
    put_be16(ip + 6, 0x4000);
    ip[8] = 64;
    ip[9] = proto;
    put_be16(ip + 10, 0);
    put_be32(ip + 12, net_ip);
    put_be32(ip + 16, dst_ip);
    put_be16(ip + 10, inet_checksum(ip, 20));
    memcpy(ip + 20, payload, length);
    return net_send(f, 34 + length);
}

static int udp_send(uint32_t dst_ip, uint16_t src_port, uint16_t dst_port, const uint8_t *payload,
                    unsigned length, const uint8_t *mac_override) {
    static uint8_t udp_buf[FRAME_MAX];
    if (length > FRAME_MAX - 42) return 0;
    put_be16(udp_buf, src_port);
    put_be16(udp_buf + 2, dst_port);
    put_be16(udp_buf + 4, (uint16_t)(8 + length));
    put_be16(udp_buf + 6, 0);
    memcpy(udp_buf + 8, payload, length);
    return ip_send(dst_ip, 17, udp_buf, 8 + length, mac_override);
}

static int net_handle_icmp(const uint8_t *ip, unsigned length) {
    unsigned ihl = (ip[0] & 15) * 4;
    if (length < ihl + 8) { ++net_bad; return 0; }
    const uint8_t *icmp = ip + ihl;
    unsigned total = length - ihl;
    if (inet_checksum(icmp, total) != 0) { ++net_bad; return 0; }
    if (icmp[0] == 0 && icmp[1] == 0) return 1; /* echo reply for our ping */
    ++net_filtered; /* echo requests and other ICMP types are not answered */
    return 0;
}

static int net_dispatch(void) {
    if (net_frame_len < 14) { ++net_bad; return 0; }
    spectre_barrier();
    uint16_t type = be16(net_frame + 12);
    if (type == 0x0806) {
        net_handle_arp(net_frame, net_frame_len);
        return 0;
    }
    if (type != 0x0800) { ++net_filtered; return 0; }
    if (net_frame_len < 34) { ++net_bad; return 0; }
    const uint8_t *ip = net_frame + 14;
    if ((ip[0] >> 4) != 4) { ++net_bad; return 0; }
    unsigned ihl = (ip[0] & 15) * 4;
    if (ihl < 20 || net_frame_len < 14 + ihl) { ++net_bad; return 0; }
    spectre_barrier();
    if (inet_checksum(ip, ihl) != 0) { ++net_bad; return 0; }
    unsigned total = be16(ip + 2);
    if (total < ihl || 14 + total > net_frame_len) { ++net_bad; return 0; }
    spectre_barrier();
    if (ip[8] == 0) { ++net_bad; return 0; }
    if (be16(ip + 6) & 0x3fff) { ++net_filtered; return 0; } /* fragments are dropped */
    uint32_t dst = be32(ip + 16);
    if (!net_ip) {
        if (ip[9] != 17 || dst != 0xffffffffu) { ++net_filtered; return 0; }
    } else if (dst != net_ip) {
        ++net_filtered;
        return 0;
    }
    if (ip[9] == 1) return net_handle_icmp(ip, total);
    if (ip[9] == 6) {
        if (total < ihl + 20) { ++net_bad; return 0; }
        if (tcp_input(ip, total)) return 1;
        ++net_filtered;
        return 0;
    }
    if (ip[9] == 17) {
        if (total < ihl + 8) { ++net_bad; return 0; }
        unsigned ulen = be16(ip + ihl + 4);
        if (ulen < 8 || ihl + ulen > total) { ++net_bad; return 0; }
        spectre_barrier();
        uint16_t dport = be16(ip + ihl + 2);
        if (!net_wait_port || dport != net_wait_port) { ++net_filtered; return 0; }
        return 1;
    }
    ++net_filtered;
    return 0;
}

static int net_poll(uint64_t deadline) {
    while (timer_ticks() < deadline) {
        if (net_receive()) {
            net_frame_allowed = net_dispatch();
            return 1;
        }
        __asm__ volatile("pause");
    }
    return 0;
}

int net_ip_send(uint32_t dst_ip, uint8_t proto, const uint8_t *payload, unsigned length) {
    return ip_send(dst_ip, proto, payload, length, NULL);
}

int net_poll_packets(uint64_t deadline) { return net_poll(deadline); }
uint32_t net_local_ip(void) { return net_ip; }
static int net_ensure(void);
int net_link_up(void) { return net_ensure(); }

static int udp_checksum_ok(const uint8_t *ip, const uint8_t *udp, unsigned ulen) {
    if (be16(udp + 6) == 0) return 1; /* checksum is optional in IPv4 */
    uint32_t sum = 0;
    sum += (uint32_t)((ip[12] << 8) | ip[13]);
    sum += (uint32_t)((ip[14] << 8) | ip[15]);
    sum += (uint32_t)((ip[16] << 8) | ip[17]);
    sum += (uint32_t)((ip[18] << 8) | ip[19]);
    sum += 17;
    sum += ulen;
    for (unsigned i = 0; i + 1 < ulen; i += 2) sum += (uint32_t)((udp[i] << 8) | udp[i + 1]);
    if (ulen & 1) sum += (uint32_t)udp[ulen - 1] << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum == 0;
}

static int net_parse_udp(const uint8_t *f, unsigned length, uint32_t *src_ip, uint16_t *src_port,
                         uint16_t *dst_port, const uint8_t **payload, unsigned *payload_len) {
    if (length < 14 + 20 + 8 || be16(f + 12) != 0x0800) return 0;
    const uint8_t *ip = f + 14;
    if ((ip[0] >> 4) != 4) return 0;
    unsigned ihl = (ip[0] & 15) * 4;
    if (ihl < 20 || length < 14 + ihl + 8 || ip[9] != 17) return 0;
    unsigned total = be16(ip + 2);
    if (total < ihl + 8 || 14 + total > length) return 0;
    const uint8_t *udp = ip + ihl;
    unsigned ulen = be16(udp + 4);
    if (ulen < 8 || ihl + ulen > total) return 0;
    if (!udp_checksum_ok(ip, udp, ulen)) return 0;
    *src_ip = be32(ip + 12);
    *src_port = be16(udp);
    *dst_port = be16(udp + 2);
    *payload = udp + 8;
    *payload_len = ulen - 8;
    return 1;
}

static unsigned dhcp_build(uint8_t *p, uint32_t xid, uint8_t type, uint32_t requested, uint32_t server) {
    memset(p, 0, 300);
    p[0] = 1;
    p[1] = 1;
    p[2] = 6;
    put_be32(p + 4, xid);
    put_be16(p + 10, 0x8000);
    memcpy(p + 28, net_mac, 6);
    put_be32(p + 236, 0x63825363u);
    unsigned i = 240;
    p[i++] = 53;
    p[i++] = 1;
    p[i++] = type;
    if (type == 3) {
        p[i++] = 50;
        p[i++] = 4;
        put_be32(p + i, requested);
        i += 4;
        if (server) {
            p[i++] = 54;
            p[i++] = 4;
            put_be32(p + i, server);
            i += 4;
        }
    }
    p[i++] = 55;
    p[i++] = 3;
    p[i++] = 1;
    p[i++] = 3;
    p[i++] = 6;
    p[i++] = 255;
    return 300;
}

static int dhcp_wait(uint8_t want, uint32_t xid, uint32_t *ip, uint32_t *mask, uint32_t *gw,
                     uint32_t *dns, uint32_t *server, uint64_t deadline) {
    net_wait_port = 68;
    while (timer_ticks() < deadline) {
        if (!net_poll(deadline)) { net_wait_port = 0; return 0; }
        if (!net_frame_allowed) continue;
        uint32_t src_ip;
        uint16_t src_port, dst_port;
        const uint8_t *p;
        unsigned plen;
        if (!net_parse_udp(net_frame, net_frame_len, &src_ip, &src_port, &dst_port, &p, &plen)) continue;
        if (src_port != 67 || dst_port != 68 || plen < 240) continue;
        if (p[0] != 2 || be32(p + 4) != xid || be32(p + 236) != 0x63825363u) continue;
        uint8_t type = 0;
        uint32_t m = 0, r = 0, d = 0, srv = 0;
        unsigned i = 240;
        while (i < plen) {
            uint8_t opt = p[i++];
            if (opt == 0) continue;
            if (opt == 255) break;
            if (i >= plen) break;
            uint8_t olen = p[i++];
            if (i + olen > plen) break;
            if (opt == 53 && olen >= 1) type = p[i];
            else if (opt == 1 && olen >= 4) m = be32(p + i);
            else if (opt == 3 && olen >= 4) r = be32(p + i);
            else if (opt == 6 && olen >= 4) d = be32(p + i);
            else if (opt == 54 && olen >= 4) srv = be32(p + i);
            i += olen;
        }
        if (type != want) continue;
        *ip = be32(p + 16);
        *mask = m;
        *gw = r;
        *dns = d;
        *server = srv;
        net_wait_port = 0;
        return 1;
    }
    net_wait_port = 0;
    return 0;
}

static int dhcp_run(void) {
    static uint8_t packet[300];
    uint32_t xid = net_random();
    for (int attempt = 0; attempt < 3; ++attempt) {
        uint32_t ip = 0, mask = 0, gw = 0, dns = 0, server = 0;
        unsigned len = dhcp_build(packet, xid, 1, 0, 0);
        uint64_t deadline = timer_ticks() + 100;
        int ok = 0;
        while (timer_ticks() < deadline && !ok) {
            udp_send(0xffffffffu, 68, 67, packet, len, broadcast_mac);
            ok = dhcp_wait(2, xid, &ip, &mask, &gw, &dns, &server, timer_ticks() + 40);
        }
        if (!ok) continue;
        len = dhcp_build(packet, xid, 3, ip, server);
        deadline = timer_ticks() + 100;
        uint32_t ack_ip = 0, ack_mask = 0, ack_gw = 0, ack_dns = 0, ack_server = 0;
        ok = 0;
        while (timer_ticks() < deadline && !ok) {
            udp_send(0xffffffffu, 68, 67, packet, len, broadcast_mac);
            ok = dhcp_wait(5, xid, &ack_ip, &ack_mask, &ack_gw, &ack_dns, &ack_server, timer_ticks() + 40);
        }
        if (!ok) continue;
        net_ip = ack_ip;
        net_mask = ack_mask ? ack_mask : 0xffffff00u;
        net_gw = ack_gw;
        net_dns_server = ack_dns;
        net_configured = 1;
        return 1;
    }
    return 0;
}

static unsigned dns_skip_name(const uint8_t *p, unsigned length, unsigned offset) {
    while (offset < length) {
        uint8_t c = p[offset];
        if (c == 0) return offset + 1;
        if ((c & 0xc0) == 0xc0) return offset + 2;
        offset += 1 + c;
    }
    return length;
}

static int dns_resolve(const char *name, uint32_t server, uint16_t port, uint32_t *out_ip) {
    if (!net_configured || !server || !port) return 0;
    static uint8_t query[512];
    uint16_t id = (uint16_t)net_random();
    put_be16(query, id);
    put_be16(query + 2, 0x0100);
    put_be16(query + 4, 1);
    put_be16(query + 6, 0);
    put_be16(query + 8, 0);
    put_be16(query + 10, 0);
    unsigned i = 12;
    const char *p = name;
    while (*p) {
        const char *dot = p;
        while (*dot && *dot != '.') ++dot;
        unsigned n = (unsigned)(dot - p);
        if (n == 0 || n > 63 || i + 1 + n + 5 >= sizeof(query)) return 0;
        query[i++] = (uint8_t)n;
        for (unsigned k = 0; k < n; ++k) query[i++] = (uint8_t)p[k];
        p = *dot ? dot + 1 : dot;
    }
    query[i++] = 0;
    put_be16(query + i, 1);
    i += 2;
    put_be16(query + i, 1);
    i += 2;
    uint16_t sport = (uint16_t)(49152 + net_random() % 16384);
    uint64_t deadline = timer_ticks() + 200;
    net_wait_port = sport;
    while (timer_ticks() < deadline) {
        udp_send(server, sport, port, query, i, NULL);
        uint64_t step = timer_ticks() + 50;
        while (timer_ticks() < step) {
            if (!net_poll(step)) break;
            if (!net_frame_allowed) continue;
            uint32_t src_ip;
            uint16_t src_port, dst_port;
            const uint8_t *pl;
            unsigned plen;
            if (!net_parse_udp(net_frame, net_frame_len, &src_ip, &src_port, &dst_port, &pl, &plen)) continue;
            if (src_ip != server || src_port != port) continue;
            if (dst_port != sport || plen < 12 || be16(pl) != id) continue;
            if ((pl[2] & 0x80) == 0 || be16(pl + 6) == 0) continue;
            unsigned off = 12;
            unsigned qd = be16(pl + 4);
            for (unsigned q = 0; q < qd && off < plen; ++q) {
                off = dns_skip_name(pl, plen, off);
                off += 4;
            }
            unsigned an = be16(pl + 6);
            for (unsigned a = 0; a < an && off + 10 <= plen; ++a) {
                off = dns_skip_name(pl, plen, off);
                if (off + 10 > plen) break;
                uint16_t type = be16(pl + off), klass = be16(pl + off + 2);
                uint16_t rdlen = be16(pl + off + 8);
                off += 10;
                if (off + rdlen > plen) break;
                if (type == 1 && klass == 1 && rdlen == 4) {
                    *out_ip = be32(pl + off);
                    net_wait_port = 0;
                    return 1;
                }
                off += rdlen;
            }
        }
    }
    net_wait_port = 0;
    return 0;
}

static int ping_once(uint32_t dst, uint16_t id, uint16_t seq, uint64_t deadline) {
    static uint8_t buf[64];
    buf[0] = 8;
    buf[1] = 0;
    buf[2] = 0;
    buf[3] = 0;
    put_be16(buf + 4, id);
    put_be16(buf + 6, seq);
    for (unsigned i = 8; i < sizeof(buf); ++i) buf[i] = (uint8_t)(i + seq);
    put_be16(buf + 2, inet_checksum(buf, sizeof(buf)));
    uint64_t next = 0;
    while (timer_ticks() < deadline) {
        if (timer_ticks() >= next) {
            if (!ip_send(dst, 1, buf, sizeof(buf), NULL)) return 0;
            next = timer_ticks() + 50;
        }
        if (!net_poll(deadline)) return 0;
        if (!net_frame_allowed) continue;
        if (net_frame_len < 14 + 20 + 8 || be16(net_frame + 12) != 0x0800) continue;
        const uint8_t *ip = net_frame + 14;
        unsigned ihl = (ip[0] & 15) * 4;
        if (ip[9] != 1 || ihl < 20 || net_frame_len < 14 + ihl + 8) continue;
        if (be32(ip + 12) != dst) continue;
        const uint8_t *icmp = ip + ihl;
        if (icmp[0] != 0 || be16(icmp + 4) != id || be16(icmp + 6) != seq) continue;
        return 1;
    }
    return 0;
}

static void net_update_link(void) {
    if (net_ready) net_link = (mmio_read(E1000_STATUS) & STATUS_LU) != 0;
}

static int net_ensure(void) {
    if (!net_ready) return 0;
    net_update_link();
    if (!net_link) return 0;
    if (!net_configured) dhcp_run();
    return net_configured;
}

void net_init(void) {
    const struct pci_device *d = pci_find(0x8086, 0x100e);
    if (!d) d = pci_find(0x8086, 0x100f);
    if (!d) d = pci_find(0x8086, 0x10d3);
    if (!d) {
        serial_text("SEVER NATIVE: NET none\r\n");
        return;
    }
    uint32_t bar0 = d->bar[0];
    if (bar0 & 1) {
        serial_text("SEVER NATIVE: NET no mmio\r\n");
        return;
    }
    net_mmio = (volatile uint8_t *)(uintptr_t)(bar0 & ~0xfu);
    uint32_t command = pci_read16(d->bus, d->slot, d->func, 0x04);
    pci_write32(d->bus, d->slot, d->func, 0x04, command | 0x6);
    mmio_write(E1000_IMC, 0xffffffffu);
    mmio_read(E1000_ICR);
    mmio_write(E1000_CTRL, mmio_read(E1000_CTRL) | CTRL_RST);
    for (unsigned i = 0; i < 1000000; ++i) {
        if (!(mmio_read(E1000_CTRL) & CTRL_RST)) break;
        __asm__ volatile("pause");
    }
    uint32_t ral = mmio_read(E1000_RAL0), rah = mmio_read(E1000_RAH0);
    if (!ral && !(rah & 0xffff)) {
        uint16_t w0 = eeprom_read(0), w1 = eeprom_read(1), w2 = eeprom_read(2);
        ral = (uint32_t)w0 | ((uint32_t)w1 << 16);
        rah = w2;
    }
    if (!ral && !(rah & 0xffff)) {
        ral = 0x12005452u;
        rah = 0x5634;
    }
    net_mac[0] = (uint8_t)ral;
    net_mac[1] = (uint8_t)(ral >> 8);
    net_mac[2] = (uint8_t)(ral >> 16);
    net_mac[3] = (uint8_t)(ral >> 24);
    net_mac[4] = (uint8_t)rah;
    net_mac[5] = (uint8_t)(rah >> 8);
    net_seed_random();
    rx_ring = (volatile struct rx_desc *)(uintptr_t)pmm_alloc(1);
    tx_ring = (volatile struct tx_desc *)(uintptr_t)pmm_alloc(1);
    rx_buffers = (uint8_t *)(uintptr_t)pmm_alloc(RX_COUNT * FRAME_MAX / 4096);
    tx_buffers = (uint8_t *)(uintptr_t)pmm_alloc(TX_COUNT * FRAME_MAX / 4096);
    if (!rx_ring || !tx_ring || !rx_buffers || !tx_buffers) {
        serial_text("SEVER NATIVE: NET no memory\r\n");
        return;
    }
    for (unsigned i = 0; i < RX_COUNT; ++i) {
        rx_ring[i].addr = (uint64_t)(uintptr_t)(rx_buffers + i * FRAME_MAX);
        rx_ring[i].status = 0;
    }
    for (unsigned i = 0; i < TX_COUNT; ++i) {
        tx_ring[i].addr = (uint64_t)(uintptr_t)(tx_buffers + i * FRAME_MAX);
        tx_ring[i].status = TXD_DD;
    }
    for (unsigned i = 0; i < 128; ++i) mmio_write(E1000_MTA + i * 4, 0);
    mmio_write(E1000_RAL0, ral);
    mmio_write(E1000_RAH0, (rah & 0xffff) | (1u << 31));
    mmio_write(E1000_RDBAL, (uint32_t)(uintptr_t)rx_ring);
    mmio_write(E1000_RDBAH, 0);
    mmio_write(E1000_RDLEN, RX_COUNT * (unsigned)sizeof(struct rx_desc));
    mmio_write(E1000_RDH, 0);
    mmio_write(E1000_RDT, RX_COUNT - 1);
    mmio_write(E1000_TDBAL, (uint32_t)(uintptr_t)tx_ring);
    mmio_write(E1000_TDBAH, 0);
    mmio_write(E1000_TDLEN, TX_COUNT * (unsigned)sizeof(struct tx_desc));
    mmio_write(E1000_TDH, 0);
    mmio_write(E1000_TDT, 0);
    mmio_write(E1000_TIPG, 0x0060200au);
    mmio_write(E1000_RCTL, RCTL_EN | RCTL_SBP | RCTL_UPE | RCTL_MPE | RCTL_BAM | RCTL_SECRC);
    mmio_write(E1000_TCTL, TCTL_EN | TCTL_PSP | TCTL_CT | TCTL_COLD);
    mmio_write(E1000_CTRL, mmio_read(E1000_CTRL) | CTRL_SLU);
    net_ready = 1;
    net_update_link();
    serial_text("SEVER NATIVE: NET e1000 mac=");
    serial_mac(net_mac);
    serial_text(net_link ? " link=up" : " link=down");
    serial_text("\r\n");
    if (net_link && dhcp_run()) {
        serial_text("SEVER NATIVE: NET ip=");
        serial_ip(net_ip);
        serial_text(" gw=");
        serial_ip(net_gw);
        serial_text(" dns=");
        serial_ip(net_dns_server);
        serial_text("\r\n");
    }
}

void net_report(void (*show)(const char *)) {
    if (!net_ready) {
        show("No network card.");
        return;
    }
    net_ensure();
    char line[96], *p = line;
    p = append(p, "NET: e1000 ");
    p = append_mac(p, net_mac);
    p = append(p, net_link ? " link up" : " link down");
    *p = 0;
    show(line);
    if (!net_configured) {
        show("No IP address. Run dhcp.");
        return;
    }
    p = line;
    p = append(p, "IP ");
    p = append_ip(p, net_ip);
    p = append(p, " mask ");
    p = append_ip(p, net_mask);
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Gateway ");
    p = append_ip(p, net_gw);
    p = append(p, " DNS ");
    p = append_ip(p, net_dns_server);
    *p = 0;
    show(line);
    p = line;
    p = append(p, "RX ");
    p = append_number(p, net_rx_count);
    p = append(p, " TX ");
    p = append_number(p, net_tx_count);
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Firewall: drop inbound, filtered ");
    p = append_number(p, net_filtered);
    p = append(p, ", bad ");
    p = append_number(p, net_bad);
    *p = 0;
    show(line);
}

void net_dhcp(void (*show)(const char *)) {
    if (!net_ready) {
        show("No network card.");
        return;
    }
    net_update_link();
    if (!net_link) {
        show("Link is down.");
        return;
    }
    if (!dhcp_run()) {
        show("DHCP failed.");
        return;
    }
    char line[96], *p = line;
    p = append(p, "DHCP: ");
    p = append_ip(p, net_ip);
    p = append(p, " gw ");
    p = append_ip(p, net_gw);
    *p = 0;
    show(line);
}

void net_ping(const char *address, void (*show)(const char *)) {
    if (!net_ensure()) {
        show("Network is down.");
        return;
    }
    uint32_t dst;
    if (!parse_ip(address, &dst)) {
        show("Usage: ping 10.0.2.2");
        return;
    }
    uint16_t id = (uint16_t)net_random();
    unsigned replies = 0;
    for (uint16_t seq = 1; seq <= 4; ++seq)
        if (ping_once(dst, id, seq, timer_ticks() + 100)) ++replies;
    char line[96], *p = line;
    p = append(p, "Ping ");
    p = append_ip(p, dst);
    p = append(p, ": ");
    p = append_number(p, replies);
    p = append(p, "/4 replies");
    *p = 0;
    show(line);
    serial_text("SEVER NATIVE: PING ");
    serial_ip(dst);
    serial_text(" replies=");
    serial_hex(replies);
    serial_text("\r\n");
}

void net_dns(const char *name, void (*show)(const char *)) {
    if (!net_ensure()) {
        show("Network is down.");
        return;
    }
    if (!*name) {
        show("Usage: dns example.com [server]");
        return;
    }
    char host[64];
    unsigned n = 0;
    while (name[n] && name[n] != ' ' && n + 1 < sizeof(host)) {
        host[n] = name[n];
        ++n;
    }
    host[n] = 0;
    const char *rest = name + n;
    while (*rest == ' ') ++rest;
    uint32_t server = net_dns_server;
    uint16_t port = 53;
    if (*rest) {
        char address[32];
        unsigned m = 0;
        while (rest[m] && rest[m] != ':' && m + 1 < sizeof(address)) {
            address[m] = rest[m];
            ++m;
        }
        address[m] = 0;
        if (!parse_ip(address, &server)) {
            show("Usage: dns example.com [server[:port]]");
            return;
        }
        if (rest[m] == ':') {
            unsigned value = 0, digits = 0;
            const char *q = rest + m + 1;
            while (*q >= '0' && *q <= '9' && digits < 5) {
                value = value * 10 + (unsigned)(*q - '0');
                ++q;
                ++digits;
            }
            if (!digits || *q || value == 0 || value > 65535) {
                show("Usage: dns example.com [server[:port]]");
                return;
            }
            port = (uint16_t)value;
        }
    }
    uint32_t ip;
    if (!dns_resolve(host, server, port, &ip)) {
        show("DNS lookup failed.");
        return;
    }
    char line[96], *p = line;
    p = append(p, host);
    p = append(p, " -> ");
    p = append_ip(p, ip);
    *p = 0;
    show(line);
    serial_text("SEVER NATIVE: DNS ");
    serial_text(host);
    serial_text("=");
    serial_ip(ip);
    serial_text("\r\n");
}

static void selftest_frame(const uint8_t *frame, unsigned length) {
    memcpy(net_frame, frame, length);
    net_frame_len = length;
}

static unsigned selftest_ip(uint8_t *f, uint32_t src, uint32_t dst, uint8_t proto,
                            const uint8_t *payload, unsigned plen, uint16_t flags_frag) {
    memset(f, 0, 14);
    memcpy(f, net_mac, 6);
    memset(f + 6, 0x22, 6);
    put_be16(f + 12, 0x0800);
    uint8_t *ip = f + 14;
    memset(ip, 0, 20);
    ip[0] = 0x45;
    put_be16(ip + 2, (uint16_t)(20 + plen));
    put_be16(ip + 4, 0x1234);
    put_be16(ip + 6, flags_frag);
    ip[8] = 64;
    ip[9] = proto;
    put_be32(ip + 12, src);
    put_be32(ip + 16, dst);
    if (plen) memcpy(ip + 20, payload, plen);
    put_be16(ip + 10, inet_checksum(ip, 20));
    return 14 + 20 + plen;
}

static unsigned selftest_icmp(uint8_t *icmp, uint8_t type, uint16_t id, uint16_t seq) {
    icmp[0] = type;
    icmp[1] = 0;
    put_be16(icmp + 2, 0);
    put_be16(icmp + 4, id);
    put_be16(icmp + 6, seq);
    put_be16(icmp + 2, inet_checksum(icmp, 8));
    return 8;
}

static unsigned selftest_udp(uint8_t *udp, uint32_t src, uint32_t dst, uint16_t sport,
                             uint16_t dport, const uint8_t *data, unsigned dlen, int bad) {
    unsigned ulen = 8 + dlen;
    put_be16(udp, sport);
    put_be16(udp + 2, dport);
    put_be16(udp + 4, (uint16_t)ulen);
    put_be16(udp + 6, 0);
    if (dlen) memcpy(udp + 8, data, dlen);
    uint32_t sum = (src >> 16) + (src & 0xffff) + (dst >> 16) + (dst & 0xffff) + 17 + ulen;
    for (unsigned i = 0; i + 1 < ulen; i += 2) sum += (uint32_t)((udp[i] << 8) | udp[i + 1]);
    if (ulen & 1) sum += (uint32_t)udp[ulen - 1] << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    uint16_t csum = (uint16_t)~sum;
    if (bad) {
        csum ^= 0x00ff;
        if (!csum) csum = 0x0001;
    } else if (!csum) {
        csum = 0xffff;
    }
    put_be16(udp + 6, csum);
    return ulen;
}

static int selftest_expect(int result, uint32_t f0, uint32_t b0, unsigned df, unsigned db) {
    return result == (df == 0 && db == 0) && net_filtered == f0 + df && net_bad == b0 + db;
}

static void selftest_check(unsigned *passed, unsigned *failed, int ok) {
    static unsigned index;
    ++index;
    if (ok) {
        ++*passed;
    } else {
        ++*failed;
        serial_text("SEVER NATIVE: NETTEST FAIL ");
        serial_hex(index);
        serial_text("\r\n");
    }
}

void net_selftest(void (*show)(const char *)) {
    unsigned passed = 0, failed = 0;
    uint8_t frame[128], icmp[8], udp[32];
    uint32_t us = net_ip ? net_ip : 0xffffffffu;
    uint32_t peer = 0x0a000202u;
    uint32_t foreign = 0x0a000263u;
    uint32_t f0, b0;
    unsigned len;

    /* 1. truncated Ethernet header */
    memset(frame, 0, 14);
    selftest_frame(frame, 10);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 0, 1));

    /* 2. non-IPv4 EtherType */
    memset(frame, 0, 60);
    memcpy(frame, net_mac, 6);
    put_be16(frame + 12, 0x86dd);
    selftest_frame(frame, 60);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 1, 0));

    /* 3. bad IPv4 header checksum */
    selftest_icmp(icmp, 0, 1, 1);
    len = selftest_ip(frame, peer, us, 1, icmp, 8, 0);
    frame[14 + 10] ^= 0xff;
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 0, 1));

    /* 4. IHL below 5 */
    len = selftest_ip(frame, peer, us, 1, icmp, 8, 0);
    frame[14] = 0x44;
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 0, 1));

    /* 5. total length beyond the frame */
    len = selftest_ip(frame, peer, us, 1, icmp, 8, 0);
    put_be16(frame + 14 + 2, 200);
    put_be16(frame + 14 + 10, 0);
    put_be16(frame + 14 + 10, inet_checksum(frame + 14, 20));
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 0, 1));

    /* 6. fragmented packet */
    len = selftest_ip(frame, peer, us, 1, icmp, 8, 0x2000);
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 1, 0));

    /* 7. packet for another host */
    len = selftest_ip(frame, peer, foreign, 1, icmp, 8, 0);
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 1, 0));

    /* 8. ICMP echo request is dropped */
    selftest_icmp(icmp, 8, 7, 1);
    len = selftest_ip(frame, peer, us, 1, icmp, 8, 0);
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 1, 0));

    /* 9. ICMP echo reply is accepted */
    selftest_icmp(icmp, 0, 7, 1);
    len = selftest_ip(frame, peer, us, 1, icmp, 8, 0);
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 0, 0));

    /* 10. UDP to a closed port is dropped */
    selftest_udp(udp, peer, us, 40000, 12345, (const uint8_t *)"hi", 2, 0);
    len = selftest_ip(frame, peer, us, 17, udp, 10, 0);
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 1, 0));

    /* 11. UDP to the port we wait on is accepted and parsed */
    net_wait_port = 5353;
    selftest_udp(udp, peer, us, 40000, 5353, (const uint8_t *)"hi", 2, 0);
    len = selftest_ip(frame, peer, us, 17, udp, 10, 0);
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    int allowed = selftest_expect(net_dispatch(), f0, b0, 0, 0);
    uint32_t sip = 0;
    uint16_t sport = 0, dport = 0;
    const uint8_t *payload = NULL;
    unsigned plen = 0;
    int parsed = net_parse_udp(frame, len, &sip, &sport, &dport, &payload, &plen);
    net_wait_port = 0;
    selftest_check(&passed, &failed,
                   allowed && parsed && sip == peer && sport == 40000 && dport == 5353 &&
                   plen == 2 && payload[0] == 'h' && payload[1] == 'i');

    /* 12. UDP checksum validation */
    selftest_udp(udp, peer, us, 40000, 5353, (const uint8_t *)"hi", 2, 0);
    int good_sum = udp_checksum_ok(frame + 14, udp, 10);
    selftest_udp(udp, peer, us, 40000, 5353, (const uint8_t *)"hi", 2, 1);
    len = selftest_ip(frame, peer, us, 17, udp, 10, 0);
    int bad_sum = udp_checksum_ok(frame + 14, udp, 10);
    selftest_check(&passed, &failed, good_sum && !bad_sum &&
                   !net_parse_udp(frame, len, &sip, &sport, &dport, &payload, &plen));

    /* 13. zero TTL */
    len = selftest_ip(frame, peer, us, 1, icmp, 8, 0);
    frame[14 + 8] = 0;
    put_be16(frame + 14 + 10, 0);
    put_be16(frame + 14 + 10, inet_checksum(frame + 14, 20));
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 0, 1));

    /* 14. unknown IP protocol */
    len = selftest_ip(frame, peer, us, 47, icmp, 8, 0);
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 1, 0));

    /* 15. UDP length below the header size */
    selftest_udp(udp, peer, us, 40000, 5353, (const uint8_t *)"hi", 2, 0);
    put_be16(udp + 4, 4);
    len = selftest_ip(frame, peer, us, 17, udp, 10, 0);
    selftest_frame(frame, len);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 0, 1));

    /* 16. truncated ARP */
    memset(frame, 0, 42);
    memcpy(frame, net_mac, 6);
    put_be16(frame + 12, 0x0806);
    selftest_frame(frame, 30);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 0, 1));

    /* 17. malformed ARP hardware type */
    memset(frame, 0, 42);
    memcpy(frame, net_mac, 6);
    put_be16(frame + 12, 0x0806);
    put_be16(frame + 14, 2);
    put_be16(frame + 16, 0x0800);
    frame[18] = 6;
    frame[19] = 4;
    put_be16(frame + 20, 1);
    selftest_frame(frame, 42);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 0, 1));

    /* 18. gratuitous ARP is ignored */
    memset(frame, 0, 42);
    memcpy(frame, net_mac, 6);
    put_be16(frame + 12, 0x0806);
    put_be16(frame + 14, 1);
    put_be16(frame + 16, 0x0800);
    frame[18] = 6;
    frame[19] = 4;
    put_be16(frame + 20, 1);
    memset(frame + 22, 0x33, 6);
    put_be32(frame + 28, 0xc0000201u);
    memset(frame + 32, 0x44, 6);
    put_be32(frame + 38, 0xc0000201u);
    selftest_frame(frame, 42);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 1, 0));

    /* 19. ARP request for us is answered without being counted as hostile */
    put_be32(frame + 38, net_ip);
    selftest_frame(frame, 42);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed,
                   net_dispatch() == 0 && net_filtered == f0 + (net_ip ? 0 : 1) && net_bad == b0);

    /* 20. unsolicited ARP reply is dropped */
    put_be16(frame + 20, 2);
    put_be32(frame + 28, 0xc0000202u);
    selftest_frame(frame, 42);
    f0 = net_filtered; b0 = net_bad;
    selftest_check(&passed, &failed, selftest_expect(net_dispatch(), f0, b0, 1, 0));

    /* 21. pseudo-random frames must not crash the filter */
    uint64_t state = security_random() | 1;
    unsigned fuzz = 256, fuzz_ok = 0;
    for (unsigned i = 0; i < fuzz; ++i) {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        unsigned length = (unsigned)(state % 128);
        for (unsigned j = 0; j < length; ++j) {
            state ^= state << 13; state ^= state >> 7; state ^= state << 17;
            frame[j] = (uint8_t)state;
        }
        if (i % 3 == 0 && length >= 14) put_be16(frame + 12, 0x0800);
        if (i % 5 == 0 && length >= 34) frame[14] = 0x45;
        selftest_frame(frame, length);
        uint32_t f1 = net_filtered, b1 = net_bad;
        int result = net_dispatch();
        if ((result == 0 || result == 1) && net_filtered >= f1 && net_bad >= b1) ++fuzz_ok;
    }
    selftest_check(&passed, &failed, fuzz_ok == fuzz);

    net_frame_len = 0;
    char line[96], *p = line;
    p = append(p, "Nettest: ");
    p = append_number(p, passed);
    p = append(p, " passed, ");
    p = append_number(p, failed);
    p = append(p, " failed, fuzz ");
    p = append_number(p, fuzz);
    p = append(p, " frames");
    *p = 0;
    show(line);
    serial_text("SEVER NATIVE: NETTEST passed=");
    serial_hex(passed);
    serial_text(" failed=");
    serial_hex(failed);
    serial_text(" fuzz=");
    serial_hex(fuzz);
    serial_text("\r\n");
}

void net_tcp_command(const char *args, void (*show)(const char *)) {
    char host[24], port_text[8], text[96];
    unsigned n = 0;
    while (*args == ' ') ++args;
    while (*args && *args != ' ' && n + 1 < sizeof(host)) host[n++] = *args++;
    host[n] = 0;
    while (*args == ' ') ++args;
    n = 0;
    while (*args && *args != ' ' && n + 1 < sizeof(port_text)) port_text[n++] = *args++;
    port_text[n] = 0;
    while (*args == ' ') ++args;
    n = 0;
    while (*args && n + 1 < sizeof(text)) text[n++] = *args++;
    text[n] = 0;
    uint32_t ip;
    unsigned port = 0;
    if (!parse_ip(host, &ip) || !port_text[0]) { show("Usage: tcp IP PORT TEXT"); return; }
    for (unsigned i = 0; port_text[i]; ++i) {
        if (port_text[i] < '0' || port_text[i] > '9') { show("Usage: tcp IP PORT TEXT"); return; }
        port = port * 10 + (unsigned)(port_text[i] - '0');
        if (port > 65535) { show("Bad port."); return; }
    }
    if (tcp_connect(ip, (uint16_t)port) != 0) {
        show("TCP connect failed.");
        serial_text("SEVER NATIVE: TCP connect=0x0\r\n");
        return;
    }
    if (n && tcp_write((const uint8_t *)text, n) != 0) {
        show("TCP send failed.");
        tcp_close();
        serial_text("SEVER NATIVE: TCP connect=0x1 send=0x0\r\n");
        return;
    }
    char reply[160];
    unsigned total = 0;
    while (total + 1 < sizeof(reply)) {
        int count = tcp_read((uint8_t *)reply + total, sizeof(reply) - 1 - total, 150);
        if (count <= 0) break;
        total += (unsigned)count;
    }
    reply[total] = 0;
    if (total) show(reply);
    tcp_close();
    serial_text("SEVER NATIVE: TCP connect=0x1 bytes=");
    serial_hex(total);
    serial_text("\r\n");
}

void net_https_command(const char *args, void (*show)(const char *)) {
    char ip_text[24], port_text[8], host[64], path[64];
    unsigned n = 0;
    while (*args == ' ') ++args;
    while (*args && *args != ' ' && n + 1 < sizeof(ip_text)) ip_text[n++] = *args++;
    ip_text[n] = 0;
    while (*args == ' ') ++args;
    n = 0;
    while (*args && *args != ' ' && n + 1 < sizeof(port_text)) port_text[n++] = *args++;
    port_text[n] = 0;
    while (*args == ' ') ++args;
    n = 0;
    while (*args && *args != ' ' && n + 1 < sizeof(host)) host[n++] = *args++;
    host[n] = 0;
    while (*args == ' ') ++args;
    n = 0;
    while (*args && *args != ' ' && n + 1 < sizeof(path)) path[n++] = *args++;
    path[n] = 0;
    uint32_t ip;
    unsigned port = 0;
    if (!parse_ip(ip_text, &ip) || !port_text[0] || !host[0]) {
        show("Usage: https IP PORT HOST PATH");
        return;
    }
    for (unsigned i = 0; port_text[i]; ++i) {
        if (port_text[i] < '0' || port_text[i] > '9') { show("Usage: https IP PORT HOST PATH"); return; }
        port = port * 10 + (unsigned)(port_text[i] - '0');
        if (port > 65535) { show("Bad port."); return; }
    }
    if (!path[0]) { path[0] = '/'; path[1] = 0; }
    if (tls_connect(ip, (uint16_t)port, host) != 0) {
        show("TLS handshake failed.");
        serial_text("SEVER NATIVE: TLS connect=0x0\r\n");
        return;
    }
    char request[256];
    unsigned length = 0;
    const char *parts[] = {"GET ", path, " HTTP/1.0\r\nHost: ", host, "\r\n\r\n"};
    for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        const char *s = parts[i];
        while (*s && length + 1 < sizeof(request)) request[length++] = *s++;
    }
    if (tls_write((const uint8_t *)request, length) != 0) {
        show("TLS send failed.");
        tls_close();
        serial_text("SEVER NATIVE: TLS connect=0x1 send=0x0\r\n");
        return;
    }
    char reply[512];
    unsigned total = 0;
    while (total + 1 < sizeof(reply)) {
        int count = tls_read((uint8_t *)reply + total, sizeof(reply) - 1 - total);
        if (count <= 0) break;
        total += (unsigned)count;
    }
    reply[total] = 0;
    for (unsigned i = 0; i < total; ++i) {
        if (reply[i] == '\r' || reply[i] == '\n') { reply[i] = 0; break; }
    }
    if (total) show(reply);
    tls_close();
    serial_text("SEVER NATIVE: TLS connect=0x1 bytes=");
    serial_hex(total);
    serial_text("\r\n");
}

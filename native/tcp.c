#include "platform.h"

/* Minimal TCP client: one connection at a time, in-order receive, one
   outstanding segment with retransmission on timeout. */

enum { TCP_CLOSED, TCP_SYN_SENT, TCP_ESTABLISHED, TCP_FIN_WAIT };
enum { TCP_RX_BYTES = 2048, TCP_MSS = 1460 };
enum { TCP_FIN = 1, TCP_SYN = 2, TCP_RST = 4, TCP_PSH = 8, TCP_ACK = 16 };

struct tcp_connection {
    int state;
    uint32_t remote_ip;
    uint16_t local_port, remote_port;
    uint32_t snd_una, snd_nxt, rcv_nxt;
    uint8_t rx[TCP_RX_BYTES];
    unsigned rx_len;
    int fin_received;
};
static struct tcp_connection tcp;

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t tcp_checksum(uint32_t src, uint32_t dst, const uint8_t *segment, unsigned length) {
    uint32_t sum = 0;
    sum += (src >> 16) & 0xffff; sum += src & 0xffff;
    sum += (dst >> 16) & 0xffff; sum += dst & 0xffff;
    sum += 6;
    sum += length;
    for (unsigned i = 0; i + 1 < length; i += 2) sum += (uint32_t)((segment[i] << 8) | segment[i + 1]);
    if (length & 1) sum += (uint32_t)(segment[length - 1] << 8);
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

static int tcp_send(uint8_t flags, uint32_t seq, uint32_t ack, const uint8_t *data, unsigned length) {
    uint8_t segment[20 + TCP_MSS];
    if (length > TCP_MSS) return 0;
    segment[0] = (uint8_t)(tcp.local_port >> 8); segment[1] = (uint8_t)tcp.local_port;
    segment[2] = (uint8_t)(tcp.remote_port >> 8); segment[3] = (uint8_t)tcp.remote_port;
    segment[4] = (uint8_t)(seq >> 24); segment[5] = (uint8_t)(seq >> 16);
    segment[6] = (uint8_t)(seq >> 8); segment[7] = (uint8_t)seq;
    segment[8] = (uint8_t)(ack >> 24); segment[9] = (uint8_t)(ack >> 16);
    segment[10] = (uint8_t)(ack >> 8); segment[11] = (uint8_t)ack;
    segment[12] = 0x50;
    segment[13] = flags;
    segment[14] = 0x20; segment[15] = 0x00;
    segment[16] = 0; segment[17] = 0;
    segment[18] = 0; segment[19] = 0;
    for (unsigned i = 0; i < length; ++i) segment[20 + i] = data[i];
    uint16_t sum = tcp_checksum(net_local_ip(), tcp.remote_ip, segment, 20 + length);
    segment[16] = (uint8_t)(sum >> 8); segment[17] = (uint8_t)sum;
    return net_ip_send(tcp.remote_ip, 6, segment, 20 + length);
}

int tcp_input(const uint8_t *ip, unsigned total) {
    unsigned ihl = (ip[0] & 15) * 4;
    if (total < ihl + 20) return 0;
    const uint8_t *segment = ip + ihl;
    unsigned length = total - ihl;
    unsigned offset = (segment[12] >> 4) * 4;
    if (offset < 20 || offset > length) return 0;
    if (tcp_checksum(read_be32(ip + 12), read_be32(ip + 16), segment, length) != 0) return 0;
    uint16_t sport = (uint16_t)((segment[0] << 8) | segment[1]);
    uint16_t dport = (uint16_t)((segment[2] << 8) | segment[3]);
    if (tcp.state == TCP_CLOSED || dport != tcp.local_port || sport != tcp.remote_port ||
        read_be32(ip + 12) != tcp.remote_ip) return 0;
    uint32_t seq = read_be32(segment + 4), ack = read_be32(segment + 8);
    uint8_t flags = segment[13];
    const uint8_t *payload = segment + offset;
    unsigned plen = length - offset;
    if (flags & TCP_RST) { tcp.state = TCP_CLOSED; return 1; }
    if (tcp.state == TCP_SYN_SENT) {
        if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK) && ack == tcp.snd_nxt) {
            tcp.snd_una = ack;
            tcp.rcv_nxt = seq + 1;
            tcp.state = TCP_ESTABLISHED;
            tcp_send(TCP_ACK, tcp.snd_nxt, tcp.rcv_nxt, NULL, 0);
        }
        return 1;
    }
    if (flags & TCP_ACK) {
        if ((int32_t)(ack - tcp.snd_una) > 0 && (int32_t)(ack - tcp.snd_nxt) <= 0) tcp.snd_una = ack;
    }
    if (tcp.state == TCP_ESTABLISHED) {
        if (plen && seq == tcp.rcv_nxt) {
            unsigned room = TCP_RX_BYTES - tcp.rx_len;
            unsigned take = plen < room ? plen : room;
            for (unsigned i = 0; i < take; ++i) tcp.rx[tcp.rx_len + i] = payload[i];
            tcp.rx_len += take;
            tcp.rcv_nxt += take;
            tcp_send(TCP_ACK, tcp.snd_nxt, tcp.rcv_nxt, NULL, 0);
        } else if (plen && (int32_t)(seq - tcp.rcv_nxt) < 0) {
            tcp_send(TCP_ACK, tcp.snd_nxt, tcp.rcv_nxt, NULL, 0);
        }
        if (flags & TCP_FIN) {
            tcp.rcv_nxt += 1;
            tcp.fin_received = 1;
            tcp_send(TCP_ACK, tcp.snd_nxt, tcp.rcv_nxt, NULL, 0);
        }
    } else if (tcp.state == TCP_FIN_WAIT) {
        if (flags & TCP_FIN) {
            tcp.rcv_nxt += 1;
            tcp.fin_received = 1;
            tcp_send(TCP_ACK, tcp.snd_nxt, tcp.rcv_nxt, NULL, 0);
        }
        if (tcp.fin_received && tcp.snd_una == tcp.snd_nxt) tcp.state = TCP_CLOSED;
    }
    return 1;
}

int tcp_connect(uint32_t ip, uint16_t port) {
    if (!net_link_up()) return -1;
    for (unsigned i = 0; i < sizeof(tcp); ++i) ((uint8_t *)&tcp)[i] = 0;
    tcp.remote_ip = ip;
    tcp.remote_port = port;
    tcp.local_port = (uint16_t)(49152 + (security_random() % 16384));
    uint32_t syn_seq = (uint32_t)security_random();
    tcp.snd_una = syn_seq;
    tcp.snd_nxt = syn_seq + 1;
    tcp.state = TCP_SYN_SENT;
    for (unsigned attempt = 0; attempt < 4 && tcp.state == TCP_SYN_SENT; ++attempt) {
        tcp_send(TCP_SYN, syn_seq, 0, NULL, 0);
        uint64_t deadline = timer_ticks() + 100;
        while (timer_ticks() < deadline && tcp.state == TCP_SYN_SENT)
            net_poll_packets(timer_ticks() + 1);
    }
    return tcp.state == TCP_ESTABLISHED ? 0 : -1;
}

int tcp_write(const uint8_t *data, unsigned length) {
    if (tcp.state != TCP_ESTABLISHED) return -1;
    unsigned sent = 0;
    while (sent < length) {
        unsigned chunk = length - sent;
        if (chunk > TCP_MSS) chunk = TCP_MSS;
        uint32_t seq = tcp.snd_nxt;
        tcp.snd_nxt += chunk;
        int acked = 0;
        for (unsigned attempt = 0; attempt < 4 && !acked; ++attempt) {
            if (!tcp_send(TCP_ACK | TCP_PSH, seq, tcp.rcv_nxt, data + sent, chunk)) return -1;
            uint64_t deadline = timer_ticks() + 100;
            while (timer_ticks() < deadline) {
                if ((int32_t)(tcp.snd_una - tcp.snd_nxt) >= 0) { acked = 1; break; }
                if (tcp.state != TCP_ESTABLISHED) return -1;
                net_poll_packets(timer_ticks() + 1);
            }
        }
        if (!acked) return -1;
        sent += chunk;
    }
    return 0;
}

int tcp_read(uint8_t *buffer, unsigned capacity, uint32_t timeout_ticks) {
    uint64_t deadline = timer_ticks() + timeout_ticks;
    while (tcp.rx_len == 0) {
        if (tcp.fin_received || tcp.state == TCP_CLOSED) return -1;
        if (timer_ticks() >= deadline) return 0;
        net_poll_packets(timer_ticks() + 1);
    }
    unsigned take = tcp.rx_len < capacity ? tcp.rx_len : capacity;
    for (unsigned i = 0; i < take; ++i) buffer[i] = tcp.rx[i];
    for (unsigned i = take; i < tcp.rx_len; ++i) tcp.rx[i - take] = tcp.rx[i];
    tcp.rx_len -= take;
    return (int)take;
}

void tcp_close(void) {
    if (tcp.state == TCP_ESTABLISHED) {
        uint32_t seq = tcp.snd_nxt;
        tcp.snd_nxt += 1;
        tcp.state = TCP_FIN_WAIT;
        for (unsigned attempt = 0; attempt < 3 && tcp.state != TCP_CLOSED; ++attempt) {
            tcp_send(TCP_FIN | TCP_ACK, seq, tcp.rcv_nxt, NULL, 0);
            uint64_t deadline = timer_ticks() + 60;
            while (timer_ticks() < deadline && tcp.state != TCP_CLOSED)
                net_poll_packets(timer_ticks() + 1);
        }
    }
    tcp.state = TCP_CLOSED;
}

int tcp_connected(void) { return tcp.state == TCP_ESTABLISHED; }

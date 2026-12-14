/*
 * EchOS — network stack.
 *
 * Layer 2/3/4 framing on top of the active Ethernet driver: Ethernet, ARP with a
 * cache and a pending queue, IPv4, ICMP echo, UDP, DHCP client and a DNS
 * query encoder/parser. TCP is limited to segment construction (checksum
 * correct) because there is no socket layer yet.
 *
 * Every checksum is computed byte-wise in network order, which removes the
 * endianness trap of summing host-order 16-bit words: the returned value is
 * the number that belongs in the wire field. net_self_test() checks this
 * against published vectors.
 */

#include <echos/net.h>
#include <echos/nic.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/pit.h>

const struct nic_driver *nic;

#define ARP_CACHE_SIZE 8
#define ARP_PENDING_MAX 8
#define NET_MAX_FRAME 1536

struct arp_entry {
    uint32_t ip; /* network order */
    uint8_t mac[ETH_ADDR_LEN];
    bool valid;
};

struct pending_frame {
    uint32_t dst_ip;
    uint16_t length;
    uint8_t data[NET_MAX_FRAME];
    bool used;
};

static struct net_config config;
static struct net_stats stats;
static struct arp_entry arp_cache[ARP_CACHE_SIZE];
static struct pending_frame pending[ARP_PENDING_MAX];
static uint16_t ip_id_counter;
static uint32_t dhcp_xid = 0x4543484f; /* "ECHO" */
static bool dhcp_bound;
static uint32_t dns_last_ip;
static uint16_t dns_last_id;

/* One outstanding ICMP echo, matched by id and sequence number. A ping is a
 * synchronous operation, so a single slot is enough and cannot be
 * mis-attributed. */
struct icmp_wait {
    bool active;
    bool done;
    uint16_t id;
    uint16_t seq;
    uint64_t started;
    uint32_t elapsed;
};
static struct icmp_wait icmp_wait;

/* Result mailbox for an in-flight DNS lookup. */
static bool dns_result_valid;
static uint32_t dns_result_ip;
static uint64_t dns_result_tick;
static uint16_t dns_expect_id;

/* Single UDP receive slot used by net_udp_exchange(). */
static bool udp_rx_active;
static bool udp_rx_ready;
static uint16_t udp_rx_port;
static uint8_t *udp_rx_buffer;
static uint64_t udp_rx_capacity;
static uint64_t udp_rx_length;

/* The single TCP connection the client tracks. */
static struct net_tcp_conn *tcp_active;

/* ---- helpers ---------------------------------------------------------- */

static uint64_t kstrlen(const char *s) {
    uint64_t n = 0;
    while (s[n] != '\0') n++;
    return n;
}

static void kcopy(void *dst, const void *src, uint64_t n) {
    uint8_t *d = dst;
    const uint8_t *s = src;
    for (uint64_t i = 0; i < n; i++) d[i] = s[i];
}

static void kzero(void *dst, uint64_t n) {
    uint8_t *d = dst;
    for (uint64_t i = 0; i < n; i++) d[i] = 0;
}

static bool is_broadcast(uint32_t ip) {
    return ip == 0xFFFFFFFFu;
}

static bool is_multicast(uint32_t ip) {
    /* 224.0.0.0/4, first byte 0xE0..0xEF, kept in network order. */
    return (ip & net_htonl(0xF0000000u)) == net_htonl(0xE0000000u);
}

/* ---- checksums -------------------------------------------------------- */

uint16_t net_checksum(const void *data, uint64_t length) {
    const uint8_t *bytes = data;
    uint32_t sum = 0;

    for (uint64_t i = 0; i + 1 < length; i += 2) {
        sum += ((uint32_t)bytes[i] << 8) | bytes[i + 1];
    }
    if ((length & 1u) != 0) {
        sum += (uint32_t)bytes[length - 1] << 8;
    }
    while ((sum >> 16) != 0) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    /*
     * The result is byte-swapped on purpose. Every caller stores it into a
     * uint16_t field of a packed protocol header, and the CPU writes those
     * little-endian; returning net_htons() here is what makes the two bytes
     * land on the wire in the order the checksum requires. Returning the raw
     * host-order sum put every IP/UDP/ICMP/TCP checksum on the wire reversed,
     * which the peer quietly drops -- QEMU's slirp discarded the DHCP
     * DISCOVER for exactly this reason.
     */
    return net_htons((uint16_t)(~sum & 0xFFFFu));
}

uint16_t net_checksum_pseudo(uint32_t src_ip, uint32_t dst_ip, uint8_t protocol,
                             uint16_t l4_length, const void *l4, uint64_t length) {
    uint8_t pseudo[12];
    pseudo[0] = (uint8_t)(src_ip >> 24);
    pseudo[1] = (uint8_t)(src_ip >> 16);
    pseudo[2] = (uint8_t)(src_ip >> 8);
    pseudo[3] = (uint8_t)(src_ip);
    pseudo[4] = (uint8_t)(dst_ip >> 24);
    pseudo[5] = (uint8_t)(dst_ip >> 16);
    pseudo[6] = (uint8_t)(dst_ip >> 8);
    pseudo[7] = (uint8_t)(dst_ip);
    pseudo[8] = 0;
    pseudo[9] = protocol;
    pseudo[10] = (uint8_t)(l4_length >> 8);
    pseudo[11] = (uint8_t)(l4_length);

    uint32_t sum = 0;
    const uint8_t *bytes = pseudo;
    for (int i = 0; i < 12; i += 2) {
        sum += ((uint32_t)bytes[i] << 8) | bytes[i + 1];
    }
    bytes = l4;
    for (uint64_t i = 0; i + 1 < length; i += 2) {
        sum += ((uint32_t)bytes[i] << 8) | bytes[i + 1];
    }
    if ((length & 1u) != 0) {
        sum += (uint32_t)bytes[length - 1] << 8;
    }
    while ((sum >> 16) != 0) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    /* Byte-swapped for the same reason as net_checksum(). */
    return net_htons((uint16_t)(~sum & 0xFFFFu));
}

/* ---- ARP -------------------------------------------------------------- */

void net_arp_clear(void) {
    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        arp_cache[i].valid = false;
    }
}

void net_arp_insert(uint32_t ip, const uint8_t *mac) {
    if (mac == NULL || ip == 0) return;

    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip) {
            kcopy(arp_cache[i].mac, mac, ETH_ADDR_LEN);
            return;
        }
    }
    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (!arp_cache[i].valid) {
            arp_cache[i].ip = ip;
            kcopy(arp_cache[i].mac, mac, ETH_ADDR_LEN);
            arp_cache[i].valid = true;
            return;
        }
    }
    /* Cache full: replace the first entry (no ageing yet). */
    arp_cache[0].ip = ip;
    kcopy(arp_cache[0].mac, mac, ETH_ADDR_LEN);
    arp_cache[0].valid = true;
}

bool net_arp_lookup(uint32_t ip, uint8_t *mac_out) {
    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip) {
            if (mac_out != NULL) {
                kcopy(mac_out, arp_cache[i].mac, ETH_ADDR_LEN);
            }
            stats.arp_cache_hits++;
            return true;
        }
    }
    return false;
}

static int net_send_frame_type(const uint8_t *dst_mac, uint16_t ether_type,
                               const uint8_t *payload, uint16_t length) {
    if (!nic || length > NET_MAX_FRAME - ETH_HEADER_SIZE) {
        stats.tx_dropped++;
        return -1;
    }

    uint8_t frame[NET_MAX_FRAME];
    struct eth_header *eth = (struct eth_header *)frame;
    kcopy(eth->dst, dst_mac, ETH_ADDR_LEN);
    kcopy(eth->src, config.mac, ETH_ADDR_LEN);
    eth->type = net_htons(ether_type);
    kcopy(frame + ETH_HEADER_SIZE, payload, length);

    int sent = nic->send(frame, (uint64_t)ETH_HEADER_SIZE + length);
    if (sent < 0) {
        stats.tx_dropped++;
        return -1;
    }
    stats.tx_packets++;
    return sent;
}

void net_arp_request(uint32_t ip) {
    struct arp_packet request;
    kzero(&request, sizeof(request));
    request.hw_type = net_htons(ARP_HW_ETH);
    request.proto_type = net_htons(ARP_PROTO_IPV4);
    request.hw_len = ETH_ADDR_LEN;
    request.proto_len = 4;
    request.op = net_htons(ARP_OP_REQUEST);
    kcopy(request.sender_mac, config.mac, ETH_ADDR_LEN);
    /* Addresses are kept in host order everywhere above layer 2; the wire
     * fields are big-endian, so they are converted on the way in and out. */
    request.sender_ip = net_htonl(config.ip);
    /* target mac stays zero, target ip is the address we want. */
    request.target_ip = net_htonl(ip);

    uint8_t broadcast[ETH_ADDR_LEN] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (net_send_frame_type(broadcast, ETH_TYPE_ARP, (const uint8_t *)&request,
                            sizeof(request)) >= 0) {
        stats.arp_requests_sent++;
    }
}

/* ---- transmit path ---------------------------------------------------- */

bool net_next_hop(uint32_t dst_ip, uint32_t *next_hop) {
    if (!config.configured) return false;

    if (is_broadcast(dst_ip) || is_multicast(dst_ip)) {
        *next_hop = dst_ip;
        return true;
    }
    if ((dst_ip & config.netmask) == (config.ip & config.netmask)) {
        *next_hop = dst_ip; /* on-link */
        return true;
    }
    if (config.gateway == 0) return false;
    *next_hop = config.gateway;
    return true;
}

static bool queue_pending(uint32_t next_hop, const uint8_t *payload,
                          uint16_t length) {
    for (int i = 0; i < ARP_PENDING_MAX; i++) {
        if (!pending[i].used) {
            pending[i].used = true;
            pending[i].dst_ip = next_hop;
            pending[i].length = length;
            kcopy(pending[i].data, payload, length);
            return true;
        }
    }
    stats.arp_pending_drops++;
    return false;
}

static void flush_pending(uint32_t ip) {
    uint8_t mac[ETH_ADDR_LEN];
    if (!net_arp_lookup(ip, mac)) return;

    for (int i = 0; i < ARP_PENDING_MAX; i++) {
        if (pending[i].used && pending[i].dst_ip == ip) {
            struct eth_header *eth = (struct eth_header *)pending[i].data;
            uint16_t type = net_ntohs(eth->type);
            net_send_frame_type(mac, type, pending[i].data + ETH_HEADER_SIZE,
                                (uint16_t)(pending[i].length - ETH_HEADER_SIZE));
            pending[i].used = false;
        }
    }
}

/* Send an L3 payload (IP packet) to dst_ip, resolving the next hop first. */
static int net_send_l3(uint32_t dst_ip, const uint8_t *ip_packet, uint16_t length) {
    if (!config.configured) return -1;

    uint8_t frame[NET_MAX_FRAME];
    struct eth_header *eth = (struct eth_header *)frame;
    eth->type = net_htons(ETH_TYPE_IPV4);
    kcopy(eth->src, config.mac, ETH_ADDR_LEN);
    kcopy(frame + ETH_HEADER_SIZE, ip_packet, length);
    uint16_t frame_len = (uint16_t)(ETH_HEADER_SIZE + length);

    if (is_broadcast(dst_ip) || is_multicast(dst_ip)) {
        uint8_t broadcast[ETH_ADDR_LEN] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        kcopy(eth->dst, broadcast, ETH_ADDR_LEN);
        if (nic->send(frame, frame_len) < 0) {
            stats.tx_dropped++;
            return -1;
        }
        stats.tx_packets++;
        return (int)length;
    }

    uint32_t next_hop;
    if (!net_next_hop(dst_ip, &next_hop)) {
        stats.tx_dropped++;
        return -1;
    }

    uint8_t mac[ETH_ADDR_LEN];
    if (!net_arp_lookup(next_hop, mac)) {
        /* Queue the frame (with a placeholder destination) and ask for the MAC.
         * The destination is filled in when the reply arrives. */
        if (queue_pending(next_hop, frame, frame_len)) {
            net_arp_request(next_hop);
            return 0; /* queued, not yet on the wire */
        }
        return -1;
    }

    kcopy(eth->dst, mac, ETH_ADDR_LEN);
    if (nic->send(frame, frame_len) < 0) {
        stats.tx_dropped++;
        return -1;
    }
    stats.tx_packets++;
    return (int)length;
}

/* ---- IPv4 framing ----------------------------------------------------- */

static uint16_t ip_build(uint8_t *packet, uint32_t dst_ip, uint8_t protocol,
                         const uint8_t *payload, uint16_t payload_len) {
    struct ip_header *ip = (struct ip_header *)packet;
    ip->version_ihl = 0x45;
    ip->tos = 0;
    ip->total_len = net_htons((uint16_t)(IP_HEADER_SIZE + payload_len));
    ip->id = net_htons(++ip_id_counter);
    ip->flags_frag = 0;
    ip->ttl = 64;
    ip->protocol = protocol;
    ip->checksum = 0;
    ip->src_ip = net_htonl(config.ip);
    ip->dst_ip = net_htonl(dst_ip);
    ip->checksum = net_checksum(ip, IP_HEADER_SIZE);
    kcopy(packet + IP_HEADER_SIZE, payload, payload_len);
    return (uint16_t)(IP_HEADER_SIZE + payload_len);
}

int net_send_icmp_echo(uint32_t dst_ip, uint16_t id, uint16_t seq) {
    if (!config.configured) return -1;

    uint8_t payload[8];
    struct icmp_header *icmp = (struct icmp_header *)payload;
    icmp->type = ICMP_ECHO_REQUEST;
    icmp->code = 0;
    icmp->checksum = 0;
    icmp->id = net_htons(id);
    icmp->seq = net_htons(seq);
    icmp->checksum = net_checksum(icmp, sizeof(payload));

    uint8_t packet[IP_HEADER_SIZE + sizeof(payload)];
    uint16_t len = ip_build(packet, dst_ip, IP_PROTO_ICMP, payload,
                            (uint16_t)sizeof(payload));
    return net_send_l3(dst_ip, packet, len);
}

int net_send_udp(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port,
                 const void *data, uint64_t length) {
    if (!config.configured) return -1;
    if (length > IP_MAX_PAYLOAD - UDP_HEADER_SIZE) return -1;

    uint16_t udp_len = (uint16_t)(UDP_HEADER_SIZE + length);
    uint8_t segment[IP_MAX_PAYLOAD];
    struct udp_header *udp = (struct udp_header *)segment;
    udp->src_port = net_htons(src_port);
    udp->dst_port = net_htons(dst_port);
    udp->length = net_htons(udp_len);
    udp->checksum = 0;
    kcopy(segment + UDP_HEADER_SIZE, data, length);

    uint16_t sum = net_checksum_pseudo(config.ip, dst_ip, IP_PROTO_UDP, udp_len,
                                       segment, udp_len);
    udp->checksum = (sum == 0) ? 0xFFFF : sum; /* 0 means "not computed" */

    uint8_t packet[IP_HEADER_SIZE + IP_MAX_PAYLOAD];
    uint16_t len = ip_build(packet, dst_ip, IP_PROTO_UDP, segment, udp_len);
    return net_send_l3(dst_ip, packet, len);
}

int net_send_tcp_syn(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port) {
    if (!config.configured) return -1;

    uint8_t segment[TCP_HEADER_SIZE];
    kzero(segment, sizeof(segment));
    struct tcp_header *tcp = (struct tcp_header *)segment;
    tcp->src_port = net_htons(src_port);
    tcp->dst_port = net_htons(dst_port);
    tcp->seq_num = net_htonl((uint32_t)(ip_id_counter * 2654435761u + 1));
    tcp->ack_num = 0;
    tcp->data_offset = (uint8_t)((TCP_HEADER_SIZE / 4) << 4);
    tcp->flags = TCP_FLAG_SYN;
    tcp->window = net_htons(65535);
    tcp->checksum = 0;
    tcp->urgent = 0;
    tcp->checksum = net_checksum_pseudo(config.ip, dst_ip, IP_PROTO_TCP,
                                        TCP_HEADER_SIZE, segment,
                                        TCP_HEADER_SIZE);

    uint8_t packet[IP_HEADER_SIZE + TCP_HEADER_SIZE];
    uint16_t len = ip_build(packet, dst_ip, IP_PROTO_TCP, segment, TCP_HEADER_SIZE);
    return net_send_l3(dst_ip, packet, len);
}

/* ---- DHCP ------------------------------------------------------------- */

#define BOOTP_FIXED 236
#define DHCP_MAGIC 0x63825363u

static uint8_t *dhcp_put_u8(uint8_t *p, uint8_t v) { *p++ = v; return p; }
static uint8_t *dhcp_put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
    return p + 4;
}

static void dhcp_build(uint8_t *msg, uint8_t type, uint32_t requested,
                       uint32_t server) {
    kzero(msg, BOOTP_FIXED + 64);
    msg[0] = 1; /* BOOTREQUEST */
    msg[1] = 1; /* Ethernet */
    msg[2] = ETH_ADDR_LEN;
    msg[4] = (uint8_t)(dhcp_xid >> 24);
    msg[5] = (uint8_t)(dhcp_xid >> 16);
    msg[6] = (uint8_t)(dhcp_xid >> 8);
    msg[7] = (uint8_t)dhcp_xid;
    msg[10] = 0x80; /* broadcast flag */
    kcopy(msg + 28, config.mac, ETH_ADDR_LEN);

    uint8_t *p = msg + BOOTP_FIXED;
    *p++ = 0x63; *p++ = 0x82; *p++ = 0x53; *p++ = 0x63;
    p = dhcp_put_u8(p, 53); p = dhcp_put_u8(p, 1); p = dhcp_put_u8(p, type);
    if (type == 3 && requested != 0) {
        p = dhcp_put_u8(p, 50); p = dhcp_put_u8(p, 4); p = dhcp_put_u32(p, requested);
        p = dhcp_put_u8(p, 54); p = dhcp_put_u8(p, 4); p = dhcp_put_u32(p, server);
    }
    p = dhcp_put_u8(p, 55); p = dhcp_put_u8(p, 3);
    p = dhcp_put_u8(p, 1); p = dhcp_put_u8(p, 3); p = dhcp_put_u8(p, 6);
    *p++ = 255;
}

bool net_dhcp_start(void) {
    if (!nic) return false;
    uint8_t msg[BOOTP_FIXED + 64];
    dhcp_build(msg, 1 /* DISCOVER */, 0, 0);
    /* Source 0.0.0.0: build the UDP/IP by hand because net_send_udp() uses the
     * configured address, which does not exist yet. */
    uint8_t packet[IP_HEADER_SIZE + IP_MAX_PAYLOAD];
    struct ip_header *ip = (struct ip_header *)packet;
    ip->version_ihl = 0x45;
    ip->tos = 0;
    ip->total_len = net_htons((uint16_t)(IP_HEADER_SIZE + UDP_HEADER_SIZE +
                                         sizeof(msg)));
    ip->id = net_htons(++ip_id_counter);
    ip->flags_frag = 0;
    ip->ttl = 64;
    ip->protocol = IP_PROTO_UDP;
    ip->checksum = 0;
    ip->src_ip = 0;
    ip->dst_ip = 0xFFFFFFFFu;
    ip->checksum = net_checksum(ip, IP_HEADER_SIZE);

    struct udp_header *udp = (struct udp_header *)(packet + IP_HEADER_SIZE);
    udp->src_port = net_htons(NET_PORT_DHCP_CLIENT);
    udp->dst_port = net_htons(NET_PORT_DHCP_SERVER);
    udp->length = net_htons((uint16_t)(UDP_HEADER_SIZE + sizeof(msg)));
    udp->checksum = 0;
    kcopy(packet + IP_HEADER_SIZE + UDP_HEADER_SIZE, msg, sizeof(msg));

    uint8_t frame[NET_MAX_FRAME];
    struct eth_header *eth = (struct eth_header *)frame;
    uint8_t broadcast[ETH_ADDR_LEN] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    kcopy(eth->dst, broadcast, ETH_ADDR_LEN);
    kcopy(eth->src, config.mac, ETH_ADDR_LEN);
    eth->type = net_htons(ETH_TYPE_IPV4);
    uint16_t ip_len = (uint16_t)(IP_HEADER_SIZE + UDP_HEADER_SIZE + sizeof(msg));
    kcopy(frame + ETH_HEADER_SIZE, packet, ip_len);

    if (nic->send(frame, (uint64_t)ETH_HEADER_SIZE + ip_len) < 0) {
        stats.tx_dropped++;
        return false;
    }
    stats.tx_packets++;
    return true;
}

bool net_dhcp_parse(const uint8_t *payload, uint16_t length, struct dhcp_lease *out) {
    if (payload == NULL || out == NULL || length < BOOTP_FIXED + 4) return false;
    if (payload[0] != 2) return false; /* BOOTREPLY */

    uint32_t magic = ((uint32_t)payload[236] << 24) | ((uint32_t)payload[237] << 16) |
                     ((uint32_t)payload[238] << 8) | payload[239];
    if (magic != DHCP_MAGIC) return false;

    kzero(out, sizeof(*out));
    out->yiaddr = ((uint32_t)payload[16] << 24) | ((uint32_t)payload[17] << 16) |
                  ((uint32_t)payload[18] << 8) | payload[19];
    out->dns = 0;
    out->router = 0;
    out->netmask = 0;
    out->server_id = 0;
    out->message_type = 0;
    out->lease_seconds = 0;

    uint16_t i = 240;
    while (i < length) {
        uint8_t code = payload[i++];
        if (code == 255) break;
        if (code == 0) continue;
        if (i >= length) return false;
        uint8_t len = payload[i++];
        if ((uint16_t)(i + len) > length) return false;

        const uint8_t *value = payload + i;
        if (code == 53 && len >= 1) out->message_type = value[0];
        if (code == 54 && len >= 4) {
            out->server_id = ((uint32_t)value[0] << 24) | ((uint32_t)value[1] << 16) |
                             ((uint32_t)value[2] << 8) | value[3];
        }
        if (code == 1 && len >= 4) {
            out->netmask = ((uint32_t)value[0] << 24) | ((uint32_t)value[1] << 16) |
                           ((uint32_t)value[2] << 8) | value[3];
        }
        if (code == 3 && len >= 4) {
            out->router = ((uint32_t)value[0] << 24) | ((uint32_t)value[1] << 16) |
                          ((uint32_t)value[2] << 8) | value[3];
        }
        if (code == 6 && len >= 4) {
            out->dns = ((uint32_t)value[0] << 24) | ((uint32_t)value[1] << 16) |
                       ((uint32_t)value[2] << 8) | value[3];
        }
        if (code == 51 && len >= 4) {
            out->lease_seconds = ((uint32_t)value[0] << 24) |
                                 ((uint32_t)value[1] << 16) |
                                 ((uint32_t)value[2] << 8) | value[3];
        }
        i = (uint16_t)(i + len);
    }
    return true;
}

bool net_dhcp_bound(void) {
    return dhcp_bound;
}

static void dhcp_handle(const uint8_t *payload, uint16_t length) {
    struct dhcp_lease lease;
    if (!net_dhcp_parse(payload, length, &lease)) return;

    if (lease.message_type == 2) { /* OFFER */
        stats.dhcp_offers++;
        uint8_t msg[BOOTP_FIXED + 64];
        dhcp_build(msg, 3 /* REQUEST */, lease.yiaddr, lease.server_id);
        /* Requests go out the same broadcast path as the discover. */
        uint8_t packet[IP_HEADER_SIZE + IP_MAX_PAYLOAD];
        struct ip_header *ip = (struct ip_header *)packet;
        ip->version_ihl = 0x45;
        ip->tos = 0;
        ip->total_len = net_htons((uint16_t)(IP_HEADER_SIZE + UDP_HEADER_SIZE +
                                             sizeof(msg)));
        ip->id = net_htons(++ip_id_counter);
        ip->flags_frag = 0;
        ip->ttl = 64;
        ip->protocol = IP_PROTO_UDP;
        ip->checksum = 0;
        ip->src_ip = 0;
        ip->dst_ip = 0xFFFFFFFFu;
        ip->checksum = net_checksum(ip, IP_HEADER_SIZE);

        struct udp_header *udp = (struct udp_header *)(packet + IP_HEADER_SIZE);
        udp->src_port = net_htons(NET_PORT_DHCP_CLIENT);
        udp->dst_port = net_htons(NET_PORT_DHCP_SERVER);
        udp->length = net_htons((uint16_t)(UDP_HEADER_SIZE + sizeof(msg)));
        udp->checksum = 0;
        kcopy(packet + IP_HEADER_SIZE + UDP_HEADER_SIZE, msg, sizeof(msg));

        uint8_t frame[NET_MAX_FRAME];
        struct eth_header *eth = (struct eth_header *)frame;
        uint8_t broadcast[ETH_ADDR_LEN] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        kcopy(eth->dst, broadcast, ETH_ADDR_LEN);
        kcopy(eth->src, config.mac, ETH_ADDR_LEN);
        eth->type = net_htons(ETH_TYPE_IPV4);
        uint16_t ip_len = (uint16_t)(IP_HEADER_SIZE + UDP_HEADER_SIZE + sizeof(msg));
        kcopy(frame + ETH_HEADER_SIZE, packet, ip_len);
        if (nic->send(frame, (uint64_t)ETH_HEADER_SIZE + ip_len) >= 0) {
            stats.tx_packets++;
        } else {
            stats.tx_dropped++;
        }
    } else if (lease.message_type == 5) { /* ACK */
        stats.dhcp_acks++;
        config.ip = lease.yiaddr;
        config.netmask = lease.netmask != 0 ? lease.netmask
                                           : net_htonl(0xFFFFFF00u);
        config.gateway = lease.router;
        config.dns = lease.dns;
        config.configured = (config.ip != 0);
        dhcp_bound = config.configured;
        net_arp_clear();

        char ipbuf[16], maskbuf[16], gwsbuf[16];
        ip_format(config.ip, ipbuf);
        ip_format(config.netmask, maskbuf);
        ip_format(config.gateway, gwsbuf);
        kprintf("DHCP        : bound %s/%s via %s\n", ipbuf, maskbuf, gwsbuf);
    }
}

/* ---- DNS -------------------------------------------------------------- */

bool net_dns_encode(const char *name, uint16_t id, uint8_t *out, uint16_t max,
                    uint16_t *out_length) {
    if (name == NULL || out == NULL || out_length == NULL) return false;
    uint64_t name_len = kstrlen(name);
    if (name_len == 0 || name_len > 253) return false;

    uint16_t pos = 0;
    if (max < 12 + 4 + 1) return false;
    out[pos++] = (uint8_t)(id >> 8);
    out[pos++] = (uint8_t)id;
    out[pos++] = 0x01; /* recursion desired */
    out[pos++] = 0x00;
    out[pos++] = 0; out[pos++] = 1; /* QDCOUNT */
    out[pos++] = 0; out[pos++] = 0;
    out[pos++] = 0; out[pos++] = 0;
    out[pos++] = 0; out[pos++] = 0;

    uint16_t label_start = pos++;
    uint16_t label_len = 0;
    for (uint64_t i = 0; i <= name_len; i++) {
        char c = (i == name_len) ? '.' : name[i];
        if (c == '.') {
            if (label_len == 0) return false;
            if (label_len > 63) return false;
            out[label_start] = (uint8_t)label_len;
            if (pos + 1 + 4 > max) return false;
            label_start = pos++;
            label_len = 0;
        } else {
            if (pos + 1 > max) return false;
            out[pos++] = (uint8_t)c;
            label_len++;
        }
    }
    /* The reserved byte becomes the terminating root label. */
    out[label_start] = 0;
    if (pos + 4 > max) return false;
    out[pos++] = 0; out[pos++] = 1; /* QTYPE A */
    out[pos++] = 0; out[pos++] = 1; /* QCLASS IN */
    *out_length = pos;
    return true;
}

/* Skip a (possibly compressed) domain name; returns the offset after it. */
static bool dns_skip_name(const uint8_t *msg, uint16_t length, uint16_t *offset) {
    uint16_t pos = *offset;
    while (pos < length) {
        uint8_t b = msg[pos];
        if (b == 0) { pos++; *offset = pos; return true; }
        if ((b & 0xC0) == 0xC0) {
            if (pos + 1 >= length) return false;
            pos += 2;
            *offset = pos;
            return true;
        }
        if ((b & 0xC0) != 0) return false;
        pos = (uint16_t)(pos + 1 + b);
    }
    return false;
}

bool net_dns_parse_a(const uint8_t *msg, uint16_t length, uint16_t id,
                     uint32_t *out_ip) {
    if (msg == NULL || out_ip == NULL || length < 12) return false;
    uint16_t msg_id = (uint16_t)((msg[0] << 8) | msg[1]);
    if (msg_id != id) return false;
    if ((msg[2] & 0x80) == 0) return false; /* not a response */
    uint16_t rcode = msg[3] & 0x0F;
    if (rcode != 0) return false;
    uint16_t qd = (uint16_t)((msg[4] << 8) | msg[5]);
    uint16_t an = (uint16_t)((msg[6] << 8) | msg[7]);

    uint16_t pos = 12;
    for (uint16_t i = 0; i < qd; i++) {
        if (!dns_skip_name(msg, length, &pos)) return false;
        if (pos + 4 > length) return false;
        pos = (uint16_t)(pos + 4);
    }
    for (uint16_t i = 0; i < an; i++) {
        if (!dns_skip_name(msg, length, &pos)) return false;
        if (pos + 10 > length) return false;
        uint16_t rtype = (uint16_t)((msg[pos] << 8) | msg[pos + 1]);
        uint16_t rdlen = (uint16_t)((msg[pos + 8] << 8) | msg[pos + 9]);
        pos = (uint16_t)(pos + 10);
        if (pos + rdlen > length) return false;
        if (rtype == 1 && rdlen == 4) {
            *out_ip = ((uint32_t)msg[pos] << 24) | ((uint32_t)msg[pos + 1] << 16) |
                      ((uint32_t)msg[pos + 2] << 8) | msg[pos + 3];
            dns_last_ip = *out_ip;
            dns_last_id = id;
            stats.dns_answers++;
            return true;
        }
        pos = (uint16_t)(pos + rdlen);
    }
    return false;
}

bool net_dns_query(const char *name, uint16_t id) {
    if (!config.configured || config.dns == 0) return false;
    uint8_t query[256];
    uint16_t qlen = 0;
    if (!net_dns_encode(name, id, query, sizeof(query), &qlen)) return false;
    return net_send_udp(config.dns, NET_PORT_DNS, 53000, query, qlen) >= 0;
}

/* ---- receive path ----------------------------------------------------- */

static void handle_arp(const uint8_t *frame, uint64_t length) {
    if (length < ETH_HEADER_SIZE + ARP_PACKET_SIZE) return;
    const struct eth_header *eth = (const struct eth_header *)frame;
    const struct arp_packet *arp =
        (const struct arp_packet *)(frame + ETH_HEADER_SIZE);

    if (net_ntohs(arp->hw_type) != ARP_HW_ETH ||
        net_ntohs(arp->proto_type) != ARP_PROTO_IPV4) {
        return;
    }

    uint16_t op = net_ntohs(arp->op);
    uint32_t sender_ip = net_ntohl(arp->sender_ip);
    if (op == ARP_OP_REPLY) {
        net_arp_insert(sender_ip, arp->sender_mac);
        flush_pending(sender_ip);
        return;
    }
    if (op != ARP_OP_REQUEST) return;

    /* Someone asks for our address: answer to their MAC directly. */
    if (net_ntohl(arp->target_ip) != config.ip || !config.configured) return;

    struct arp_packet reply;
    kzero(&reply, sizeof(reply));
    reply.hw_type = net_htons(ARP_HW_ETH);
    reply.proto_type = net_htons(ARP_PROTO_IPV4);
    reply.hw_len = ETH_ADDR_LEN;
    reply.proto_len = 4;
    reply.op = net_htons(ARP_OP_REPLY);
    kcopy(reply.sender_mac, config.mac, ETH_ADDR_LEN);
    reply.sender_ip = net_htonl(config.ip);
    kcopy(reply.target_mac, arp->sender_mac, ETH_ADDR_LEN);
    reply.target_ip = arp->sender_ip; /* already in wire order */

    if (net_send_frame_type(arp->sender_mac, ETH_TYPE_ARP,
                            (const uint8_t *)&reply, sizeof(reply)) >= 0) {
        stats.arp_replies_sent++;
        net_arp_insert(sender_ip, arp->sender_mac);
    }
    (void)eth;
}

static void handle_icmp(const uint8_t *frame, uint64_t length, uint32_t src_ip,
                        uint32_t dst_ip, const struct ip_header *ip,
                        uint64_t ihl) {
    if (length < ETH_HEADER_SIZE + ihl + 8) return;
    const struct eth_header *eth = (const struct eth_header *)frame;
    const struct icmp_header *req =
        (const struct icmp_header *)(frame + ETH_HEADER_SIZE + ihl);
    uint16_t total = net_ntohs(ip->total_len);
    if (total < ihl + 8) return;
    uint16_t icmp_len = (uint16_t)(total - ihl);
    if (ETH_HEADER_SIZE + ihl + icmp_len > length) return;

    /* A reply is only trusted when its own checksum validates. */
    if (net_checksum(req, icmp_len) != 0) {
        stats.checksum_errors++;
        return;
    }

    if (req->type == ICMP_ECHO_REQUEST) {
        uint8_t reply[IP_MAX_PAYLOAD];
        if (icmp_len > sizeof(reply)) return;
        kcopy(reply, req, icmp_len);
        struct icmp_header *out = (struct icmp_header *)reply;
        out->type = ICMP_ECHO_REPLY;
        out->code = 0;
        out->checksum = 0;
        out->checksum = net_checksum(reply, icmp_len);

        uint8_t packet[IP_HEADER_SIZE + IP_MAX_PAYLOAD];
        struct ip_header *rip = (struct ip_header *)packet;
        rip->version_ihl = 0x45;
        rip->tos = 0;
        rip->total_len = net_htons((uint16_t)(IP_HEADER_SIZE + icmp_len));
        rip->id = net_htons(++ip_id_counter);
        rip->flags_frag = 0;
        rip->ttl = 64;
        rip->protocol = IP_PROTO_ICMP;
        rip->checksum = 0;
        rip->src_ip = net_htonl(config.ip);
        rip->dst_ip = net_htonl(src_ip);
        rip->checksum = net_checksum(rip, IP_HEADER_SIZE);
        kcopy(packet + IP_HEADER_SIZE, reply, icmp_len);

        if (net_send_frame_type(eth->src, ETH_TYPE_IPV4, packet,
                                (uint16_t)(IP_HEADER_SIZE + icmp_len)) >= 0) {
            stats.icmp_echo_replies++;
        }
        (void)dst_ip;
    } else if (req->type == ICMP_ECHO_REPLY) {
        stats.icmp_echo_received++;
        uint16_t id = net_ntohs(req->id);
        uint16_t seq = net_ntohs(req->seq);
        if (icmp_wait.active && id == icmp_wait.id && seq == icmp_wait.seq) {
            uint64_t now = timer_ticks();
            icmp_wait.elapsed = (uint32_t)(now - icmp_wait.started);
            icmp_wait.done = true;
            icmp_wait.active = false;
        }
    }
}

static void handle_udp(const uint8_t *frame, uint64_t length, uint32_t src_ip,
                       const struct ip_header *ip, uint64_t ihl) {
    if (length < ETH_HEADER_SIZE + ihl + UDP_HEADER_SIZE) return;
    const struct udp_header *udp =
        (const struct udp_header *)(frame + ETH_HEADER_SIZE + ihl);
    uint16_t udp_len = net_ntohs(udp->length);
    if (udp_len < UDP_HEADER_SIZE) return;
    if (ETH_HEADER_SIZE + ihl + udp_len > length) return;
    uint16_t data_len = (uint16_t)(udp_len - UDP_HEADER_SIZE);
    const uint8_t *data = frame + ETH_HEADER_SIZE + ihl + UDP_HEADER_SIZE;
    uint16_t dst_port = net_ntohs(udp->dst_port);
    uint16_t src_port = net_ntohs(udp->src_port);
    stats.udp_received++;

    /* Hand the datagram to a waiting net_udp_exchange(), if the port matches. */
    if (udp_rx_active && dst_port == udp_rx_port) {
        uint64_t take = data_len;
        if (take > udp_rx_capacity) take = udp_rx_capacity;
        kcopy(udp_rx_buffer, data, take);
        udp_rx_length = take;
        udp_rx_ready = true;
    }

    if (dst_port == NET_PORT_DHCP_CLIENT) {
        dhcp_handle(data, data_len);
    } else if (src_ip == config.dns && src_port == NET_PORT_DNS && dst_port == 53000) {
        uint32_t resolved;
        /* Only accept the answer to the query we actually asked. */
        if (dns_result_valid == false && net_dns_parse_a(data, data_len, dns_expect_id,
                                                         &resolved)) {
            dns_result_ip = resolved;
            dns_result_tick = timer_ticks();
            dns_result_valid = true;
        }
    }
    (void)ip;
}

/* ---- TCP receive ------------------------------------------------------ */

static int tcp_send_segment(struct net_tcp_conn *connection, uint8_t flags,
                            const void *data, uint16_t length, uint32_t seq);

static void handle_tcp(const uint8_t *frame, uint64_t length, uint32_t src_ip,
                       const struct ip_header *ip, uint64_t ihl) {
    struct net_tcp_conn *c = tcp_active;
    if (c == NULL) return;
    if (src_ip != c->remote_ip) return;
    if (length < ETH_HEADER_SIZE + ihl + TCP_HEADER_SIZE) return;

    const struct tcp_header *tcp =
        (const struct tcp_header *)(frame + ETH_HEADER_SIZE + ihl);
    if (net_ntohs(tcp->src_port) != c->remote_port) return;
    if (net_ntohs(tcp->dst_port) != c->local_port) return;

    uint16_t total = net_ntohs(ip->total_len);
    if (total < ihl + TCP_HEADER_SIZE) return;
    uint16_t tcp_len = (uint16_t)(total - ihl);
    if (ETH_HEADER_SIZE + ihl + tcp_len > length) return;

    uint64_t data_offset = (uint64_t)(tcp->data_offset >> 4) * 4;
    if (data_offset < TCP_HEADER_SIZE || data_offset > tcp_len) return;

    /* The pseudo-header sum covers the checksum field itself: a valid
     * segment folds to zero. */
    if (net_checksum_pseudo(src_ip, net_ntohl(ip->dst_ip), IP_PROTO_TCP, tcp_len,
                            tcp, tcp_len) != 0) {
        stats.checksum_errors++;
        return;
    }

    uint8_t flags = tcp->flags;
    uint32_t seq = net_ntohl(tcp->seq_num);
    uint32_t ack = net_ntohl(tcp->ack_num);
    uint16_t payload = (uint16_t)(tcp_len - data_offset);

    if ((flags & TCP_FLAG_RST) != 0) {
        c->reset = true;
        c->state = NET_TCP_CLOSED;
        tcp_active = NULL;
        return;
    }

    /* Accept a cumulative acknowledgement only inside the window we sent. */
    if ((flags & TCP_FLAG_ACK) != 0) {
        if ((int32_t)(ack - c->snd_una) > 0 &&
            (int32_t)(ack - c->snd_nxt) <= 0) {
            c->snd_una = ack;
        }
    }

    if ((flags & TCP_FLAG_SYN) != 0 && c->state == NET_TCP_SYN_SENT) {
        c->rcv_nxt = seq + 1;
        c->state = NET_TCP_ESTABLISHED;
    }

    if (payload > 0) {
        /* A retransmission can overlap the bytes already delivered. Keep its
         * new suffix, and acknowledge the gap for an out-of-order segment. */
        uint32_t skip = c->rcv_nxt - seq;
        if (skip < payload && !c->fin) {
            uint16_t take = (uint16_t)(payload - skip);
            uint16_t room = NET_TCP_RX_CAPACITY - c->rx_length;
            if (take > room) take = room;
            uint16_t tail = (c->rx_head + c->rx_length) % NET_TCP_RX_CAPACITY;
            uint16_t first = NET_TCP_RX_CAPACITY - tail;
            if (first > take) first = take;
            const uint8_t *bytes = (const uint8_t *)tcp + data_offset + skip;
            kcopy(c->rx + tail, bytes, first);
            if (take > first) kcopy(c->rx, bytes + first, take - first);
            c->rx_length += take;
            c->rcv_nxt += take;
        }
        tcp_send_segment(c, TCP_FLAG_ACK, NULL, 0, c->snd_nxt);
    }

    if ((flags & TCP_FLAG_FIN) != 0 && seq + payload == c->rcv_nxt) {
        c->rcv_nxt = seq + payload + 1;
        c->fin = true;
        tcp_send_segment(c, TCP_FLAG_ACK, NULL, 0, c->snd_nxt);
        if (c->state == NET_TCP_ESTABLISHED) {
            c->state = NET_TCP_CLOSE_WAIT;
        } else if (c->state == NET_TCP_FIN_WAIT_1 ||
                   c->state == NET_TCP_FIN_WAIT_2) {
            c->state = NET_TCP_TIME_WAIT;
        }
    }
}

static void handle_ipv4(const uint8_t *frame, uint64_t length) {
    if (length < ETH_HEADER_SIZE + IP_HEADER_SIZE) return;
    const struct ip_header *ip =
        (const struct ip_header *)(frame + ETH_HEADER_SIZE);
    if ((ip->version_ihl >> 4) != 4) return;
    uint64_t ihl = (uint64_t)(ip->version_ihl & 0x0F) * 4;
    if (ihl < IP_HEADER_SIZE || length < ETH_HEADER_SIZE + ihl) return;

    /* Header checksum must be valid before we trust any field. */
    if (net_checksum(ip, ihl) != 0) {
        stats.checksum_errors++;
        return;
    }

    uint16_t total = net_ntohs(ip->total_len);
    if (total < ihl) return;

    uint32_t dst = net_ntohl(ip->dst_ip);
    uint32_t src = net_ntohl(ip->src_ip);
    if (config.configured && dst != config.ip && dst != 0xFFFFFFFFu &&
        !is_multicast(dst)) {
        return; /* not for us */
    }

    switch (ip->protocol) {
        case IP_PROTO_ICMP:
            handle_icmp(frame, length, src, dst, ip, ihl);
            break;
        case IP_PROTO_UDP:
            handle_udp(frame, length, src, ip, ihl);
            break;
        case IP_PROTO_TCP: {
            if (length >= ETH_HEADER_SIZE + ihl + TCP_HEADER_SIZE) {
                stats.tcp_segments++;
                handle_tcp(frame, length, src, ip, ihl);
            }
            break;
        }
        default:
            break;
    }
}

void net_poll(void) {
    if (!nic) return;

    uint8_t buffer[NET_MAX_FRAME];
    /* Bound the work per call so a packet storm cannot starve the caller. */
    for (int i = 0; i < 16; i++) {
        int len = nic->recv(buffer, sizeof(buffer));
        if (len <= 0) break;
        stats.rx_packets++;

        if (len < ETH_HEADER_SIZE) continue;
        const struct eth_header *eth = (const struct eth_header *)buffer;
        uint16_t type = net_ntohs(eth->type);
        if (type == ETH_TYPE_ARP) {
            handle_arp(buffer, (uint64_t)len);
        } else if (type == ETH_TYPE_IPV4) {
            handle_ipv4(buffer, (uint64_t)len);
        }
    }
}

/* ---- blocking helpers -------------------------------------------------- */

static net_wait_hook wait_hook;

void net_set_wait_hook(net_wait_hook hook) { wait_hook = hook; }

/*
 * One iteration of a wait loop: let the caller (a system call) re-enable
 * interrupts so the timer keeps advancing, then idle the pipeline briefly.
 */
static void net_relax(void) {
    if (wait_hook != NULL) wait_hook();
    __asm__ volatile("pause");
}

bool net_arp_resolve(uint32_t ip, uint8_t *mac_out, uint32_t timeout_ticks) {
    uint8_t mac[ETH_ADDR_LEN];
    if (net_arp_lookup(ip, mac)) {
        if (mac_out != NULL) kcopy(mac_out, mac, ETH_ADDR_LEN);
        return true;
    }

    net_arp_request(ip);
    uint64_t deadline = timer_ticks() + timeout_ticks;
    while (timer_ticks() < deadline) {
        net_poll();
        if (net_arp_lookup(ip, mac)) {
            if (mac_out != NULL) kcopy(mac_out, mac, ETH_ADDR_LEN);
            return true;
        }
        net_relax();
    }
    return false;
}

bool net_ping(uint32_t dst_ip, uint16_t count, uint32_t timeout_ticks,
              struct net_ping_result *out) {
    if (!config.configured || out == NULL || count == 0) return false;

    kzero(out, sizeof(*out));
    out->min_ticks = 0xFFFFFFFFu;
    uint16_t id = (uint16_t)((timer_ticks() * 7919u) ^ 0x4543u);

    for (uint16_t i = 0; i < count; i++) {
        icmp_wait.active = true;
        icmp_wait.done = false;
        icmp_wait.id = id;
        icmp_wait.seq = i;
        icmp_wait.started = timer_ticks();
        icmp_wait.elapsed = 0;

        if (net_send_icmp_echo(dst_ip, id, i) < 0) {
            icmp_wait.active = false;
            out->sent++;
            continue;
        }
        out->sent++;

        uint64_t deadline = timer_ticks() + timeout_ticks;
        while (timer_ticks() < deadline && !icmp_wait.done) {
            net_poll();
            net_relax();
        }
        icmp_wait.active = false;

        if (icmp_wait.done) {
            out->replies++;
            out->total_ticks += icmp_wait.elapsed;
            if (icmp_wait.elapsed < out->min_ticks) out->min_ticks = icmp_wait.elapsed;
            if (icmp_wait.elapsed > out->max_ticks) out->max_ticks = icmp_wait.elapsed;
        }
    }

    if (out->replies == 0) out->min_ticks = 0;
    return out->replies != 0;
}

bool net_dns_lookup(const char *name, uint32_t *out_ip, uint32_t timeout_ticks) {
    if (!config.configured || config.dns == 0 || name == NULL || out_ip == NULL) {
        return false;
    }
    /* The resolver may be outside the subnet offered by DHCP. */
    uint32_t hop;
    if (!net_next_hop(config.dns, &hop) || !net_arp_resolve(hop, NULL, timeout_ticks))
        return false;

    dns_result_valid = false;
    dns_expect_id = (uint16_t)(timer_ticks() & 0xFFFFu);
    if (!net_dns_query(name, dns_expect_id)) return false;

    uint64_t deadline = timer_ticks() + timeout_ticks;
    while (timer_ticks() < deadline) {
        net_poll();
        if (dns_result_valid) {
            *out_ip = dns_result_ip;
            return true;
        }
        net_relax();
    }
    return false;
}

bool net_udp_exchange(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port,
                      const void *out, uint64_t out_length,
                      void *in, uint64_t in_max, uint64_t *in_length,
                      uint32_t timeout_ticks) {
    if (!config.configured || in == NULL || in_max == 0) return false;
    uint32_t hop;
    if (!net_next_hop(dst_ip, &hop) || !net_arp_resolve(hop, NULL, timeout_ticks))
        return false;

    udp_rx_active = true;
    udp_rx_ready = false;
    udp_rx_port = src_port;
    udp_rx_buffer = in;
    udp_rx_capacity = in_max;
    udp_rx_length = 0;

    if (net_send_udp(dst_ip, dst_port, src_port, out, out_length) < 0) {
        udp_rx_active = false;
        return false;
    }

    uint64_t deadline = timer_ticks() + timeout_ticks;
    while (timer_ticks() < deadline) {
        net_poll();
        if (udp_rx_ready) {
            if (in_length != NULL) *in_length = udp_rx_length;
            udp_rx_active = false;
            return true;
        }
        net_relax();
    }
    udp_rx_active = false;
    return false;
}

/* ---- TCP client -------------------------------------------------------- */

const char *net_tcp_state_name(enum net_tcp_state state) {
    switch (state) {
        case NET_TCP_CLOSED: return "CLOSED";
        case NET_TCP_SYN_SENT: return "SYN-SENT";
        case NET_TCP_ESTABLISHED: return "ESTABLISHED";
        case NET_TCP_FIN_WAIT_1: return "FIN-WAIT-1";
        case NET_TCP_FIN_WAIT_2: return "FIN-WAIT-2";
        case NET_TCP_CLOSE_WAIT: return "CLOSE-WAIT";
        case NET_TCP_LAST_ACK: return "LAST-ACK";
        case NET_TCP_TIME_WAIT: return "TIME-WAIT";
        default: return "?";
    }
}

static int tcp_send_segment(struct net_tcp_conn *connection, uint8_t flags,
                            const void *data, uint16_t length, uint32_t seq) {
    if (connection == NULL || length > NET_TCP_TX_CAPACITY) return -1;

    uint16_t seg_len = (uint16_t)(TCP_HEADER_SIZE + length);
    uint8_t segment[TCP_HEADER_SIZE + NET_TCP_TX_CAPACITY];
    kzero(segment, TCP_HEADER_SIZE);

    struct tcp_header *tcp = (struct tcp_header *)segment;
    tcp->src_port = net_htons(connection->local_port);
    tcp->dst_port = net_htons(connection->remote_port);
    tcp->seq_num = net_htonl(seq);
    tcp->ack_num = (flags & TCP_FLAG_ACK) ? net_htonl(connection->rcv_nxt) : 0;
    tcp->data_offset = (uint8_t)((TCP_HEADER_SIZE / 4) << 4);
    tcp->flags = flags;
    /* Keep bursts within the polled adapter's receive queue, even with
     * small TCP segments. The stream buffer can hold several such bursts. */
    uint16_t room = NET_TCP_RX_CAPACITY - connection->rx_length;
    tcp->window = net_htons(room > 8192 ? 8192 : room);
    tcp->checksum = 0;
    tcp->urgent = 0;
    if (length > 0) {
        kcopy(segment + TCP_HEADER_SIZE, data, length);
    }
    tcp->checksum = net_checksum_pseudo(config.ip, connection->remote_ip,
                                        IP_PROTO_TCP, seg_len, segment, seg_len);

    uint8_t packet[IP_HEADER_SIZE + TCP_HEADER_SIZE + NET_TCP_TX_CAPACITY];
    uint16_t len = ip_build(packet, connection->remote_ip, IP_PROTO_TCP,
                            segment, seg_len);
    int sent = net_send_l3(connection->remote_ip, packet, len);
    return sent < 0 ? -1 : (int)length;
}

bool net_tcp_connect(struct net_tcp_conn *conn, uint32_t dst_ip,
                     uint16_t dst_port, uint32_t timeout_ticks) {
    if (!config.configured || conn == NULL) return false;
    uint32_t hop;
    if (!net_next_hop(dst_ip, &hop) || !net_arp_resolve(hop, NULL, timeout_ticks))
        return false;

    kzero(conn, sizeof(*conn));
    conn->state = NET_TCP_SYN_SENT;
    conn->remote_ip = dst_ip;
    conn->remote_port = dst_port;
    conn->local_port = (uint16_t)(49152u + (uint16_t)(timer_ticks() * 37u & 0x3FFFu));
    conn->snd_nxt = (uint32_t)(timer_ticks() * 1103515245u + 12345u) | 1u;
    conn->snd_una = conn->snd_nxt;
    tcp_active = conn;

    uint32_t syn_seq = conn->snd_nxt;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (tcp_send_segment(conn, TCP_FLAG_SYN, NULL, 0, syn_seq) < 0) {
            tcp_active = NULL;
            return false;
        }
        conn->snd_nxt = syn_seq + 1;

        uint64_t deadline = timer_ticks() + timeout_ticks;
        while (timer_ticks() < deadline) {
            net_poll();
            if (conn->reset) {
                tcp_active = NULL;
                return false;
            }
            if (conn->state == NET_TCP_ESTABLISHED) {
                tcp_send_segment(conn, TCP_FLAG_ACK, NULL, 0, conn->snd_nxt);
                return true;
            }
            net_relax();
        }
    }

    tcp_active = NULL;
    return false;
}

int net_tcp_send(struct net_tcp_conn *conn, const void *data, uint64_t length,
                 uint32_t timeout_ticks) {
    if (conn == NULL || data == NULL || length == 0 ||
        length > NET_TCP_TX_CAPACITY) {
        return -1;
    }
    if (conn->state != NET_TCP_ESTABLISHED && conn->state != NET_TCP_CLOSE_WAIT) {
        return -1;
    }

    uint32_t start_seq = conn->snd_nxt;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (tcp_send_segment(conn, TCP_FLAG_PSH | TCP_FLAG_ACK, data,
                             (uint16_t)length, start_seq) < 0) {
            return -1;
        }
        conn->snd_nxt = start_seq + (uint32_t)length;

        uint64_t deadline = timer_ticks() + timeout_ticks;
        while (timer_ticks() < deadline) {
            net_poll();
            if (conn->reset) return -1;
            if ((int32_t)(conn->snd_una - (start_seq + (uint32_t)length)) >= 0) {
                return (int)length;
            }
            net_relax();
        }
    }
    return -1;
}

int net_tcp_recv(struct net_tcp_conn *conn, void *buffer, uint64_t max,
                 uint32_t timeout_ticks) {
    if (conn == NULL || buffer == NULL || max == 0) return -1;

    uint64_t deadline = timer_ticks() + timeout_ticks;
    for (;;) {
        if (conn->rx_length > 0) {
            uint64_t take = conn->rx_length > max ? max : conn->rx_length;
            /* Advance the circular buffer instead of shifting all unread
             * data on every short read from the TLS engine. */
            uint16_t first = NET_TCP_RX_CAPACITY - conn->rx_head;
            if (first > take) first = (uint16_t)take;
            kcopy(buffer, conn->rx + conn->rx_head, first);
            if (take > first) kcopy((uint8_t *)buffer + first, conn->rx, take - first);
            conn->rx_head = (conn->rx_head + take) % NET_TCP_RX_CAPACITY;
            uint16_t old_room = NET_TCP_RX_CAPACITY - conn->rx_length;
            conn->rx_length -= take;
            if (!conn->fin && !conn->reset && old_room < 8192 &&
                (old_room == 0 || take >= 512 || old_room + take >= 8192))
                tcp_send_segment(conn, TCP_FLAG_ACK, NULL, 0, conn->snd_nxt);
            return (int)take;
        }
        if (conn->reset) return -1;
        if (conn->fin && conn->rx_length == 0) return 0;
        if (timer_ticks() >= deadline) return 0;
        net_poll();
        net_relax();
    }
}

bool net_tcp_close(struct net_tcp_conn *conn, uint32_t timeout_ticks) {
    if (conn == NULL) return false;
    if (conn->state == NET_TCP_CLOSED) return true;

    uint32_t fin_seq = conn->snd_nxt;
    if (conn->state == NET_TCP_ESTABLISHED || conn->state == NET_TCP_CLOSE_WAIT) {
        conn->state = NET_TCP_FIN_WAIT_1;
    }

    bool acked = false;
    for (int attempt = 0; attempt < 3 && !acked; attempt++) {
        if (tcp_send_segment(conn, TCP_FLAG_FIN | TCP_FLAG_ACK, NULL, 0,
                             fin_seq) < 0) {
            break;
        }
        conn->snd_nxt = fin_seq + 1;

        uint64_t deadline = timer_ticks() + timeout_ticks;
        while (timer_ticks() < deadline) {
            net_poll();
            if (conn->reset) break;
            if ((int32_t)(conn->snd_una - (fin_seq + 1)) >= 0) {
                acked = true;
                break;
            }
            net_relax();
        }
    }

    /* Give the peer a moment to close from its side; either way the local
     * endpoint is done and no further traffic is accepted. */
    if (acked && conn->state == NET_TCP_FIN_WAIT_1) {
        conn->state = NET_TCP_FIN_WAIT_2;
        uint64_t deadline = timer_ticks() + timeout_ticks;
        while (timer_ticks() < deadline && !conn->fin && !conn->reset) {
            net_poll();
            net_relax();
        }
        conn->state = conn->fin ? NET_TCP_TIME_WAIT : NET_TCP_CLOSED;
    } else {
        conn->state = NET_TCP_CLOSED;
    }

    if (tcp_active == conn) tcp_active = NULL;
    return acked;
}

/* ---- configuration ---------------------------------------------------- */

bool net_init(void) {
    kzero(&config, sizeof(config));
    kzero(&stats, sizeof(stats));
    net_arp_clear();

    if (virtio_nic.init()) nic = &virtio_nic;
    else if (e1000_nic.init()) nic = &e1000_nic;
    else {
        kprintf("Net         : no supported Ethernet device (stack idle)\n");
        return false;
    }

    nic->mac(config.mac);
    config.netmask = net_htonl(0xFFFFFF00u);
    config.configured = false;

    bool zero_mac = true;
    for (int i = 0; i < ETH_ADDR_LEN; i++) {
        if (config.mac[i] != 0) { zero_mac = false; break; }
    }
    if (zero_mac) {
        /* Deterministic locally administered address when the device has
         * no MAC feature. */
        config.mac[0] = 0x02;
        config.mac[1] = 0x45;
        config.mac[2] = 0x43;
        config.mac[3] = 0x48;
        config.mac[4] = 0x4F;
        config.mac[5] = 0x53;
    }

    kprintf("Net         : MAC %02x:%02x:%02x:%02x:%02x:%02x, link %s\n",
            config.mac[0], config.mac[1], config.mac[2], config.mac[3],
            config.mac[4], config.mac[5], net_link_up() ? "up" : "down");
    return true;
}

bool net_link_up(void) {
    return nic && nic->link_up();
}

bool net_ready(void) {
    return nic && config.configured;
}

struct net_config *net_get_config(void) { return &config; }
const struct net_stats *net_get_stats(void) { return &stats; }

void net_set_config(uint32_t ip, uint32_t netmask, uint32_t gateway) {
    config.ip = ip;
    config.netmask = netmask != 0 ? netmask : net_htonl(0xFFFFFF00u);
    config.gateway = gateway;
    config.configured = (ip != 0);
    net_arp_clear();
}

void net_set_dns(uint32_t dns) { config.dns = dns; }

/* ---- address text ----------------------------------------------------- */

uint32_t ip_parse(const char *str) {
    if (str == NULL) return 0;
    uint32_t parts[4] = {0, 0, 0, 0};
    int part = 0;
    bool digits = false;
    for (int i = 0; str[i] != '\0'; i++) {
        char c = str[i];
        if (c >= '0' && c <= '9') {
            parts[part] = parts[part] * 10 + (uint32_t)(c - '0');
            if (parts[part] > 255) return 0;
            digits = true;
        } else if (c == '.') {
            if (!digits || part >= 3) return 0;
            part++;
            digits = false;
        } else {
            return 0;
        }
    }
    if (!digits || part != 3) return 0;
    return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
}

void ip_format(uint32_t ip, char *buf) {
    if (buf == NULL) return;
    uint8_t octets[4] = {
        (uint8_t)(ip >> 24), (uint8_t)(ip >> 16),
        (uint8_t)(ip >> 8), (uint8_t)ip,
    };
    int pos = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t v = octets[i];
        if (v >= 100) buf[pos++] = (char)('0' + v / 100);
        if (v >= 10) buf[pos++] = (char)('0' + (v / 10) % 10);
        buf[pos++] = (char)('0' + v % 10);
        if (i != 3) buf[pos++] = '.';
    }
    buf[pos] = '\0';
}

/* ---- boot-time self test ---------------------------------------------- */

bool net_self_test(void) {
    /* 1. Internet checksum vectors (RFC 1071 style). */
    static const uint8_t header[20] = {
        0x45, 0x00, 0x00, 0x73, 0x00, 0x00, 0x40, 0x00, 0x40, 0x11,
        0x00, 0x00, 0xC0, 0xA8, 0x00, 0x01, 0xC0, 0xA8, 0x00, 0xC7,
    };
    if (net_checksum(header, sizeof(header)) != net_htons(0xB861)) return false;

    static const uint8_t header_filled[20] = {
        0x45, 0x00, 0x00, 0x73, 0x00, 0x00, 0x40, 0x00, 0x40, 0x11,
        0xB8, 0x61, 0xC0, 0xA8, 0x00, 0x01, 0xC0, 0xA8, 0x00, 0xC7,
    };
    if (net_checksum(header_filled, sizeof(header_filled)) != 0) return false;

    /* Odd length: the trailing byte is padded on the right. */
    static const uint8_t odd[5] = {0x01, 0x02, 0x03, 0x04, 0x05};
    if (net_checksum(odd, sizeof(odd)) == net_checksum(odd, 4)) return false;

    /* 2. Address text round-trip. */
    if (ip_parse("192.168.0.1") != 0xC0A80001u) return false;
    if (ip_parse("10.0.2.15") != 0x0A00020Fu) return false;
    if (ip_parse("256.1.1.1") != 0) return false;      /* out of range */
    if (ip_parse("1.2.3") != 0) return false;          /* too few octets */
    if (ip_parse("1.2.3.4.5") != 0) return false;      /* too many */

    char text[16];
    ip_format(0xC0A80001u, text);
    if (kstrlen(text) != 11) return false;
    const char *expected = "192.168.0.1";
    for (int i = 0; i < 12; i++) {
        if (text[i] != expected[i]) return false;
    }

    /* 3. Next-hop decision: on-link vs gateway. */
    struct net_config saved = config;
    config.configured = true;
    config.ip = 0xC0A80005u;
    config.netmask = 0xFFFFFF00u;
    config.gateway = 0xC0A80001u;
    uint32_t hop = 0;
    if (!net_next_hop(0xC0A80064u, &hop) || hop != 0xC0A80064u) return false;
    if (!net_next_hop(0x08080808u, &hop) || hop != 0xC0A80001u) return false;
    config = saved;

    /* 4. ARP cache insert and lookup. */
    net_arp_clear();
    static const uint8_t mac[ETH_ADDR_LEN] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    net_arp_insert(0xC0A80001u, mac);
    uint8_t found[ETH_ADDR_LEN];
    if (!net_arp_lookup(0xC0A80001u, found)) return false;
    for (int i = 0; i < ETH_ADDR_LEN; i++) {
        if (found[i] != mac[i]) return false;
    }
    if (net_arp_lookup(0xC0A80002u, found)) return false;
    net_arp_clear();

    /* 5. DHCP option parsing on a synthetic ACK. */
    uint8_t dhcp[240 + 64];
    kzero(dhcp, sizeof(dhcp));
    dhcp[0] = 2; /* BOOTREPLY */
    dhcp[16] = 10; dhcp[17] = 0; dhcp[18] = 2; dhcp[19] = 15;  /* yiaddr */
    dhcp[236] = 0x63; dhcp[237] = 0x82; dhcp[238] = 0x53; dhcp[239] = 0x63;
    uint16_t p = 240;
    dhcp[p++] = 53; dhcp[p++] = 1; dhcp[p++] = 5;               /* ACK */
    dhcp[p++] = 54; dhcp[p++] = 4;
    dhcp[p++] = 10; dhcp[p++] = 0; dhcp[p++] = 2; dhcp[p++] = 2;
    dhcp[p++] = 1; dhcp[p++] = 4;
    dhcp[p++] = 255; dhcp[p++] = 255; dhcp[p++] = 255; dhcp[p++] = 0;
    dhcp[p++] = 3; dhcp[p++] = 4;
    dhcp[p++] = 10; dhcp[p++] = 0; dhcp[p++] = 2; dhcp[p++] = 2;
    dhcp[p++] = 6; dhcp[p++] = 4;
    dhcp[p++] = 10; dhcp[p++] = 0; dhcp[p++] = 2; dhcp[p++] = 3;
    dhcp[p++] = 255;

    struct dhcp_lease lease;
    if (!net_dhcp_parse(dhcp, p, &lease)) return false;
    if (lease.message_type != 5) return false;
    if (lease.yiaddr != 0x0A00020Fu) return false;
    if (lease.netmask != 0xFFFFFF00u) return false;
    if (lease.router != 0x0A000202u) return false;
    if (lease.dns != 0x0A000203u) return false;
    if (net_dhcp_parse(dhcp, 200, &lease)) return false; /* truncated must fail */

    /* 6. DNS query encoding and A-record parsing. */
    uint8_t query[128];
    uint16_t qlen = 0;
    if (!net_dns_encode("example.com", 0x1234, query, sizeof(query), &qlen)) {
        return false;
    }
    if (qlen != 12 + (1 + 7) + (1 + 3) + 1 + 4) return false;
    if (query[12] != 7 || query[13] != 'e') return false;
    if (query[qlen - 4] != 0 || query[qlen - 3] != 1) return false;

    uint8_t response[64];
    kzero(response, sizeof(response));
    uint16_t r = 0;
    response[r++] = 0x12; response[r++] = 0x34;   /* id */
    response[r++] = 0x81; response[r++] = 0x80;   /* QR, RD, RA, no error */
    response[r++] = 0; response[r++] = 1;         /* QDCOUNT */
    response[r++] = 0; response[r++] = 1;         /* ANCOUNT */
    response[r++] = 0; response[r++] = 0;
    response[r++] = 0; response[r++] = 0;
    /* question: example.com A IN (name uses a pointer to offset 12) */
    response[r++] = 7;
    static const char ex[] = "example";
    kcopy(response + r, ex, 7); r = (uint16_t)(r + 7);
    response[r++] = 3;
    static const char com[] = "com";
    kcopy(response + r, com, 3); r = (uint16_t)(r + 3);
    response[r++] = 0;
    response[r++] = 0; response[r++] = 1;
    response[r++] = 0; response[r++] = 1;
    /* answer: pointer to the question name, A, IN, 4 bytes */
    response[r++] = 0xC0; response[r++] = 12;
    response[r++] = 0; response[r++] = 1;
    response[r++] = 0; response[r++] = 1;
    response[r++] = 0; response[r++] = 0; response[r++] = 0; response[r++] = 60;
    response[r++] = 0; response[r++] = 4;
    response[r++] = 93; response[r++] = 184; response[r++] = 216; response[r++] = 34;

    uint32_t resolved = 0;
    if (!net_dns_parse_a(response, r, 0x1234, &resolved)) return false;
    if (resolved != 0x5DB8D822u) return false;
    if (net_dns_parse_a(response, r, 0x9999, &resolved)) return false; /* wrong id */

    /* 7. UDP/TCP pseudo-header checksum is stable for a fixed segment. */
    static const uint8_t segment[8] = {0x00, 0x35, 0x00, 0x35, 0x00, 0x08, 0x00, 0x00};
    uint16_t pseudo = net_checksum_pseudo(0xC0A80001u, 0x08080808u,
                                          IP_PROTO_UDP, 8, segment, 8);
    if (pseudo == 0) return false; /* a zero result must be remapped */

    kprintf("SELFTEST    : net checksum/address/arp/dhcp/dns ok\n");
    return true;
}

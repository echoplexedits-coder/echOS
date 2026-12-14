/* EchOS — network stack (Ethernet, ARP, IPv4, ICMP, UDP, DHCP, DNS, TCP). */

#ifndef ECHOS_NET_H
#define ECHOS_NET_H

#include <echos/types.h>

/* Ethernet. */
#define ETH_ADDR_LEN 6
#define ETH_TYPE_IPV4 0x0800
#define ETH_TYPE_ARP 0x0806
#define ETH_HEADER_SIZE 14

struct eth_header {
    uint8_t dst[ETH_ADDR_LEN];
    uint8_t src[ETH_ADDR_LEN];
    uint16_t type;
} __attribute__((packed));

/* ARP. */
#define ARP_HW_ETH 1
#define ARP_PROTO_IPV4 0x0800
#define ARP_OP_REQUEST 1
#define ARP_OP_REPLY 2
#define ARP_PACKET_SIZE 28

struct arp_packet {
    uint16_t hw_type;
    uint16_t proto_type;
    uint8_t hw_len;
    uint8_t proto_len;
    uint16_t op;
    uint8_t sender_mac[ETH_ADDR_LEN];
    uint32_t sender_ip;
    uint8_t target_mac[ETH_ADDR_LEN];
    uint32_t target_ip;
} __attribute__((packed));

/* IPv4. */
#define IP_PROTO_ICMP 1
#define IP_PROTO_TCP 6
#define IP_PROTO_UDP 17
#define IP_HEADER_SIZE 20
#define IP_MAX_PAYLOAD 1472

struct ip_header {
    uint8_t version_ihl;
    uint8_t tos;
    uint16_t total_len;
    uint16_t id;
    uint16_t flags_frag;
    uint8_t ttl;
    uint8_t protocol;
    uint16_t checksum;
    uint32_t src_ip;
    uint32_t dst_ip;
} __attribute__((packed));

/* ICMP. */
#define ICMP_ECHO_REPLY 0
#define ICMP_ECHO_REQUEST 8

struct icmp_header {
    uint8_t type;
    uint8_t code;
    uint16_t checksum;
    uint16_t id;
    uint16_t seq;
} __attribute__((packed));

/* UDP. */
#define UDP_HEADER_SIZE 8

struct udp_header {
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t length;
    uint16_t checksum;
} __attribute__((packed));

/* TCP. */
#define TCP_HEADER_SIZE 20

struct tcp_header {
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq_num;
    uint32_t ack_num;
    uint8_t data_offset;
    uint8_t flags;
    uint16_t window;
    uint16_t checksum;
    uint16_t urgent;
} __attribute__((packed));

#define TCP_FLAG_FIN 0x01
#define TCP_FLAG_SYN 0x02
#define TCP_FLAG_RST 0x04
#define TCP_FLAG_PSH 0x08
#define TCP_FLAG_ACK 0x10
#define TCP_FLAG_URG 0x20

/* Ports used by the stack itself. */
#define NET_PORT_DHCP_SERVER 67
#define NET_PORT_DHCP_CLIENT 68
#define NET_PORT_DNS 53

/* Byte order helpers. The stack keeps every wire field in network order. */
static inline uint16_t net_htons(uint16_t v) {
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline uint32_t net_htonl(uint32_t v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
}

static inline uint16_t net_ntohs(uint16_t v) { return net_htons(v); }
static inline uint32_t net_ntohl(uint32_t v) { return net_htonl(v); }

/* Network configuration. */
struct net_config {
    uint32_t ip;      /* network order */
    uint32_t netmask; /* network order */
    uint32_t gateway; /* network order */
    uint32_t dns;     /* network order */
    uint8_t mac[ETH_ADDR_LEN];
    bool configured;
};

/* Statistics, so "the stack works" is a measurable claim. */
struct net_stats {
    uint64_t rx_packets;
    uint64_t tx_packets;
    uint64_t tx_dropped;
    uint64_t arp_requests_sent;
    uint64_t arp_replies_sent;
    uint64_t arp_cache_hits;
    uint64_t arp_pending_drops;
    uint64_t icmp_echo_replies;
    uint64_t icmp_echo_received;
    uint64_t udp_received;
    uint64_t tcp_segments;
    uint64_t checksum_errors;
    uint64_t dhcp_offers;
    uint64_t dhcp_acks;
    uint64_t dns_answers;
};

/* DHCP lease, filled by the option parser. */
struct dhcp_lease {
    uint32_t yiaddr;
    uint32_t server_id;
    uint32_t netmask;
    uint32_t router;
    uint32_t dns;
    uint32_t lease_seconds;
    uint8_t message_type;
};

/* Network API. */
bool net_init(void);
bool net_ready(void);
bool net_link_up(void);
struct net_config *net_get_config(void);
const struct net_stats *net_get_stats(void);
void net_set_config(uint32_t ip, uint32_t netmask, uint32_t gateway);
void net_set_dns(uint32_t dns);
void net_poll(void);

/* Resolve the next-hop address for `dst` (itself on-link, else the gateway). */
bool net_next_hop(uint32_t dst_ip, uint32_t *next_hop);

/* ARP cache access (exposed so the self-test can exercise it). */
bool net_arp_lookup(uint32_t ip, uint8_t *mac_out);
void net_arp_insert(uint32_t ip, const uint8_t *mac);
void net_arp_clear(void);
void net_arp_request(uint32_t ip);

int net_send_icmp_echo(uint32_t dst_ip, uint16_t id, uint16_t seq);
int net_send_udp(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port,
                 const void *data, uint64_t length);
int net_send_tcp_syn(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port);

/* DHCP client. */
bool net_dhcp_start(void);
bool net_dhcp_bound(void);
/* Parse a BOOTP/DHCP payload (UDP data only). */
bool net_dhcp_parse(const uint8_t *payload, uint16_t length, struct dhcp_lease *out);

/* DNS resolver: encode a query, parse an A answer. */
bool net_dns_encode(const char *name, uint16_t id, uint8_t *out, uint16_t max,
                    uint16_t *out_length);
bool net_dns_parse_a(const uint8_t *msg, uint16_t length, uint16_t id,
                     uint32_t *out_ip);
bool net_dns_query(const char *name, uint16_t id);

/* ---- runtime interface tests ------------------------------------------ */

/* Resolve `ip` to a MAC, polling the device for at most `timeout_ticks`.
 * Returns true only when an actual ARP reply arrived (a cache hit counts only
 * if the entry was installed by a reply). */
bool net_arp_resolve(uint32_t ip, uint8_t *mac_out, uint32_t timeout_ticks);

struct net_ping_result {
    uint32_t sent;
    uint32_t replies;
    uint32_t min_ticks;
    uint32_t max_ticks;
    uint32_t total_ticks;
};

/* Send `count` ICMP echo requests to `dst_ip` and wait for each reply. */
bool net_ping(uint32_t dst_ip, uint16_t count, uint32_t timeout_ticks,
              struct net_ping_result *out);

/* Send a DNS A query for `name` and wait for a matching answer. */
bool net_dns_lookup(const char *name, uint32_t *out_ip, uint32_t timeout_ticks);

/* One UDP request/response exchange on `dst_ip:dst_port`, replying to
 * `src_port`. Returns true when a datagram reached that port in time. */
bool net_udp_exchange(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port,
                      const void *out, uint64_t out_length,
                      void *in, uint64_t in_max, uint64_t *in_length,
                      uint32_t timeout_ticks);

/* ---- minimal TCP client ----------------------------------------------- */

#define NET_TCP_TX_CAPACITY 1400
#define NET_TCP_RX_CAPACITY 32768

enum net_tcp_state {
    NET_TCP_CLOSED = 0,
    NET_TCP_SYN_SENT,
    NET_TCP_ESTABLISHED,
    NET_TCP_FIN_WAIT_1,
    NET_TCP_FIN_WAIT_2,
    NET_TCP_CLOSE_WAIT,
    NET_TCP_LAST_ACK,
    NET_TCP_TIME_WAIT,
};

struct net_tcp_conn {
    enum net_tcp_state state;
    uint32_t remote_ip;
    uint16_t remote_port;
    uint16_t local_port;
    uint32_t snd_nxt; /* next sequence number we will send */
    uint32_t snd_una; /* oldest unacknowledged sequence number */
    uint32_t rcv_nxt; /* next sequence number we expect */
    uint8_t rx[NET_TCP_RX_CAPACITY];
    uint16_t rx_head, rx_length;
    bool reset;   /* the peer sent RST */
    bool fin;     /* the peer sent FIN */
};

/* Open a connection to `dst_ip:dst_port`. Returns false on timeout or RST;
 * `conn->state` then says how far the handshake got. */
bool net_tcp_connect(struct net_tcp_conn *conn, uint32_t dst_ip,
                     uint16_t dst_port, uint32_t timeout_ticks);

/* Send `length` bytes and wait until they are acknowledged. Returns the number
 * of bytes sent, or -1 when the peer never acknowledged them. */
int net_tcp_send(struct net_tcp_conn *conn, const void *data, uint64_t length,
                 uint32_t timeout_ticks);

/* Wait for received data and copy it out. Returns bytes copied, 0 when nothing
 * arrived before the timeout, or -1 when the connection is gone. */
int net_tcp_recv(struct net_tcp_conn *conn, void *buffer, uint64_t max,
                 uint32_t timeout_ticks);

/* Send FIN and wait for the peer to acknowledge it. */
bool net_tcp_close(struct net_tcp_conn *conn, uint32_t timeout_ticks);

const char *net_tcp_state_name(enum net_tcp_state state);

/* Utility. */
uint16_t net_checksum(const void *data, uint64_t length);
uint16_t net_checksum_pseudo(uint32_t src_ip, uint32_t dst_ip, uint8_t protocol,
                             uint16_t l4_length, const void *l4, uint64_t length);
uint32_t ip_parse(const char *str);
void ip_format(uint32_t ip, char *buf);

/* Exercised at boot; returns false when a check fails. */
bool net_self_test(void);

/* Drives the real device through ARP/ICMP/UDP/DNS/TCP at boot and prints one
 * NETTEST line per stage with PASS, FAIL, BLOCKED or SKIP. */
void net_runtime_test(void);

/*
 * The blocking helpers below poll the receive path while they wait. When they
 * are called from a system call the CPU holds the interrupt flag clear for the
 * duration of the gate, so the timer would never advance and every deadline
 * would be unreachable. A caller in that situation installs a hook here; the
 * wait loops invoke it on every iteration, which gives the caller a place to
 * re-enable interrupts for a moment. Outside a syscall the hook is NULL and the
 * loops just spin.
 */
typedef void (*net_wait_hook)(void);
void net_set_wait_hook(net_wait_hook hook);

#endif /* ECHOS_NET_H */

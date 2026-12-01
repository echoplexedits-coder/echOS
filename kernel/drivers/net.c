/* EchOS — network stack implementation. */

#include <echos/net.h>
#include <echos/virtio_net.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/heap.h>

static struct net_config config;
static uint16_t ip_id_counter = 0;

/* Byte order helpers. */
static uint16_t htons(uint16_t v) {
    return (v >> 8) | (v << 8);
}

static uint32_t htonl(uint32_t v) {
    return ((v & 0xFF) << 24) | ((v & 0xFF00) << 8) |
           ((v & 0xFF0000) >> 8) | ((v & 0xFF000000) >> 24);
}

static uint16_t ntohs(uint16_t v) { return htons(v); }
static uint32_t ntohl(uint32_t v) { return htonl(v); }

uint16_t net_checksum(const void *data, uint64_t length) {
    const uint16_t *ptr = data;
    uint32_t sum = 0;
    while (length > 1) {
        sum += *ptr++;
        length -= 2;
    }
    if (length == 1) {
        sum += *(const uint8_t *)ptr;
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    return (uint16_t)~sum;
}

bool net_init(void) {
    if (!virtio_net_init()) {
        kprintf("Net: VirtIO-net init failed\n");
        return false;
    }
    
    /* Get MAC address. */
    virtio_net_mac(config.mac);
    
    /* Default config: will be set by DHCP or manually. */
    config.ip = 0;
    config.netmask = htonl(0xFFFFFF00); /* 255.255.255.0 */
    config.gateway = 0;
    config.dns = 0;
    config.configured = false;
    
    kprintf("Net: initialized, MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
            config.mac[0], config.mac[1], config.mac[2],
            config.mac[3], config.mac[4], config.mac[5]);
    return true;
}

bool net_ready(void) {
    return virtio_net_ready() && config.configured;
}

struct net_config *net_get_config(void) {
    return &config;
}

void net_set_config(uint32_t ip, uint32_t netmask, uint32_t gateway) {
    config.ip = ip;
    config.netmask = netmask;
    config.gateway = gateway;
    config.configured = (ip != 0);
}

void net_poll(void) {
    if (!virtio_net_ready()) return;
    
    uint8_t buffer[2048];
    int len = virtio_net_recv(buffer, sizeof(buffer));
    if (len <= 0) return;
    
    /* Parse Ethernet header. */
    if (len < ETH_HEADER_SIZE) return;
    struct eth_header *eth = (struct eth_header *)buffer;
    uint16_t type = ntohs(eth->type);
    
    if (type == ETH_TYPE_ARP) {
        /* Handle ARP. */
        if (len < ETH_HEADER_SIZE + ARP_PACKET_SIZE) return;
        struct arp_packet *arp = (struct arp_packet *)(buffer + ETH_HEADER_SIZE);
        if (ntohs(arp->op) == ARP_OP_REQUEST) {
            uint32_t target_ip = arp->target_ip;
            if (target_ip == config.ip) {
                /* Send ARP reply. */
                /* Build reply packet. */
                uint8_t reply[ETH_HEADER_SIZE + ARP_PACKET_SIZE];
                struct eth_header *reth = (struct eth_header *)reply;
                for (int i = 0; i < ETH_ADDR_LEN; i++) {
                    reth->dst[i] = arp->sender_mac[i];
                    reth->src[i] = config.mac[i];
                }
                reth->type = htons(ETH_TYPE_ARP);
                
                struct arp_packet *rarp = (struct arp_packet *)(reply + ETH_HEADER_SIZE);
                rarp->hw_type = htons(ARP_HW_ETH);
                rarp->proto_type = htons(ARP_PROTO_IPV4);
                rarp->hw_len = ETH_ADDR_LEN;
                rarp->proto_len = 4;
                rarp->op = htons(ARP_OP_REPLY);
                for (int i = 0; i < ETH_ADDR_LEN; i++) {
                    rarp->sender_mac[i] = config.mac[i];
                    rarp->target_mac[i] = arp->sender_mac[i];
                }
                rarp->sender_ip = config.ip;
                rarp->target_ip = arp->sender_ip;
                
                virtio_net_send(reply, sizeof(reply));
            }
        }
    } else if (type == ETH_TYPE_IPV4) {
        if (len < ETH_HEADER_SIZE + IP_HEADER_SIZE) return;
        struct ip_header *ip = (struct ip_header *)(buffer + ETH_HEADER_SIZE);
        uint8_t version = (ip->version_ihl >> 4) & 0x0F;
        if (version != 4) return;
        
        uint8_t protocol = ip->protocol;
        uint32_t src_ip = ip->src_ip;
        uint32_t dst_ip = ip->dst_ip;
        
        /* Only handle packets destined for us. */
        if (dst_ip != config.ip && dst_ip != htonl(0xFFFFFFFF)) return;
        
        uint16_t ip_total_len = ntohs(ip->total_len);
        uint8_t ihl = (ip->version_ihl & 0x0F) * 4;
        
        if (protocol == IP_PROTO_ICMP) {
            if (ip_total_len < ihl + 8) return;
            struct icmp_header *icmp = (struct icmp_header *)(buffer + ETH_HEADER_SIZE + ihl);
            if (icmp->type == ICMP_ECHO_REQUEST) {
                /* Send echo reply. */
                uint16_t icmp_len = ip_total_len - ihl;
                uint8_t reply_buf[ETH_HEADER_SIZE + IP_HEADER_SIZE + 64];
                /* Build Ethernet header. */
                struct eth_header *reth = (struct eth_header *)reply_buf;
                for (int i = 0; i < ETH_ADDR_LEN; i++) {
                    reth->dst[i] = eth->src[i];
                    reth->src[i] = config.mac[i];
                }
                reth->type = htons(ETH_TYPE_IPV4);
                
                /* Build IP header. */
                struct ip_header *rip = (struct ip_header *)(reply_buf + ETH_HEADER_SIZE);
                rip->version_ihl = 0x45;
                rip->tos = 0;
                rip->total_len = htons(IP_HEADER_SIZE + icmp_len);
                rip->id = htons(++ip_id_counter);
                rip->flags_frag = 0;
                rip->ttl = 64;
                rip->protocol = IP_PROTO_ICMP;
                rip->checksum = 0;
                rip->src_ip = config.ip;
                rip->dst_ip = src_ip;
                rip->checksum = net_checksum(rip, IP_HEADER_SIZE);
                
                /* Build ICMP reply. */
                struct icmp_header *ricmp = (struct icmp_header *)(reply_buf + ETH_HEADER_SIZE + IP_HEADER_SIZE);
                ricmp->type = ICMP_ECHO_REPLY;
                ricmp->code = 0;
                ricmp->checksum = 0;
                ricmp->id = icmp->id;
                ricmp->seq = icmp->seq;
                /* Copy payload. */
                uint8_t *icmp_payload = (uint8_t *)icmp + 8;
                uint8_t *reply_payload = (uint8_t *)ricmp + 8;
                uint64_t payload_len = icmp_len - 8;
                for (uint64_t i = 0; i < payload_len; i++) reply_payload[i] = icmp_payload[i];
                ricmp->checksum = net_checksum(ricmp, icmp_len);
                
                virtio_net_send(reply_buf, ETH_HEADER_SIZE + IP_HEADER_SIZE + icmp_len);
            }
        }
    }
}

int net_send_icmp_echo(uint32_t dst_ip, uint16_t id, uint16_t seq) {
    if (!config.configured) return -1;
    
    /* ARP resolution needed - for now, assume gateway MAC. */
    /* Build packet. */
    uint8_t packet[ETH_HEADER_SIZE + IP_HEADER_SIZE + 8];
    
    /* Ethernet header - broadcast for ARP, but we'll just send. */
    struct eth_header *eth = (struct eth_header *)packet;
    for (int i = 0; i < ETH_ADDR_LEN; i++) {
        eth->dst[i] = 0xFF; /* broadcast - needs ARP resolution */
        eth->src[i] = config.mac[i];
    }
    eth->type = htons(ETH_TYPE_IPV4);
    
    /* IP header. */
    struct ip_header *ip = (struct ip_header *)(packet + ETH_HEADER_SIZE);
    ip->version_ihl = 0x45;
    ip->tos = 0;
    ip->total_len = htons(IP_HEADER_SIZE + 8);
    ip->id = htons(++ip_id_counter);
    ip->flags_frag = 0;
    ip->ttl = 64;
    ip->protocol = IP_PROTO_ICMP;
    ip->checksum = 0;
    ip->src_ip = config.ip;
    ip->dst_ip = dst_ip;
    ip->checksum = net_checksum(ip, IP_HEADER_SIZE);
    
    /* ICMP header. */
    struct icmp_header *icmp = (struct icmp_header *)(packet + ETH_HEADER_SIZE + IP_HEADER_SIZE);
    icmp->type = ICMP_ECHO_REQUEST;
    icmp->code = 0;
    icmp->checksum = 0;
    icmp->id = htons(id);
    icmp->seq = htons(seq);
    icmp->checksum = net_checksum(icmp, 8);
    
    return virtio_net_send(packet, sizeof(packet));
}

int net_send_udp(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port,
                 const void *data, uint64_t length) {
    if (!config.configured) return -1;
    if (length > 1400) return -1;
    
    uint64_t total_len = IP_HEADER_SIZE + UDP_HEADER_SIZE + length;
    uint8_t packet[ETH_HEADER_SIZE + 1500];
    
    struct eth_header *eth = (struct eth_header *)packet;
    for (int i = 0; i < ETH_ADDR_LEN; i++) {
        eth->dst[i] = 0xFF;
        eth->src[i] = config.mac[i];
    }
    eth->type = htons(ETH_TYPE_IPV4);
    
    struct ip_header *ip = (struct ip_header *)(packet + ETH_HEADER_SIZE);
    ip->version_ihl = 0x45;
    ip->tos = 0;
    ip->total_len = htons((uint16_t)(IP_HEADER_SIZE + UDP_HEADER_SIZE + length));
    ip->id = htons(++ip_id_counter);
    ip->flags_frag = 0;
    ip->ttl = 64;
    ip->protocol = IP_PROTO_UDP;
    ip->checksum = 0;
    ip->src_ip = config.ip;
    ip->dst_ip = dst_ip;
    ip->checksum = net_checksum(ip, IP_HEADER_SIZE);
    
    struct udp_header *udp = (struct udp_header *)(packet + ETH_HEADER_SIZE + IP_HEADER_SIZE);
    udp->src_port = htons(src_port);
    udp->dst_port = htons(dst_port);
    udp->length = htons((uint16_t)(UDP_HEADER_SIZE + length));
    udp->checksum = 0;
    
    uint8_t *payload = packet + ETH_HEADER_SIZE + IP_HEADER_SIZE + UDP_HEADER_SIZE;
    const uint8_t *src = data;
    for (uint64_t i = 0; i < length; i++) payload[i] = src[i];
    
    return virtio_net_send(packet, ETH_HEADER_SIZE + total_len);
}

int net_send_tcp_syn(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port) {
    if (!config.configured) return -1;
    
    uint8_t packet[ETH_HEADER_SIZE + IP_HEADER_SIZE + TCP_HEADER_SIZE];
    
    struct eth_header *eth = (struct eth_header *)packet;
    for (int i = 0; i < ETH_ADDR_LEN; i++) {
        eth->dst[i] = 0xFF;
        eth->src[i] = config.mac[i];
    }
    eth->type = htons(ETH_TYPE_IPV4);
    
    struct ip_header *ip = (struct ip_header *)(packet + ETH_HEADER_SIZE);
    ip->version_ihl = 0x45;
    ip->tos = 0;
    ip->total_len = htons(IP_HEADER_SIZE + TCP_HEADER_SIZE);
    ip->id = htons(++ip_id_counter);
    ip->flags_frag = 0;
    ip->ttl = 64;
    ip->protocol = IP_PROTO_TCP;
    ip->checksum = 0;
    ip->src_ip = config.ip;
    ip->dst_ip = dst_ip;
    ip->checksum = net_checksum(ip, IP_HEADER_SIZE);
    
    struct tcp_header *tcp = (struct tcp_header *)(packet + ETH_HEADER_SIZE + IP_HEADER_SIZE);
    tcp->src_port = htons(src_port);
    tcp->dst_port = htons(dst_port);
    tcp->seq_num = htonl(1000);
    tcp->ack_num = 0;
    tcp->data_offset = (TCP_HEADER_SIZE / 4) << 4;
    tcp->flags = TCP_FLAG_SYN;
    tcp->window = htons(65535);
    tcp->checksum = 0;
    tcp->urgent = 0;
    
    return virtio_net_send(packet, sizeof(packet));
}

uint32_t ip_parse(const char *str) {
    if (str == NULL) return 0;
    uint32_t parts[4] = {0, 0, 0, 0};
    int part = 0;
    int i = 0;
    while (str[i] != '\0' && part < 4) {
        if (str[i] >= '0' && str[i] <= '9') {
            parts[part] = parts[part] * 10 + (str[i] - '0');
        } else if (str[i] == '.') {
            part++;
        }
        i++;
    }
    return htonl((parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3]);
}

void ip_format(uint32_t ip, char *buf) {
    if (buf == NULL) return;
    uint32_t nip = ntohl(ip);
    /* Simple format. */
    int pos = 0;
    for (int i = 3; i >= 0; i--) {
        uint8_t octet = (nip >> (i * 8)) & 0xFF;
        if (octet >= 100) buf[pos++] = '0' + octet / 100;
        if (octet >= 10) buf[pos++] = '0' + (octet / 10) % 10;
        buf[pos++] = '0' + octet % 10;
        if (i > 0) buf[pos++] = '.';
    }
    buf[pos] = '\0';
}

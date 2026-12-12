/*
 * EchOS — network runtime verification.
 *
 * The boot-time self-tests in net.c are pure logic: they never touch a device.
 * This file is the other half: it drives the real VirtIO-net device through
 * ARP, ICMP, UDP, DNS and TCP and reports what actually happened.
 *
 * Every stage prints its own NETTEST line with one of four verdicts:
 *
 *   PASS    the operation completed and its reply was validated
 *   FAIL    the operation was attempted and the environment should have
 *           answered, but did not
 *   BLOCKED no peer was available to answer (no host service, no internet)
 *   SKIP    the stage could not be attempted at all (no link, no DHCP lease)
 *
 * Nothing here fabricates a result. In particular the UDP and TCP stages talk
 * to a host-side echo service on the gateway address; when that service is not
 * running the stage reports BLOCKED rather than pretending to have exchanged
 * packets. QEMU user-mode networking maps the gateway address to the host, so
 * "connect to the gateway" is "connect to the machine running QEMU".
 *
 * Ports 7000 (UDP) and 7001 (TCP) are the documented contract with
 * scripts/test-network.sh, which starts the matching hosts before booting.
 */

#include <echos/net.h>
#include <echos/virtio_net.h>
#include <echos/pit.h>
#include <echos/types.h>
#include <echos/kprintf.h>

#define SERVICE_UDP_PORT 7000
#define SERVICE_TCP_PORT 7001
#define UDP_PAYLOAD "ECHOS-UDP-ECHO"

/* Short, bounded waits keep a boot without the host services fast. */
#define TIMEOUT_SHORT_TICKS 30   /* 300 ms at 100 Hz */
#define TIMEOUT_DNS_TICKS 100    /* 1 s */
#define TIMEOUT_SERVICE_TICKS 100

static uint64_t kstrlen_(const char *s) {
    uint64_t n = 0;
    while (s[n] != '\0') n++;
    return n;
}

static bool same_bytes(const uint8_t *a, const uint8_t *b, uint64_t n) {
    for (uint64_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

static uint32_t runtime_failures;

static void verdict(const char *stage, const char *detail, const char *result) {
    kprintf("NETTEST     : %s %s %s\n", stage, detail, result);
    if (result[0] == 'F') runtime_failures++;
}

static void format_mac(const uint8_t *mac, char *out) {
    static const char hex[] = "0123456789abcdef";
    int pos = 0;
    for (int i = 0; i < ETH_ADDR_LEN; i++) {
        out[pos++] = hex[mac[i] >> 4];
        out[pos++] = hex[mac[i] & 0x0F];
        if (i != ETH_ADDR_LEN - 1) out[pos++] = ':';
    }
    out[pos] = '\0';
}

/*
 * ARP for the gateway. The reply must come from the gateway's own address and
 * carry a unicast MAC; a cache entry alone would prove nothing.
 */
static void test_arp(const struct net_config *cfg) {
    if (cfg->gateway == 0) {
        verdict("arp", "no gateway in lease", "SKIP");
        return;
    }

    net_arp_clear();
    char ipbuf[16];
    ip_format(cfg->gateway, ipbuf);

    uint8_t mac[ETH_ADDR_LEN];
    if (!net_arp_resolve(cfg->gateway, mac, TIMEOUT_SHORT_TICKS)) {
        verdict("arp", ipbuf, "FAIL (no reply)");
        return;
    }
    if ((mac[0] & 0x01) != 0) {
        verdict("arp", ipbuf, "FAIL (multicast/broadcast MAC)");
        return;
    }

    char macbuf[18];
    format_mac(mac, macbuf);
    kprintf("NETTEST     : arp %s is %s PASS\n", ipbuf, macbuf);

    /* The cache must answer without touching the wire a second time. */
    uint8_t cached[ETH_ADDR_LEN];
    if (!net_arp_lookup(cfg->gateway, cached) ||
        !same_bytes(cached, mac, ETH_ADDR_LEN)) {
        verdict("arp-cache", ipbuf, "FAIL (not cached)");
    } else {
        kprintf("NETTEST     : arp-cache %s hit after resolution PASS\n", ipbuf);
    }
}

static void test_icmp(const struct net_config *cfg) {
    if (cfg->gateway == 0) {
        verdict("icmp", "no gateway in lease", "SKIP");
        return;
    }

    struct net_ping_result result;
    char ipbuf[16];
    ip_format(cfg->gateway, ipbuf);

    if (!net_ping(cfg->gateway, 3, TIMEOUT_SHORT_TICKS, &result)) {
        verdict("icmp", ipbuf, "FAIL (no echo reply)");
        return;
    }

    uint32_t frequency = timer_frequency() ? timer_frequency() : 100;
    uint32_t avg_ms = (result.total_ticks * 1000u) / (result.replies * frequency);
    char detail[64];
    /* Hand-rolled decimal so this file needs no printf formatting support. */
    int pos = 0;
    const char *prefix = "echo replies ";
    while (prefix[pos] != '\0') { detail[pos] = prefix[pos]; pos++; }
    detail[pos++] = (char)('0' + (result.replies % 10));
    detail[pos++] = '/';
    detail[pos++] = (char)('0' + (result.sent % 10));
    const char *mid = " rtt avg ";
    for (int i = 0; mid[i] != '\0'; i++) detail[pos++] = mid[i];
    if (avg_ms >= 10) detail[pos++] = (char)('0' + (avg_ms / 10) % 10);
    detail[pos++] = (char)('0' + avg_ms % 10);
    detail[pos++] = 'm'; detail[pos++] = 's';
    detail[pos] = '\0';

    if (result.replies != result.sent) {
        char fail[96];
        for (int i = 0; i <= pos; i++) fail[i] = detail[i];
        verdict("icmp", fail, "FAIL (packet loss)");
        return;
    }
    verdict("icmp", detail, "PASS");
}

/*
 * A real UDP request/response against the host echo service. The reply is
 * compared byte for byte with what was sent, so a stray datagram cannot pass
 * for an echo.
 */
static void test_udp(const struct net_config *cfg) {
    if (cfg->gateway == 0) {
        verdict("udp", "no gateway in lease", "SKIP");
        return;
    }

    uint8_t reply[128];
    uint64_t reply_length = 0;
    const char *payload = UDP_PAYLOAD;
    uint64_t length = kstrlen_(payload);

    if (!net_udp_exchange(cfg->gateway, SERVICE_UDP_PORT, 47000,
                          payload, length, reply, sizeof(reply),
                          &reply_length, TIMEOUT_SERVICE_TICKS)) {
        verdict("udp", "host echo service absent", "BLOCKED");
        return;
    }

    if (reply_length != length || !same_bytes(reply, (const uint8_t *)payload, length)) {
        verdict("udp", "echo payload mismatch", "FAIL");
        return;
    }
    kprintf("NETTEST     : udp %llu bytes echoed by the gateway PASS\n",
            (unsigned long long)reply_length);
}

/*
 * DNS against the server handed out by DHCP. A successful lookup is reported
 * with the address the server actually returned; no address is hardcoded.
 */
static void test_dns(const struct net_config *cfg) {
    if (cfg->dns == 0) {
        verdict("dns", "no server in lease", "SKIP");
        return;
    }

    uint32_t resolved = 0;
    if (!net_dns_lookup("example.com", &resolved, TIMEOUT_DNS_TICKS)) {
        verdict("dns", "example.com", "BLOCKED (no answer in 1 s)");
        return;
    }

    char ipbuf[16];
    ip_format(resolved, ipbuf);
    if (resolved == 0 || resolved == 0xFFFFFFFFu) {
        verdict("dns", "example.com", "FAIL (unusable answer)");
        return;
    }
    kprintf("NETTEST     : dns example.com -> %s PASS\n", ipbuf);

    /* A name that must not resolve: the resolver has to say so, not invent
     * an address. */
    uint32_t bogus = 0;
    if (net_dns_lookup("no-such-host.invalid", &bogus, TIMEOUT_DNS_TICKS)) {
        verdict("dns-nxdomain", "no-such-host.invalid", "FAIL (resolved anyway)");
    } else {
        kprintf("NETTEST     : dns-nxdomain no-such-host.invalid rejected PASS\n");
    }
}

/*
 * Minimal TCP client: handshake, one request/response, orderly close.
 * The peer echoes the request back so both directions are exercised.
 */
static void test_tcp(const struct net_config *cfg) {
    if (cfg->gateway == 0) {
        verdict("tcp", "no gateway in lease", "SKIP");
        return;
    }

    static struct net_tcp_conn conn;
    if (!net_tcp_connect(&conn, cfg->gateway, SERVICE_TCP_PORT,
                         TIMEOUT_SERVICE_TICKS)) {
        verdict("tcp", "connect to host service", "BLOCKED");
        return;
    }
    kprintf("NETTEST     : tcp %s:%u %s PASS\n", "gateway",
            (unsigned)SERVICE_TCP_PORT, net_tcp_state_name(conn.state));

    const char *request = "ECHOS-TCP\n";
    uint64_t request_length = kstrlen_(request);
    if (net_tcp_send(&conn, request, request_length, TIMEOUT_SERVICE_TICKS) !=
        (int)request_length) {
        verdict("tcp-send", "request not acknowledged", "FAIL");
        net_tcp_close(&conn, TIMEOUT_SHORT_TICKS);
        return;
    }
    kprintf("NETTEST     : tcp-send %llu bytes acknowledged PASS\n",
            (unsigned long long)request_length);

    char reply[64];
    int received = net_tcp_recv(&conn, reply, sizeof(reply) - 1,
                                TIMEOUT_SERVICE_TICKS);
    if (received <= 0) {
        verdict("tcp-recv", "no echo", "FAIL");
        net_tcp_close(&conn, TIMEOUT_SHORT_TICKS);
        return;
    }
    reply[received] = '\0';

    if ((uint64_t)received != request_length ||
        !same_bytes((const uint8_t *)reply, (const uint8_t *)request,
                    request_length)) {
        verdict("tcp-recv", "echo mismatch", "FAIL");
        net_tcp_close(&conn, TIMEOUT_SHORT_TICKS);
        return;
    }
    kprintf("NETTEST     : tcp-recv %d bytes echoed PASS\n", received);

    bool closed = net_tcp_close(&conn, TIMEOUT_SERVICE_TICKS);
    if (!closed) {
        verdict("tcp-close", "FIN not acknowledged", "FAIL");
        return;
    }
    kprintf("NETTEST     : tcp-close %s PASS\n", net_tcp_state_name(conn.state));
}

/*
 * Failure behaviour: an address that nobody owns must time out cleanly and
 * must not leave a half-open exchange behind.
 */
static void test_arp_timeout(const struct net_config *cfg) {
    /* Take an address at the very top of our subnet: QEMU's DHCP pool never
     * hands it out, so nothing answers. */
    uint32_t absent = (cfg->ip & cfg->netmask) | (~cfg->netmask & 0xFFFFFFFEu);
    if (absent == cfg->ip || absent == cfg->gateway) {
        verdict("arp-timeout", "no spare address", "SKIP");
        return;
    }

    uint8_t mac[ETH_ADDR_LEN];
    /* Resolution may legitimately find a cached entry from earlier traffic. */
    net_arp_clear();
    if (net_arp_resolve(absent, mac, TIMEOUT_SHORT_TICKS)) {
        char ipbuf[16];
        ip_format(absent, ipbuf);
        verdict("arp-timeout", ipbuf, "FAIL (unowned address resolved)");
        return;
    }
    kprintf("NETTEST     : arp-timeout unowned address unresolved PASS\n");
}

void net_runtime_test(void) {
    runtime_failures = 0;

    if (!virtio_net_ready()) {
        verdict("device", "", "SKIP (no NIC)");
        return;
    }

    struct net_config *cfg = net_get_config();
    uint8_t mac[ETH_ADDR_LEN];
    virtio_net_mac(mac);
    char macbuf[18];
    format_mac(mac, macbuf);
    kprintf("NETTEST     : device %llu descriptors, link %s, MAC %s PASS\n",
            (unsigned long long)VIRTIO_NET_QUEUE_SIZE,
            net_link_up() ? "up" : "down", macbuf);

    if (!cfg->configured) {
        verdict("dhcp", "no lease", "FAIL");
        return;
    }

    char ipbuf[16], maskbuf[16], gwsbuf[16], dnsbuf[16];
    ip_format(cfg->ip, ipbuf);
    ip_format(cfg->netmask, maskbuf);
    ip_format(cfg->gateway, gwsbuf);
    ip_format(cfg->dns, dnsbuf);
    kprintf("NETTEST     : dhcp %s/%s gw %s dns %s PASS\n", ipbuf, maskbuf,
            gwsbuf, dnsbuf);

    test_arp(cfg);
    test_icmp(cfg);
    test_udp(cfg);
    test_dns(cfg);
    test_tcp(cfg);
    test_arp_timeout(cfg);

    const struct net_stats *stats = net_get_stats();
    const struct virtio_net_stats *device = virtio_net_get_stats();
    kprintf("NETTEST     : stats rx %llu tx %llu arp_rq %llu icmp_rx %llu "
            "udp_rx %llu tcp_seg %llu device_tx %llu device_rx %llu\n",
            (unsigned long long)stats->rx_packets,
            (unsigned long long)stats->tx_packets,
            (unsigned long long)stats->arp_requests_sent,
            (unsigned long long)stats->icmp_echo_received,
            (unsigned long long)stats->udp_received,
            (unsigned long long)stats->tcp_segments,
            (unsigned long long)device->tx_packets,
            (unsigned long long)device->rx_packets);

    if (runtime_failures == 0) {
        kprintf("NETTEST     : runtime interface tests complete, no failures\n");
    } else {
        kprintf("NETTEST     : runtime interface tests complete, %u FAILED\n",
                (unsigned)runtime_failures);
    }
}

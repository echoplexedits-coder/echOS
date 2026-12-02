/*
 * EchOS — netstat: the network stack's own counters.
 *
 * Every number is a kernel counter, read through SYS_NETINFO. A non-zero
 * checksum_errors count means the stack rejected a malformed frame, which is
 * exactly the kind of fact a status tool should surface rather than hide.
 */

#include <echos/runtime.h>
#include <echos/abi.h>
#include <echos/netutil.h>
#include <echos/unistd.h>
#include <echos/types.h>

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    struct echos_netinfo info;
    if (echos_syscall3(SYS_NETINFO, (long)&info, (long)sizeof(info), 0) != 0) {
        print_line("netstat: the kernel refused the request");
        return 1;
    }

    printf("device        : %s\n", info.device_up ? "VirtIO-net" : "none");
    printf("link          : %s\n", info.link_up ? "up" : "down");
    printf("lease         : %s\n", info.configured ? "bound" : "none");
    printf("rx packets    : %llu\n", (unsigned long long)info.rx_packets);
    printf("tx packets    : %llu\n", (unsigned long long)info.tx_packets);
    printf("tx dropped    : %llu\n", (unsigned long long)info.tx_dropped);
    printf("arp requests  : %llu\n", (unsigned long long)info.arp_requests);
    printf("arp cache hits: %llu\n", (unsigned long long)info.arp_cache_hits);
    printf("icmp replies  : %llu\n",
           (unsigned long long)info.icmp_replies_received);
    printf("udp received  : %llu\n", (unsigned long long)info.udp_received);
    printf("tcp segments  : %llu\n", (unsigned long long)info.tcp_segments);
    printf("checksum errs : %llu\n", (unsigned long long)info.checksum_errors);
    printf("dhcp offer/ack: %llu/%llu\n", (unsigned long long)info.dhcp_offers,
           (unsigned long long)info.dhcp_acks);
    printf("dns answers   : %llu\n", (unsigned long long)info.dns_answers);
    return 0;
}

/*
 * EchOS — ping: send real ICMP echo requests through the kernel stack.
 *
 *   ping <address> [count]
 *
 * The kernel builds and transmits the frames, matches the replies by identifier
 * and sequence number, and reports the round-trip time it measured with the PIT.
 * This program only formats the result; it never prints a reply the kernel did
 * not receive.
 */

#include <echos/runtime.h>
#include <echos/abi.h>
#include <echos/netutil.h>
#include <echos/unistd.h>
#include <echos/types.h>

int main(int argc, char **argv, char **envp) {
    (void)envp;

    if (argc < 2) {
        print_line("usage: ping <address> [count]");
        return 1;
    }

    uint32_t target = echos_parse_ip(argv[1]);
    if (target == 0) {
        printf("ping: %s is not an address\n", argv[1]);
        return 1;
    }

    uint32_t count = 3;
    if (argc > 2) {
        uint32_t value = 0;
        int digits = 0;
        for (const char *p = argv[2]; *p != '\0'; p++) {
            if (*p < '0' || *p > '9') {
                print_line("ping: count must be a number");
                return 1;
            }
            value = value * 10 + (uint32_t)(*p - '0');
            digits = 1;
        }
        if (!digits || value == 0 || value > 10) {
            print_line("ping: count must be between 1 and 10");
            return 1;
        }
        count = value;
    }

    char text[16];
    echos_format_ip(target, text);
    printf("PING %s: %u echo requests\n", text, count);

    struct echos_netping report;
    int64_t replies = echos_syscall3(SYS_NETPING, target, count,
                                     (uint64_t)&report);
    if (replies < 0) {
        if (replies == -2) {
            printf("ping: %s is not on a configured network\n", text);
        } else {
            printf("ping: the network stack is not available (%lld)\n",
                   (long long)replies);
        }
        return 1;
    }

    /* The kernel reports the round-trip times as a minimum, an average and a
     * maximum; it does not hand back one figure per request, so each reply is
     * printed with its sequence number only. */
    for (uint32_t i = 0; i < report.replies; i++) {
        printf("64 bytes from %s: seq=%u\n", text, i);
    }

    uint32_t loss = report.sent - report.replies;
    printf("--- %s statistics ---\n", text);
    printf("%u transmitted, %u received, %u lost\n", report.sent,
           report.replies, loss);
    if (report.replies != 0) {
        printf("rtt min/avg/max = %u/%u/%u ms\n", report.min_ms,
               report.avg_ms, report.max_ms);
    }

    return report.replies == report.sent ? 0 : 1;
}

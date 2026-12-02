/*
 * EchOS — nslookup: resolve a name with the DNS server DHCP supplied.
 *
 * The kernel encodes the query, transmits it, and parses the A record, including
 * compressed names. A name that does not resolve is reported as a failure, never
 * as a made-up address.
 */

#include <echos/runtime.h>
#include <echos/abi.h>
#include <echos/netutil.h>
#include <echos/unistd.h>
#include <echos/types.h>

int main(int argc, char **argv, char **envp) {
    (void)envp;

    if (argc < 2) {
        print_line("usage: nslookup <hostname>");
        return 1;
    }

    uint32_t address = 0;
    long result = echos_syscall3(SYS_NETDNS, (long)argv[1], (long)&address, 0);
    if (result != 0) {
        if (result == -11) {
            printf("nslookup: %s did not resolve (no answer from the server)\n",
                   argv[1]);
        } else if (result == -19) {
            print_line("nslookup: no DNS server (the interface has no lease)");
        } else {
            printf("nslookup: %s failed (%lld)\n", argv[1], (long long)result);
        }
        return 1;
    }

    char text[16];
    echos_format_ip(address, text);
    printf("%s has address %s\n", argv[1], text);
    return 0;
}

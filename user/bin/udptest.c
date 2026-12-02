/*
 * EchOS — udptest: exchange one UDP datagram with a host-side echo service.
 *
 *   udptest [port]
 *
 * The destination is always the gateway, which under QEMU user networking is
 * the host running the emulator. scripts/net-echo-servers.py listens on port
 * 7000 and echoes whatever it receives. The kernel performs the exchange; this
 * program sends a payload, waits for the reply and compares it byte for byte.
 *
 * Without the host service the call times out and this program says so instead
 * of pretending the datagram was answered.
 */

#include <echos/runtime.h>
#include <echos/abi.h>
#include <echos/netutil.h>
#include <echos/unistd.h>
#include <echos/types.h>

#define DEFAULT_PORT 7000

int main(int argc, char **argv, char **envp) {
    (void)envp;

    uint32_t port = DEFAULT_PORT;
    if (argc > 1) {
        port = 0;
        for (const char *p = argv[1]; *p != '\0'; p++) {
            if (*p < '0' || *p > '9') {
                print_line("udptest: port must be a number");
                return 1;
            }
            port = port * 10 + (uint32_t)(*p - '0');
            if (port > 65535) {
                print_line("udptest: port out of range");
                return 1;
            }
        }
        if (port == 0) {
            print_line("udptest: port must not be zero");
            return 1;
        }
    }

    static const char payload[] = "ECHOS-UDP-ECHO";
    char buffer[64];
    uint64_t length = sizeof(payload) - 1; /* without the NUL */
    for (uint64_t i = 0; i < length; i++) buffer[i] = payload[i];

    int64_t received = echos_syscall3(SYS_NETUDP, port, (uint64_t)buffer,
                                      length);
    if (received < 0) {
        if (received == -11) {
            printf("udptest: no reply on port %u (is the host service "
                   "running?)\n", port);
        } else if (received == -19) {
            print_line("udptest: no gateway (the interface has no lease)");
        } else {
            printf("udptest: exchange failed (%lld)\n", (long long)received);
        }
        return 1;
    }

    if ((uint64_t)received != length) {
        printf("udptest: echo length mismatch: sent %llu, got %lld\n",
               (unsigned long long)length, (long long)received);
        return 1;
    }
    for (uint64_t i = 0; i < length; i++) {
        if (buffer[i] != payload[i]) {
            print_line("udptest: echo payload mismatch");
            return 1;
        }
    }

    printf("udptest: %lld bytes echoed on port %u\n", (long long)received, port);
    return 0;
}

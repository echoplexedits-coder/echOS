/*
 * EchOS — ip: show the live network configuration and route.
 *
 *   ip          address, netmask, gateway, DNS, MAC and link state
 *   ip route    the default route and the on-link network
 *
 * Everything printed comes from SYS_NETINFO, which the kernel fills straight
 * from the configuration the DHCP client accepted. Nothing is hardcoded and
 * nothing is invented when the interface is down.
 */

#include <echos/runtime.h>
#include <echos/abi.h>
#include <echos/netutil.h>
#include <echos/unistd.h>
#include <echos/types.h>

int main(int argc, char **argv, char **envp) {
    (void)envp;

    struct echos_netinfo info;
    if (echos_syscall3(SYS_NETINFO, (long)&info, (long)sizeof(info), 0) != 0) {
        print_line("ip: the kernel refused the request");
        return 1;
    }

    char address[16];
    char mask[16];

    if (argc > 1 && argv[1][0] == 'r') {
        if (!info.configured) {
            print_line("ip route: no default route: the interface has no address");
            return 1;
        }
        echos_format_ip(info.gateway, address);
        echos_format_ip(info.ip & info.netmask, mask);
        printf("default via %s dev eth0\n", address);
        echos_format_ip(info.netmask, address);
        printf("%s/%s dev eth0 scope link\n", mask, address);
        return 0;
    }

    if (!info.device_up) {
        print_line("eth0: no supported Ethernet device");
        return 1;
    }

    if (info.configured) {
        echos_format_ip(info.ip, address);
        echos_format_ip(info.netmask, mask);
        printf("eth0: inet %s netmask %s\n", address, mask);
    } else {
        print_line("eth0: no address (DHCP did not complete)");
    }

    printf("      adapter %s\n", echos_nic_name(info.driver));
    char mac[18];
    echos_format_mac(info.mac, mac);
    printf("      link %s  mac %s\n", info.link_up ? "up" : "down", mac);

    if (info.configured) {
        echos_format_ip(info.gateway, address);
        printf("      gateway %s\n", address);
        echos_format_ip(info.dns, address);
        printf("      dns %s\n", address);
    }
    return 0;
}

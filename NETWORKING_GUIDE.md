# EchOS Networking Guide

## Status: VERIFIED END TO END UNDER QEMU (BIOS), UEFI BOOT PATH UNCHANGED

The stack has now been driven against a real emulated VirtIO-net device. The
result below is the serial output of `scripts/test-network.sh bios`, not a design
claim; `scripts/boot-test.sh bios` also still passes with no NIC attached.

## Architecture

- **Driver**: VirtIO-net PCI device 1AF4:1000, the legacy I/O interface (QEMU's
  `virtio-net-pci` on q35 presents this transitional device)
- **Stack**: Ethernet -> ARP (cache + pending queue + timeout) -> IPv4 ->
  ICMP / UDP / DNS / a minimal TCP client
- **Configuration**: DHCP client (DISCOVER/OFFER/REQUEST/ACK), no hardcoded address
- **Name resolution**: DNS A queries sent as UDP and parsed, including
  compressed names; a name that does not resolve is reported as such

## Verified result (QEMU 8.2.2, q35, BIOS, QEMU user networking)

```
VirtIO-net: legacy device at I/O 0xc040, queues 256/256, 8 descriptors resident, MAC 52:54:00:12:34:56
Net         : MAC 52:54:00:12:34:56, link up
DHCP        : bound 10.0.2.15/255.255.255.0 via 10.0.2.2
NETTEST     : device 8 descriptors, link up, MAC 52:54:00:12:34:56 PASS
NETTEST     : dhcp 10.0.2.15/255.255.255.0 gw 10.0.2.2 dns 10.0.2.3 PASS
NETTEST     : arp 10.0.2.2 is 52:55:0a:00:02:02 PASS
NETTEST     : arp-cache 10.0.2.2 hit after resolution PASS
NETTEST     : icmp echo replies 3/3 rtt avg 0ms PASS
NETTEST     : udp 14 bytes echoed by the gateway PASS
NETTEST     : dns example.com -> 104.20.23.154 PASS
NETTEST     : dns-nxdomain no-such-host.invalid rejected PASS
NETTEST     : tcp gateway:7001 ESTABLISHED PASS
NETTEST     : tcp-send 10 bytes acknowledged PASS
NETTEST     : tcp-recv 10 bytes echoed PASS
NETTEST     : tcp-close TIME-WAIT PASS
NETTEST     : arp-timeout unowned address unresolved PASS
```

The DHCP address, gateway, mask, DNS server and MAC in that log all came from the
device and the DHCP server; nothing in the kernel is hardcoded to those values.
The host-side UDP/TCP echo service (`scripts/net-echo-servers.py`) and the
`filter-dump` capture confirm the same packets independently.

## Bugs this run found (all fixed)

1. `net_checksum()` returned a host-order sum, but every caller stored it into a
   little-endian field of a packed header. Every IP/UDP/ICMP/TCP checksum went on
   the wire byte-swapped and slirp silently dropped the DHCP DISCOVER.
2. IPv4 addresses were written into wire headers without byte swapping, so ARP
   asked "who has 2.2.0.10" while holding 10.0.2.2 and every received frame
   failed the destination test.
3. `VIRTIO_NET_F_MAC` was defined as bit 1 instead of bit 5, so the driver always
   fell back to a locally made-up MAC instead of the device's.
4. TCP had no receive path: only a SYN builder existed. The SYN is now sent by a
   real client with a state table behind it.

## Runtime verification

`net_runtime_test()` runs at boot when a NIC is present and prints one `NETTEST`
line per stage, with one of four verdicts:

- `PASS` the operation completed and its reply was validated
- `FAIL` it was attempted and the environment should have answered
- `BLOCKED` no peer was available (no host service, no upstream DNS)
- `SKIP` the stage could not be attempted (no link, no lease)

`scripts/test-network.sh [bios|uefi]` boots with `-device virtio-net-pci`, starts
the host echo service, captures the NIC traffic and asserts the report.

## Network Utilities

All five are ring 3 programs that reach the kernel through the `SYS_NET*` calls;
none of them invents a result.

- `ip` / `ip route` — the live lease, MAC and link state, and the default route
- `netstat` — the kernel's own packet counters
- `ping <addr> [count]` — real ICMP echo requests with measured round-trip times
- `nslookup <name>` — an A lookup through the DHCP-provided DNS server
- `udptest [port]` — one UDP request/response with the host echo service

Verified from the interactive shell (`scripts/test-net-tools.sh`, which types the
commands through the QEMU monitor and checks the console output):

```
eth0: inet 10.0.2.15 netmask 255.255.255.0
      link up  mac 52:54:00:12:34:56
      gateway 10.0.2.2
      dns 10.0.2.3
default via 10.0.2.2 dev eth0
10.0.2.0/255.255.255.0 dev eth0 scope link
device        : VirtIO-net
lease         : bound
rx packets    : 15
tx packets    : 17
checksum errs : 0
dns answers   : 1
PING 10.0.2.2: 3 echo requests
64 bytes from 10.0.2.2: seq=0
3 transmitted, 3 received, 0 lost
udptest: 14 bytes echoed on port 7000
nslookup: example.com has address ...
nslookup: no-such-host.invalid did not resolve
```

## Configuration

With QEMU user networking no configuration is needed: the DHCP client obtains
`10.0.2.15/24` with gateway `10.0.2.2` and DNS `10.0.2.3`. The gateway is the
host running the emulator, which is why the UDP/TCP echo services are reachable
there. `net_set_config()` still exists for a manual address.

## Limitations

- Only the legacy VirtIO interface (1AF4:1000) is implemented. A modern device
  (1AF4:1041, registers behind PCI capabilities) is recognised and reported, but
  not driven; QEMU's q35 transitional device uses the legacy interface.
- TCP is a client only: handshake, data both ways, orderly close, and RST. There is
  no listener, no retransmission timer beyond three retries, no window scaling,
  no congestion control and no socket API for arbitrary programs.
- No IPv6, no fragmentation/reassembly, no UDP retransmission.
- DNS has no cache and no TCP fallback for truncated answers.
- The UEFI path boots the same kernel and must be re-tested with a NIC attached;
  the last full UEFI boot test with networking did not finish inside the 300 s
  command limit of this environment.
- Physical NIC drivers are not implemented.

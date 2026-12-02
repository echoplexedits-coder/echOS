# EchOS Networking Guide

## Status: EXPERIMENTAL / UNVERIFIED

The networking stack is implemented but not fully tested on real hardware.

## Architecture

- **Driver**: VirtIO-net (PCI device 1AF4:1000/1041)
- **Stack**: Ethernet -> ARP (cache + pending queue) -> IPv4 -> ICMP/UDP/TCP
- **Configuration**: Manual IP, or DHCP client (DISCOVER/OFFER/REQUEST/ACK)
- **Name resolution**: DNS query encoder and A-record parser (synchronous
  query is sent; a live reply has not been observed)

## Supported Protocols

- Ethernet framing
- ARP request/reply
- IPv4 with checksum validation
- ICMP echo request/reply (ping)
- UDP send/receive
- TCP SYN (connection establishment started)

## Network Utilities

- `ping` - Send ICMP echo requests
- `ip` / `ifconfig` - Configure network interface
- `nslookup` - DNS resolution (not yet implemented)
- `wget` - HTTP download (not yet implemented)

## Configuration

Network must be configured manually:
```
ip addr 10.0.2.15/24
ip route 10.0.2.2
```

## What is verified

A device-free self-test (`net_self_test()`) runs at boot and covers the
Internet-checksum vectors, address parse/format, next-hop selection, ARP cache
insert/lookup, DHCP option parsing (including a truncated packet) and DNS query
encoding plus A-record parsing with compression pointers.

## Limitations

- No QEMU run has ever attached a virtio-net device, so neither
  `virtio_net_init()` nor packet transmission/reception is verified
- DHCP is sent but a lease has never been observed; no lease state persists
  across a reboot
- DNS resolution has no retransmission, caching or timeout handling yet
- No TCP connection management (only SYN construction on the wire)
- No HTTP client
- Only the legacy VirtIO device (0x1000) is supported; modern devices are
  reported and skipped
- Physical NIC drivers are not implemented

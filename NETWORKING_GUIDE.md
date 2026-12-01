# EchOS Networking Guide

## Status: EXPERIMENTAL / UNVERIFIED

The networking stack is implemented but not fully tested on real hardware.

## Architecture

- **Driver**: VirtIO-net (PCI device 1AF4:1000/1041)
- **Stack**: Ethernet -> ARP -> IPv4 -> ICMP/UDP/TCP
- **Configuration**: Manual IP or DHCP (DHCP not yet implemented)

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

## Limitations

- No DHCP client yet
- No DNS resolver yet
- No TCP connection management (only SYN)
- No HTTP client
- MAC address resolution via ARP not fully integrated
- Only tested in QEMU with user networking
- Physical NIC drivers not implemented

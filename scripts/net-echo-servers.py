#!/usr/bin/env python3
"""EchOS — host-side echo services for the network runtime tests.

QEMU user-mode networking maps the guest's gateway address (10.0.2.2, the
address DHCP hands out) to the host's loopback interface. The guest therefore
reaches these servers by connecting to <gateway>:<port>.

    UDP 127.0.0.1:7000   echoes every datagram back to its sender
    TCP 127.0.0.1:7001   echoes every byte it receives back to the client

The ports are the contract with kernel/drivers/net_runtime.c
(SERVICE_UDP_PORT / SERVICE_TCP_PORT). Nothing is mocked: the guest's packets
leave the emulated NIC, traverse slirp, and arrive on these real sockets.

Usage: scripts/net-echo-servers.py     (runs until killed)
"""

import socket
import sys
import threading

UDP_PORT = 7000
TCP_PORT = 7001


def udp_echo():
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("127.0.0.1", UDP_PORT))
    sys.stderr.write("SERVICE listening udp 127.0.0.1:%d\n" % UDP_PORT)
    sys.stderr.flush()
    while True:
        data, peer = sock.recvfrom(2048)
        sys.stderr.write("SERVICE udp %d bytes from %s:%d\n" % (len(data), peer[0], peer[1]))
        sys.stderr.flush()
        sock.sendto(data, peer)


def tcp_client(conn, peer):
    with conn:
        sys.stderr.write("SERVICE tcp connection from %s:%d\n" % (peer[0], peer[1]))
        sys.stderr.flush()
        while True:
            data = conn.recv(1024)
            if not data:
                break
            sys.stderr.write("SERVICE tcp %d bytes, echoing\n" % len(data))
            sys.stderr.flush()
            conn.sendall(data)


def tcp_echo():
    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("127.0.0.1", TCP_PORT))
    server.listen(4)
    sys.stderr.write("SERVICE listening tcp 127.0.0.1:%d\n" % TCP_PORT)
    sys.stderr.flush()
    while True:
        conn, peer = server.accept()
        threading.Thread(target=tcp_client, args=(conn, peer), daemon=True).start()


if __name__ == "__main__":
    threading.Thread(target=tcp_echo, daemon=True).start()
    udp_echo()

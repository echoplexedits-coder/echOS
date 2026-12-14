/*
 * EchOS — network address text helpers for user programs.
 *
 * The syscall gate itself is echos_syscall3() from <echos/unistd.h>; this
 * header only holds the conversions the network tools share, so `ip`, `ping`,
 * `nslookup` and `udptest` accept and print addresses the same way.
 */
#ifndef ECHOS_USER_NETUTIL_H
#define ECHOS_USER_NETUTIL_H

#include <echos/types.h>
#include <echos/abi.h>

static inline const char *echos_nic_name(uint8_t driver) {
    if (driver == ECHOS_NIC_E1000) return "Intel E1000";
    if (driver == ECHOS_NIC_VIRTIO) return "VirtIO-net";
    return "No adapter";
}

/* Parse dotted-quad text into the numeric form the kernel uses. Returns 0 when
 * the text is not an address (0.0.0.0 is not a useful destination either). */
static inline uint32_t echos_parse_ip(const char *text) {
    uint32_t parts[4] = {0, 0, 0, 0};
    int part = 0;
    int digits = 0;
    for (const char *p = text; *p != '\0'; p++) {
        if (*p >= '0' && *p <= '9') {
            parts[part] = parts[part] * 10 + (uint32_t)(*p - '0');
            if (parts[part] > 255) return 0;
            digits = 1;
        } else if (*p == '.') {
            if (!digits || part >= 3) return 0;
            part++;
            digits = 0;
        } else {
            return 0;
        }
    }
    if (!digits || part != 3) return 0;
    return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
}

/* Format into a caller-supplied 18-byte buffer, six two-digit groups. */
static inline void echos_format_mac(const unsigned char *mac, char *out) {
    static const char hex[] = "0123456789abcdef";
    int pos = 0;
    for (int i = 0; i < 6; i++) {
        out[pos++] = hex[mac[i] >> 4];
        out[pos++] = hex[mac[i] & 0x0F];
        if (i != 5) out[pos++] = ':';
    }
    out[pos] = '\0';
}

/* Format into a caller-supplied 16-byte buffer. */
static inline void echos_format_ip(uint32_t ip, char *out) {
    int pos = 0;
    for (int i = 3; i >= 0; i--) {
        uint32_t octet = (ip >> (i * 8)) & 0xFFu;
        if (octet >= 100) out[pos++] = (char)('0' + octet / 100);
        if (octet >= 10) out[pos++] = (char)('0' + (octet / 10) % 10);
        out[pos++] = (char)('0' + octet % 10);
        if (i != 0) out[pos++] = '.';
    }
    out[pos] = '\0';
}

#endif /* ECHOS_USER_NETUTIL_H */

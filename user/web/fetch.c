/* Network worker. stdin carries one URL, stdout a bounded reply.
 * No window or graphics object is owned by this process. */
#include <bearssl.h>
#include <echos/web.h>
#include <echos/netutil.h>
#include <echos/datetime.h>

static const br_x509_trust_anchor anchors[] = {
#include "roots.inc"
#ifdef WEB_TEST
#include "test-root.inc"
#endif
};
static struct web_reply reply;
static br_ssl_client_context client;
static br_x509_minimal_context verifier;
static br_sslio_context io;
static unsigned char tlsbuf[BR_SSL_BUFSIZE_BIDI];
static uint64_t deadline;

static int transmit(void *ctx, const unsigned char *data, size_t len) {
    (void)ctx;
    if (getticks() >= deadline) return -1;
    return echos_syscall3(SYS_TCP, TCP_SEND, (long)data, len > 1400 ? 1400 : len);
}

static int receive(void *ctx, unsigned char *data, size_t len) {
    (void)ctx;
    uint64_t now = getticks();
    if (now >= deadline || poll(POLL_TCP, 0,
        deadline-now > 400 ? 400 : deadline-now) != POLL_TCP) return -1;
    int n = echos_syscall3(SYS_TCP, TCP_RECV, (long)data, len > 4096 ? 4096 : len);
    return n > 0 ? n : -1;
}

static const char *handshake(const char *host) {
    unsigned char seed[48];
    if (echos_syscall3(SYS_RANDOM, (long)seed, sizeof(seed), 0) != sizeof(seed))
        return "Hardware randomness unavailable. Enable RDRAND.";
    int64_t utc = rtc_utc();
    if (utc <= 0) return "Cannot verify the certificate without a valid UTC clock.";
    br_ssl_client_init_full(&client, &verifier, anchors, sizeof(anchors)/sizeof(*anchors));
    static const uint16_t suites[] = {
        BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
        BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
        BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
        BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
        BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
        BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384
    };
    br_ssl_engine_set_suites(&client.eng, suites, sizeof(suites)/sizeof(*suites));
    br_ssl_engine_set_versions(&client.eng, BR_TLS12, BR_TLS12);
    br_x509_minimal_set_time(&verifier, utc/86400 + 719528, utc%86400);
    br_ssl_engine_set_buffer(&client.eng, tlsbuf, sizeof(tlsbuf), 1);
    br_ssl_engine_inject_entropy(&client.eng, seed, sizeof(seed));
    memset(seed, 0, sizeof(seed));
    if (!br_ssl_client_reset(&client, host, 0)) return "TLS initialization failed.";
    br_sslio_init(&io, &client.eng, receive, NULL, transmit, NULL);
    return NULL;
}

static char *next_line(char *line) {
    while (*line && !starts(line,"\r\n")) line++;
    if (!*line) return NULL;
    *line = 0;
    return line+2;
}

static int chunks(char *p, char *end) {
    int written = 0;
    while (p < end) {
        char *data = next_line(p);
        if (!data || !*p || *p==';') return -1;
        int size = 0;
        for (; *p && *p != ';'; p++) {
            int d = *p >= '0' && *p <= '9' ? *p-'0' :
                (*p|32) >= 'a' && (*p|32) <= 'f' ? (*p|32)-'a'+10 : -1;
            if (d < 0 || size > WEB_LIMIT) return -1;
            size = size*16 + d;
        }
        if (!size) {
            /* A zero chunk is followed by optional trailers and a blank line. */
            while (data < end) {
                char *trailer = data;
                data = next_line(data);
                if (!data) break;
                if (!*trailer) return written;
            }
            return -1;
        }
        if (end-data < size+2 || !starts(data+size,"\r\n")) return -1;
        memmove(reply.bytes+written, data, size);
        written += size;
        p = data+size+2;
    }
    return -1;
}

static const char *request(char *redirect) {
    char host[254] = {0}, query[896] = "GET ";
    bool tls = reply.tls = starts(reply.url,"https://");
    if (!tls && !starts(reply.url,"http://")) return "Unsupported address.";
    const char *path = reply.url + (tls ? 8 : 7);
    int h = 0;
    while (*path && *path != '/' && *path != '?' && *path != '#') {
        char c = *path++;
        if (h == 253 || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '.' || c == '-')) return "Invalid hostname.";
        host[h++] = c;
    }
    if (!h) return "Missing hostname.";
    uint32_t ip = echos_parse_ip(host);
    if (tls && ip) return "Use a DNS name for certificate verification.";
#ifdef WEB_TEST
    if (!strcmp(host,"web.test") || !strcmp(host,"wrong.test")) ip = 0x0a000202;
#endif
    if (!ip && echos_syscall3(SYS_NETDNS,(long)host,(long)&ip,0))
        return "Name lookup failed. Check the address and DNS in Settings > Network.";
    int pos = 4;
    if (*path != '/') query[pos++] = '/';
    while (*path && *path != '#') {
        if (*path < 33 || *path > 126) return "Invalid request path.";
        query[pos++] = *path++;
    }
    const char *parts[] = {" HTTP/1.0\r\nHost: ",host,"\r\nConnection: close\r\nAccept-Encoding: identity\r\n\r\n"};
    for (int i=0; i<3; i++) pos += strlcpy(query+pos,parts[i],sizeof(query)-pos);
    if (echos_syscall3(SYS_TCP,TCP_OPEN,ip,tls?443:80)) return "Connection failed or network busy.";
    deadline = getticks()+1500;
    if (tls) {
        const char *error = handshake(host);
        if (error) return error;
        if (br_sslio_write_all(&io,query,pos) || br_sslio_flush(&io)) {
            return "TLS handshake or certificate verification failed.";
        }
    } else if (transmit(NULL,(void *)query,pos) != pos) return "HTTP send failed.";
    int total = 0, expected = -1, header = 0;
    while (total < WEB_LIMIT) {
        char *buf = reply.bytes+total;
        int n = tls ? br_sslio_read(&io,buf,WEB_LIMIT-total)
                    : receive(NULL,(void *)buf,WEB_LIMIT-total);
        if (n <= 0) break;
        total += n;
        reply.bytes[total] = 0;
        if (!header) {
            for (int i=total-n > 3 ? total-n-3 : 0; i+4<=total; i++) {
                if (!memcmp(reply.bytes+i,"\r\n\r\n",4)) { header=i+4; break; }
            }
            if (!header) continue;
            if ((!starts(reply.bytes,"http/1.0 ") && !starts(reply.bytes,"http/1.1 ")) ||
                header < 16) return "Invalid HTTP status.";
            for (int i = 9; i < 12; i++)
                if (reply.bytes[i] < '0' || reply.bytes[i] > '9') return "Invalid HTTP status.";
            int code = (reply.bytes[9]-48)*100+(reply.bytes[10]-48)*10+reply.bytes[11]-48;
            char *line = next_line(reply.bytes);
            bool chunked = false;
            while (line && line < reply.bytes+header-2) {
                char *next = next_line(line);
                if (!next) return "Malformed HTTP header.";
                char *v = line;
                while (*v && *v != ':') v++;
                if (*v) v++;
                while (*v == ' ' || *v == '\t') v++;
                if (starts(line,"location:") && (code==301 || code==302 || code==303 || code==307 || code==308)) {
                    if (!resolve_url(redirect,reply.url,v) ||
                        (tls && !starts(redirect,"https://"))) return "Unsafe or invalid redirect.";
                    return NULL;
                }
                if (starts(line,"transfer-encoding:")) {
                    if (!starts(v,"chunked") || v[7]) return "Unsupported transfer encoding.";
                    chunked=true;
                }
                if (starts(line,"content-length:")) {
                    if (expected>=0 || *v<'0' || *v>'9') return "Invalid Content-Length.";
                    expected=0;
                    while (*v >= '0' && *v <= '9' && expected <= WEB_LIMIT)
                        expected=expected*10+*v++-'0';
                    if (*v) return "Invalid Content-Length.";
                    if (expected > WEB_LIMIT-header) return "Response exceeds 128 KiB.";
                }
                line=next;
            }
            if (code < 200 || code >= 300) return "HTTP request was unsuccessful.";
            if (chunked && expected >= 0) return "Ambiguous HTTP response length.";
            if (chunked) expected=-2;
        }
        if (expected >= 0 && total-header >= expected) break;
    }
    if (!header || total-header < expected) return "Incomplete HTTP response.";
    if (expected == -1 && (total == WEB_LIMIT ||
        (tls && br_ssl_engine_last_error(&client.eng)))) return "Incomplete response.";
    if (expected == -2) {
        expected=chunks(reply.bytes+header,reply.bytes+total);
        if (expected < 0) return "Incomplete chunked response.";
    } else {
        if (expected < 0) expected=total-header;
        memmove(reply.bytes, reply.bytes+header, expected);
    }
    reply.length=expected;
    return NULL;
}

int main(void) {
    struct web_request job;
    if (read(0,&job,sizeof(job)) != sizeof(job)) return 1;
    job.url[WEB_URL-1]=0;
    strlcpy(reply.url,job.url,WEB_URL);
    for (int hops=0;;hops++) {
        char redirect[WEB_URL] = {0};
        const char *error = request(redirect);
        echos_syscall3(SYS_TCP,TCP_CLOSE,0,0);
        if (!error && job.image && *redirect && !same_origin(job.url,redirect))
            error="Cross-origin image redirect refused.";
        if (!error && *redirect && hops == 5) error="Too many redirects.";
        if (error) strlcpy(reply.error,error,sizeof(reply.error));
        if (error || !*redirect) break;
        strlcpy(reply.url,redirect,sizeof(reply.url));
    }
    reply.bytes[reply.length]=0;
    int size=__builtin_offsetof(struct web_reply,bytes)+reply.length+1;
    for (int i=0; i<size;) {
        int n=write(1,(char *)&reply+i,size-i>1024?1024:size-i);
        if (n<=0) return 1;
        i+=n;
    }
    return 0;
}

#ifndef ECHOS_WEB_H
#define ECHOS_WEB_H
#include <echos/unistd.h>
#include <echos/string.h>
#define WEB_URL 512
#define WEB_LIMIT (128 * 1024)
struct web_request { char url[WEB_URL]; bool image; };
struct web_reply {
    char url[WEB_URL];
    char error[96];
    int length;
    bool tls;
    char bytes[WEB_LIMIT + 1];
};

static inline bool starts(const char *p, const char *s) {
    while (*s) {
        char c = *p++;
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c != *s++) return false;
    }
    return true;
}

static inline size_t web_scheme(const char *url) {
    return starts(url, "https://") ? 8 : starts(url, "http://") ? 7 : 0;
}

static inline size_t web_authority(const char *url) {
    size_t n = web_scheme(url);
    if (n) while (url[n] && url[n] != '/' && url[n] != '?' && url[n] != '#') n++;
    return n;
}

/* Resolve into separate storage. On failure the result stays empty, so an
 * invalid href cannot accidentally become a local file or a partial URL. */
static inline bool resolve_url(char *out, const char *base, const char *ref) {
    out[0] = 0;
    if (!*ref || *ref == '#') return false;
    size_t scheme = web_scheme(base), prefix = 0;
    bool slash = false;
    if (starts(ref, "//")) {
        if (!scheme) return false;
        prefix = scheme - 2;
    } else if (!web_scheme(ref)) {
        for (const char *p = ref; *p && *p != '/' && *p != '?' && *p != '#'; p++)
            if (*p == ':') return false;
        size_t host = web_authority(base);
        prefix = host;
        if (*ref != '/') {
            if (!host && *base != '/') return false;
            while (base[prefix] && base[prefix] != '?' && base[prefix] != '#') prefix++;
            if (*ref != '?') {
                while (prefix > host && base[prefix-1] != '/') prefix--;
                slash = prefix == host;
            }
        }
    }
    char tmp[WEB_URL];
    if (prefix + slash + strlen(ref) >= sizeof(tmp)) return false;
    memcpy(tmp, base, prefix);
    if (slash) tmp[prefix++] = '/';
    strlcpy(tmp + prefix, ref, sizeof(tmp) - prefix);
    size_t host = web_authority(tmp);
    if (host && host == web_scheme(tmp)) return false;
    if (!host && tmp[0] != '/') return false;
    /* Remove dot segments only from the path. Preserve empty segments and
     * leave the query string byte-for-byte intact. */
    size_t n = host;
    memcpy(out, tmp, host);
    const char *p = tmp + host;
    if (*p == '/') {
        out[n++] = *p++;
        while (*p && *p != '?' && *p != '#') {
            const char *segment = p;
            while (*p && *p != '/' && *p != '?' && *p != '#') p++;
            size_t len = p - segment;
            if (len == 2 && !memcmp(segment, "..", 2)) {
                if (n > host + 1) n--;
                while (n > host + 1 && out[n-1] != '/') n--;
            } else if (len != 1 || *segment != '.') {
                memcpy(out + n, segment, len);
                n += len;
                if (*p == '/') out[n++] = '/';
            }
            if (*p == '/') p++;
        }
    }
    strlcpy(out + n, p, WEB_URL - n);
    return true;
}

static inline bool same_origin(const char *url, const char *other) {
    size_t n = web_authority(url);
    if (n <= web_scheme(url) || n != web_authority(other)) return false;
    for (size_t i = 0; i < n; i++) {
        char a = url[i], b = other[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return false;
    }
    return true;
}
#endif

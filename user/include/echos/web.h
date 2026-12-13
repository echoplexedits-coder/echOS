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

static inline bool resolve_url(char *out, const char *base, const char *ref) {
    out[0] = 0;
    if (!*ref || *ref == '#') return false;
    int prefix = starts(base,"https://") ? 8 : starts(base,"http://") ? 7 : 0;
    size_t n = 0;
    if (starts(ref,"//") && prefix) n = prefix - 2;
    else if (!starts(ref,"http://") && !starts(ref,"https://")) {
        if (prefix) {
            n = prefix;
            while (base[n] && base[n] != '/' && base[n] != '?') n++;
        }
        if (*ref != '/') {
            size_t end = n;
            while (base[end] && base[end] != '?' && base[end] != '#') end++;
            while (end > n && base[end-1] != '/') end--;
            n = end;
        }
    }
    bool slash = n && base[n-1] != '/' && *ref != '/';
    if (n + slash + strlen(ref) >= WEB_URL) return false;
    memcpy(out, base, n);
    if (slash) out[n++] = '/';
    strlcpy(out+n, ref, WEB_URL-n);
    return true;
}
static inline bool same_origin(const char *url,const char *other) {
    int n=starts(url,"https://")?8:starts(url,"http://")?7:0;
    if (!n) return false;
    while (url[n] && url[n]!='/' && url[n]!='?') n++;
    return !strncmp(url,other,n) && (other[n]=='/' || !other[n]);
}

#endif

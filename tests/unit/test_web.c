#include <echos/web.h>
#include <echos/datetime.h>
#include <stdio.h>

static int checks, failures;
#define CHECK(expr) do { checks++; if (!(expr)) { failures++; printf("FAIL %s\n", #expr); } } while (0)

static void resolve(const char *base, const char *ref, const char *expected) {
    char url[WEB_URL];
    bool ok = resolve_url(url, base, ref);
    checks++;
    if (ok != (*expected != 0) || strcmp(url, expected)) {
        printf("FAIL %s + %s -> %s, expected %s\n", base, ref, url, expected);
        failures++;
    }
}

int main(void) {
    const char *base = "https://site.test/a/b/page?q=1#pos";
    resolve(base,"../../img.png","https://site.test/img.png");
    resolve(base,"../../../x","https://site.test/x");
    resolve(base,"./../d/.","https://site.test/a/d/");
    resolve(base,"../..","https://site.test/");
    resolve(base,"?q=/x/../","https://site.test/a/b/page?q=/x/../");
    resolve(base,"//cdn.test/img","https://cdn.test/img");
    resolve(base,"/a//b","https://site.test/a//b");
    resolve(base,"#fragment","");
    resolve(base,"http://example.test","http://example.test");
    resolve(base,"https:///oops","");
    resolve(base,"mailto:user@x","");
    resolve(base,"javascript:void(0)","");
    resolve(base,"file:///hello.txt","");
    resolve("https://site.test?raw","file", "https://site.test/file");
    resolve("/DOC/INDEX.HTM","../HELLO.TXT","/HELLO.TXT");
    resolve("about:home","/HELLO.TXT","/HELLO.TXT");
    char large[WEB_URL+1];
    memset(large,'a',WEB_URL);
    large[WEB_URL]=0;
    resolve(base,large,"");
    CHECK(same_origin(base,"HTTPS://SITE.test?x"));
    CHECK(!same_origin(base,"https://site.test.invalid/x"));
    CHECK(!same_origin(base,"http://site.test/x"));
    CHECK(!same_origin(base,"/local"));
    char value[24];
    CHECK(!format_utc(value,-1));
    CHECK(format_utc(value,946684800) && !strcmp(value,"2000-01-01 00:00:00 UTC"));
    CHECK(format_utc(value,1709251199) && !strcmp(value,"2024-02-29 23:59:59 UTC"));
    CHECK(format_utc(value,1709251200) && !strcmp(value,"2024-03-01 00:00:00 UTC"));
    CHECK(format_utc(value,4102444799LL) && !strcmp(value,"2099-12-31 23:59:59 UTC"));
    CHECK(!format_utc(value,4102444800LL));
    printf("%d web and clock checks, %d failed\n",checks,failures);
    return failures != 0;
}

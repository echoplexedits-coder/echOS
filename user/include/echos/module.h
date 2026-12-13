#ifndef ECHOS_MODULE_H
#define ECHOS_MODULE_H
#include <echos/types.h>

/* Trusted, self-contained x86-64 shared objects. Close before reusing. */
struct module {
    uint8_t *base;
    size_t size, symbols, strings, count, names;
};
bool module_open(struct module *out, const char *path);
void *module_function(const struct module *m, const char *name);
void module_close(struct module *m);
#endif

#ifndef ECHOS_USER_ELF64_H
#define ECHOS_USER_ELF64_H
#include <echos/types.h>

struct header {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t size, stride, count, shsize, shcount, shnames;
};
struct segment {
    uint32_t type, flags;
    uint64_t offset, addr, physical, bytes, memory, alignment;
};
struct symbol {
    uint32_t name;
    uint8_t info, other;
    uint16_t section;
    uint64_t value, size;
};
struct dynamic { uint64_t tag, value; };
struct relocation { uint64_t offset, info, addend; };

#endif

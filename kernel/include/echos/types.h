/* EchOS — freestanding fixed-width types (no host libc) */
#ifndef ECHOS_TYPES_H
#define ECHOS_TYPES_H

/*
 * Use the compiler's own type builtins. They are identical to the
 * definitions in GCC's stdint.h (which limine.h pulls in), so both can be
 * included in the same translation unit without conflicting typedefs.
 */
typedef __UINT8_TYPE__  uint8_t;
typedef __INT8_TYPE__   int8_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __INT16_TYPE__  int16_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __INT32_TYPE__  int32_t;
typedef __UINT64_TYPE__ uint64_t;
typedef __INT64_TYPE__  int64_t;

typedef __SIZE_TYPE__    size_t;
typedef __PTRDIFF_TYPE__ ssize_t;
typedef __UINTPTR_TYPE__ uintptr_t;

typedef _Bool            bool;
#define true  1
#define false 0

#ifndef NULL
#define NULL ((void *)0)
#endif

#endif /* ECHOS_TYPES_H */

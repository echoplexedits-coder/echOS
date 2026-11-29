/*
 * EchOS — the handful of memory and string routines the runtime needs.
 *
 * GCC may emit calls to memcpy/memset/memmove for structure copies and array
 * initialisers even in freestanding code, so these have to exist for any
 * non-trivial program to link. They are deliberately plain: no vector code, no
 * platform tricks, just the semantics the C standard requires.
 */
#ifndef ECHOS_USER_STRING_H
#define ECHOS_USER_STRING_H

#include <echos/types.h>

void *memcpy(void *destination, const void *source, size_t length);
void *memmove(void *destination, const void *source, size_t length);
void *memset(void *destination, int value, size_t length);
int memcmp(const void *left, const void *right, size_t length);

size_t strlen(const char *text);
int strcmp(const char *left, const char *right);
int strncmp(const char *left, const char *right, size_t length);
size_t strlcpy(char *destination, const char *source, size_t size);

#endif /* ECHOS_USER_STRING_H */

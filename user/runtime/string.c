/*
 * EchOS — memory and string routines for user programs.
 *
 * Compiled with -fno-builtin so the compiler never turns one of these into a
 * call to itself.
 */

#include <echos/string.h>
#include <echos/types.h>

void *memcpy(void *destination, const void *source, size_t length) {
    uint8_t *out = destination;
    const uint8_t *in = source;
    for (size_t i = 0; i < length; i++) {
        out[i] = in[i];
    }
    return destination;
}

void *memmove(void *destination, const void *source, size_t length) {
    uint8_t *out = destination;
    const uint8_t *in = source;
    if (out == in || length == 0) {
        return destination;
    }
    if (out < in) {
        for (size_t i = 0; i < length; i++) {
            out[i] = in[i];
        }
    } else {
        for (size_t i = length; i > 0; i--) {
            out[i - 1] = in[i - 1];
        }
    }
    return destination;
}

void *memset(void *destination, int value, size_t length) {
    uint8_t *out = destination;
    for (size_t i = 0; i < length; i++) {
        out[i] = (uint8_t)value;
    }
    return destination;
}

int memcmp(const void *left, const void *right, size_t length) {
    const uint8_t *a = left;
    const uint8_t *b = right;
    for (size_t i = 0; i < length; i++) {
        if (a[i] != b[i]) {
            return (a[i] < b[i]) ? -1 : 1;
        }
    }
    return 0;
}

size_t strlen(const char *text) {
    size_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}

int strcmp(const char *left, const char *right) {
    while (*left != '\0' && *left == *right) {
        left++;
        right++;
    }
    if (*left == *right) {
        return 0;
    }
    return ((uint8_t)*left < (uint8_t)*right) ? -1 : 1;
}

int strncmp(const char *left, const char *right, size_t length) {
    for (size_t i = 0; i < length; i++) {
        if (left[i] != right[i]) {
            return ((uint8_t)left[i] < (uint8_t)right[i]) ? -1 : 1;
        }
        if (left[i] == '\0') {
            return 0;
        }
    }
    return 0;
}

size_t strlcpy(char *destination, const char *source, size_t size) {
    size_t length = strlen(source);
    if (size != 0) {
        size_t copy = (length < size - 1) ? length : size - 1;
        for (size_t i = 0; i < copy; i++) {
            destination[i] = source[i];
        }
        destination[copy] = '\0';
    }
    return length;
}

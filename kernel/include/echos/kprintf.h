/* EchOS — kernel logging */
#ifndef ECHOS_KPRINTF_H
#define ECHOS_KPRINTF_H

#include <echos/types.h>

/*
 * Minimal formatted output, written to the serial console and to the
 * framebuffer console when one is attached.
 *
 * Supported conversions: %s %c %d %i %u %x %X %p %% with optional
 * zero-padding and field width, and 'l' / 'll' length modifiers.
 */
void kprintf(const char *format, ...);

#endif /* ECHOS_KPRINTF_H */

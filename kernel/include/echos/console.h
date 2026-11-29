/* EchOS — linear-framebuffer text console */
#ifndef ECHOS_CONSOLE_H
#define ECHOS_CONSOLE_H

#include <echos/types.h>
#include <limine.h>

#define CONSOLE_CELL_W 16
#define CONSOLE_CELL_H 16

/*
 * Attach the console to the Limine framebuffer.
 * Returns false (and stays inert) when no suitable 32-bit-per-pixel
 * linear framebuffer is available.
 */
bool console_init(struct limine_framebuffer *fb);

void console_clear(void);
void console_putc(char c);
void console_write(const char *text);

/* 0xRRGGBB. Applies to characters drawn after the call. */
void console_set_colors(uint32_t fg, uint32_t bg);
void console_fill(uint32_t rgb);
bool console_ready(void);

/* Basic drawing primitives used by the console and by later milestones. */
void console_draw_rect(uint64_t x, uint64_t y, uint64_t w, uint64_t h, uint32_t rgb);
void console_draw_text(uint64_t x, uint64_t y, const char *text, uint32_t rgb);

#endif /* ECHOS_CONSOLE_H */

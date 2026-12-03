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

/*
 * Detach the framebuffer without resetting the console: logging keeps
 * working over serial, but console output no longer touches the screen.
 * The desktop compositor takes the framebuffer over with this, so kernel
 * messages cannot paint over a drawn desktop.
 */
void console_detach_framebuffer(void);
void console_putc(char c);
void console_write(const char *text);

/* 0xRRGGBB. Applies to characters drawn after the call. */
void console_set_colors(uint32_t fg, uint32_t bg);
void console_fill(uint32_t rgb);
bool console_ready(void);

/* Basic drawing primitives used by the console and by later milestones. */
void console_draw_rect(uint64_t x, uint64_t y, uint64_t w, uint64_t h, uint32_t rgb);
void console_draw_line(uint64_t x0, uint64_t y0, uint64_t x1, uint64_t y1, uint32_t rgb);
void console_draw_circle(uint64_t cx, uint64_t cy, uint64_t r, uint32_t rgb);
void console_blit(uint64_t x, uint64_t y, uint64_t w, uint64_t h, const uint32_t *pixels);
void console_draw_text(uint64_t x, uint64_t y, const char *text, uint32_t rgb);

/* Cursor rendering. */
void console_draw_cursor(uint64_t x, uint64_t y, uint64_t w, uint64_t h);
void console_hide_cursor(void);

/* Double buffering. */
void console_swap_buffers(void);
bool console_double_buffered(void);

/* Draws into an off-screen surface and checks the geometry; no display needed. */
bool console_self_test(void);

#endif /* ECHOS_CONSOLE_H */

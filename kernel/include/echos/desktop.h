/* EchOS — desktop environment (Milestone 19) */
#ifndef ECHOS_DESKTOP_H
#define ECHOS_DESKTOP_H

#include <echos/types.h>

/*
 * Run the desktop. It takes ownership of the Limine framebuffer (the kernel
 * text console is detached at that point, so logging continues over serial
 * only), composes the desktop into a back buffer and never returns. It is
 * entered with `echos.desktop=1`, never on a normal boot.
 */
void desktop_run(void);

/*
 * Off-screen verification of the graphics engine, the window manager and the
 * desktop's own composition rules. It allocates its own surfaces from the
 * heap and checks exact pixels, so it runs on every boot without a display
 * and fails the boot instead of trusting the renderer.
 */
bool desktop_self_test(void);

#endif /* ECHOS_DESKTOP_H */

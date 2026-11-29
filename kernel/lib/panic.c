/* EchOS — kernel panic handler */

#include <echos/panic.h>
#include <echos/kprintf.h>
#include <echos/console.h>
#include <echos/serial.h>
#include <echos/io.h>

void panic(const char *message) {
    interrupts_disable();

    console_set_colors(0xFFC2CE, 0x33070F);
    kprintf("\n*** KERNEL PANIC ***\n");
    if (message != NULL) {
        kprintf("%s\n", message);
    }
    kprintf("\nSystem halted. Reset the machine to boot again.\n");

    cpu_halt_forever();
}

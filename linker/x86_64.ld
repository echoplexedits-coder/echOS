/*
 * EchOS — x86_64 kernel linker script.
 *
 * The kernel is linked into the higher half at 0xffffffff80000000, which is
 * the address Limine maps executables at on x86_64. Limine loads the PT_LOAD
 * segments at their physical addresses and keeps the higher-half mapping in
 * the page tables it installs before jumping to _start.
 *
 * Each segment is page aligned so Limine can apply per-segment permissions
 * (read/execute for text and rodata, read/write for data).
 */

OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)
ENTRY(_start)

PHDRS
{
    text   PT_LOAD FLAGS(5); /* R-X */
    rodata PT_LOAD FLAGS(4); /* R-- */
    data   PT_LOAD FLAGS(6); /* RW- */
}

SECTIONS
{
    . = 0xffffffff80000000;

    __kernel_start = .;

    .text : ALIGN(0x1000)
    {
        KEEP(*(.text.entry))
        *(.text .text.*)
    } :text

    . = ALIGN(0x1000);

    .rodata : ALIGN(0x1000)
    {
        __rodata_start = .;
        *(.rodata .rodata.*)
        __rodata_end = .;
    } :rodata

    /*
     * Limine scans the loaded image for the request markers. Keeping them in
     * a dedicated output section makes the layout explicit and keeps them out
     * of the discarded sections below.
     */
    .limine_requests : ALIGN(0x1000)
    {
        KEEP(*(.limine_requests_start))
        KEEP(*(.limine_requests))
        KEEP(*(.limine_requests_end))
    } :rodata

    . = ALIGN(0x1000);

    .data : ALIGN(0x1000)
    {
        __data_start = .;
        *(.data .data.*)
    } :data

    .bss : ALIGN(0x1000)
    {
        __bss_start = .;
        *(COMMON)
        *(.bss .bss.*)
        __bss_end = .;
    } :data

    __kernel_end = .;

    /DISCARD/ :
    {
        *(.eh_frame)
        *(.eh_frame_hdr)
        *(.note .note.*)
        *(.comment)
        *(.gcc_except_table)
    }
}

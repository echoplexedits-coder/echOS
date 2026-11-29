/*
 * EchOS — link script for native user programs.
 *
 * Three PT_LOAD segments, because the loader is supposed to honour ELF
 * permissions rather than assume one flat mapping:
 *
 *   text    R + X   at 0x400000 (ELF_LOAD_MIN), headers included
 *   rodata  R       no execute
 *   data    R + W   no execute (bss is NOBITS inside it)
 *
 * Every segment starts on a page boundary, so no page is shared between two
 * segments with different permissions. The loader handles shared pages anyway
 * (it merges the flags), but a normal program should not need that.
 *
 * Nothing is loaded above ELF_LOAD_MAX (1 GiB); the stack lives at 0x7FFF...
 * and can therefore never be reached by a program's own segments.
 */

ENTRY(_start)

/*
 * FILEHDR PHDRS puts the ELF header and the program header table inside the
 * first loadable segment, so the loader can compute a valid AT_PHDR for the
 * program (the kernel only advertises it when it really is mapped readable).
 */
PHDRS
{
    text   PT_LOAD FILEHDR PHDRS FLAGS(5); /* PF_R | PF_X */
    rodata PT_LOAD FLAGS(4);               /* PF_R */
    data   PT_LOAD FLAGS(6);               /* PF_R | PF_W */
}

SECTIONS
{
    . = 0x400000 + SIZEOF_HEADERS;

    .text : {
        *(.text .text.*)
    } :text

    . = ALIGN(0x1000);
    .rodata : {
        *(.rodata .rodata.*)
    } :rodata

    . = ALIGN(0x1000);
    .data : {
        *(.data .data.*)
    } :data

    .bss : {
        *(.bss .bss.*)
        *(COMMON)
    } :data

    /* Not part of any loadable segment: debug/dynamic/link metadata. */
    /DISCARD/ : {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame .eh_frame_hdr)
        *(.interp)
        *(.dynamic)
        *(.dynsym)
        *(.dynstr)
        *(.hash)
        *(.gnu.hash)
        *(.rela .rela.*)
        *(.got .got.plt)
    }
}

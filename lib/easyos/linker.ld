/* easyOs kernel - x86-64 ELF linker script for the Limine boot protocol. */
OUTPUT_FORMAT(elf64-x86-64)

/* Limine jumps to _start (defined below), which calls kmain. */
ENTRY(_start)

/*
 * Explicit program headers give Limine control over page permissions:
 * requests RW, code RX, rodata R, remaining data/BSS RW.
 */
PHDRS
{
    limine_requests PT_LOAD FLAGS(0x06); /* read + write */
    text PT_LOAD FLAGS(0x05);            /* read + execute */
    rodata PT_LOAD FLAGS(0x04);          /* read */
    data PT_LOAD FLAGS(0x06);            /* read + write */
}

SECTIONS
{
    /* Topmost 2 GiB, as required by the Limine protocol. */
    . = 0xffffffff80000000;

    .limine_requests : {
        KEEP(*(.limine_requests_start))
        KEEP(*(.limine_requests))
        KEEP(*(.limine_requests_end))
    } :limine_requests

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    .text : {
        *(.text .text.*)
    } :text

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    .rodata : {
        *(.rodata .rodata.*)
    } :rodata

    .note.gnu.build-id : {
        *(.note.gnu.build-id)
    } :rodata

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    .got : {
        *(.got)
    } :data

    .got.plt : {
        *(.got.plt)
    } :data

    .data : {
        *(.data .data.*)
    } :data

    /* .bss is last so the ELF file does not need to store its zeros. */
    .bss : {
        *(.bss .bss.*)
        *(COMMON)
    } :data

    /DISCARD/ : {
        *(.eh_frame*)
        *(.note .note.*)
    }
}

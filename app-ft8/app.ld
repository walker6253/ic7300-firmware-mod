/* FT8.BIN layout. Same as sdk/runtime/app.ld but with a 64 KB coroutine stack:
 * ft8_lib's monitor_process() keeps ~30 KB of FFT temporaries on the stack. */
MEMORY { APP (rwx) : ORIGIN = 0x20610000, LENGTH = 1M }

ENTRY(_hb_start)

SECTIONS
{
    .text : {
        KEEP(*(.hb_header))
        *(.text .text.*)
        *(.rodata .rodata.*)
        *(.data .data.*)
        . = ALIGN(4);
    } > APP

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.*) *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > APP

    .stack (NOLOAD) : {
        . = ALIGN(8);
        . += 64K;
        __hb_stack_top = .;
    } > APP

    __hb_image_end = .;

    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes) *(.comment) }
}

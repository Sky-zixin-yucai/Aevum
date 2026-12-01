/*
 * ESP32-C3 RAM-linked bring-up image.
 *
 * This is NOT yet a flashable ESP image: the C3 ROM bootloader expects an
 * image header and a flash-mapped application.  This linker map is for JTAG /
 * debugger load and for checking that the M-mode startup path fits in C3 SRAM.
 */
ENTRY(_start)

MEMORY
{
    IRAM (rx)  : ORIGIN = 0x40380000, LENGTH = 0x00064000
    DRAM (rw)  : ORIGIN = 0x3FC80000, LENGTH = 0x00064000
}

SECTIONS
{
    .text : {
        KEEP(*(.text.start))
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > IRAM

    .data : {
        __data_start = .;
        *(.data .data.*)
        . = ALIGN(4);
        __data_end = .;
    } > DRAM AT > IRAM

    __data_load_start = LOADADDR(.data);

    .bss : {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > DRAM

    .stack (NOLOAD) : {
        . = ALIGN(16);
        . += 0x4000;
        __stack_top = .;
    } > DRAM

    /DISCARD/ : {
        *(.eh_frame)
        *(.note*)
    }
}

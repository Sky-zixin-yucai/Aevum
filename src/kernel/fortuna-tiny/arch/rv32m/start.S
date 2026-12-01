    .section .text.start, "ax", @progbits
    .global _start
    .type _start, @function

_start:
    la sp, __stack_top

    /* Copy .data from its IRAM load image into DRAM. */
    la t0, __data_load_start
    la t1, __data_start
    la t2, __data_end

1:
    bgeu t1, t2, 2f
    lw t3, 0(t0)
    sw t3, 0(t1)
    addi t0, t0, 4
    addi t1, t1, 4
    j 1b

2:
    /* Clear .bss.  The linker aligns __bss_end to 4 bytes. */
    la t0, __bss_start
    la t1, __bss_end

3:
    bgeu t0, t1, 4f
    sw zero, 0(t0)
    addi t0, t0, 4
    j 3b

4:
    call main

5:
    wfi
    j 5b

    .size _start, . - _start

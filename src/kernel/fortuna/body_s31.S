/*
 * 个体随身的那份权重：训练机存下来的行为网快照，原样压在镜像的 .rodata 里。
 *
 * 它在 RAM 里占一份（SRAM 512 KB 放得下），开机由 main.c 交给 mem_restore
 * 装进核。板子上没有文件系统，所以"带在身上的记忆"只能是镜像的一部分。
 *
 * 内容由 tools/gpu/s31pack.py 从 dist/models/behavior.state 压成板核的容量：
 * 训练件是 3×64，板核是 2×32，这里换的是行的排布，不是数值。
 */

    .section .rodata.fortuna_body, "a"
    .balign 16
    .global fortuna_body_blob
    .global fortuna_body_end
fortuna_body_blob:
    .incbin "build/esp32s31/body_s31.bin"
fortuna_body_end:
    .balign 4

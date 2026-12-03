#ifndef FORTUNA_TINY_TRAP_H
#define FORTUNA_TINY_TRAP_H

#include "types.h"

/*
 * The frame is deliberately larger than the fields below: trap.S uses a
 * 144-byte, 16-byte-aligned frame so a task stack can be switched by moving
 * sp to another saved frame and running the same epilogue.
 */
#define TRAP_FRAME_BYTES 144u

typedef struct {
    uint32_t x1;
    uint32_t x2;
    uint32_t x3;
    uint32_t x4;
    uint32_t x5;
    uint32_t x6;
    uint32_t x7;
    uint32_t x8;
    uint32_t x9;
    uint32_t x10;
    uint32_t x11;
    uint32_t x12;
    uint32_t x13;
    uint32_t x14;
    uint32_t x15;
    uint32_t x16;
    uint32_t x17;
    uint32_t x18;
    uint32_t x19;
    uint32_t x20;
    uint32_t x21;
    uint32_t x22;
    uint32_t x23;
    uint32_t x24;
    uint32_t x25;
    uint32_t x26;
    uint32_t x27;
    uint32_t x28;
    uint32_t x29;
    uint32_t x30;
    uint32_t x31;
    uint32_t mcause;
    uint32_t mepc;
    uint32_t mstatus;
} trap_frame_t;

void trap_init(void);
trap_frame_t *trap_handler(trap_frame_t *frame);

#endif

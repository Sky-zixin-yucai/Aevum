#ifndef AEVUM_COMMON_MEMORIA_REF_FLOAT_H
#define AEVUM_COMMON_MEMORIA_REF_FLOAT_H

#include "memoria.h"

/*
 * Double precision twin of the fixed point core, used only by the host test.
 * It runs the same topology over the same weights and exists to prove that
 * the Q16.16 implementation did not lose the network, not to be shipped.
 */
void ref_float_reset(void);
void ref_float_step(const struct mem_input *in, double drives[MEM_DRIVES],
                    double *density);

#endif

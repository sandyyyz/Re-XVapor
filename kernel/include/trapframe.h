#ifndef __TRAPFRAME_H
#define __TRAPFRAME_H

/* The trapframe is arch-defined (struct trapframe in the arch
 * header that include/arch.h routes to). Generic code may only
 * touch the arch-neutral fields: epc, sp, ra, tp, a0-a7. */
#include "arch.h"

#endif

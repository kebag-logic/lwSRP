/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Fault-injecting allocation port for the fuzz harnesses.
 *
 * fuzz_alloc.c replaces the hosted allocation port (src/ports/alloc.c) in the
 * harness binaries. It counts live allocations, so a harness can require that
 * destroying an application frees everything it allocated, and it can fail
 * one chosen allocation, so receive meets the allocation failures that
 * mrp.h promises to recover from.
 * Issue: kebag-logic/lwSRP#24.
 */
#ifndef LWSRP_FUZZ_ALLOC_H
#define LWSRP_FUZZ_ALLOC_H

#include <stddef.h>

/* Fail the Nth following allocation; zero disables injection. */
void fuzz_alloc_fail_after(unsigned count);

/* Allocations made and not yet freed. */
size_t fuzz_alloc_live(void);

#endif

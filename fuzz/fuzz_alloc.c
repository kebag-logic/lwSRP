/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Fault-injecting allocation port; the contract is in fuzz_alloc.h.
 * shlan_printf discards its output, so a fuzz run's log holds only findings.
 * Issue: kebag-logic/lwSRP#24.
 */
#include <stdlib.h>

#include "fuzz_alloc.h"
#include "ports/alloc.h"

static unsigned remaining;
static size_t live;

void fuzz_alloc_fail_after(unsigned count)
{
    remaining = count;
}

size_t fuzz_alloc_live(void)
{
    return live;
}

static int fail_now(void)
{
    if (remaining != 0u && --remaining == 0u) {
        return 1;
    }
    return 0;
}

static void *counted(void *p)
{
    if (p) {
        ++live;
    }
    return p;
}

void *shlan_malloc(size_t size)
{
    return fail_now() ? NULL : counted(malloc(size));
}

void *shlan_calloc(size_t count, size_t size)
{
    return fail_now() ? NULL : counted(calloc(count, size));
}

void shlan_free(void *p)
{
    if (p) {
        --live;
    }
    free(p);
}

int shlan_printf(const char *fmt, ...)
{
    (void)fmt;
    return 0;
}

/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Fuzz input records, shared by the MRP receive-path harnesses.
 *
 * A harness input is a sequence of records. Each record is one operation
 * octet, a two-octet big-endian payload length and that many payload octets.
 * A record cut short by the end of the input carries the octets that remain.
 * The low nibble of the operation octet selects the operation, modulo the
 * operation count, so every octet value is valid; the high nibble selects
 * the port, modulo the port count. A count that does not divide 16 weights
 * the choice: with eleven operations, the first five each take two of the
 * sixteen nibble values and the rest one; with three ports, port 0 takes six,
 * and with one port every value selects port 0.
 *
 * A received MRPDU is copied into a heap buffer of exactly its length, so
 * AddressSanitizer reports any read past the PDU the parser was handed
 * (IEEE 802.1Q-2018 10.8.3: a PDU's own lengths may not be trusted).
 *
 * Inputs: the libFuzzer input. Outputs: records, PDU copies, and an abort
 * naming the invariant when a harness check fails.
 * Build, run and reproduce: doc/fuzzing.md.
 * Issue: kebag-logic/lwSRP#24.
 */
#ifndef LWSRP_FUZZ_RECORD_H
#define LWSRP_FUZZ_RECORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_RECORD_HEADER 3u

struct fuzz_input {
    const uint8_t *data;
    size_t size;
};

struct fuzz_record {
    uint8_t op;
    const uint8_t *payload;
    size_t len;
};

/* Take the next record; false once the input is used up. */
static inline bool fuzz_next(struct fuzz_input *in, struct fuzz_record *r)
{
    if (in->size < FUZZ_RECORD_HEADER) {
        return false;
    }
    size_t want = ((size_t)in->data[1] << 8) | in->data[2];
    size_t have = in->size - FUZZ_RECORD_HEADER;
    r->op = in->data[0];
    r->payload = in->data + FUZZ_RECORD_HEADER;
    r->len = want < have ? want : have;
    in->data += FUZZ_RECORD_HEADER + r->len;
    in->size -= FUZZ_RECORD_HEADER + r->len;
    return true;
}

/* The first payload octet, or zero for an empty record. */
static inline uint8_t fuzz_arg(const struct fuzz_record *r)
{
    return r->len != 0u ? r->payload[0] : 0u;
}

/* Report a broken harness invariant the way libFuzzer reports a crash. */
static inline void fuzz_fail(const char *what)
{
    fprintf(stderr, "fuzz invariant broken: %s\n", what);
    abort();
}

#define FUZZ_REQUIRE(condition, what) \
    do { \
        if (!(condition)) { \
            fuzz_fail(what); \
        } \
    } while (0)

/* Copy a record's payload into a buffer of exactly its length; free() it. */
static inline uint8_t *fuzz_pdu_copy(const struct fuzz_record *r)
{
    uint8_t *pdu = malloc(r->len);
    FUZZ_REQUIRE(pdu != NULL || r->len == 0u, "PDU copy allocated");
    if (r->len != 0u) {
        memcpy(pdu, r->payload, r->len);
    }
    return pdu;
}

#endif

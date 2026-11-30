/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Stateful record driver shared by the MSRP, MVRP and MMRP harnesses.
 *
 * mrp_fuzz_run() creates one application with MRP_FUZZ_PORTS configured ports
 * (three, or one in the end-station option set), plays the input's records
 * (fuzz_record.h) against it, then destroys it. A record receives an MRPDU
 * through mrp_rx(), ticks the timers, offers a transmit opportunity, declares
 * or withdraws a value, changes a port's role or periodic state, reclaims
 * attributes, arms an allocation failure, or sets a port's transmit capacity.
 * Each harness supplies a target describing its application's local
 * declarations.
 *
 * Beyond the sanitizers, the driver checks the mrp.h contracts it can see:
 * every sent MRPDU fits its buffer and is one the library's own parser
 * accepts (IEEE 802.1Q-2018 10.8.1.2), a port holding a refused PDU refuses
 * receive and local declarations, results are documented error codes, and
 * destroying the application frees every allocation.
 * Issue: kebag-logic/lwSRP#24.
 */
#ifndef LWSRP_FUZZ_MRP_DRIVER_H
#define LWSRP_FUZZ_MRP_DRIVER_H

#include <stddef.h>
#include <stdint.h>

#include "shish_lan/mrp.h"

/* Ports per application: three, so that propagation between ports runs.
 * The end-station build defines one (CMakeLists.txt), the participant its
 * switches are for (doc/integrator.md, one-port propagation). */
#ifndef MRP_FUZZ_PORTS
#define MRP_FUZZ_PORTS 3u
#endif
#define MRP_FUZZ_VALUE_MAX 64u

/* The low nibble of a record's operation octet, modulo MRP_FUZZ_OP_COUNT. */
enum mrp_fuzz_op {
    MRP_FUZZ_OP_RX = 0,
    MRP_FUZZ_OP_TICK,
    MRP_FUZZ_OP_TRANSMIT,
    MRP_FUZZ_OP_SEND_REFUSES,
    MRP_FUZZ_OP_DECLARE,
    MRP_FUZZ_OP_WITHDRAW,
    MRP_FUZZ_OP_ROLE_CHANGE,
    MRP_FUZZ_OP_PERIODIC,
    MRP_FUZZ_OP_RECLAIM,
    MRP_FUZZ_OP_ALLOC_FAIL,
    MRP_FUZZ_OP_CAPACITY,
    MRP_FUZZ_OP_COUNT,
};

/* What the driver needs to know about one MRP application. */
struct mrp_fuzz_target {
    struct mrp_app *(*create)(uint8_t n_ports);
    void (*destroy)(struct mrp_app *app);
    /* The attribute types a local declaration may name. */
    const uint8_t *types;
    unsigned n_types;
    /* A well-formed in-memory value of type, built from any octets. */
    void (*make_value)(uint8_t type, const uint8_t *octets, size_t len, uint8_t value[MRP_FUZZ_VALUE_MAX]);
};

/* Play one fuzz input against a fresh application; always returns 0. */
int mrp_fuzz_run(const struct mrp_fuzz_target *target, const uint8_t *data, size_t size);

/* Abort unless an indication names one of the driver's ports. */
void mrp_fuzz_check_port(uint8_t port_id);

#endif

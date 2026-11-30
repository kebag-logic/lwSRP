/* SPDX-License-Identifier: Apache-2.0 */
/*
 * libFuzzer harness for MVRP receive, mrp_rx() on an MVRP application
 * (IEEE 802.1Q-2018 clause 11.2).
 *
 * The stateful driver (mrp_driver.h) plays each input against an MVRP
 * application of three ports, or one in the end-station option set, whose
 * local declarations name VIDs. Beyond the driver's checks, every registered
 * or deregistered VID must be one the decoder can produce, 1 through 4094
 * (the range mvrp.h gives), however a vector's NumberOfValues runs past the
 * last VID.
 *
 * Build, run and reproduce: doc/fuzzing.md.
 * Issue: kebag-logic/lwSRP#24.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "fuzz_record.h"
#include "mrp_driver.h"
#include "shish_lan/mvrp.h"

static void check_vid(uint8_t port_id, uint16_t vid)
{
    mrp_fuzz_check_port(port_id);
    FUZZ_REQUIRE(vid >= MVRP_VID_MIN && vid <= MVRP_VID_MAX, "an indicated VID is 1 through 4094");
}

static void on_vlan_registered(struct mvrp_ctx *ctx, uint8_t port_id, uint16_t vid, bool is_new)
{
    (void)ctx;
    (void)is_new;
    check_vid(port_id, vid);
}

static void on_vlan_deregistered(struct mvrp_ctx *ctx, uint8_t port_id, uint16_t vid)
{
    (void)ctx;
    check_vid(port_id, vid);
}

static struct mvrp_ctx callbacks = {
    .on_vlan_registered = on_vlan_registered,
    .on_vlan_deregistered = on_vlan_deregistered,
};

/* A big-endian VID from 1 through 4094, as mvrp_declare() stores it. */
static void make_value(uint8_t type, const uint8_t *octets, size_t len, uint8_t value[MRP_FUZZ_VALUE_MAX])
{
    (void)type;
    unsigned raw = len >= 2u ? ((unsigned)octets[0] << 8) | octets[1] : 0u;
    uint16_t vid = (uint16_t)(MVRP_VID_MIN + raw % MVRP_VID_MAX);
    memset(value, 0, MRP_FUZZ_VALUE_MAX);
    value[0] = (uint8_t)(vid >> 8);
    value[1] = (uint8_t)vid;
}

static struct mrp_app *create(uint8_t n_ports)
{
    return mvrp_app_create(n_ports, &callbacks);
}

static const uint8_t types[] = { MVRP_ATTR_TYPE_VID };

static const struct mrp_fuzz_target target = {
    .create = create,
    .destroy = mvrp_app_destroy,
    .types = types,
    .n_types = sizeof types / sizeof types[0],
    .make_value = make_value,
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    return mrp_fuzz_run(&target, data, size);
}

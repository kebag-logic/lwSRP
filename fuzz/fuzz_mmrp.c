/* SPDX-License-Identifier: Apache-2.0 */
/*
 * libFuzzer harness for MMRP receive, mrp_rx() on an MMRP application
 * (IEEE 802.1Q-2018 clauses 10.9 to 10.12).
 *
 * The stateful driver (mrp_driver.h) plays each input against an MMRP
 * application of three ports, or one in the end-station option set, whose
 * local declarations name service requirements and MAC addresses. MMRP
 * shares the MRPDU parser and MAD with MSRP and MVRP, so this harness reaches
 * their common code without AttributeListLength.
 *
 * Build, run and reproduce: doc/fuzzing.md.
 * Issue: kebag-logic/lwSRP#24.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "mrp_driver.h"
#include "shish_lan/mmrp.h"

static void on_mac(struct mmrp_ctx *ctx, uint8_t port_id, const struct mmrp_mac *mac)
{
    (void)ctx;
    (void)mac;
    mrp_fuzz_check_port(port_id);
}

static void on_svc(struct mmrp_ctx *ctx, uint8_t port_id, uint8_t svc)
{
    (void)ctx;
    (void)svc;
    mrp_fuzz_check_port(port_id);
}

static struct mmrp_ctx callbacks = {
    .on_mac_registered = on_mac,
    .on_mac_deregistered = on_mac,
    .on_svc_registered = on_svc,
    .on_svc_deregistered = on_svc,
};

/* A service requirement from mmrp.h, or a six-octet MAC address. */
static void make_value(uint8_t type, const uint8_t *octets, size_t len, uint8_t value[MRP_FUZZ_VALUE_MAX])
{
    memset(value, 0, MRP_FUZZ_VALUE_MAX);
    if (type == MMRP_ATTR_TYPE_SVC) {
        value[0] = len > 0u && (octets[0] & 1u) ? MMRP_SVC_FORWARD_UNREGISTERED : MMRP_SVC_FORWARD_ALL;
        return;
    }
    for (size_t i = 0; i < len && i < MMRP_ATTR_LEN_MAC; ++i) {
        value[i] = octets[i];
    }
}

static struct mrp_app *create(uint8_t n_ports)
{
    return mmrp_app_create(n_ports, &callbacks);
}

static const uint8_t types[] = { MMRP_ATTR_TYPE_SVC, MMRP_ATTR_TYPE_MAC };

static const struct mrp_fuzz_target target = {
    .create = create,
    .destroy = mmrp_app_destroy,
    .types = types,
    .n_types = sizeof types / sizeof types[0],
    .make_value = make_value,
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    return mrp_fuzz_run(&target, data, size);
}

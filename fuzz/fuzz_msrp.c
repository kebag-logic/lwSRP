/* SPDX-License-Identifier: Apache-2.0 */
/*
 * libFuzzer harness for MSRP receive, mrp_rx() on an MSRP application
 * (IEEE 802.1Q-2018 clause 35).
 *
 * The stateful driver (mrp_driver.h) plays each input against an MSRP
 * application of three ports, or one in the end-station option set. Local
 * declarations name Talker Advertise, Talker Failed, Listener and Domain
 * values (35.2.2), so received MRPDUs meet registered, declared, replaced and
 * leaving attributes, and LeaveAll in every state.
 *
 * Beyond the driver's checks, each indication must carry a value the decoder
 * could produce: a Listener declaration other than Ignore (35.2.2.7.2), a
 * three-bit Domain priority (the range msrp.c accepts), and a known type.
 *
 * Build, run and reproduce: doc/fuzzing.md.
 * Issue: kebag-logic/lwSRP#24.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "fuzz_record.h"
#include "mrp_driver.h"
#include "shish_lan/msrp.h"

static uint16_t octets16(const uint8_t *octets, size_t len, size_t at)
{
    uint8_t high = at < len ? octets[at] : 0u;
    uint8_t low = at + 1u < len ? octets[at + 1u] : 0u;
    return (uint16_t)((high << 8) | low);
}

static void copy_octets(uint8_t *to, size_t count, const uint8_t *octets, size_t len, size_t at)
{
    for (size_t i = 0; i < count; ++i) {
        to[i] = at + i < len ? octets[at + i] : 0u;
    }
}

/* Field by field, so the structure's padding stays zero as decode leaves it. */
static void make_talker(const uint8_t *octets, size_t len, struct msrp_talker_adv *t)
{
    copy_octets(t->stream_id.bytes, sizeof t->stream_id.bytes, octets, len, 0u);
    copy_octets(t->dest_mac, sizeof t->dest_mac, octets, len, 8u);
    t->vlan_id = octets16(octets, len, 14u);
    t->max_frame_size = octets16(octets, len, 16u);
    t->max_interval_frames = octets16(octets, len, 18u);
    t->priority_and_rank = len > 20u ? octets[20] : 0u;
    t->accumulated_latency = ((uint32_t)octets16(octets, len, 21u) << 16) | octets16(octets, len, 23u);
}

static void make_value(uint8_t type, const uint8_t *octets, size_t len, uint8_t value[MRP_FUZZ_VALUE_MAX])
{
    memset(value, 0, MRP_FUZZ_VALUE_MAX);
    if (type == MSRP_ATTR_TYPE_TALKER_ADV) {
        make_talker(octets, len, (struct msrp_talker_adv *)(void *)value);
    } else if (type == MSRP_ATTR_TYPE_TALKER_FAILED) {
        struct msrp_talker_failed *f = (struct msrp_talker_failed *)(void *)value;
        make_talker(octets, len, &f->talker);
        copy_octets(f->failure_info, sizeof f->failure_info, octets, len, 25u);
    } else if (type == MSRP_ATTR_TYPE_LISTENER) {
        /* msrp.h: StreamID, then a declaration from Asking Failed to Ready Failed. */
        copy_octets(value, sizeof(struct msrp_stream_id), octets, len, 0u);
        value[sizeof(struct msrp_stream_id)] = (uint8_t)(1u + (len > 8u ? octets[8] : 0u) % 3u);
    } else {
        struct msrp_domain *d = (struct msrp_domain *)(void *)value;
        d->class_id = len > 0u ? octets[0] : 0u;
        d->priority = (uint8_t)((len > 1u ? octets[1] : 0u) % 8u);
        d->vid = octets16(octets, len, 2u);
    }
}

static void on_talker_advertise(struct msrp_ctx *ctx, uint8_t port_id, const struct msrp_talker_adv *attr,
                                bool is_new)
{
    (void)ctx;
    (void)attr;
    (void)is_new;
    mrp_fuzz_check_port(port_id);
}

static void on_talker_failed(struct msrp_ctx *ctx, uint8_t port_id, const struct msrp_talker_failed *attr,
                             bool is_new)
{
    (void)ctx;
    (void)attr;
    (void)is_new;
    mrp_fuzz_check_port(port_id);
}

static void on_listener(struct msrp_ctx *ctx, uint8_t port_id, const struct msrp_stream_id *stream_id,
                        enum msrp_listener_decl decl, bool is_new)
{
    (void)ctx;
    (void)stream_id;
    (void)is_new;
    mrp_fuzz_check_port(port_id);
    FUZZ_REQUIRE(decl >= MSRP_LISTENER_DECL_ASKING_FAILED && decl <= MSRP_LISTENER_DECL_READY_FAILED,
                 "a registered Listener declaration is not Ignore");
}

static void on_leave(struct msrp_ctx *ctx, uint8_t port_id, uint8_t attr_type, const void *attr_val)
{
    (void)ctx;
    (void)attr_val;
    mrp_fuzz_check_port(port_id);
    FUZZ_REQUIRE(attr_type >= MSRP_ATTR_TYPE_TALKER_ADV && attr_type <= MSRP_ATTR_TYPE_DOMAIN,
                 "a Leave indication names an MSRP attribute type");
}

static void on_domain(struct msrp_ctx *ctx, uint8_t port_id, const struct msrp_domain *domain, bool is_new)
{
    (void)ctx;
    (void)is_new;
    mrp_fuzz_check_port(port_id);
    FUZZ_REQUIRE(domain->priority <= 7u, "a registered Domain priority is a priority");
}

static struct msrp_ctx callbacks = {
    .on_talker_advertise = on_talker_advertise,
    .on_talker_failed = on_talker_failed,
    .on_listener = on_listener,
    .on_leave = on_leave,
    .on_domain = on_domain,
};

static struct mrp_app *create(uint8_t n_ports)
{
    return msrp_app_create(n_ports, &callbacks);
}

static const uint8_t types[] = {
    MSRP_ATTR_TYPE_TALKER_ADV, MSRP_ATTR_TYPE_TALKER_FAILED, MSRP_ATTR_TYPE_LISTENER, MSRP_ATTR_TYPE_DOMAIN,
};

static const struct mrp_fuzz_target target = {
    .create = create,
    .destroy = msrp_app_destroy,
    .types = types,
    .n_types = sizeof types / sizeof types[0],
    .make_value = make_value,
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    return mrp_fuzz_run(&target, data, size);
}

/* SPDX-License-Identifier: Apache-2.0 */
/*
 * libFuzzer harness for the MRPDU parser, mrpdu_parse() (IEEE 802.1Q-2018
 * 10.8), with each application's attribute decoding.
 *
 * Input: one octet that selects the application (MSRP, MVRP or MMRP, modulo
 * three), then the MRPDU, copied into a buffer of exactly its length. The
 * parser runs with the selected application's operations, so it decodes
 * VectorHeaders, FirstValues, ThreePacked and FourPacked vectors and LeaveAll
 * as that application's receive path does, without any state machine.
 *
 * Beyond the sanitizers, the harness checks the parser's contract
 * (mrp_pdu.h): the result is zero or a documented error, a rejected PDU
 * delivers no event and no LeaveAll (the whole PDU is validated first,
 * 10.8.3), and every delivered event is an AttributeEvent (10.8.2.5).
 *
 * Build, run and reproduce: doc/fuzzing.md.
 * Issue: kebag-logic/lwSRP#24.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "fuzz_record.h"
#include "shish_lan/error.h"
#include "shish_lan/mmrp.h"
#include "shish_lan/mrp_pdu.h"
#include "shish_lan/msrp.h"
#include "shish_lan/mvrp.h"

enum mrpdu_fuzz_app {
    MRPDU_FUZZ_APP_MSRP = 0,
    MRPDU_FUZZ_APP_MVRP,
    MRPDU_FUZZ_APP_MMRP,
    MRPDU_FUZZ_APP_COUNT,
};

struct delivered {
    const struct mrp_app_ops *ops;
    unsigned events;
    unsigned leave_alls;
};

static void on_attr(void *ctx, uint8_t attr_type, enum mrp_attr_event attr_event, const void *attr_val)
{
    struct delivered *d = ctx;
    (void)attr_val;
    FUZZ_REQUIRE(attr_event <= MRP_ATTR_EVENT_LV, "a delivered event is an AttributeEvent");
    FUZZ_REQUIRE(d->ops->attr_len(attr_type) != 0u, "a delivered event names a known attribute type");
    d->events++;
}

static void on_leaveall(void *ctx, uint8_t attr_type)
{
    struct delivered *d = ctx;
    FUZZ_REQUIRE(d->ops->attr_len(attr_type) != 0u, "a delivered LeaveAll names a known attribute type");
    d->leave_alls++;
}

static struct mrp_app *create(enum mrpdu_fuzz_app app)
{
    static struct msrp_ctx msrp;
    static struct mvrp_ctx mvrp;
    static struct mmrp_ctx mmrp;
    if (app == MRPDU_FUZZ_APP_MSRP) {
        return msrp_app_create(1u, &msrp);
    }
    if (app == MRPDU_FUZZ_APP_MVRP) {
        return mvrp_app_create(1u, &mvrp);
    }
    return mmrp_app_create(1u, &mmrp);
}

static bool documented_result(int r)
{
    return r == 0 || r == -SHLAN_ERROR_INVALID || r == -SHLAN_ERROR_RANGE;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0u) {
        return 0;
    }
    struct mrp_app *app = create((enum mrpdu_fuzz_app)(data[0] % MRPDU_FUZZ_APP_COUNT));
    FUZZ_REQUIRE(app != NULL, "the application is created");
    struct fuzz_record pdu_record = { 0u, data + 1, size - 1u };
    uint8_t *pdu = fuzz_pdu_copy(&pdu_record);
    struct delivered d = { app->ops, 0u, 0u };
    int r = mrpdu_parse(pdu, pdu_record.len, app->ops, on_attr, on_leaveall, &d);
    free(pdu);
    mrp_app_destroy(app);
    FUZZ_REQUIRE(documented_result(r), "mrpdu_parse returns a documented result");
    FUZZ_REQUIRE(r == 0 || (d.events == 0u && d.leave_alls == 0u), "a rejected MRPDU delivers nothing");
    return 0;
}

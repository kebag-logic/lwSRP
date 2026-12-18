/* SPDX-License-Identifier: Apache-2.0 */
#include <cgreen/cgreen.h>
#include <string.h>
#include "shish_lan/mmrp.h"
#include "shish_lan/msrp.h"
#include "shish_lan/mvrp.h"
#include "shish_lan/mrp_pdu.h"
#include "ports/timer.h"
#include "shish_lan/error.h"
#include "fault_alloc.h"

Describe(Boundaries);
static unsigned joins, leaves, maps, decoded, leavealls;
static unsigned indicated_value;
BeforeEach(Boundaries)
{
    joins = leaves = maps = decoded = leavealls = 0;
    allocation_fail_after(0);
    assert_that(allocation_live(), is_equal_to(0));
}
AfterEach(Boundaries)
{
    allocation_fail_after(0);
    assert_that(allocation_live(), is_equal_to(0));
}
static void tick(unsigned n)
{
    while (n--) {
        shlan_timer_tick();
    }
}
static void joined(struct mrp_app *a, uint8_t p, uint8_t t, const void *v, bool n)
{
    (void)a; (void)p; (void)n; ++joins;
    if (t == MSRP_ATTR_TYPE_LISTENER) {
        indicated_value = ((const uint8_t *)v)[8];
    } else if (t == MSRP_ATTR_TYPE_TALKER_ADV) {
        /* Only stream tests inspect this captured value. */
        indicated_value = 0;
    }
}
static void left(struct mrp_app *a, uint8_t p, uint8_t t, const void *v)
{
    (void)a; (void)p; (void)t; (void)v; ++leaves;
}
static uint32_t mapped(const struct mrp_app *a, uint8_t p, uint8_t t, const void *v)
{
    (void)a; (void)p; (void)t; (void)v; ++maps; return 0;
}
static struct mrp_app *application(unsigned kind, unsigned ports, bool propagate)
{
    struct msrp_ctx stream = {0}; struct mvrp_ctx vlan = {0}; struct mmrp_ctx mac = {0};
    struct mrp_app *prototype = kind == 0 ? mvrp_app_create(1, &vlan) :
        kind == 1 ? mmrp_app_create(1, &mac) : msrp_app_create(1, &stream);
    struct mrp_app_ops ops = *prototype->ops;
    ops.join_ind = joined; ops.leave_ind = left; ops.ctx = NULL;
    if (!propagate) {
        ops.map_join = mapped; ops.map_leave = NULL;
    }
    mrp_app_destroy(prototype);
    return mrp_app_create(&ops, (uint8_t)ports);
}
static void attribute(void *ctx, uint8_t t, enum mrp_attr_event e, const void *v)
{
    (void)ctx; (void)t; (void)e; (void)v; ++decoded;
}
static void leaveall(void *ctx, uint8_t t)
{
    (void)ctx; (void)t; ++leavealls;
}
static void unchanged_rejection(struct mrp_app *a, uint8_t *pdu, size_t len)
{
    unsigned before = joins;
    assert_that(mrpdu_parse(pdu, len, a->ops, attribute, leaveall, NULL), is_less_than(0));
    assert_that(decoded + leavealls, is_equal_to(0));
    assert_that(mrp_rx(a, 0, pdu, len), is_less_than(0));
    assert_that(joins, is_equal_to(before));
    assert_that(mrp_attr_visit(a, 0, NULL, NULL), is_equal_to(0));
}
Ensure(Boundaries, application_errors_reject_the_whole_pdu)
{
    struct mrp_app *a = application(2, 1, false);
    uint8_t invalid_first[] = {0,4,4,0,9,0,1,5,8,0,2,0,0,0,
                              3,8,0,14,0,1,1,2,3,4,5,6,0,1,0,128,0,0,0,0};
    unchanged_rejection(a, invalid_first, sizeof(invalid_first));
    uint8_t invalid_last[] = {0,3,8,0,14,0x20,1,1,2,3,4,5,6,0,1,0,128,0,0,
                             4,4,0,9,0,1,5,8,0,2,0,0,0,0,0};
    unchanged_rejection(a, invalid_last, sizeof(invalid_last));
    uint8_t domain[] = {0,4,4,0,9,0,2,5,7,0,2,0,0,0,0,0};
    unchanged_rejection(a, domain, sizeof(domain));
    domain[7] = 255; domain[8] = 6;
    unchanged_rejection(a, domain, sizeof(domain));
    domain[7] = 254;
    assert_that(mrp_rx(a, 0, domain, sizeof(domain)), is_equal_to(0));
    assert_that(joins, is_equal_to(2));
    mrp_app_destroy(a);
}
Ensure(Boundaries, stream_vectors_cannot_wrap_identity_or_destination)
{
    for (uint8_t type = 1; type <= 3; ++type) {
        unsigned alen = type == 1 ? 25 : type == 2 ? 34 : 8;
        unsigned list = 2 + alen + 1 + (type == 3) + 2;
        uint8_t pdu[48] = {0};
        pdu[1] = type; pdu[2] = (uint8_t)alen; pdu[4] = (uint8_t)list;
        pdu[6] = 2; pdu[13] = 255; pdu[14] = 255;
        if (type == 3) {
            pdu[16] = 160; /* Both Listener values Ready. */
        }
        struct mrp_app *a = application(2, 1, false);
        unchanged_rejection(a, pdu, 7 + list);
        pdu[14] = 254;
        assert_that(mrp_rx(a, 0, pdu, 7 + list), is_equal_to(0));
        assert_that(mrp_attr_visit(a, 0, NULL, NULL), is_equal_to(2));
        mrp_app_destroy(a);
        if (type != 3) {
            a = application(2, 1, false);
            pdu[13] = pdu[14] = 0;
            memset(pdu + 15, 255, 6);
            unchanged_rejection(a, pdu, 7 + list);
            pdu[20] = 254;
            assert_that(mrp_rx(a, 0, pdu, 7 + list), is_equal_to(0));
            assert_that(mrp_attr_visit(a, 0, NULL, NULL), is_equal_to(2));
            mrp_app_destroy(a);
        }
    }
}
Ensure(Boundaries, vlan_and_mac_vector_ranges_are_atomic)
{
    uint8_t vlan[] = {0,1,2,0,2,15,254,0,0,0,0,0};
    struct mrp_app *a = application(0, 1, false);
    unchanged_rejection(a, vlan, sizeof(vlan));
    vlan[5] = 255; vlan[6] = 255;
    unchanged_rejection(a, vlan, sizeof(vlan));
    vlan[5] = 15; vlan[6] = 253;
    assert_that(mrp_rx(a, 0, vlan, sizeof(vlan)), is_equal_to(0));
    assert_that(mrp_attr_visit(a, 0, NULL, NULL), is_equal_to(2));
    mrp_app_destroy(a);
    uint8_t mac[] = {0,2,6,0,2,255,255,255,255,255,255,0,0,0,0,0};
    a = application(1, 1, false);
    unchanged_rejection(a, mac, sizeof(mac));
    mac[10] = 254;
    assert_that(mrp_rx(a, 0, mac, sizeof(mac)), is_equal_to(0));
    assert_that(mrp_attr_visit(a, 0, NULL, NULL), is_equal_to(2));
    mrp_app_destroy(a);
}
Ensure(Boundaries, later_versions_skip_unknown_messages_in_every_application)
{
    uint8_t vlan[] = {1,9,1,0,1,7,0,0,0,1,2,0,1,0,2,0,0,0,0,0};
    uint8_t mac[] = {1,9,2,0,1,7,8,0,0,0,2,6,0,1,1,2,3,4,5,6,0,0,0,0,0};
    uint8_t stream[] = {1,9,1,0,6,0,1,7,0,0,0,3,8,0,14,0,1,1,2,3,4,5,6,0,1,0,128,0,0,0,0};
    uint8_t *pdus[] = {vlan, mac, stream};
    size_t sizes[] = {sizeof(vlan), sizeof(mac), sizeof(stream)};
    for (unsigned kind = 0; kind < 3; ++kind) {
        struct mrp_app *a = application(kind, 1, false);
        joins = 0;
        assert_that(mrp_rx(a, 0, pdus[kind], sizes[kind]), is_equal_to(0));
        assert_that(joins, is_equal_to(1));
        assert_that(mrp_attr_visit(a, 0, NULL, NULL), is_equal_to(1));
        mrp_app_destroy(a);
        a = application(kind, 1, false);
        pdus[kind][0] = 0;
        unchanged_rejection(a, pdus[kind], sizes[kind]);
        mrp_app_destroy(a);
    }
}
Ensure(Boundaries, later_versions_skip_unknown_events_but_current_versions_reject_them)
{
    for (unsigned kind = 0; kind < 3; ++kind) {
        uint8_t vlan[] = {1,1,2,0,1,0,9,216,0,1,0,2,0,0,0,0,0};
        uint8_t mac[] = {1,1,1,0,1,1,216,0,1,0,0,0,0,0,0};
        uint8_t stream[] = {1,3,8,0,26,0,1,1,2,3,4,5,6,0,9,216,128,
                           0,1,1,2,3,4,5,6,0,2,0,128,0,0,0,0};
        uint8_t *pdu = kind == 0 ? vlan : kind == 1 ? mac : stream;
        size_t len = kind == 0 ? sizeof(vlan) : kind == 1 ? sizeof(mac) : sizeof(stream);
        for (unsigned event = 216; event <= 255; ++event) {
            unsigned event_at = kind == 0 ? 7 : kind == 1 ? 6 : 15;
            pdu[event_at] = (uint8_t)event;
            struct mrp_app *a = application(kind, 1, false);
            joins = 0;
            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            assert_that(joins, is_equal_to(1));
            assert_that(mrp_attr_visit(a, 0, NULL, NULL), is_equal_to(1));
            mrp_app_destroy(a);
            a = application(kind, 1, false); pdu[0] = 0;
            unchanged_rejection(a, pdu, len);
            mrp_app_destroy(a); pdu[0] = 1;
        }
    }
}
Ensure(Boundaries, reserved_leaveall_events_are_rejected_atomically)
{
    uint8_t pdu[] = {0,1,2,0,1,0,2,0,0,0,1,2,0,1,0,3,0,0,0,0,0};
    for (unsigned la = 2; la <= 7; ++la) {
        struct mrp_app *a = application(0, 1, false);
        pdu[12] = (uint8_t)(la << 5);
        unchanged_rejection(a, pdu, sizeof(pdu));
        mrp_app_destroy(a);
    }
}
struct status {
    enum mrp_appl_state appl;
    enum mrp_reg_state reg;
    unsigned count;
};
static void snapshot(void *ctx, const struct mrp_attr_status *s)
{
    struct status *st = ctx;
    if (s->attr_type == 1) {
        st->appl = s->appl; st->reg = s->reg; ++st->count;
    }
}
static struct status state(struct mrp_app *a, uint8_t p)
{
    struct status st = {0};
    mrp_attr_visit(a, p, snapshot, &st);
    return st;
}
static int accept(void *ctx, uint8_t p, const uint8_t *data, size_t len)
{
    (void)ctx; (void)p; (void)data; (void)len; return 0;
}
static int refuse(void *ctx, uint8_t p, const uint8_t *data, size_t len)
{
    (void)ctx; (void)p; (void)data; (void)len; return -1;
}
Ensure(Boundaries, retained_ports_replay_propagated_join_and_timer_leave_in_order)
{
    for (unsigned withdrawal = 0; withdrawal < 2; ++withdrawal) {
        struct mrp_app *a = application(2, 2, true);
        uint8_t talker[37] = {0,1,25,0,30,0,1}; talker[14] = 1;
        uint8_t tx[256], saved[256];
        struct msrp_domain domain = {6,3,2};
        for (uint8_t p = 0; p < 2; ++p) {
            assert_that(mrp_port_configure(a, p, 20, 60, 10000, 1, true), is_equal_to(0));
            mrp_set_periodic(a, p, false);
        }
        if (withdrawal) {
            assert_that(mrp_rx(a, 0, talker, sizeof(talker)), is_equal_to(0));
            assert_that(mrp_transmit(a, 1, tx, sizeof(tx), accept, NULL), is_equal_to(1));
            tick(20);
            assert_that(mrp_transmit(a, 1, tx, sizeof(tx), accept, NULL), is_equal_to(1));
            tick(20);
            assert_that(state(a, 1).appl, is_equal_to(MRP_APPL_STATE_QA));
        }
        assert_that(mrp_mad_join(a, 1, 4, &domain, true), is_equal_to(0));
        memset(tx, 0, sizeof(tx));
        assert_that(mrp_transmit(a, 1, tx, sizeof(tx), refuse, NULL), is_less_than(0));
        memcpy(saved, tx, sizeof(tx));
        if (!withdrawal) {
            assert_that(mrp_rx(a, 0, talker, sizeof(talker)), is_equal_to(0));
            assert_that(state(a, 1).count, is_equal_to(0));
        } else {
            talker[5] = 0x20; talker[32] = 144;
            assert_that(mrp_rx(a, 0, talker, sizeof(talker)), is_equal_to(0));
            tick(60); /* Timer-driven withdrawal in both profiles. */
            assert_that(state(a, 1).appl, is_equal_to(MRP_APPL_STATE_QA));
            assert_that(mrp_reclaim(a, 0), is_equal_to(1));
        }
        assert_that(mrp_transmit(a, 1, tx, sizeof(tx), accept, NULL), is_equal_to(1));
        assert_that(memcmp(saved, tx, sizeof(tx)), is_equal_to(0));
        assert_that(state(a, 1).count, is_equal_to(1));
        assert_that(state(a, 1).appl, is_equal_to(withdrawal ? MRP_APPL_STATE_LA : MRP_APPL_STATE_VP));
        tick(20);
        assert_that(mrp_transmit(a, 1, tx, sizeof(tx), accept, NULL), is_equal_to(1));
        assert_that(state(a, 1).appl, is_equal_to(withdrawal ? MRP_APPL_STATE_VO : MRP_APPL_STATE_AA));
        mrp_app_destroy(a);
    }
}
Ensure(Boundaries, queued_propagation_owns_values_and_survives_source_reclamation)
{
    struct mrp_app *a = application(2, 2, true);
    uint8_t tx[256]; struct msrp_domain domain = {6,3,2};
    assert_that(mrp_mad_join(a, 1, 4, &domain, true), is_equal_to(0));
    assert_that(mrp_transmit(a, 1, tx, sizeof(tx), refuse, NULL), is_less_than(0));
    uint8_t pdu[37] = {0,1,25,0,30,0,1}; pdu[14] = 1;
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    mrp_port_role_change(a, 0, true); /* Queue Join, then Leave. */
    assert_that(mrp_reclaim(a, 0), is_equal_to(1));
    pdu[14] = 2;
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    memset(pdu, 255, sizeof(pdu));
    assert_that(mrp_transmit(a, 1, tx, sizeof(tx), accept, NULL), is_equal_to(1));
    assert_that(state(a, 1).count, is_equal_to(2));
    /* The last visited Talker is the withdrawn first identity. */
    assert_that(state(a, 1).appl, is_equal_to(MRP_APPL_STATE_VO));
    mrp_app_destroy(a);
}
/* LWSRP_ONE_PORT_MAP calls no policy at one port (doc/integrator.md, one-port propagation). */
#ifndef LWSRP_ONE_PORT_MAP
#define LWSRP_ONE_PORT_MAP 0
#endif
Ensure(Boundaries, registrar_recovery_stops_aging_without_duplicate_join_or_map)
{
    for (unsigned run = 0; run < 4; ++run) {
        const unsigned join = run % 2u ? 3u : 1u, ports = run < 2u ? 1u : 2u;
        const unsigned policy_calls = ports == 1u && LWSRP_ONE_PORT_MAP ? 0u : 1u;
        struct mrp_app *a = application(0, ports, false);
        uint8_t pdu[] = {0,1,2,0,1,0,2,0,0,0,0,0};
        joins = maps = leaves = 0;
        assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
        pdu[7] = 180;
        assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
        assert_that(state(a, 0).reg, is_equal_to(MRP_REG_STATE_LV));
        tick(30); pdu[7] = (uint8_t)(36 * join);
        assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
        assert_that(state(a, 0).reg, is_equal_to(MRP_REG_STATE_IN));
        tick(60);
        assert_that(state(a, 0).reg, is_equal_to(MRP_REG_STATE_IN));
        assert_that(joins, is_equal_to(1)); assert_that(maps, is_equal_to(policy_calls));
        assert_that(leaves, is_equal_to(0));
        mrp_app_destroy(a);
    }
}
struct vid_status {
    uint8_t value[2];
    enum mrp_appl_state appl;
    enum mrp_reg_state reg;
};
static void vid_snapshot(void *ctx, const struct mrp_attr_status *s)
{
    struct vid_status *st = ctx;
    if (memcmp(s->attr_val, st->value, sizeof(st->value)) == 0) {
        st->appl = s->appl; st->reg = s->reg;
    }
}
static struct vid_status vid_state(struct mrp_app *a, uint16_t vid)
{
    struct vid_status st = {{(uint8_t)(vid >> 8), (uint8_t)vid},
                            MRP_APPL_STATE_COUNT, MRP_REG_STATE_COUNT};
    mrp_attr_visit(a, 0, vid_snapshot, &st);
    return st;
}
/* Both VIDs reach QA, registered by a peer, before a LeaveAll that fits just one. */
static struct mrp_app *two_quiet_vlans(void)
{
    struct mrp_app *a = application(0, 1, false);
    uint8_t large[128];
    mrp_set_periodic(a, 0, false);
    for (uint16_t vid = 2; vid < 4; ++vid) {
        assert_that(mvrp_declare(a, 0, vid), is_equal_to(0));
    }
    assert_that(mrp_transmit(a, 0, large, sizeof(large), accept, NULL), is_equal_to(1));
    tick(20);
    assert_that(mrp_transmit(a, 0, large, sizeof(large), accept, NULL), is_equal_to(1));
    uint8_t joined_in[] = {0,1,2,0,1,0,2,36,0,1,0,3,36,0,0,0,0};
    assert_that(mrp_rx(a, 0, joined_in, sizeof(joined_in)), is_equal_to(0));
    tick(1500);
    return a;
}
/* Issue #20: each Applicant takes one of txLA! or txLAF!, and no local rLA!. */
Ensure(Boundaries, committed_leaveall_gives_each_applicant_one_leaveall_event)
{
    struct mrp_app *a = two_quiet_vlans();
    uint8_t tx[20];
    assert_that(mrp_transmit(a, 0, tx, sizeof(tx), accept, NULL), is_equal_to(1));
    /* LeaveAll, then the fitting VID 3's JoinIn (IEEE 802.1Q-2018 10.8.1.2). */
    const uint8_t sent[] = {0, 1, 2, 0x20, 0, 0, 0, 0, 1, 0, 3, 36, 0, 0, 0, 0};
    assert_that(memcmp(tx, sent, sizeof(sent)), is_equal_to(0));
    /* Fitting QA -txLA!/sJ-> QA; omitted QA -txLAF!-> VP (Table 10-3). */
    assert_that(vid_state(a, 3).appl, is_equal_to(MRP_APPL_STATE_QA));
    assert_that(vid_state(a, 2).appl, is_equal_to(MRP_APPL_STATE_VP));
    /* Both Registrars take the LeaveAll: txLA! for VID 3, the sLA's rLA! for VID 2. */
    assert_that(vid_state(a, 3).reg, is_equal_to(MRP_REG_STATE_LV));
    assert_that(vid_state(a, 2).reg, is_equal_to(MRP_REG_STATE_LV));
    mrp_app_destroy(a);
}
static unsigned local_rla, applicant_rla, omitted_txlaf, fitted_txla;
static void events(void *ctx, const struct mrp_transition *t)
{
    (void)ctx;
    if (t->event == MRP_EVENT_RLA) {
        ++local_rla;
        applicant_rla += t->appl_from != t->appl_to;
    }
    if (t->event == MRP_EVENT_TXLAF) { ++omitted_txlaf; }
    if (t->event == MRP_EVENT_TXLA) { ++fitted_txla; }
}
Ensure(Boundaries, full_leaveall_reports_each_required_transition)
{
    struct mrp_app *a = two_quiet_vlans();
    uint8_t tx[20];
    local_rla = applicant_rla = omitted_txlaf = fitted_txla = 0;
    mrp_set_observer(a, events, NULL);
    assert_that(mrp_transmit(a, 0, tx, sizeof(tx), accept, NULL), is_equal_to(1));
    /* VID 3: txLA! (IN -> LV). VID 2: txLAF! (QA -> VP), then the sLA's rLA!
     * for its Registrar alone (IN -> LV, 10.7.6.6). */
    assert_that(fitted_txla, is_equal_to(1));
    assert_that(omitted_txlaf, is_equal_to(1));
    assert_that(local_rla, is_equal_to(1));
    assert_that(applicant_rla, is_equal_to(0));
    mrp_app_destroy(a);
}
Ensure(Boundaries, leaving_observer_is_retained_until_its_pending_transmission)
{
    struct mrp_app *a = application(0, 1, false);
    uint8_t pdu[] = {0,1,2,0,1,0,2,36,0,0,0,0}, tx[64];
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    pdu[7] = 180;
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    tick(MRP_LEAVE_TIME_CS + 1u);
    assert_that(state(a, 0).reg, is_equal_to(MRP_REG_STATE_MT));
    assert_that(state(a, 0).appl, is_equal_to(MRP_APPL_STATE_LO));
    assert_that(mrp_reclaim(a, 0), is_equal_to(0));
    assert_that(mrp_transmit(a, 0, tx, sizeof(tx), accept, NULL), is_equal_to(1));
    assert_that(mrp_reclaim(a, 0), is_equal_to(1));
    mrp_app_destroy(a);
}
Ensure(Boundaries, received_leaveall_restarts_the_participant_deadline)
{
    struct mrp_app *a = application(0, 1, false);
    assert_that(mrp_port_configure(a, 0, 20, 60, 1000, 1, false), is_equal_to(0));
    tick(900);
    uint8_t pdu[] = {0,1,2,0x20,0,0,0,0,0,0,0};
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    tick(999);
    enum mrp_la_state la;
    mrp_port_status(a, 0, &la, NULL);
    assert_that(la, is_equal_to(MRP_LA_STATE_PASSIVE));
    tick(500); mrp_port_status(a, 0, &la, NULL);
    assert_that(la, is_equal_to(MRP_LA_STATE_ACTIVE));
    mrp_app_destroy(a);
}
static size_t stream_pdu(uint8_t *pdu, bool listener, unsigned value,
                         unsigned event, bool leave_all)
{
    size_t len = listener ? 21 : 37;
    memset(pdu, 0, len);
    pdu[1] = listener ? 3 : 1;
    pdu[2] = listener ? 8 : 25;
    pdu[4] = listener ? 14 : 30;
    pdu[5] = leave_all ? 0x20 : 0;
    pdu[6] = 1; pdu[14] = 1;
    if (listener) {
        pdu[15] = (uint8_t)(36 * event);
        pdu[16] = (uint8_t)(value << 6);
    } else {
        pdu[23] = (uint8_t)(value >> 8); pdu[24] = (uint8_t)value;
        pdu[32] = (uint8_t)(36 * event);
    }
    return len;
}
struct stream_state {
    unsigned value;
    enum mrp_reg_state reg;
    enum mrp_appl_state appl;
};
static void stream_snapshot(void *ctx, const struct mrp_attr_status *s)
{
    struct stream_state *st = ctx;
    if (s->attr_type == MSRP_ATTR_TYPE_TALKER_ADV) {
        st->value = ((const struct msrp_talker_adv *)s->attr_val)->max_frame_size;
    } else if (s->attr_type == MSRP_ATTR_TYPE_LISTENER) {
        st->value = ((const uint8_t *)s->attr_val)[8];
    } else {
        return;
    }
    st->reg = s->reg; st->appl = s->appl;
}
static struct stream_state stream_state(struct mrp_app *a, uint8_t port)
{
    struct stream_state st = {0};
    mrp_attr_visit(a, port, stream_snapshot, &st);
    return st;
}
static uint32_t stream_targets(const struct mrp_app *a, uint8_t p, uint8_t t, const void *v)
{
    (void)a; (void)t; (void)v; ++maps;
    return p == 0 ? 6u : 0;
}
static void stream_joined(struct mrp_app *a, uint8_t p, uint8_t t, const void *v, bool n)
{
    joined(a, p, t, v, n);
    if (t == MSRP_ATTR_TYPE_TALKER_ADV) {
        indicated_value = ((const struct msrp_talker_adv *)v)->max_frame_size;
    }
}
static struct mrp_app *stream_bridge(void)
{
    struct mrp_app *base = application(2, 1, true);
    struct mrp_app_ops ops = *base->ops;
    ops.join_ind = stream_joined;
    ops.map_join = stream_targets; ops.map_leave = stream_targets;
    mrp_app_destroy(base);
    struct mrp_app *a = mrp_app_create(&ops, 3);
    for (uint8_t p = 0; p < 3; ++p) {
        assert_that(mrp_port_configure(a, p, 20, 60, 10000, 1, true), is_equal_to(0));
        mrp_set_periodic(a, p, false);
    }
    return a;
}
static void changed_after_leaveall(bool transmitted)
{
    for (unsigned listener = 0; listener < 2; ++listener) {
        for (unsigned event = 1; event <= 3; event += 2) {
            struct mrp_app *a = stream_bridge();
            uint8_t pdu[64], tx[256];
            unsigned old = listener ? 2 : 100, next = listener ? 1 : 200;
            size_t len = stream_pdu(pdu, listener, old, event, false);
            joins = leaves = maps = 0;
            if (transmitted) {
                assert_that(mrp_port_configure(a, 0, 20, 60, 1000, 1, true), is_equal_to(0));
            }
            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            if (transmitted) {
                tick(1500);
                assert_that(mrp_transmit(a, 0, tx, sizeof(tx), accept, NULL), is_equal_to(1));
            } else {
                /* A LeaveAll-only message enters LV without renewing the value. */
                pdu[5] = 0x20; pdu[6] = 0;
                pdu[4] = listener ? 12 : 29;
                len = listener ? 19 : 36;
                memset(pdu + 7 + pdu[2], 0, 4);
                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            }
            assert_that(stream_state(a, 0).reg, is_equal_to(MRP_REG_STATE_LV));
            len = stream_pdu(pdu, listener, next, event, false);
            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            assert_that(joins, is_equal_to(2));
            assert_that(indicated_value, is_equal_to(next));
            assert_that(maps, is_equal_to(2));
            assert_that(leaves, is_equal_to(0));
            assert_that(stream_state(a, 0).reg, is_equal_to(MRP_REG_STATE_IN));
            assert_that(stream_state(a, 1).value, is_equal_to(next));
            assert_that(stream_state(a, 2).value, is_equal_to(next));
            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            tick(60);
            assert_that(joins, is_equal_to(2));
            assert_that(leaves, is_equal_to(0));
            mrp_app_destroy(a);
        }
    }
}
Ensure(Boundaries, changed_values_after_received_leaveall_are_indicated_and_propagated)
{
    changed_after_leaveall(false);
}
Ensure(Boundaries, changed_values_after_transmitted_leaveall_are_indicated_and_propagated)
{
    changed_after_leaveall(true);
}
Ensure(Boundaries, unknown_stream_layout_uses_attribute_list_length)
{
    uint8_t pdu[] = {1,9,1,0,8,0,1,7,36,0,0,0xaa,0xbb,
                    3,8,0,14,0,1,1,2,3,4,5,6,0,1,36,128,0,0,0,0};
    struct mrp_app *a = application(2, 1, false);
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    assert_that(joins, is_equal_to(1));
    assert_that(indicated_value, is_equal_to(2));
    mrp_app_destroy(a);
    a = application(2, 1, false); pdu[0] = 0;
    unchanged_rejection(a, pdu, sizeof(pdu));
    mrp_app_destroy(a);
}
Ensure(Boundaries, unknown_generic_messages_reject_zero_attribute_length)
{
    uint8_t pdu[] = {1,9,0,0,1,0,0,0,1,2,0,1,0,2,0,0,0,0,0};
    for (unsigned kind = 0; kind < 2; ++kind) {
        struct mrp_app *a = application(kind, 1, false);
        uint8_t mac[] = {1,9,0,0,1,0,0,0,1,1,0,1,0,0,0,0,0,0};
        unchanged_rejection(a, kind == 0 ? pdu : mac, kind == 0 ? sizeof(pdu) : sizeof(mac));
        mrp_app_destroy(a);
    }
}
Ensure(Boundaries, changed_value_allocation_failure_preserves_retry)
{
    for (unsigned listener = 0; listener < 2; ++listener) {
        for (unsigned lv = 0; lv < 2; ++lv) {
            struct mrp_app *a = stream_bridge();
            unsigned old = listener ? 2 : 100, next = listener ? 1 : 200;
            uint8_t pdu[64]; size_t len = stream_pdu(pdu, listener, old, 1, false);
            joins = leaves = 0;
            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            len = stream_pdu(pdu, listener, next, 1, lv);
            allocation_fail_after(2); /* Partial reservation must be discarded. */
            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(-SHLAN_ERROR_NO_MEMORY));
            assert_that(joins, is_equal_to(1));
            assert_that(indicated_value, is_equal_to(old));
            assert_that(stream_state(a, 0).value, is_equal_to(old));
            assert_that(stream_state(a, 0).reg, is_equal_to(lv ? MRP_REG_STATE_LV : MRP_REG_STATE_IN));
            assert_that(stream_state(a, 1).value, is_equal_to(old));
            assert_that(stream_state(a, 2).value, is_equal_to(old));
            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            assert_that(joins, is_equal_to(2));
            assert_that(stream_state(a, 0).value, is_equal_to(next));
            assert_that(stream_state(a, 1).value, is_equal_to(next));
            assert_that(stream_state(a, 2).value, is_equal_to(next));
            mrp_app_destroy(a);
        }
    }
}
Ensure(Boundaries, reservation_failure_is_reported_without_partial_publication)
{
    struct mrp_app *a = stream_bridge();
    assert_that(mrp_port_configure(a, 0, 20, 60, 10000, 1, false), is_equal_to(0));
    uint8_t pdu[64], tx[256]; size_t len = stream_pdu(pdu, false, 100, 1, false);
    allocation_fail_after(3); /* Source instance, first reservation, then fail. */
    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(-SHLAN_ERROR_NO_MEMORY));
    assert_that(joins, is_equal_to(0)); assert_that(maps, is_equal_to(0));
    assert_that(stream_state(a, 0).reg, is_equal_to(MRP_REG_STATE_MT));
    assert_that(stream_state(a, 0).appl, is_equal_to(MRP_APPL_STATE_VO));
    for (uint8_t p = 1; p < 3; ++p) {
        assert_that(mrp_transmit(a, p, tx, sizeof(tx), accept, NULL), is_equal_to(0));
        assert_that(mrp_attr_visit(a, p, NULL, NULL), is_equal_to(0));
    }
    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
    assert_that(joins, is_equal_to(1));
    assert_that(stream_state(a, 1).value, is_equal_to(100));
    assert_that(stream_state(a, 2).value, is_equal_to(100));
    mrp_app_destroy(a);
}
Ensure(Boundaries, timer_allocation_failure_rolls_back_and_retries)
{
    struct mrp_app *a = stream_bridge();
    uint8_t pdu[64]; size_t len = stream_pdu(pdu, false, 100, 1, false);
    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
    /* LeaveAll plus Mt starts the IEEE deadline in both profiles. */
    stream_pdu(pdu, false, 100, 4, true);
    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
    tick(59); allocation_fail_after(2); tick(1);
    assert_that(leaves, is_equal_to(0));
    assert_that(stream_state(a, 0).reg, is_equal_to(MRP_REG_STATE_LV));
    tick(1);
    assert_that(leaves, is_equal_to(1));
    assert_that(stream_state(a, 0).reg, is_equal_to(MRP_REG_STATE_MT));
    assert_that(stream_state(a, 1).appl, is_equal_to(MRP_APPL_STATE_VO));
    assert_that(stream_state(a, 2).appl, is_equal_to(MRP_APPL_STATE_VO));
    mrp_app_destroy(a);
}
static void retain_target(struct mrp_app *a, uint8_t *tx, size_t len)
{
    struct msrp_domain d = {6,3,2};
    assert_that(mrp_mad_join(a, 1, 4, &d, true), is_equal_to(0));
    assert_that(mrp_transmit(a, 1, tx, len, refuse, NULL), is_less_than(0));
}
Ensure(Boundaries, failed_commit_replay_is_retried_by_the_next_poll)
{
    struct mrp_app *a = stream_bridge();
    uint8_t pdu[64], tx[256], saved[256];
    retain_target(a, tx, sizeof(tx)); memcpy(saved, tx, sizeof(tx));
    size_t len = stream_pdu(pdu, false, 100, 1, false);
    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
    allocation_fail_after(1);
    assert_that(mrp_transmit(a, 1, tx, sizeof(tx), accept, NULL), is_equal_to(1));
    assert_that(memcmp(tx, saved, sizeof(tx)), is_equal_to(0));
    assert_that(stream_state(a, 1).value, is_equal_to(0));
    (void)mrp_transmit(a, 1, tx, sizeof(tx), accept, NULL);
    assert_that(stream_state(a, 1).value, is_equal_to(100));
    mrp_app_destroy(a);
}
Ensure(Boundaries, destroy_releases_all_queued_allocations)
{
    size_t before = allocation_live();
    struct mrp_app *a = stream_bridge();
    uint8_t pdu[64], tx[256]; retain_target(a, tx, sizeof(tx));
    size_t len = stream_pdu(pdu, false, 100, 1, false);
    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
    mrp_app_destroy(a);
    assert_that(allocation_live(), is_equal_to(before));
}
static unsigned join_seen, leave_seen;
static uint32_t join_after_indication(const struct mrp_app *a, uint8_t p, uint8_t t, const void *v)
{
    (void)a; (void)p; (void)t; (void)v;
    join_seen = joins;
    return joins ? 2u : 0;
}
static uint32_t leave_after_indication(const struct mrp_app *a, uint8_t p, uint8_t t, const void *v)
{
    (void)a; (void)p; (void)t; (void)v;
    leave_seen = leaves;
    return leaves ? 2u : 0;
}
Ensure(Boundaries, propagation_policy_observes_completed_host_indications)
{
    struct mrp_app *base = application(0, 1, false);
    struct mrp_app_ops ops = *base->ops;
    ops.map_join = join_after_indication; ops.map_leave = leave_after_indication;
    mrp_app_destroy(base);
    struct mrp_app *a = mrp_app_create(&ops, 2);
    uint8_t pdu[] = {0,1,2,0,1,0,2,0,0,0,0,0};
    join_seen = leave_seen = 0;
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    assert_that(join_seen, is_equal_to(1));
    assert_that(mrp_attr_visit(a, 1, NULL, NULL), is_equal_to(1));
    pdu[7] = 180;
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    tick(60);
    assert_that(leave_seen, is_equal_to(1));
    assert_that(state(a, 1).appl, is_equal_to(MRP_APPL_STATE_VO));
    mrp_app_destroy(a);
}
Ensure(Boundaries, flush_allocation_failures_retry_withdrawal_on_the_next_tick)
{
    for (unsigned repeats = 0; repeats <= 2; ++repeats) {
        for (unsigned lv = 0; lv < 2; ++lv) {
            for (unsigned fault = 0; fault <= 3; ++fault) {
                struct mrp_app *a = stream_bridge();
                uint8_t pdu[64];
                size_t len = stream_pdu(pdu, false, 100, 1, false);
                joins = leaves = maps = 0;
                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                if (lv) {
                    stream_pdu(pdu, false, 100, 4, true);
                    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                }
                allocation_fail_after(fault);
                mrp_port_role_change(a, 0, true);
                assert_that(leaves, is_equal_to(fault ? 0 : 1));
                assert_that(stream_state(a, 0).reg,
                            is_equal_to(fault ? MRP_REG_STATE_LV : MRP_REG_STATE_MT));
                assert_that(allocation_failures(), is_equal_to(fault ? 1 : 0));
                for (unsigned retry = 0; fault && retry < repeats; ++retry) {
                    /* Each failed tick must actually attempt the reservation. */
                    allocation_fail_after(fault);
                    tick(1);
                    assert_that(allocation_failures(), is_equal_to(1));
                    assert_that(leaves, is_equal_to(0));
                    assert_that(stream_state(a, 0).reg, is_equal_to(MRP_REG_STATE_LV));
                }
                allocation_fail_after(0);
                tick(1);
                assert_that(leaves, is_equal_to(1));
                assert_that(maps, is_equal_to(2));
                assert_that(stream_state(a, 0).reg, is_equal_to(MRP_REG_STATE_MT));
                assert_that(stream_state(a, 1).appl, is_equal_to(MRP_APPL_STATE_VO));
                assert_that(stream_state(a, 2).appl, is_equal_to(MRP_APPL_STATE_VO));
                len = stream_pdu(pdu, false, 100, 1, false);
                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                tick(2);
                assert_that(joins, is_equal_to(2));
                assert_that(leaves, is_equal_to(1));
                assert_that(stream_state(a, 0).reg, is_equal_to(MRP_REG_STATE_IN));
                mrp_app_destroy(a);
                assert_that(allocation_live(), is_equal_to(0));
            }
        }
    }
}

static unsigned indication_order[8], indication_values[8], indication_count;
static unsigned registration_value(uint8_t type, const void *value)
{
    if (type == MSRP_ATTR_TYPE_LISTENER) {
        return ((const uint8_t *)value)[8];
    }
    return ((const struct msrp_talker_adv *)value)->max_frame_size;
}
static void ordered_join(struct mrp_app *a, uint8_t p, uint8_t t, const void *v, bool n)
{
    joined(a, p, t, v, n);
    if (indication_count < 8) {
        indication_values[indication_count] = registration_value(t, v);
        indication_order[indication_count++] = t;
    }
}
static void ordered_leave(struct mrp_app *a, uint8_t p, uint8_t t, const void *v)
{
    left(a, p, t, v);
    if (indication_count < 8) {
        indication_values[indication_count] = registration_value(t, v);
        indication_order[indication_count++] = 10u + t;
    }
}
struct typed_state {
    uint8_t type;
    unsigned sid;
    struct status state;
};
static void typed_snapshot(void *ctx, const struct mrp_attr_status *s)
{
    struct typed_state *st = ctx;
    if (s->attr_type == st->type && ((const uint8_t *)s->attr_val)[7] == st->sid) {
        st->state.appl = s->appl;
        st->state.reg = s->reg;
        ++st->state.count;
    }
}
static struct status typed_state(struct mrp_app *a, uint8_t port, uint8_t type, unsigned sid)
{
    struct typed_state st = {.type = type, .sid = sid};
    mrp_attr_visit(a, port, typed_snapshot, &st);
    return st.state;
}
static size_t talker_pdu(uint8_t *pdu, unsigned type)
{
    size_t len = stream_pdu(pdu, false, 100, 1, false);
    if (type == MSRP_ATTR_TYPE_TALKER_FAILED) {
        memset(pdu + 32, 0, 14);
        pdu[1] = 2; pdu[2] = 34; pdu[4] = 39;
        pdu[40] = 1; pdu[41] = 36;
        len = 46;
    }
    return len;
}
/* declared: port 0 also declares the old type, so the new type needs its own instance. */
static void replacement_failures(bool lv, bool declared)
{
    /* The new instance on port 0 if it declares the old type (otherwise the
     * new type takes that instance in place, 35.2.6), three Leave and three
     * Join reservations, then two destination instances, whose failure
     * keeps the MAP work: sweep every allocation. */
    const unsigned failing = declared ? 7u : 6u;
    const unsigned allocations = failing + 2u;
    const unsigned before_leave = declared ? 4u : 3u;
    for (unsigned old_type = 1; old_type <= 2; ++old_type) {
        for (unsigned fault = 0; fault <= allocations; ++fault) {
            struct mrp_app *base = stream_bridge();
            struct mrp_app_ops ops = *base->ops;
            ops.join_ind = ordered_join; ops.leave_ind = ordered_leave;
            mrp_app_destroy(base);
            struct mrp_app *a = mrp_app_create(&ops, 3);
            uint8_t pdu[64], tx[256];
            if (declared) {
                struct msrp_talker_failed value = {
                    .talker = {.stream_id.bytes = {0,0,0,0,0,0,0,1}, .max_frame_size = 100},
                    .failure_info = {0,0,0,0,0,0,0,0,1},
                };
                assert_that(mrp_mad_join(a, 0, (uint8_t)old_type, &value, false), is_equal_to(0));
            }
            size_t len = talker_pdu(pdu, old_type);
            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            if (lv) {
                pdu[5] = 0x20;
                pdu[7 + pdu[2]] = 144; /* LeaveAll with Mt enters LV. */
                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                assert_that(typed_state(a, 0, (uint8_t)old_type, 1).reg,
                            is_equal_to(MRP_REG_STATE_LV));
            }
            indication_count = 0;
            unsigned next_type = 3u - old_type;
            len = talker_pdu(pdu, next_type);
            size_t live = allocation_live();
            allocation_fail_after(fault);
            int r = mrp_rx(a, 0, pdu, len);
            assert_that(allocation_failures(), is_equal_to(fault ? 1 : 0));
            allocation_fail_after(0);
            assert_that(r, is_equal_to(fault > 0 && fault <= failing ? -SHLAN_ERROR_NO_MEMORY : 0));
            if (fault > 0 && fault <= before_leave) {
                assert_that(indication_count, is_equal_to(0));
            }
            if (r < 0) {
                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            }
            size_t withdrawn = 0;
            for (uint8_t p = 1; p < 3; ++p) {
                assert_that(mrp_transmit(a, p, tx, sizeof(tx), accept, NULL), is_greater_than(-1));
                assert_that(typed_state(a, p, (uint8_t)next_type, 1).count, is_equal_to(1));
                /* MAP propagation withdraws the old type; it is no longer declared. */
                struct status old = typed_state(a, p, (uint8_t)old_type, 1);
                if (old.count) {
                    ++withdrawn;
                    assert_that(old.appl == MRP_APPL_STATE_VO || old.appl == MRP_APPL_STATE_LO, is_true);
                }
            }
            tick(1);
            assert_that(indication_count, is_equal_to(2));
            assert_that(indication_order[0], is_equal_to(10u + old_type));
            assert_that(indication_order[1], is_equal_to(next_type));
            if (declared) {
                assert_that(typed_state(a, 0, (uint8_t)old_type, 1).reg, is_equal_to(MRP_REG_STATE_MT));
            } else {
                assert_that(typed_state(a, 0, (uint8_t)old_type, 1).count, is_equal_to(0));
            }
            assert_that(typed_state(a, 0, (uint8_t)next_type, 1).reg, is_equal_to(MRP_REG_STATE_IN));
            /* Two destination instances are added; reclaimed old ones are gone. */
            assert_that(allocation_live(), is_equal_to(live + (declared ? 1u : 0u) + withdrawn));
            mrp_app_destroy(a);
            assert_that(allocation_live(), is_equal_to(0));
        }
    }
}
Ensure(Boundaries, replacement_allocation_failures_keep_leave_before_join)
{
    replacement_failures(false, false);
}
Ensure(Boundaries, replacement_from_lv_keeps_leave_before_join_at_every_allocation)
{
    replacement_failures(true, false);
}
Ensure(Boundaries, declared_replacement_allocation_failures_keep_leave_before_join)
{
    replacement_failures(false, true);
}
Ensure(Boundaries, declared_replacement_from_lv_keeps_leave_before_join_at_every_allocation)
{
    replacement_failures(true, true);
}
/* One Talker Message with StreamID ...01, one New or JoinIn vector. */
static size_t replay_talker(uint8_t *pdu, uint8_t type, unsigned event)
{
    uint8_t alen = type == MSRP_ATTR_TYPE_TALKER_ADV ? 25 : 34;
    memset(pdu, 0, 64);
    pdu[1] = type; pdu[2] = alen; pdu[4] = (uint8_t)(2 + alen + 1 + 2);
    pdu[6] = 1;
    pdu[7 + 7] = 1;
    if (type == MSRP_ATTR_TYPE_TALKER_FAILED) {
        pdu[7 + alen - 1] = 1;
    }
    pdu[7 + alen] = (uint8_t)(36u * event);
    return 7u + alen + 1u + 2u + 2u;
}
static unsigned replay_failed_appl;
static bool replay_failed_seen;
static void replay_visit(void *ctx, const struct mrp_attr_status *st)
{
    (void)ctx;
    if (st->attr_type == MSRP_ATTR_TYPE_TALKER_FAILED) {
        replay_failed_seen = true;
        replay_failed_appl = st->appl;
    }
}
/*
 * Port 1's Talker Failed cannot be declared on port 0 for lack of memory, so
 * the MAP work waits. Port 0's own talker then changes to Failed: the leave of
 * its Advertise replays that work, and the declaration must survive the change.
 */
Ensure(Boundaries, replayed_declaration_survives_the_type_change_that_replays_it)
{
    struct msrp_ctx ctx = {0};
    uint8_t adv[64], failed[64];
    size_t adv_len = replay_talker(adv, MSRP_ATTR_TYPE_TALKER_ADV, 1);
    size_t failed_len = replay_talker(failed, MSRP_ATTR_TYPE_TALKER_FAILED, 1);
    unsigned fault = 0;
    for (unsigned f = 1; f < 16u && fault == 0; ++f) {
        struct mrp_app *b = msrp_app_create(2, &ctx);
        assert_that(mrp_rx(b, 0, adv, adv_len), is_equal_to(0));
        allocation_fail_after(f);
        int r = mrp_rx(b, 1, failed, failed_len);
        unsigned failures = allocation_failures();
        allocation_fail_after(0);
        if (r == 0 && failures == 1u && mrp_attr_visit(b, 0, NULL, NULL) == 1) {
            fault = f;
        }
        msrp_app_destroy(b);
    }
    assert_that(fault, is_not_equal_to(0));
    struct mrp_app *a = msrp_app_create(2, &ctx);
    assert_that(mrp_rx(a, 0, adv, adv_len), is_equal_to(0));
    allocation_fail_after(fault);
    assert_that(mrp_rx(a, 1, failed, failed_len), is_equal_to(0));
    allocation_fail_after(0);
    assert_that(mrp_rx(a, 0, failed, failed_len), is_equal_to(0));
    replay_failed_seen = false;
    mrp_attr_visit(a, 0, replay_visit, NULL);
    assert_that(replay_failed_seen, is_true);
    assert_that(replay_failed_appl, is_not_equal_to(MRP_APPL_STATE_VO));
    assert_that(replay_failed_appl, is_not_equal_to(MRP_APPL_STATE_AO));
    assert_that(replay_failed_appl, is_not_equal_to(MRP_APPL_STATE_QO));
    assert_that(replay_failed_appl, is_not_equal_to(MRP_APPL_STATE_LO));
    msrp_app_destroy(a);
}
static struct mrp_app *ordered_bridge(void)
{
    struct mrp_app *base = stream_bridge();
    struct mrp_app_ops ops = *base->ops;
    ops.join_ind = ordered_join; ops.leave_ind = ordered_leave;
    mrp_app_destroy(base);
    struct mrp_app *a = mrp_app_create(&ops, 3);
    for (uint8_t p = 0; p < 3; ++p) {
        assert_that(mrp_port_configure(a, p, 20, 60, 10000, 1, true), is_equal_to(0));
        mrp_set_periodic(a, p, false);
    }
    return a;
}
static size_t registration_pdu(uint8_t *pdu, unsigned type, unsigned value,
                               unsigned event, bool la)
{
    size_t len = type == MSRP_ATTR_TYPE_LISTENER ?
        stream_pdu(pdu, true, value, event, la) : talker_pdu(pdu, type);
    pdu[5] = la ? 0x20 : 0;
    pdu[7 + pdu[2]] = (uint8_t)(36 * event);
    if (type != MSRP_ATTR_TYPE_LISTENER) {
        pdu[23] = (uint8_t)(value >> 8); pdu[24] = (uint8_t)value;
    }
    return len;
}
struct value_query {
    unsigned type;
    unsigned value;
};
static void value_snapshot(void *ctx, const struct mrp_attr_status *s)
{
    struct value_query *q = ctx;
    if (s->attr_type == q->type) {
        q->value = registration_value(s->attr_type, s->attr_val);
    }
}
static unsigned stored_value(struct mrp_app *a, uint8_t port, unsigned type)
{
    struct value_query q = {.type = type};
    mrp_attr_visit(a, port, value_snapshot, &q);
    return q.value;
}
/* Production propagation remains active while the focused source owes Leave. */
static unsigned withdrawal_type, withdrawal_maps, withdrawal_map_value;
static uint32_t (*production_leave)(const struct mrp_app *, uint8_t, uint8_t, const void *);
static void focused_join(struct mrp_app *a, uint8_t p, uint8_t t, const void *v, bool n)
{
    if (p == 0 && t == withdrawal_type) {
        ordered_join(a, p, t, v, n);
    }
}
static void focused_leave(struct mrp_app *a, uint8_t p, uint8_t t, const void *v)
{
    if (p == 0 && t == withdrawal_type) {
        ordered_leave(a, p, t, v);
    }
}
static uint32_t focused_map_leave(const struct mrp_app *a, uint8_t p, uint8_t t, const void *v)
{
    if (p == 0 && t == withdrawal_type) {
        ++withdrawal_maps;
        withdrawal_map_value = registration_value(t, v);
    }
    return production_leave(a, p, t, v);
}
static struct mrp_app *snapshot_bridge(unsigned type)
{
    struct mrp_app *base = application(2, 3, true);
    struct mrp_app_ops ops = *base->ops;
    production_leave = ops.map_leave;
    ops.join_ind = focused_join; ops.leave_ind = focused_leave;
    ops.map_leave = focused_map_leave;
    mrp_app_destroy(base);
    struct mrp_app *a = mrp_app_create(&ops, 3);
    assert_that(a, is_non_null);
    withdrawal_type = type;
    joins = leaves = indication_count = withdrawal_maps = 0;
    for (uint8_t p = 0; p < 3; ++p) {
        assert_that(mrp_port_configure(a, p, 20, 60, 10000, 1, true), is_equal_to(0));
        mrp_set_periodic(a, p, false);
    }
    if (type == MSRP_ATTR_TYPE_LISTENER) {
        /* Real Listener routing requires registered Talkers on both ports. */
        uint8_t pdu[64];
        size_t len = registration_pdu(pdu, MSRP_ATTR_TYPE_TALKER_ADV, 100, 1, false);
        assert_that(mrp_rx(a, 1, pdu, len), is_equal_to(0));
        assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
    }
    return a;
}
static void pending_snapshot(unsigned type, bool local)
{
    for (unsigned fault = 0; fault <= 3; ++fault) {
        for (unsigned lv = 0; lv < 2; ++lv) {
            for (unsigned receive = 0; receive < 2; ++receive) {
                struct mrp_app *a = snapshot_bridge(type);
                uint8_t pdu[64];
                unsigned old = type == MSRP_ATTR_TYPE_LISTENER ? 2 : 100;
                unsigned other = type == MSRP_ATTR_TYPE_LISTENER ? 1 : 200;
                unsigned next = type == MSRP_ATTR_TYPE_LISTENER ? 3 : 300;
                size_t len = registration_pdu(pdu, type, old, 1, false);
                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                assert_that(indication_values[0], is_equal_to(old));
                if (lv) {
                    len = registration_pdu(pdu, type, old, 4, true);
                    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                }
                indication_count = 0;
                allocation_fail_after(fault);
                mrp_port_role_change(a, 0, true);
                assert_that(allocation_failures(), is_equal_to(fault ? 1 : 0));
                assert_that(indication_count, is_equal_to(fault ? 0 : 1));
                allocation_fail_after(0);
                if (type == MSRP_ATTR_TYPE_LISTENER) {
                    len = registration_pdu(pdu, MSRP_ATTR_TYPE_TALKER_ADV, 100, 1, false);
                    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                }
                len = registration_pdu(pdu, type, other, 1, false);
                if (local) {
                    _Alignas(max_align_t) uint8_t value[48] = {0};
                    assert_that(a->ops->decode_attr((uint8_t)type, 0, pdu + 7, pdu[2], value), is_equal_to(pdu[2]));
                    if (type == MSRP_ATTR_TYPE_LISTENER) {
                        value[8] = (uint8_t)other;
                    }
                    assert_that(mrp_mad_join(a, 0, (uint8_t)type, value, false), is_equal_to(0));
                    assert_that(mrp_mad_join(a, 0, (uint8_t)type, value, true), is_equal_to(0));
                } else {
                    assert_that(mrp_rx(a, 1, pdu, len), is_equal_to(0));
                }
                /* Later Applicant updates must remain visible before and after Leave. */
                assert_that(stored_value(a, 0, type), is_equal_to(other));
                assert_that(indication_count, is_equal_to(fault ? 0 : 1));
                if (local && fault) {
                    /* A second failed Flush must not replace the owed snapshot. */
                    allocation_fail_after(fault);
                    mrp_port_role_change(a, 0, true);
                    assert_that(allocation_failures(), is_equal_to(1));
                    assert_that(indication_count, is_equal_to(0));
                    allocation_fail_after(fault);
                    tick(1);
                    assert_that(allocation_failures(), is_equal_to(1));
                    assert_that(indication_count, is_equal_to(0));
                    allocation_fail_after(0);
                }
                if (receive) {
                    len = registration_pdu(pdu, type, next, 1, false);
                    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                } else {
                    tick(1);
                }
                assert_that(indication_count, is_equal_to(1u + receive));
                assert_that(indication_order[0], is_equal_to(10u + type));
                assert_that(indication_values[0], is_equal_to(old));
                assert_that(withdrawal_maps, is_equal_to(1));
                assert_that(withdrawal_map_value, is_equal_to(old));
                assert_that(stored_value(a, 0, type), is_equal_to(receive ? next : other));
                if (receive) {
                    assert_that(indication_order[1], is_equal_to(type));
                    assert_that(indication_values[1], is_equal_to(next));
                }
                /* Clear completion on both routes; unchanged refreshes stay quiet. */
                len = registration_pdu(pdu, type, next, 1, false);
                for (unsigned refresh = 0; refresh < 3; ++refresh) {
                    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                }
                tick(61);
                assert_that(indication_count, is_equal_to(2));
                assert_that(withdrawal_maps, is_equal_to(1));
                /* A new failed Flush must snapshot this later registration. */
                allocation_fail_after(1);
                mrp_port_role_change(a, 0, true);
                assert_that(allocation_failures(), is_equal_to(1));
                allocation_fail_after(0);
                tick(1);
                assert_that(indication_count, is_equal_to(3));
                assert_that(indication_values[2], is_equal_to(next));
                assert_that(withdrawal_map_value, is_equal_to(next));
                mrp_app_destroy(a);
                assert_that(allocation_live(), is_equal_to(0));
            }
        }
    }
}
Ensure(Boundaries, pending_flush_talker_snapshot_survives_cross_port_updates)
{
    pending_snapshot(MSRP_ATTR_TYPE_TALKER_ADV, false);
}
Ensure(Boundaries, pending_flush_failed_talker_snapshot_survives_cross_port_updates)
{
    pending_snapshot(MSRP_ATTR_TYPE_TALKER_FAILED, false);
}
Ensure(Boundaries, pending_flush_listener_snapshot_survives_cross_port_updates)
{
    pending_snapshot(MSRP_ATTR_TYPE_LISTENER, false);
}
Ensure(Boundaries, pending_flush_snapshot_survives_local_declarations_and_repeated_failure)
{
    for (unsigned type = 1; type <= 3; ++type) {
        pending_snapshot(type, true);
    }
}
Ensure(Boundaries, timer_completed_flush_keeps_unchanged_registrations_quiet)
{
    for (unsigned type = 1; type <= 3; ++type) {
        for (unsigned lv = 0; lv < 2; ++lv) {
            for (unsigned fault = 1; fault <= 3; ++fault) {
                struct mrp_app *a = ordered_bridge();
                uint8_t pdu[64];
                unsigned old = type == MSRP_ATTR_TYPE_LISTENER ? 2 : 100;
                size_t len = registration_pdu(pdu, type, old, 1, false);
                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                if (lv) {
                    len = registration_pdu(pdu, type, old, 4, true);
                    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                }
                indication_count = maps = 0;
                allocation_fail_after(fault);
                mrp_port_role_change(a, 0, true);
                assert_that(allocation_failures(), is_equal_to(1));
                allocation_fail_after(0);
                tick(1);
                assert_that(indication_count, is_equal_to(1));
                len = registration_pdu(pdu, type, old, 1, false);
                for (unsigned refresh = 0; refresh < 3; ++refresh) {
                    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                    assert_that(indication_count, is_equal_to(2));
                    assert_that(maps, is_equal_to(2));
                }
                assert_that(indication_order[0], is_equal_to(10u + type));
                assert_that(indication_order[1], is_equal_to(type));
                assert_that(indication_values[0], is_equal_to(old));
                assert_that(indication_values[1], is_equal_to(old));
                tick(61);
                assert_that(indication_count, is_equal_to(2));
                mrp_app_destroy(a);
                assert_that(allocation_live(), is_equal_to(0));
            }
        }
    }
}
static void flush_before_receive(unsigned retry_faults, unsigned first_type, unsigned last_type)
{
    for (unsigned type = first_type; type <= last_type; ++type) {
        for (unsigned lv = 0; lv < 2; ++lv) {
            for (unsigned changed = 0; changed < 2; ++changed) {
                const unsigned events[] = {0, 1, 3};
                for (unsigned event = retry_faults ? 1 : 0; event < (retry_faults ? 2u : 3u); ++event) {
                    for (unsigned fault = retry_faults ? 1 : 0; fault <= 3; ++fault) {
                        for (unsigned retry = retry_faults ? 1 : 0; retry <= retry_faults; ++retry) {
                            struct mrp_app *a = ordered_bridge();
                            uint8_t pdu[64];
                            unsigned old = type == MSRP_ATTR_TYPE_LISTENER ? 2 : 100;
                            unsigned next = changed ? old + 1 : old;
                            size_t len = registration_pdu(pdu, type, old, 1, false);
                            joins = leaves = maps = indication_count = 0;
                            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                            if (lv) {
                                len = registration_pdu(pdu, type, old, 4, true);
                                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                            }
                            indication_count = 0;
                            allocation_fail_after(fault);
                            mrp_port_role_change(a, 0, true);
                            assert_that(allocation_failures(), is_equal_to(fault ? 1 : 0));
                            assert_that(leaves, is_equal_to(fault ? 0 : 1));
                            len = registration_pdu(pdu, type, next, events[event], false);
                            allocation_fail_after(retry);
                            int r = mrp_rx(a, 0, pdu, len);
                            assert_that(allocation_failures(), is_equal_to(retry ? 1 : 0));
                            assert_that(r, is_equal_to(retry ? -SHLAN_ERROR_NO_MEMORY : 0));
                            if (retry) {
                                assert_that(indication_count, is_equal_to(retry <= 3 ? 0 : 1));
                                assert_that(stored_value(a, 0, type), is_equal_to(old));
                                assert_that(typed_state(a, 0, (uint8_t)type, 1).reg,
                                            is_equal_to(retry <= 3 ? MRP_REG_STATE_LV : MRP_REG_STATE_MT));
                                /* A further failed receive must still refuse the new value. */
                                allocation_fail_after(1);
                                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(-SHLAN_ERROR_NO_MEMORY));
                                assert_that(allocation_failures(), is_equal_to(1));
                                assert_that(indication_count, is_equal_to(retry <= 3 ? 0 : 1));
                                allocation_fail_after(0);
                                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                            }
                            assert_that(indication_count, is_equal_to(2));
                            assert_that(indication_order[0], is_equal_to(10u + type));
                            assert_that(indication_values[0], is_equal_to(old));
                            assert_that(indication_order[1], is_equal_to(type));
                            assert_that(indication_values[1], is_equal_to(next));
                            assert_that(typed_state(a, 0, (uint8_t)type, 1).reg, is_equal_to(MRP_REG_STATE_IN));
                            for (uint8_t port = 0; port < 3; ++port) {
                                assert_that(stored_value(a, port, type), is_equal_to(next));
                            }
                            tick(61);
                            len = registration_pdu(pdu, type, next, 1, false);
                            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
                            assert_that(indication_count, is_equal_to(2));
                            assert_that(leaves, is_equal_to(1));
                            assert_that(joins, is_equal_to(2));
                            mrp_app_destroy(a);
                            assert_that(allocation_live(), is_equal_to(0));
                        }
                    }
                }
            }
        }
    }
}
Ensure(Boundaries, pending_flush_precedes_received_registration)
{
    flush_before_receive(0, 1, 3);
}
Ensure(Boundaries, pending_flush_talker_receive_failures_preserve_order_and_values)
{
    /* Three withdrawal reservations, then three fresh registration reservations. */
    flush_before_receive(6, MSRP_ATTR_TYPE_TALKER_ADV, MSRP_ATTR_TYPE_TALKER_ADV);
}
Ensure(Boundaries, pending_flush_failed_talker_receive_failures_preserve_order_and_values)
{
    flush_before_receive(6, MSRP_ATTR_TYPE_TALKER_FAILED, MSRP_ATTR_TYPE_TALKER_FAILED);
}
Ensure(Boundaries, pending_flush_listener_receive_failures_preserve_order_and_values)
{
    flush_before_receive(6, MSRP_ATTR_TYPE_LISTENER, MSRP_ATTR_TYPE_LISTENER);
}
struct continuity {
    enum mrp_reg_state reg;
    enum mrp_appl_state appl;
    unsigned retained;
    unsigned withdrawn;
};
static void continuous_transition(void *ctx, const struct mrp_transition *t)
{
    struct continuity *seen = ctx;
    if (t->port_id != 0) {
        return;
    }
    assert_that(t->reg_from, is_equal_to(seen->reg));
    assert_that(t->appl_from, is_equal_to(seen->appl));
    seen->reg = t->reg_to; seen->appl = t->appl_to;
    if (t->event == MRP_EVENT_FLUSH && t->reg_to == MRP_REG_STATE_LV) {
        ++seen->retained;
    }
    if (t->reg_from == MRP_REG_STATE_LV && t->reg_to == MRP_REG_STATE_MT) {
        ++seen->withdrawn;
    }
}
Ensure(Boundaries, failed_flush_reports_continuous_observer_transitions)
{
    for (unsigned receive = 0; receive < 2; ++receive) {
        for (unsigned fault = 1; fault <= 3; ++fault) {
            struct mrp_app *a = stream_bridge();
            struct continuity seen = {.reg = MRP_REG_STATE_MT, .appl = MRP_APPL_STATE_VO};
            mrp_set_observer(a, continuous_transition, &seen);
            uint8_t pdu[64];
            size_t len = stream_pdu(pdu, false, 100, 1, false);
            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            allocation_fail_after(fault);
            mrp_port_role_change(a, 0, true);
            assert_that(allocation_failures(), is_equal_to(1));
            assert_that(seen.reg, is_equal_to(MRP_REG_STATE_LV));
            assert_that(seen.retained, is_equal_to(1));
            allocation_fail_after(fault);
            tick(1);
            assert_that(allocation_failures(), is_equal_to(1));
            assert_that(seen.retained, is_equal_to(1));
            allocation_fail_after(0);
            if (receive) {
                assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            } else {
                tick(1);
            }
            assert_that(seen.withdrawn, is_equal_to(1));
            assert_that(seen.reg, is_equal_to(receive ? MRP_REG_STATE_IN : MRP_REG_STATE_MT));
            mrp_app_destroy(a);
            assert_that(allocation_live(), is_equal_to(0));
        }
    }
}
Ensure(Boundaries, reservation_failure_stops_later_receive_messages)
{
    for (unsigned fault = 1; fault <= 4; ++fault) {
        struct mrp_app *a = stream_bridge();
        uint8_t pdu[80], second[64];
        size_t len = stream_pdu(pdu, false, 100, 1, false);
        size_t next = stream_pdu(second, false, 200, 1, false);
        second[14] = 2;
        memcpy(pdu + len - 2, second + 1, next - 1);
        len += next - 3;
        joins = 0;
        allocation_fail_after(fault);
        assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(-SHLAN_ERROR_NO_MEMORY));
        assert_that(joins, is_equal_to(0));
        assert_that(allocation_failures(), is_equal_to(1));
        for (uint8_t p = 0; p < 3; ++p) {
            assert_that(typed_state(a, p, 1, 2).count, is_equal_to(0));
        }
        assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
        assert_that(joins, is_equal_to(2));
        assert_that(typed_state(a, 1, 1, 2).count, is_equal_to(1));
        assert_that(typed_state(a, 2, 1, 2).count, is_equal_to(1));
        mrp_app_destroy(a);
    }
}
Ensure(Boundaries, propagation_obeys_talker_and_listener_policy_masks)
{
    struct mrp_app *a = application(2, 3, true);
    for (uint8_t p = 0; p < 3; ++p) {
        assert_that(mrp_port_configure(a, p, 20, 60, 10000, 1, true), is_equal_to(0));
    }
    uint8_t pdu[64];
    size_t len = stream_pdu(pdu, false, 100, 1, false);
    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
    assert_that(typed_state(a, 0, 1, 1).appl, is_equal_to(MRP_APPL_STATE_VO));
    assert_that(typed_state(a, 1, 1, 1).appl, is_equal_to(MRP_APPL_STATE_VP));
    assert_that(typed_state(a, 2, 1, 1).appl, is_equal_to(MRP_APPL_STATE_VP));
    len = stream_pdu(pdu, true, 2, 1, false);
    assert_that(mrp_rx(a, 2, pdu, len), is_equal_to(0));
    assert_that(typed_state(a, 0, 3, 1).appl, is_equal_to(MRP_APPL_STATE_VP));
    assert_that(typed_state(a, 1, 3, 1).count, is_equal_to(0));
    assert_that(typed_state(a, 2, 3, 1).appl, is_equal_to(MRP_APPL_STATE_VO));
    mrp_app_destroy(a);
}
Ensure(Boundaries, applications_without_policy_do_not_reserve_propagation)
{
    struct mrp_app *a = application(0, 3, true);
    uint8_t pdu[] = {0,1,2,0,1,0,2,36,0,0,0,0};
    allocation_fail_after(2); /* The source instance is the only allocation. */
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    allocation_fail_after(0);
    assert_that(joins, is_equal_to(1));
    assert_that(state(a, 0).reg, is_equal_to(MRP_REG_STATE_IN));
    allocation_fail_after(1); /* Withdrawal must also allocate nothing. */
    mrp_port_role_change(a, 0, true);
    allocation_fail_after(0);
    assert_that(leaves, is_equal_to(1));
    assert_that(state(a, 0).reg, is_equal_to(MRP_REG_STATE_MT));
    assert_that(mrp_attr_visit(a, 1, NULL, NULL), is_equal_to(0));
    assert_that(mrp_attr_visit(a, 2, NULL, NULL), is_equal_to(0));
    mrp_app_destroy(a);
}
TestSuite *boundaries_suite(void)
{
    TestSuite *s = create_test_suite();
    add_test_with_context(s, Boundaries, application_errors_reject_the_whole_pdu);
    add_test_with_context(s, Boundaries, stream_vectors_cannot_wrap_identity_or_destination);
    add_test_with_context(s, Boundaries, vlan_and_mac_vector_ranges_are_atomic);
    add_test_with_context(s, Boundaries, later_versions_skip_unknown_messages_in_every_application);
    add_test_with_context(s, Boundaries, later_versions_skip_unknown_events_but_current_versions_reject_them);
    add_test_with_context(s, Boundaries, reserved_leaveall_events_are_rejected_atomically);
    add_test_with_context(s, Boundaries, retained_ports_replay_propagated_join_and_timer_leave_in_order);
    add_test_with_context(s, Boundaries, queued_propagation_owns_values_and_survives_source_reclamation);
    add_test_with_context(s, Boundaries, registrar_recovery_stops_aging_without_duplicate_join_or_map);
    add_test_with_context(s, Boundaries, committed_leaveall_gives_each_applicant_one_leaveall_event);
    add_test_with_context(s, Boundaries, full_leaveall_reports_each_required_transition);
    add_test_with_context(s, Boundaries, leaving_observer_is_retained_until_its_pending_transmission);
    add_test_with_context(s, Boundaries, received_leaveall_restarts_the_participant_deadline);
    add_test_with_context(s, Boundaries, changed_values_after_received_leaveall_are_indicated_and_propagated);
    add_test_with_context(s, Boundaries, changed_values_after_transmitted_leaveall_are_indicated_and_propagated);
    add_test_with_context(s, Boundaries, unknown_stream_layout_uses_attribute_list_length);
    add_test_with_context(s, Boundaries, unknown_generic_messages_reject_zero_attribute_length);
    add_test_with_context(s, Boundaries, changed_value_allocation_failure_preserves_retry);
    add_test_with_context(s, Boundaries, reservation_failure_is_reported_without_partial_publication);
    add_test_with_context(s, Boundaries, timer_allocation_failure_rolls_back_and_retries);
    add_test_with_context(s, Boundaries, failed_commit_replay_is_retried_by_the_next_poll);
    add_test_with_context(s, Boundaries, destroy_releases_all_queued_allocations);
    add_test_with_context(s, Boundaries, propagation_policy_observes_completed_host_indications);
    add_test_with_context(s, Boundaries, flush_allocation_failures_retry_withdrawal_on_the_next_tick);
    add_test_with_context(s, Boundaries, replacement_allocation_failures_keep_leave_before_join);
    add_test_with_context(s, Boundaries, replacement_from_lv_keeps_leave_before_join_at_every_allocation);
    add_test_with_context(s, Boundaries, declared_replacement_allocation_failures_keep_leave_before_join);
    add_test_with_context(s, Boundaries, declared_replacement_from_lv_keeps_leave_before_join_at_every_allocation);
    add_test_with_context(s, Boundaries, replayed_declaration_survives_the_type_change_that_replays_it);
    add_test_with_context(s, Boundaries, reservation_failure_stops_later_receive_messages);
    add_test_with_context(s, Boundaries, propagation_obeys_talker_and_listener_policy_masks);
    add_test_with_context(s, Boundaries, applications_without_policy_do_not_reserve_propagation);
    add_test_with_context(s, Boundaries, pending_flush_precedes_received_registration);
    add_test_with_context(s, Boundaries, pending_flush_talker_receive_failures_preserve_order_and_values);
    add_test_with_context(s, Boundaries, pending_flush_failed_talker_receive_failures_preserve_order_and_values);
    add_test_with_context(s, Boundaries, pending_flush_listener_receive_failures_preserve_order_and_values);
    add_test_with_context(s, Boundaries, failed_flush_reports_continuous_observer_transitions);
    add_test_with_context(s, Boundaries, pending_flush_talker_snapshot_survives_cross_port_updates);
    add_test_with_context(s, Boundaries, pending_flush_failed_talker_snapshot_survives_cross_port_updates);
    add_test_with_context(s, Boundaries, pending_flush_listener_snapshot_survives_cross_port_updates);
    add_test_with_context(s, Boundaries, pending_flush_snapshot_survives_local_declarations_and_repeated_failure);
    add_test_with_context(s, Boundaries, timer_completed_flush_keeps_unchanged_registrations_quiet);
    return s;
}

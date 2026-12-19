/* SPDX-License-Identifier: Apache-2.0 */
#include <cgreen/cgreen.h>
#include <string.h>
#include "shish_lan/msrp.h"
#include "shish_lan/mrp_pdu.h"
#include "shish_lan/mvrp.h"
#include "ports/timer.h"
Describe(Receive);
BeforeEach(Receive) {}
AfterEach(Receive) {}
static unsigned attributes, leavealls;
static void attr(void *ctx, uint8_t type, enum mrp_attr_event ev, const void *value)
{
    (void)ctx; (void)type; (void)ev; (void)value; ++attributes;
}
static void la(void *ctx, uint8_t type)
{
    (void)ctx; (void)type; ++leavealls;
}
Ensure(Receive, truncation_respects_complete_vectors_and_pdu_end)
{
    struct msrp_ctx ctx = {0};
    struct mrp_app *a = msrp_app_create(1, &ctx);
    /* One Listener New/Ready, with LeaveAll and both EndMarks. */
    uint8_t pdu[] = {0,3,8,0,14,0x20,1,1,2,3,4,5,6,7,8,0,128,0,0,0,0};
    for (unsigned n = 0; n < sizeof(pdu); ++n) {
        attributes = leavealls = 0;
        if (n == 17 || n == 19) {
            assert_that(mrpdu_parse(pdu,n,a->ops,attr,la,0), is_equal_to(0));
            assert_that(attributes, is_equal_to(1));
            assert_that(leavealls, is_equal_to(1));
        } else {
            assert_that(mrpdu_parse(pdu,n,a->ops,attr,la,0), is_less_than(0));
            assert_that(attributes + leavealls, is_equal_to(0));
        }
    }
    attributes = leavealls = 0;
    assert_that(mrpdu_parse(pdu,sizeof(pdu),a->ops,attr,la,0), is_equal_to(0));
    assert_that(attributes, is_equal_to(1));
    assert_that(leavealls, is_equal_to(1));
    pdu[16] = 0; attributes = leavealls = 0;
    assert_that(mrpdu_parse(pdu,sizeof(pdu),a->ops,attr,la,0), is_equal_to(0));
    assert_that(attributes, is_equal_to(0));
    assert_that(leavealls, is_equal_to(1));
    pdu[15] = 216;
    assert_that(mrpdu_parse(pdu,sizeof(pdu),a->ops,attr,la,0), is_less_than(0));
    pdu[15] = 0; pdu[4] = 12;
    assert_that(mrpdu_parse(pdu,sizeof(pdu),a->ops,attr,la,0), is_less_than(0));
    msrp_app_destroy(a);
}
static unsigned changes, declaration;
static void listener_changed(struct msrp_ctx *ctx, uint8_t port,
                             const struct msrp_stream_id *sid,
                             enum msrp_listener_decl decl, bool is_new)
{
    (void)ctx; (void)port; (void)sid; (void)is_new;
    ++changes; declaration = decl;
}
Ensure(Receive, changed_registered_listener_notifies_without_duplicate_join)
{
    struct msrp_ctx ctx = {.on_listener = listener_changed};
    struct mrp_app *a = msrp_app_create(1,&ctx);
    uint8_t pdu[] = {0,3,8,0,14,0,1,1,2,3,4,5,6,7,8,36,128,0,0,0,0};
    changes = 0;
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    assert_that(changes,is_equal_to(1));
    assert_that(declaration,is_equal_to(MSRP_LISTENER_DECL_READY));
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    assert_that(changes,is_equal_to(1));
    pdu[16] = 64;
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    assert_that(changes,is_equal_to(2));
    assert_that(declaration,is_equal_to(MSRP_LISTENER_DECL_ASKING_FAILED));
    pdu[15] = 3 * 36; pdu[16] = 192;
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    assert_that(changes,is_equal_to(3));
    assert_that(declaration,is_equal_to(MSRP_LISTENER_DECL_READY_FAILED));
    msrp_app_destroy(a);
}
static bool interest(void *ctx, uint8_t port, uint8_t type, const void *value)
{
    (void)port; (void)type;
    return ((const uint8_t *)value)[7] == *(const uint8_t *)ctx;
}
Ensure(Receive, uninteresting_and_unknown_values_do_not_allocate)
{
    struct msrp_ctx ctx = {0};
    struct mrp_app *a = msrp_app_create(1,&ctx);
    uint8_t pdu[] = {0,3,8,0,14,0,1,1,2,3,4,5,6,7,8,0,128,0,0,0,0};
    uint8_t wanted=9;
    mrp_set_rx_filter(a,interest,&wanted);
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    assert_that(mrp_attr_visit(a,0,0,0),is_equal_to(0));
    pdu[15]=144;
    wanted=8;
    /* Table 10-3 note 11: an Mt for a value never declared or registered creates no state. */
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    assert_that(mrp_attr_visit(a,0,0,0),is_equal_to(0));
    pdu[15]=0;
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    assert_that(mrp_reclaim(a,0),is_equal_to(0));
    assert_that(mrp_attr_visit(a,0,0,0),is_equal_to(1));
    msrp_app_destroy(a);
}
static unsigned stored_decl;
static void stored(void *ctx, const struct mrp_attr_status *status)
{
    (void)ctx;
    stored_decl=((const uint8_t *)status->attr_val)[8];
}
Ensure(Receive, withdrawal_does_not_replace_the_registered_declaration)
{
    struct msrp_ctx ctx={0}; struct mrp_app *a=msrp_app_create(1,&ctx);
    uint8_t pdu[]={0,3,8,0,14,0,1,1,2,3,4,5,6,7,8,0,128,0,0,0,0};
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    pdu[5]=0x20; pdu[15]=4*36;
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    pdu[5]=0; pdu[15]=5*36; pdu[16]=64;
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    assert_that(mrp_attr_visit(a,0,stored,0),is_equal_to(1));
    assert_that(stored_decl,is_equal_to(2));
    msrp_app_destroy(a);
}
static unsigned registered_talkers, registered_type;
static void talker_status(void *ctx, const struct mrp_attr_status *status)
{
    (void)ctx;
    if (status->reg != MRP_REG_STATE_MT && status->attr_type <= 2) {
        ++registered_talkers; registered_type=status->attr_type;
    }
}
Ensure(Receive, talker_join_replaces_the_other_type_on_the_same_port)
{
    struct msrp_ctx ctx={0}; struct mrp_app *a=msrp_app_create(2,&ctx);
    uint8_t pdu[44]={0,2,34,0,39,0,1};
    pdu[14]=1; pdu[40]=3*36;
    assert_that(mrp_rx(a,0,pdu,sizeof(pdu)),is_equal_to(0));
    assert_that(mrp_rx(a,1,pdu,sizeof(pdu)),is_equal_to(0));
    pdu[1]=1; pdu[2]=25; pdu[4]=30; pdu[31]=0; pdu[32]=3*36;
    assert_that(mrp_rx(a,0,pdu,37),is_equal_to(0));
    registered_talkers=0; mrp_attr_visit(a,0,talker_status,0);
    assert_that(registered_talkers,is_equal_to(1));
    assert_that(registered_type,is_equal_to(1));
    registered_talkers=0; mrp_attr_visit(a,1,talker_status,0);
    assert_that(registered_talkers,is_equal_to(1));
    assert_that(registered_type,is_equal_to(2));
    msrp_app_destroy(a);
}
/* One Talker value, StreamID ...:01, as a one-value Message; event is the wire event. */
static size_t talker_message(uint8_t *pdu, uint8_t type, unsigned event)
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
struct talker_states {
    unsigned count;
    bool present[3];
    enum mrp_appl_state appl[3];
    enum mrp_reg_state reg[3];
};
static void talker_visit(void *ctx, const struct mrp_attr_status *status)
{
    struct talker_states *t = ctx;
    ++t->count;
    if (status->attr_type == MSRP_ATTR_TYPE_TALKER_ADV ||
        status->attr_type == MSRP_ATTR_TYPE_TALKER_FAILED) {
        t->present[status->attr_type] = true;
        t->appl[status->attr_type] = status->appl;
        t->reg[status->attr_type] = status->reg;
    }
}
static struct talker_states talkers_on(struct mrp_app *a, uint8_t port)
{
    struct talker_states t = {0};
    mrp_attr_visit(a, port, talker_visit, &t);
    return t;
}
static unsigned order[8], ordered;
static void talker_advertised(struct msrp_ctx *ctx, uint8_t port,
                              const struct msrp_talker_adv *attr, bool is_new)
{
    (void)ctx; (void)port; (void)attr; (void)is_new;
    order[ordered++ % 8] = MSRP_ATTR_TYPE_TALKER_ADV;
}
static void talker_failed(struct msrp_ctx *ctx, uint8_t port,
                          const struct msrp_talker_failed *attr, bool is_new)
{
    (void)ctx; (void)port; (void)attr; (void)is_new;
    order[ordered++ % 8] = MSRP_ATTR_TYPE_TALKER_FAILED;
}
static void talker_left(struct msrp_ctx *ctx, uint8_t port, uint8_t type, const void *value)
{
    (void)ctx; (void)port; (void)value;
    order[ordered++ % 8] = 10u + type;
}
static unsigned sent_pdus, sent_values, sent_types;
static void count_sent(void *ctx, uint8_t type, enum mrp_attr_event ev, const void *value)
{
    (void)ctx; (void)value;
    ++sent_values; sent_types |= 1u << type;
    if (type == MSRP_ATTR_TYPE_TALKER_FAILED) {
        assert_that(ev, is_equal_to(MRP_ATTR_EVENT_NEW));
    }
}
static void count_leaveall(void *ctx, uint8_t type)
{
    (void)ctx; (void)type;
}
static int capture(void *ctx, uint8_t port, const uint8_t *data, size_t len)
{
    const struct mrp_app_ops *ops = ctx;
    (void)port;
    ++sent_pdus;
    assert_that(mrpdu_parse(data, len, ops, count_sent, count_leaveall, NULL), is_equal_to(0));
    return 0;
}
/* Polls one port until a PDU goes or two join periods pass. */
static void transmit_once(struct mrp_app *a, uint8_t port)
{
    uint8_t tx[256];
    sent_pdus = sent_values = sent_types = 0;
    for (unsigned n = 0; n < 2u * MRP_JOIN_TIME_CS && sent_pdus == 0; ++n) {
        assert_that(mrp_transmit(a, port, tx, sizeof(tx), capture, (void *)a->ops), is_greater_than(-1));
        shlan_timer_tick();
    }
}
Ensure(Receive, leave_in_and_mt_for_unknown_talkers_create_no_state_and_send_nothing)
{
    static const unsigned events[] = {2, 4, 5};
    for (unsigned e = 0; e < 3; ++e) {
        for (uint8_t type = MSRP_ATTR_TYPE_TALKER_ADV; type <= MSRP_ATTR_TYPE_TALKER_FAILED; ++type) {
            struct msrp_ctx ctx = {0};
            struct mrp_app *a = msrp_app_create(1, &ctx);
            uint8_t pdu[64];
            size_t len = talker_message(pdu, type, events[e]);
            assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
            assert_that(mrp_attr_visit(a, 0, 0, 0), is_equal_to(0));
            transmit_once(a, 0);
            assert_that(sent_pdus, is_equal_to(0));
            msrp_app_destroy(a);
        }
    }
}
Ensure(Receive, leave_for_an_unknown_vlan_creates_no_state_and_sends_nothing)
{
    struct mvrp_ctx ctx = {0};
    struct mrp_app *a = mvrp_app_create(1, &ctx);
    uint8_t pdu[] = {0,1,2,0,1,0,100,180,0,0,0,0};
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    assert_that(mrp_attr_visit(a, 0, 0, 0), is_equal_to(0));
    transmit_once(a, 0);
    assert_that(sent_pdus, is_equal_to(0));
    mvrp_app_destroy(a);
}
static uint16_t registered_vids[2][4];
static unsigned registered_count[2];
static void vlan_registered(struct mvrp_ctx *ctx, uint8_t port, uint16_t vid, bool is_new)
{
    (void)ctx; (void)is_new;
    registered_vids[port][registered_count[port]++ & 3u] = vid;
}
static uint16_t port_vid(struct mvrp_ctx *ctx, uint8_t port)
{
    (void)ctx;
    return port == 0 ? 1 : 300;
}
/* 11.2.3.1.7: a received 0 is the PVID of the port, and 0 to 4094 are valid. */
Ensure(Receive, vid_0_registers_the_pvid_of_the_port)
{
    struct mvrp_ctx ctx = {.on_vlan_registered = vlan_registered, .port_vid = port_vid};
    struct mrp_app *a = mvrp_app_create(2, &ctx);
    /* Three values from 0, all JoinIn. */
    uint8_t pdu[] = {0,1,2,0,3,0,0,43,0,0,0,0};
    memset(registered_count, 0, sizeof(registered_count));
    assert_that(mrp_rx(a, 1, pdu, sizeof(pdu)), is_equal_to(0));
    assert_that(registered_count[1], is_equal_to(3));
    assert_that(registered_vids[1][0], is_equal_to(300));
    assert_that(registered_vids[1][1], is_equal_to(1));
    assert_that(registered_vids[1][2], is_equal_to(2));
    /* On port 0 the values 0 and 1 are the same VLAN. */
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    assert_that(registered_count[0], is_equal_to(2));
    assert_that(registered_vids[0][0], is_equal_to(1));
    assert_that(registered_vids[0][1], is_equal_to(2));
    mvrp_app_destroy(a);
}
Ensure(Receive, vid_0_is_vlan_1_without_a_pvid_callback)
{
    struct mvrp_ctx ctx = {.on_vlan_registered = vlan_registered};
    struct mrp_app *a = mvrp_app_create(1, &ctx);
    uint8_t pdu[] = {0,1,2,0,1,0,0,36,0,0,0,0};
    memset(registered_count, 0, sizeof(registered_count));
    assert_that(mrp_rx(a, 0, pdu, sizeof(pdu)), is_equal_to(0));
    assert_that(registered_count[0], is_equal_to(1));
    assert_that(registered_vids[0][0], is_equal_to(1));
    mvrp_app_destroy(a);
}
Ensure(Receive, every_declaring_event_changes_the_talker_type_in_place)
{
    static const unsigned events[] = {0, 1, 3};
    for (unsigned e = 0; e < 3; ++e) {
        struct msrp_ctx ctx = {.on_talker_advertise = talker_advertised,
                               .on_talker_failed = talker_failed, .on_leave = talker_left};
        struct mrp_app *a = msrp_app_create(1, &ctx);
        uint8_t pdu[64];
        size_t len = talker_message(pdu, MSRP_ATTR_TYPE_TALKER_ADV, events[e]);
        assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
        ordered = 0;
        len = talker_message(pdu, MSRP_ATTR_TYPE_TALKER_FAILED, events[e]);
        assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
        struct talker_states t = talkers_on(a, 0);
        assert_that(t.count, is_equal_to(1));
        assert_that(t.present[MSRP_ATTR_TYPE_TALKER_FAILED], is_true);
        assert_that(t.reg[MSRP_ATTR_TYPE_TALKER_FAILED], is_equal_to(MRP_REG_STATE_IN));
        assert_that(ordered, is_equal_to(2));
        assert_that(order[0], is_equal_to(10u + MSRP_ATTR_TYPE_TALKER_ADV));
        assert_that(order[1], is_equal_to(MSRP_ATTR_TYPE_TALKER_FAILED));
        ordered = 0;
        len = talker_message(pdu, MSRP_ATTR_TYPE_TALKER_ADV, events[e]);
        assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
        t = talkers_on(a, 0);
        assert_that(t.count, is_equal_to(1));
        assert_that(t.present[MSRP_ATTR_TYPE_TALKER_ADV], is_true);
        assert_that(order[0], is_equal_to(10u + MSRP_ATTR_TYPE_TALKER_FAILED));
        assert_that(order[1], is_equal_to(MSRP_ATTR_TYPE_TALKER_ADV));
        msrp_app_destroy(a);
    }
}
Ensure(Receive, both_talker_types_in_one_pdu_leave_talker_failed)
{
    struct msrp_ctx ctx = {0};
    struct mrp_app *a = msrp_app_create(1, &ctx);
    uint8_t adv[64], failed[64], pdu[128];
    size_t adv_len = talker_message(adv, MSRP_ATTR_TYPE_TALKER_ADV, 0) - 2u;
    size_t failed_len = talker_message(failed, MSRP_ATTR_TYPE_TALKER_FAILED, 0);
    memcpy(pdu, adv, adv_len);
    memcpy(pdu + adv_len, failed + 1, failed_len - 1u);
    assert_that(mrp_rx(a, 0, pdu, adv_len + failed_len - 1u), is_equal_to(0));
    struct talker_states t = talkers_on(a, 0);
    assert_that(t.count, is_equal_to(1));
    assert_that(t.present[MSRP_ATTR_TYPE_TALKER_FAILED], is_true);
    msrp_app_destroy(a);
}
Ensure(Receive, a_declared_talker_changes_its_type_in_place_without_a_leave)
{
    struct msrp_ctx ctx = {0};
    struct mrp_app *a = msrp_app_create(1, &ctx);
    struct msrp_talker_failed value = {.talker.stream_id.bytes = {0,0,0,0,0,0,0,1},
                                       .failure_info = {0,0,0,0,0,0,0,0,1}};
    assert_that(mrp_mad_join(a, 0, MSRP_ATTR_TYPE_TALKER_ADV, &value.talker, true), is_equal_to(0));
    transmit_once(a, 0);
    assert_that(sent_types, is_equal_to(1u << MSRP_ATTR_TYPE_TALKER_ADV));
    assert_that(mrp_mad_join(a, 0, MSRP_ATTR_TYPE_TALKER_FAILED, &value, true), is_equal_to(0));
    struct talker_states t = talkers_on(a, 0);
    assert_that(t.count, is_equal_to(1));
    assert_that(t.present[MSRP_ATTR_TYPE_TALKER_FAILED], is_true);
    /* The next PDU carries only the New of Talker Failed (count_sent). */
    transmit_once(a, 0);
    assert_that(sent_values, is_equal_to(1));
    assert_that(sent_types, is_equal_to(1u << MSRP_ATTR_TYPE_TALKER_FAILED));
    msrp_app_destroy(a);
}
static unsigned typed_pdus, typed_types;
static void note_type(void *ctx, uint8_t type, enum mrp_attr_event ev, const void *value)
{
    (void)ctx; (void)ev; (void)value;
    typed_types |= 1u << type;
}
static int capture_types(void *ctx, uint8_t port, const uint8_t *data, size_t len)
{
    (void)port;
    ++typed_pdus;
    assert_that(mrpdu_parse(data, len, (const struct mrp_app_ops *)ctx, note_type, count_leaveall, NULL),
                is_equal_to(0));
    return 0;
}
/* Transmits and ticks one port for n centiseconds; the tick of the first PDU with type, or -1. */
static int first_sent(struct mrp_app *a, uint8_t port, unsigned n, uint8_t type)
{
    uint8_t tx[256];
    for (unsigned t = 0; t < n; ++t) {
        typed_types = 0;
        assert_that(mrp_transmit(a, port, tx, sizeof(tx), capture_types, (void *)a->ops),
                    is_greater_than(-1));
        if (typed_types & (1u << type)) {
            return (int)t;
        }
        shlan_timer_tick();
    }
    return -1;
}
Ensure(Receive, a_quiet_declaration_sends_its_new_type_at_the_next_transmission)
{
    struct msrp_ctx ctx = {0};
    struct mrp_app *a = msrp_app_create(1, &ctx);
    struct msrp_talker_failed value = {.talker.stream_id.bytes = {0,0,0,0,0,0,0,1},
                                       .failure_info = {0,0,0,0,0,0,0,0,1}};
    mrp_set_periodic(a, 0, false);
    assert_that(mrp_mad_join(a, 0, MSRP_ATTR_TYPE_TALKER_ADV, &value.talker, false), is_equal_to(0));
    (void)first_sent(a, 0, 5u * MRP_JOIN_TIME_CS, 0);
    assert_that(talkers_on(a, 0).appl[MSRP_ATTR_TYPE_TALKER_ADV], is_equal_to(MRP_APPL_STATE_QA));
    assert_that(mrp_mad_join(a, 0, MSRP_ATTR_TYPE_TALKER_FAILED, &value, false), is_equal_to(0));
    assert_that(first_sent(a, 0, 2u * MRP_JOIN_TIME_CS, MSRP_ATTR_TYPE_TALKER_FAILED), is_greater_than(-1));
    msrp_app_destroy(a);
}
/* 35.2.6 NOTE: Talker Failed takes precedence in either Message order. */
Ensure(Receive, talker_failed_stands_when_its_message_comes_first)
{
    struct msrp_ctx ctx = {0};
    struct mrp_app *a = msrp_app_create(1, &ctx);
    uint8_t adv[64], failed[64], pdu[128];
    size_t failed_len = talker_message(failed, MSRP_ATTR_TYPE_TALKER_FAILED, 0) - 2u;
    size_t adv_len = talker_message(adv, MSRP_ATTR_TYPE_TALKER_ADV, 0);
    memcpy(pdu, failed, failed_len);
    memcpy(pdu + failed_len, adv + 1, adv_len - 1u);
    assert_that(mrp_rx(a, 0, pdu, failed_len + adv_len - 1u), is_equal_to(0));
    struct talker_states t = talkers_on(a, 0);
    assert_that(t.count, is_equal_to(1));
    assert_that(t.present[MSRP_ATTR_TYPE_TALKER_FAILED], is_true);
    assert_that(t.reg[MSRP_ATTR_TYPE_TALKER_FAILED], is_equal_to(MRP_REG_STATE_IN));
    /* A later PDU with Talker Advertise alone changes the type. */
    size_t len = talker_message(pdu, MSRP_ATTR_TYPE_TALKER_ADV, 1);
    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
    t = talkers_on(a, 0);
    assert_that(t.count, is_equal_to(1));
    assert_that(t.reg[MSRP_ATTR_TYPE_TALKER_ADV], is_equal_to(MRP_REG_STATE_IN));
    msrp_app_destroy(a);
}
/* MAP keeps one declaration per registered type, so one talker leaving leaves the other declared. */
Ensure(Receive, propagated_talker_types_keep_their_own_declarations)
{
    struct msrp_ctx ctx = {0};
    struct mrp_app *a = msrp_app_create(3, &ctx);
    uint8_t pdu[64];
    size_t len = talker_message(pdu, MSRP_ATTR_TYPE_TALKER_ADV, 1);
    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
    len = talker_message(pdu, MSRP_ATTR_TYPE_TALKER_FAILED, 1);
    assert_that(mrp_rx(a, 1, pdu, len), is_equal_to(0));
    len = talker_message(pdu, MSRP_ATTR_TYPE_TALKER_FAILED, 5);
    assert_that(mrp_rx(a, 1, pdu, len), is_equal_to(0));
    for (unsigned n = 0; n <= MRP_LEAVE_TIME_CS; ++n) {
        shlan_timer_tick();
    }
    (void)first_sent(a, 2, 2u * MRP_JOIN_TIME_CS, 0);
    struct talker_states t = talkers_on(a, 2);
    assert_that(t.present[MSRP_ATTR_TYPE_TALKER_ADV], is_true);
    assert_that(t.appl[MSRP_ATTR_TYPE_TALKER_ADV], is_not_equal_to(MRP_APPL_STATE_VO));
    assert_that(t.appl[MSRP_ATTR_TYPE_TALKER_ADV], is_not_equal_to(MRP_APPL_STATE_LO));
    msrp_app_destroy(a);
}
Ensure(Receive, a_talker_declared_over_the_registered_other_type_withdraws_only_its_declaration)
{
    struct msrp_ctx ctx = {0};
    struct mrp_app *a = msrp_app_create(1, &ctx);
    struct msrp_talker_failed value = {.talker.stream_id.bytes = {0,0,0,0,0,0,0,1},
                                       .failure_info = {0,0,0,0,0,0,0,0,1}};
    uint8_t pdu[64];
    assert_that(mrp_mad_join(a, 0, MSRP_ATTR_TYPE_TALKER_ADV, &value.talker, true), is_equal_to(0));
    size_t len = talker_message(pdu, MSRP_ATTR_TYPE_TALKER_ADV, 1);
    assert_that(mrp_rx(a, 0, pdu, len), is_equal_to(0));
    assert_that(mrp_mad_join(a, 0, MSRP_ATTR_TYPE_TALKER_FAILED, &value, true), is_equal_to(0));
    struct talker_states t = talkers_on(a, 0);
    assert_that(t.count, is_equal_to(2));
    assert_that(t.reg[MSRP_ATTR_TYPE_TALKER_ADV], is_equal_to(MRP_REG_STATE_IN));
    assert_that(t.appl[MSRP_ATTR_TYPE_TALKER_ADV], is_equal_to(MRP_APPL_STATE_LA));
    assert_that(t.appl[MSRP_ATTR_TYPE_TALKER_FAILED], is_equal_to(MRP_APPL_STATE_VN));
    msrp_app_destroy(a);
}
TestSuite *receive_suite(void)
{
    TestSuite *s = create_test_suite();
    add_test_with_context(s, Receive, truncation_respects_complete_vectors_and_pdu_end);
    add_test_with_context(s, Receive, changed_registered_listener_notifies_without_duplicate_join);
    add_test_with_context(s, Receive, uninteresting_and_unknown_values_do_not_allocate);
    add_test_with_context(s, Receive, withdrawal_does_not_replace_the_registered_declaration);
    add_test_with_context(s, Receive, talker_join_replaces_the_other_type_on_the_same_port);
    add_test_with_context(s, Receive, leave_in_and_mt_for_unknown_talkers_create_no_state_and_send_nothing);
    add_test_with_context(s, Receive, leave_for_an_unknown_vlan_creates_no_state_and_sends_nothing);
    add_test_with_context(s, Receive, vid_0_registers_the_pvid_of_the_port);
    add_test_with_context(s, Receive, vid_0_is_vlan_1_without_a_pvid_callback);
    add_test_with_context(s, Receive, every_declaring_event_changes_the_talker_type_in_place);
    add_test_with_context(s, Receive, both_talker_types_in_one_pdu_leave_talker_failed);
    add_test_with_context(s, Receive, a_declared_talker_changes_its_type_in_place_without_a_leave);
    add_test_with_context(s, Receive, a_talker_declared_over_the_registered_other_type_withdraws_only_its_declaration);
    add_test_with_context(s, Receive, a_quiet_declaration_sends_its_new_type_at_the_next_transmission);
    add_test_with_context(s, Receive, talker_failed_stands_when_its_message_comes_first);
    add_test_with_context(s, Receive, propagated_talker_types_keep_their_own_declarations);
    return s;
}

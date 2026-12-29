/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MRP Attribute Declaration (MAD) state machine implementation.
 * IEEE 802.1Q-2018, §10.7 — Tables 10-3 through 10-6.
 *
 * Four state machines per MRP Participant (one Participant per port):
 *   a) Applicant   — per-Attribute (Table 10-3)
 *   b) Registrar   — per-Attribute (Table 10-4)
 *   c) LeaveAll    — per-Participant (Table 10-5)
 *   d) PeriodicTransmission — per-Participant (Table 10-6)
 */

#include "shish_lan/error.h"
#include <stdint.h>
#include <string.h>

#include "shish_lan/mrp.h"
#include "shish_lan/mrp_pdu.h"
#include "ports/alloc.h"
#include "ports/timer.h"

/*
 * Lookup buckets a participant keeps by attr_key, a power of two of at most
 * 256, or 0 for a scan of the participant's list. A bucket holds its
 * instances in the list's order, so every lookup finds the list's first
 * match either way. Build every translation unit with the same value.
 * Reason: a lookup visits its key bucket instead of the participant's whole list.
 * Requirement: one state machine pair per attribute value (IEEE 802.1Q-2018,
 * clause 10.7). Issues: kebag-logic/milan-fpga#872 and #977, part of #665.
 */
#ifndef LWSRP_ATTR_BUCKETS
#define LWSRP_ATTR_BUCKETS 0u
#endif
#if LWSRP_ATTR_BUCKETS && !LWSRP_ATTR_KEY
#error "LWSRP_ATTR_BUCKETS hashes attr_key: it needs LWSRP_ATTR_KEY"
#endif
#if LWSRP_ATTR_BUCKETS
_Static_assert((LWSRP_ATTR_BUCKETS & (LWSRP_ATTR_BUCKETS - 1u)) == 0u && LWSRP_ATTR_BUCKETS != 0u &&
               LWSRP_ATTR_BUCKETS <= 256u, "LWSRP_ATTR_BUCKETS must be a power of two of at most 256");
#endif
/*
 * 1 builds each Message by merging runs of its encoded vectors in FirstValue
 * order, 0 by swapping each vector backwards past every greater one. Both
 * place equal FirstValues in the list's order.
 * Reason: a Message's build does not grow with the square of its vectors.
 * Requirement: Message and vector encoding (IEEE 802.1Q-2018, clause 10.8.2).
 * Issues: kebag-logic/milan-fpga#872 and #977, part of #665.
 */
#ifndef LWSRP_TX_MERGE
#define LWSRP_TX_MERGE 0
#endif
/*
 * 1 skips the MAP work of a participant created with one port: an
 * indication reserves no propagation target and calls no map_join or
 * map_leave. Propagation goes to the other ports of the MAP context, never to
 * the port the registration came from (IEEE 802.1Q-2018, clause 10.3), and a
 * participant of one port has no other: its policy can name no port, and
 * the reservation is always freed unused. Every output, indication,
 * observation and their order are the same; the policy is not called, and
 * where the reservation's allocation would have been refused the event is
 * applied instead of refusing the receive (doc/integrator.md). 0 reserves and
 * calls the policy at every port count.
 * Reason: an end station's indication allocates and frees nothing.
 * Requirement: MAP propagation (IEEE 802.1Q-2018, clause 10.3).
 * Issue: kebag-logic/milan-fpga#977, part of #665.
 */
#ifndef LWSRP_ONE_PORT_MAP
#define LWSRP_ONE_PORT_MAP 0
#endif

/*
 * A replaced registration (35.2.6, attr_replaces) takes rLv! and then the
 * leave timer's event. Where rLv! left its Registrar MT, as the Milan rapid
 * leave does from IN and LV (milan_rapid_leave), the leave timer's row leaves MT
 * and both machines unchanged and indicates nothing (Tables 10-3 and 10-4),
 * so 1 delivers it only where rLv! left the Registrar elsewhere: every
 * output, indication, observation and their order are the same. 0 delivers
 * it always.
 * Reason: a peer may replace every Talker at each transmit opportunity.
 * Requirements: IEEE 802.1Q-2018, clause 35.2.6 and Tables 10-3 and 10-4;
 * Milan v1.2, clause 4.2.7.2.2. Issue: kebag-logic/milan-fpga#977, part of #665.
 */
#ifndef LWSRP_RAPID_REPLACE
#define LWSRP_RAPID_REPLACE 0
#endif

/*
 * 1 copies no more than it uses: a Registrar row is copied only where a
 * changed value's rJoinIn! or rJoinMt! rewrites its indication, and a
 * receive keeps for its restore only the stored length of the value it may
 * rewrite, the only octets a refresh writes (get_or_create_attr); with
 * msrp.c's fixed-size fields copied with no call of memcpy. The same
 * states, values and outputs; 0 copies the row and the whole value always.
 * Reason: a copy costs a cacheless core about one fetch an octet.
 * Requirements: the Registrar (IEEE 802.1Q-2018, clause 10.7.8) and MSRP's
 * attribute encodings (clause 35.2.2). Issue: kebag-logic/milan-fpga#977,
 * part of #665.
 */
#ifndef LWSRP_LEAN_COPY
#define LWSRP_LEAN_COPY 0
#endif

/*
 * After a send, every selected attribute takes tx!. The Registrar ignores
 * tx! (Table 10-4) and the Applicant's row leaves VO, QA, AO, QO and QP as
 * they are with nothing to send (Table 10-3), so 1 delivers it only to an
 * Applicant the row moves: the same states, outputs and observations, an
 * observer seeing no change in either case. And the assembler passes over
 * the AttributeTypes of an open set's word that holds none from there on,
 * where 0 tests each of the 256: the same Messages in the same order. 0
 * delivers tx! to every one.
 * Reason: a send skips event delivery for Applicants whose tx! row changes nothing.
 * Requirements: IEEE 802.1Q-2018, Tables 10-3 and 10-4 and clause 10.8.2.
 * Issue: kebag-logic/milan-fpga#977, part of #665.
 */
#ifndef LWSRP_LEAN_TX
#define LWSRP_LEAN_TX 0
#endif

/* ------------------------------------------------------------------ */
/* Internal types                                                       */
/* ------------------------------------------------------------------ */

/* §10.7.6.1 — what message to place in the next MRPDU transmission */
enum tx_msg {
    TX_MSG_NONE  = 0,
    TX_MSG_NEW,    /* §10.7.6.2 sN  */
    TX_MSG_JOIN,   /* §10.7.6.3 sJ  (JoinIn if Reg=IN, JoinMt otherwise) */
    TX_MSG_LEAVE,  /* §10.7.6.4 sL  */
    TX_MSG_IN,     /* §10.7.6.5 s   (In if Reg=IN, Mt otherwise)          */
};

/*
 * Callback argument types for port- and attribute-level timers.
 * Embedded directly in the state structs to avoid separate heap allocation.
 */

struct mrp_port_timer_arg {
    struct mrp_app *app;
    uint8_t         port_id;
};

/* mrp_attr_inst is defined below; the pointer in mrp_attr_timer_arg only
 * requires a forward declaration here. */
struct mrp_attr_inst;

struct mrp_attr_timer_arg {
    struct mrp_app       *app;
    struct mrp_attr_inst *ai;
    uint8_t               port_id;
};

/* Forward declarations — bodies follow the state machine functions. */
static void on_la_timer(void *arg);
static void on_pt_timer(void *arg);
static void on_leave_timer(void *arg);
static void on_join_timer(void *arg);

/* Per-attribute instance: one Applicant SM + one Registrar SM */
struct mrp_attr_inst {
    uint8_t              attr_type;
#if LWSRP_ATTR_KEY
    uint8_t              key;          /* attr_key of attr_val, fixed at creation */
#endif
    /* Largest in-memory value (struct msrp_talker_failed) with margin;
     * see attr_store_len(). */
    _Alignas(max_align_t) uint8_t attr_val[48];
    enum mrp_appl_state  appl;         /* Applicant state          */
    enum mrp_reg_state   reg;          /* Registrar state          */
    bool                 flush_pending; /* Withdrawal precedes re-registration. */
    /* Owned pending-withdrawal value; Applicant refreshes use attr_val. */
    _Alignas(max_align_t) uint8_t flush_value[48];
    bool                 tx_selected;
    bool                 tx_deferred;
    /* The port's receive count when a received declaration last reached this instance. */
    uint16_t             rx_pdu;
    enum tx_msg          pending_tx;   /* message scheduled for next tx */
    struct mrp_attr_inst *next;
#if LWSRP_ATTR_BUCKETS
    /* The next instance of its lookup bucket, in the list's order. */
    struct mrp_attr_inst *key_next;
#endif
#if LWSRP_TX_MERGE
    /* While one Message is built: the next vector chosen, and the
     * FirstValue this instance's vector encoded. */
    struct mrp_attr_inst *tx_next;
    const uint8_t        *tx_key;
#endif
    /* Leave timer: fires MRP_EVENT_LEAVETIMER into the Registrar SM on expiry */
    struct shlan_timer          leave_timer;
    struct mrp_attr_timer_arg   leave_timer_arg;
};

/* Owned FIFO entries survive source value changes and Registrar reclamation. */
struct mrp_map_work {
    struct mrp_map_work *next;
    uint8_t port_id;
    uint8_t attr_type;
    bool join;
    _Alignas(max_align_t) uint8_t value[48];
};

/* Per-port MRP Participant state */
struct mrp_port_state {
    enum mrp_la_state    la;          /* LeaveAll SM state (Table 10-5) */
    enum mrp_pt_state    pt;          /* PeriodicTransmission SM state  */
    bool                 tx_pending;  /* transmission opportunity needed */
    uint32_t join_cs;
    uint32_t leave_cs;
    uint32_t leaveall_cs;
    uint32_t join_wait;
    uint32_t random;
    bool point_to_point;
    bool in_send;
    bool periodic_owed;
    bool prepared_la;
    /* Counts received PDUs, never 0, so an instance can tell what this PDU declared. */
    uint16_t rx_pdu;
    uint8_t *prepared_pdu;
    size_t prepared_len;
    struct mrp_map_work *map_head;
    struct mrp_map_work *map_tail;
    struct mrp_attr_inst *attrs;      /* linked list of attribute instances */
#if LWSRP_ATTR_BUCKETS
    /* The same instances by attr_key, each bucket in the list's order. */
    struct mrp_attr_inst *by_key[LWSRP_ATTR_BUCKETS];
#endif
    /* LeaveAll timer: fires MRP_EVENT_LEAVEALLTIMER on expiry */
    struct shlan_timer          la_timer;
    /* PeriodicTransmission timer: fires MRP_EVENT_PERIODICTIMER on expiry */
    struct shlan_timer          pt_timer;
    struct shlan_timer          join_timer;
    /* Shared callback arg for la_timer and pt_timer (same app + port_id) */
    struct mrp_port_timer_arg   timer_arg;
};

/* Private data hanging off struct mrp_app */
struct mrp_priv {
    uint8_t              n_ports;
    /* Optional transition observer (mrp_set_observer) */
    void               (*obs_fn)(void *ctx, const struct mrp_transition *t);
    void                *obs_ctx;
    int                  map_error;
    mrp_rx_filter_fn      filter;
    void                *filter_ctx;
    struct mrp_port_state ports[]; /* flexible array */
};

/* ------------------------------------------------------------------ */
/* Applicant state machine — Table 10-3                                */
/* ------------------------------------------------------------------ */

/*
 * Entry format: {tx_msg, next_appl_state}
 * MRP_APPL_STATE_COUNT means "no transition" (stay in current state).
 */
struct appl_entry {
    enum tx_msg         tx;
    enum mrp_appl_state ns;
};
#define _X  { TX_MSG_NONE, MRP_APPL_STATE_COUNT }  /* no action, no state change */
#define _S(m, s) { (m), (s) }

/*
 * appl_table[event][state] — §10.7.7, Table 10-3.
 * Columns: VO, VP, VN, AN, AA, QA, LA, AO, QO, AP, QP, LO
 */
static const struct appl_entry appl_table[MRP_EVENT_COUNT][MRP_APPL_STATE_COUNT] = {
    /* BEGIN: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_BEGIN] = {
        _S(TX_MSG_NONE, MRP_APPL_STATE_VO), _S(TX_MSG_NONE, MRP_APPL_STATE_VO), _S(TX_MSG_NONE, MRP_APPL_STATE_VO),
        _S(TX_MSG_NONE, MRP_APPL_STATE_VO), _S(TX_MSG_NONE, MRP_APPL_STATE_VO), _S(TX_MSG_NONE, MRP_APPL_STATE_VO),
        _S(TX_MSG_NONE, MRP_APPL_STATE_VO), _S(TX_MSG_NONE, MRP_APPL_STATE_VO), _S(TX_MSG_NONE, MRP_APPL_STATE_VO),
        _S(TX_MSG_NONE, MRP_APPL_STATE_VO), _S(TX_MSG_NONE, MRP_APPL_STATE_VO), _S(TX_MSG_NONE, MRP_APPL_STATE_VO),
    },
    /* NEW: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_NEW] = {
        _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _X,
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _S(TX_MSG_NONE, MRP_APPL_STATE_VN),
        _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _S(TX_MSG_NONE, MRP_APPL_STATE_VN),
        _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _S(TX_MSG_NONE, MRP_APPL_STATE_VN),
    },
    /* JOIN: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_JOIN] = {
        _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _X, _X,
        _X, _X, _X,
        _S(TX_MSG_NONE, MRP_APPL_STATE_AA), _S(TX_MSG_NONE, MRP_APPL_STATE_AP), _S(TX_MSG_NONE, MRP_APPL_STATE_QP),
        _X, _X, _S(TX_MSG_NONE, MRP_APPL_STATE_VP),
    },
    /* LV: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_LV] = {
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_VO), _S(TX_MSG_NONE, MRP_APPL_STATE_LA),
        _S(TX_MSG_NONE, MRP_APPL_STATE_LA), _S(TX_MSG_NONE, MRP_APPL_STATE_LA), _S(TX_MSG_NONE, MRP_APPL_STATE_LA),
        _X, _X, _X,
        _S(TX_MSG_NONE, MRP_APPL_STATE_AO), _S(TX_MSG_NONE, MRP_APPL_STATE_QO), _X,
    },
    /* TX: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_TX] = {
        _X, _S(TX_MSG_JOIN, MRP_APPL_STATE_AA), _S(TX_MSG_NEW, MRP_APPL_STATE_AN),
        _S(TX_MSG_NEW, MRP_APPL_STATE_QA), _S(TX_MSG_JOIN, MRP_APPL_STATE_QA), _X,
        _S(TX_MSG_LEAVE, MRP_APPL_STATE_VO), _X, _X,
        _S(TX_MSG_JOIN, MRP_APPL_STATE_QA), _X, _S(TX_MSG_IN, MRP_APPL_STATE_VO),
    },
    /* TXLA: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_TXLA] = {
        _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _S(TX_MSG_IN, MRP_APPL_STATE_AA), _S(TX_MSG_NEW, MRP_APPL_STATE_AN),
        _S(TX_MSG_NEW, MRP_APPL_STATE_QA), _S(TX_MSG_JOIN, MRP_APPL_STATE_QA), _S(TX_MSG_JOIN, MRP_APPL_STATE_QA),
        _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _S(TX_MSG_NONE, MRP_APPL_STATE_LO),
        _S(TX_MSG_JOIN, MRP_APPL_STATE_QA), _S(TX_MSG_JOIN, MRP_APPL_STATE_QA), _X,
    },
    /* TXLAF: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_TXLAF] = {
        _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _S(TX_MSG_NONE, MRP_APPL_STATE_VN),
        _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _S(TX_MSG_NONE, MRP_APPL_STATE_VP),
        _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _S(TX_MSG_NONE, MRP_APPL_STATE_LO),
        _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _X,
    },
    /* RNEW: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_RNEW] = {
        _X, _X, _X,
        _X, _X, _X,
        _X, _X, _X,
        _X, _X, _X,
    },
    /* RJOININ: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_RJOININ] = {
        _S(TX_MSG_NONE, MRP_APPL_STATE_AO), _S(TX_MSG_NONE, MRP_APPL_STATE_AP), _X,
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_QA), _X,
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_QO), _X,
        _S(TX_MSG_NONE, MRP_APPL_STATE_QP), _X, _X,
    },
    /* RJOINMT: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_RJOINMT] = {
        _X, _X, _X,
        _X, _X, _S(TX_MSG_NONE, MRP_APPL_STATE_AA),
        _X, _X, _S(TX_MSG_NONE, MRP_APPL_STATE_AO),
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_AP), _S(TX_MSG_NONE, MRP_APPL_STATE_VO),
    },
    /* RIN: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_RIN] = {
        _X, _X, _X,
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_QA), _X,
        _X, _X, _X,
        _X, _X, _X,
    },
    /* RMT: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_RMT] = {
        _X, _X, _X,
        _X, _X, _S(TX_MSG_NONE, MRP_APPL_STATE_AA),
        _X, _X, _S(TX_MSG_NONE, MRP_APPL_STATE_AO),
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_AP), _S(TX_MSG_NONE, MRP_APPL_STATE_VO),
    },
    /* RLV: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_RLV] = {
        _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _X, _X,
        _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _S(TX_MSG_NONE, MRP_APPL_STATE_VP),
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _S(TX_MSG_NONE, MRP_APPL_STATE_LO),
        _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _X,
    },
    /* RLA: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_RLA] = {
        _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _X, _X,
        _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _S(TX_MSG_NONE, MRP_APPL_STATE_VP),
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _S(TX_MSG_NONE, MRP_APPL_STATE_LO),
        _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _X,
    },
    /* FLUSH: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_FLUSH] = {
        _X, _X, _X,
        _X, _X, _X,
        _X, _X, _X,
        _X, _X, _X,
    },
    /* REDECLARE: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_REDECLARE] = {
        _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _X, _X,
        _S(TX_MSG_NONE, MRP_APPL_STATE_VN), _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _S(TX_MSG_NONE, MRP_APPL_STATE_VP),
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_LO), _S(TX_MSG_NONE, MRP_APPL_STATE_LO),
        _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _S(TX_MSG_NONE, MRP_APPL_STATE_VP), _X,
    },
    /* PERIODIC: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_PERIODIC] = {
        _X, _X, _X,
        _X, _X, _S(TX_MSG_NONE, MRP_APPL_STATE_AA),
        _X, _X, _X,
        _X, _S(TX_MSG_NONE, MRP_APPL_STATE_AP), _X,
    },
    /* LEAVETIMER: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_LEAVETIMER] = {
        _X, _X, _X,
        _X, _X, _X,
        _X, _X, _X,
        _X, _X, _X,
    },
    /* LEAVEALLTIMER: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_LEAVEALLTIMER] = {
        _X, _X, _X,
        _X, _X, _X,
        _X, _X, _X,
        _X, _X, _X,
    },
    /* PERIODICTIMER: VO VP VN AN AA QA LA AO QO AP QP LO */
    [MRP_EVENT_PERIODICTIMER] = {
        _X, _X, _X,
        _X, _X, _X,
        _X, _X, _X,
        _X, _X, _X,
    },
};
#undef _X
#undef _S

/* ------------------------------------------------------------------ */
/* Registrar state machine — Table 10-4                                */
/* ------------------------------------------------------------------ */

enum reg_ind {
    REG_IND_NONE,
    REG_IND_NEW,
    REG_IND_JOIN,
    REG_IND_LV,
};

enum reg_timer {
    REG_TIMER_NONE,
    REG_TIMER_START,
    REG_TIMER_STOP,
};

struct reg_entry {
    enum reg_ind       ind;
    enum reg_timer     timer;
    enum mrp_reg_state ns;
};

#define _RX { REG_IND_NONE, REG_TIMER_NONE, MRP_REG_STATE_COUNT }
#define _RE(i, t, s) { (i), (t), (s) }

/*
 * reg_table[event][state] — Table 10-4.
 * Columns: IN, LV, MT
 * MRP_REG_STATE_COUNT = no state change.
 */
static const struct reg_entry reg_table[MRP_EVENT_COUNT][MRP_REG_STATE_COUNT] = {
    /* MRP_EVENT_BEGIN */
    {
        _RE(REG_IND_NONE, REG_TIMER_NONE, MRP_REG_STATE_MT),
        _RE(REG_IND_NONE, REG_TIMER_NONE, MRP_REG_STATE_MT),
        _RE(REG_IND_NONE, REG_TIMER_NONE, MRP_REG_STATE_MT),
    },
    /* Local New never registers a peer. */
    { _RX, _RX, _RX },
    /* MRP_EVENT_JOIN — ignored by Registrar (handled by Applicant) */
    { _RX, _RX, _RX },
    /* MRP_EVENT_LV — ignored */
    { _RX, _RX, _RX },
    /* MRP_EVENT_TX — Registrar ignores tx events */
    { _RX, _RX, _RX },
    /* MRP_EVENT_TXLA */
    {   /* IN: start leavetimer → LV */
        _RE(REG_IND_NONE, REG_TIMER_START, MRP_REG_STATE_LV),
        _RX, _RX,
    },
    /* MRP_EVENT_TXLAF */
    { _RX, _RX, _RX },
    /* MRP_EVENT_RNEW — same as rNew! in Table 10-4 */
    {
        _RE(REG_IND_NEW,  REG_TIMER_NONE, MRP_REG_STATE_IN),
        _RE(REG_IND_NEW,  REG_TIMER_STOP, MRP_REG_STATE_IN),
        _RE(REG_IND_NEW,  REG_TIMER_NONE, MRP_REG_STATE_IN),
    },
    /* MRP_EVENT_RJOININ || MRP_EVENT_RJOINMT — Table 10-4 rJoinIn!||rJoinMt! row */
    {
        _RE(REG_IND_NONE, REG_TIMER_NONE, MRP_REG_STATE_IN),  /* IN: stay IN          */
        _RE(REG_IND_NONE, REG_TIMER_STOP, MRP_REG_STATE_IN),  /* LV: Stop; IN         */
        _RE(REG_IND_JOIN, REG_TIMER_NONE, MRP_REG_STATE_IN),  /* MT: Join; IN         */
    },
    /* MRP_EVENT_RJOINMT — same entry as RJOININ for Registrar */
    {
        _RE(REG_IND_NONE, REG_TIMER_NONE, MRP_REG_STATE_IN),
        _RE(REG_IND_NONE, REG_TIMER_STOP, MRP_REG_STATE_IN),
        _RE(REG_IND_JOIN, REG_TIMER_NONE, MRP_REG_STATE_IN),
    },
    /* MRP_EVENT_RIN — ignored by Registrar */
    { _RX, _RX, _RX },
    /* MRP_EVENT_RMT — ignored by Registrar */
    { _RX, _RX, _RX },
    /* MRP_EVENT_RLV — Table 10-4 rLv!||rLA!||Re-declare! row */
    {
        _RE(REG_IND_NONE, REG_TIMER_START, MRP_REG_STATE_LV), /* IN: Start leavetimer; LV */
        _RX,                                /* LV: -x-                  */
        _RX,                                /* MT: -x-                  */
    },
    /* MRP_EVENT_RLA — same as RLV for Registrar */
    {
        _RE(REG_IND_NONE, REG_TIMER_START, MRP_REG_STATE_LV),
        _RX,
        _RX,
    },
    /* MRP_EVENT_FLUSH — Table 10-4 Flush! row */
    {
        _RE(REG_IND_LV, REG_TIMER_NONE, MRP_REG_STATE_MT),    /* IN: Lv; MT            */
        _RE(REG_IND_LV, REG_TIMER_NONE, MRP_REG_STATE_MT),    /* LV: Lv; MT            */
        _RE(REG_IND_NONE, REG_TIMER_NONE, MRP_REG_STATE_MT),  /* MT: stay MT           */
    },
    /* MRP_EVENT_REDECLARE — same as RLV for Registrar */
    {
        _RE(REG_IND_NONE, REG_TIMER_START, MRP_REG_STATE_LV),
        _RX,
        _RX,
    },
    /* MRP_EVENT_PERIODIC — ignored */
    { _RX, _RX, _RX },
    /* MRP_EVENT_LEAVETIMER — Table 10-4 leavetimer! row */
    {
        _RX,                                /* IN: -x-               */
        _RE(REG_IND_LV, REG_TIMER_NONE, MRP_REG_STATE_MT),    /* LV: Lv; MT            */
        _RE(REG_IND_NONE, REG_TIMER_NONE, MRP_REG_STATE_MT),  /* MT: stay MT           */
    },
    /* MRP_EVENT_LEAVEALLTIMER — ignored by Registrar */
    { _RX, _RX, _RX },
    /* MRP_EVENT_PERIODICTIMER — ignored by Registrar */
    { _RX, _RX, _RX },
};
#undef _RX
#undef _RE

/* ------------------------------------------------------------------ */
/* Internal helpers                                                     */
/* ------------------------------------------------------------------ */

static struct mrp_priv *priv_of(struct mrp_app *app)
{
    return (struct mrp_priv *)app->priv;
}

uint8_t mrp_app_n_ports(const struct mrp_app *app)
{
    return priv_of((struct mrp_app *)app)->n_ports;
}

#if !LWSRP_ATTR_BUCKETS
uint32_t mrp_attr_registered_ports(const struct mrp_app *app,
                                   uint8_t attr_type, const void *attr_val)
{
    const struct mrp_priv *priv = priv_of((struct mrp_app *)app);
    uint32_t mask = 0;
    for (uint8_t p = 0; p < priv->n_ports && p < 32u; p++) {
        const struct mrp_port_state *ps = &priv->ports[p];
        for (const struct mrp_attr_inst *a = ps->attrs; a; a = a->next) {
            if (a->attr_type == attr_type &&
                app->ops->attr_cmp(attr_type, a->attr_val, attr_val) == 0 &&
                a->reg == MRP_REG_STATE_IN) {
                mask |= (1u << p);
                break;
            }
        }
    }
    return mask;
}

#if LWSRP_ATTR_KEY
/* The value's key (attr_key), or 0 for an application without one. */
static uint8_t key_of(const struct mrp_app_ops *ops, uint8_t type, const void *val)
{
    return ops->attr_key ? ops->attr_key(type, val) : 0u;
}
#endif

static struct mrp_attr_inst *find_attr(struct mrp_port_state *ps, const struct mrp_app_ops *ops,
                                   uint8_t type, const void *val)
{
#if LWSRP_ATTR_KEY
    const uint8_t key = key_of(ops, type, val);
    for (struct mrp_attr_inst *a = ps->attrs; a; a = a->next) {
        if (a->key == key && a->attr_type == type && ops->attr_cmp(type, a->attr_val, val) == 0) {
#else
    for (struct mrp_attr_inst *a = ps->attrs; a; a = a->next) {
        if (a->attr_type == type && ops->attr_cmp(type, a->attr_val, val) == 0) {
#endif
#else
/* The value's key (attr_key), or 0 for an application without one. */
static uint8_t key_of(const struct mrp_app_ops *ops, uint8_t type, const void *val)
{
    return ops->attr_key ? ops->attr_key(type, val) : 0u;
}

/*
 * The lookup bucket of a key. Values attr_cmp holds equal, and pairs
 * attr_replaces accepts, share a key (mrp.h attr_key), so every instance a
 * lookup can match is in its value's bucket. Instances enter a bucket at
 * its head as they enter the list, and leave both together, so a bucket
 * holds its instances in the list's order and its first match is the
 * list's first match.
 */
static struct mrp_attr_inst *const *bucket_of(const struct mrp_port_state *ps, uint8_t key)
{
    return &ps->by_key[key % LWSRP_ATTR_BUCKETS];
}

uint32_t mrp_attr_registered_ports(const struct mrp_app *app,
                                   uint8_t attr_type, const void *attr_val)
{
    const struct mrp_priv *priv = priv_of((struct mrp_app *)app);
    const uint8_t key = key_of(app->ops, attr_type, attr_val);
    uint32_t mask = 0;
    for (uint8_t p = 0; p < priv->n_ports && p < 32u; p++) {
        const struct mrp_port_state *ps = &priv->ports[p];
        for (const struct mrp_attr_inst *a = *bucket_of(ps, key); a; a = a->key_next) {
            if (a->key == key && a->attr_type == attr_type &&
                app->ops->attr_cmp(attr_type, a->attr_val, attr_val) == 0 &&
                a->reg == MRP_REG_STATE_IN) {
                mask |= (1u << p);
                break;
            }
        }
    }
    return mask;
}

static struct mrp_attr_inst *find_attr(struct mrp_port_state *ps, const struct mrp_app_ops *ops,
                                   uint8_t type, const void *val)
{
    const uint8_t key = key_of(ops, type, val);
    for (struct mrp_attr_inst *a = *bucket_of(ps, key); a; a = a->key_next) {
        if (a->key == key && a->attr_type == type && ops->attr_cmp(type, a->attr_val, val) == 0) {
#endif
            return a;
        }
    }
    return NULL;
}

/*
 * Stored value length: the in-memory representation the app's
 * decode_attr produces (attr_mem_len), falling back to the wire
 * FirstValue length when the two are identical.
 */
static size_t attr_store_len(const struct mrp_app_ops *ops, uint8_t type)
{
    size_t n = ops->attr_mem_len ? ops->attr_mem_len(type)
                                 : ops->attr_len(type);

    if (n > sizeof(((struct mrp_attr_inst *)0)->attr_val)) {
        n = sizeof(((struct mrp_attr_inst *)0)->attr_val);
    }
    return n;
}

static struct mrp_attr_inst *get_or_create_attr(struct mrp_app *app,
                                            struct mrp_port_state *ps,
                                            uint8_t port_id,
                                            uint8_t type, const void *val)
{
    const struct mrp_app_ops *ops = app->ops;
    struct mrp_attr_inst *a = find_attr(ps, ops, type, val);
    if (a) {
        /*
         * Refresh the stored value: identity (attr_cmp) is unchanged,
         * but the payload may not be — a re-advertised Talker TSpec,
         * a Listener declaration subtype.
         */
        memcpy(a->attr_val, val, attr_store_len(ops, type));
        return a;
    }

    a = shlan_calloc(1, sizeof(*a));
    if (!a) {
        return NULL;
    }

    a->attr_type = type;
#if LWSRP_ATTR_KEY
    a->key       = key_of(ops, type, val);
#endif
    memcpy(a->attr_val, val, attr_store_len(ops, type));
    a->appl       = MRP_APPL_STATE_VO;
    a->reg        = MRP_REG_STATE_MT;
    a->pending_tx = TX_MSG_NONE;
    a->next       = ps->attrs;
    ps->attrs     = a;
#if LWSRP_ATTR_BUCKETS
    a->key_next   = *bucket_of(ps, a->key);
    ps->by_key[a->key % LWSRP_ATTR_BUCKETS] = a;
#endif

    a->leave_timer_arg.app     = app;
    a->leave_timer_arg.ai      = a;
    a->leave_timer_arg.port_id = port_id;
    shlan_timer_init(&a->leave_timer, on_leave_timer, &a->leave_timer_arg);

    return a;
}

/* The port's instance of another type that the value replaces (attr_replaces, 35.2.6). */
static struct mrp_attr_inst *find_replaced(struct mrp_port_state *ps, const struct mrp_app_ops *ops,
                                           uint8_t type, const void *val)
{
    if (!ops->attr_replaces) {
        return NULL;
    }
#if LWSRP_ATTR_KEY
    const uint8_t key = key_of(ops, type, val);
#endif
#if !LWSRP_ATTR_BUCKETS
    for (struct mrp_attr_inst *a = ps->attrs; a; a = a->next) {
#else
    for (struct mrp_attr_inst *a = *bucket_of(ps, key); a; a = a->key_next) {
#endif
#if LWSRP_ATTR_KEY
        if (a->key == key && ops->attr_replaces(a->attr_type, a->attr_val, type, val)) {
#else
        if (ops->attr_replaces(a->attr_type, a->attr_val, type, val)) {
#endif
            return a;
        }
    }
    return NULL;
}

/* The instance becomes the replacing value. Replacement pairs share a key (mrp.h attr_key). */
static void attr_retype(const struct mrp_app_ops *ops, struct mrp_attr_inst *a,
                        uint8_t type, const void *val)
{
    a->attr_type = type;
    memset(a->attr_val, 0, sizeof(a->attr_val));
    memcpy(a->attr_val, val, attr_store_len(ops, type));
}

static bool appl_declares(enum mrp_appl_state s)
{
    return s != MRP_APPL_STATE_VO && s != MRP_APPL_STATE_AO &&
           s != MRP_APPL_STATE_QO && s != MRP_APPL_STATE_LO;
}

/* Apply one Applicant SM event to an attribute instance. */
static void appl_event(struct mrp_attr_inst *ai, enum mrp_event ev, bool p2p)
{
    if ((p2p && ev == MRP_EVENT_RJOININ &&
         (ai->appl == MRP_APPL_STATE_VO || ai->appl == MRP_APPL_STATE_VP)) ||
        (!p2p && ev == MRP_EVENT_RIN)) {
        return;
    }
    const struct appl_entry *e = &appl_table[ev][ai->appl];
    if (ev == MRP_EVENT_TX && ai->appl == MRP_APPL_STATE_AN &&
        ai->reg != MRP_REG_STATE_IN) {
        ai->appl = MRP_APPL_STATE_AA;
    } else if (e->ns != MRP_APPL_STATE_COUNT) {
        ai->appl = e->ns;
    }
    if (e->tx != TX_MSG_NONE) {
        ai->pending_tx = e->tx;
    }
}

/*
 * MAP helpers — apply the port bitmask returned by map_join / map_leave.
 *
 * Propagation uses is_new=false (MRP_EVENT_JOIN).  The Registrar SM
 * ignores MRP_EVENT_JOIN, so no join_ind fires on the target ports and
 * there is no indication loop.
 */
/* Reserve every possible policy target before the host indication. Policy
 * runs afterwards, so its destination mask may depend on that indication. */
static int map_reserve(struct mrp_app *app, uint8_t type, const void *value,
                       bool join, struct mrp_map_work **reserved)
{
    struct mrp_map_work *head = NULL;
    *reserved = NULL;
    if (join ? !app->ops->map_join : !app->ops->map_leave) {
        return 0;
    }
#if LWSRP_ONE_PORT_MAP
    if (priv_of(app)->n_ports <= 1u) {
        return 0; /* No other port to propagate to (LWSRP_ONE_PORT_MAP). */
    }
#endif
    for (uint8_t p = 0; p < priv_of(app)->n_ports && p < 32u; ++p) {
        struct mrp_map_work *work = shlan_calloc(1, sizeof(*work));
        if (!work) {
            while (head) {
                struct mrp_map_work *next = head->next;
                shlan_free(head);
                head = next;
            }
            priv_of(app)->map_error = -SHLAN_ERROR_NO_MEMORY;
            return -SHLAN_ERROR_NO_MEMORY;
        }
        work->port_id = p;
        work->attr_type = type;
        work->join = join;
        memcpy(work->value, value, attr_store_len(app->ops, type));
        work->next = head;
        head = work;
    }
    *reserved = head;
    return 0;
}

static void map_publish(struct mrp_app *app, uint8_t src_port, uint8_t type,
                         const void *value, bool join, struct mrp_map_work *head)
{
    uint32_t ports = 0;
    if (join && app->ops->map_join) {
        ports = app->ops->map_join(app, src_port, type, value);
    } else if (!join && app->ops->map_leave) {
        ports = app->ops->map_leave(app, src_port, type, value);
    }
    while (head) {
        struct mrp_map_work *work = head;
        head = head->next;
        if (!(ports & (1u << work->port_id))) {
            shlan_free(work);
            continue;
        }
        work->next = NULL;
        struct mrp_port_state *ps = &priv_of(app)->ports[work->port_id];
        if (ps->map_tail) {
            ps->map_tail->next = work;
        } else {
            ps->map_head = work;
        }
        ps->map_tail = work;
    }
}

static int mad_join(struct mrp_app *app, uint8_t port_id, uint8_t attr_type,
                    const void *attr_val, bool is_new, bool replace);

static void map_replay(struct mrp_app *app, uint8_t port_id)
{
    struct mrp_port_state *ps = &priv_of(app)->ports[port_id];
    if (ps->prepared_pdu || ps->in_send) {
        return;
    }
    while (ps->map_head) {
        struct mrp_map_work *work = ps->map_head;
        int r = work->join ? mad_join(app, port_id, work->attr_type, work->value, false, false) :
                            mrp_mad_leave(app, port_id, work->attr_type, work->value);
        if (r < 0) {
            return; /* Retain work if destination allocation is exhausted. */
        }
        ps->map_head = work->next;
        shlan_free(work);
    }
    ps->map_tail = NULL;
}

static void map_replay_all(struct mrp_app *app)
{
    for (uint8_t p = 0; p < priv_of(app)->n_ports; ++p) {
        map_replay(app, p);
    }
}

/* Apply one Registrar SM event; issues MAD indications via ops callbacks. */
static int reg_event(struct mrp_app *app, struct mrp_attr_inst *ai,
                     enum mrp_event ev, uint8_t port_id, bool changed)
{
    const struct reg_entry *e = &reg_table[ev][ai->reg];
    /*
     * Milan v1.2 4.2.7.2.2 names the IN / rLv! cell. Its note gives the
     * purpose: an explicit withdrawal must not take a LeaveTime of 5 s. A
     * Leave that arrives after a LeaveAll or Re-declare! started the leave
     * timer is the same withdrawal, so the LV / rLv! cell follows and stops
     * that timer. rLA!, txLA! and Re-declare! keep Table 10-4.
     */
    static const struct reg_entry milan_leave = {
        REG_IND_LV, REG_TIMER_STOP, MRP_REG_STATE_MT
    };
    if (app->ops->milan_rapid_leave && ev == MRP_EVENT_RLV &&
        (ai->reg == MRP_REG_STATE_IN || ai->reg == MRP_REG_STATE_LV)) {
        e = &milan_leave;
    }

#if LWSRP_LEAN_COPY
    struct reg_entry update;
    if (changed && (ev == MRP_EVENT_RJOININ || ev == MRP_EVENT_RJOINMT)) {
        update = *e;
#else
    struct reg_entry update = *e;
    if (changed && (ev == MRP_EVENT_RJOININ || ev == MRP_EVENT_RJOINMT)) {
#endif
        update.ind = REG_IND_JOIN;
        e = &update;
    }
    enum mrp_reg_state previous = ai->reg;
    if (e->ns != MRP_REG_STATE_COUNT) {
        ai->reg = e->ns;
    }
    bool indicated = e->ind != REG_IND_NONE;
    bool join = e->ind == REG_IND_NEW || e->ind == REG_IND_JOIN;
    const void *ind_value = e->ind == REG_IND_LV && ai->flush_pending ?
        ai->flush_value : ai->attr_val;
    struct mrp_map_work *reserved = NULL;
    int mapped = indicated ? map_reserve(app, ai->attr_type, ind_value,
                                        join, &reserved) : 0;
    if (mapped < 0) {
        ai->reg = previous;
        if (ev == MRP_EVENT_FLUSH) {
            /* The topology API cannot report refusal. Retain its withdrawal. */
            if (!ai->flush_pending) {
                memcpy(ai->flush_value, ai->attr_val, attr_store_len(app->ops, ai->attr_type));
            }
            ai->flush_pending = true;
            ai->reg = MRP_REG_STATE_LV;
            shlan_timer_arm(&ai->leave_timer, 1u);
        }
        if (ev == MRP_EVENT_LEAVETIMER) {
            shlan_timer_arm(&ai->leave_timer, 1u);
        }
        return mapped;
    }

    switch (e->timer) {
    case REG_TIMER_START: shlan_timer_arm(&ai->leave_timer, priv_of(app)->ports[port_id].leave_cs); break;
    case REG_TIMER_STOP:  shlan_timer_disarm(&ai->leave_timer);                 break;
    default:                                                                     break;
    }

    if (e->ind == REG_IND_LV) {
        ai->flush_pending = false;
    }
    switch (e->ind) {
    case REG_IND_NEW:
        app->ops->join_ind(app, port_id, ai->attr_type, ai->attr_val, true);
        break;
    case REG_IND_JOIN:
        app->ops->join_ind(app, port_id, ai->attr_type, ai->attr_val, false);
        break;
    case REG_IND_LV:
        app->ops->leave_ind(app, port_id, ai->attr_type, ind_value);
        break;
    default:
        break;
    }
#if LWSRP_ONE_PORT_MAP
    /* One port: nothing was reserved, nothing is queued, the policy names no port. */
    indicated = indicated && priv_of(app)->n_ports > 1u;
#endif
    if (indicated) {
        map_publish(app, port_id, ai->attr_type, ind_value, join, reserved);
        map_replay_all(app);
    }
    return 0;
}

/*
 * Report an Applicant/Registrar state change to the registered observer.
 * Called with the states captured before the event was applied.
 */
static void observe(struct mrp_app *app, const struct mrp_attr_inst *ai,
                    enum mrp_event ev, uint8_t port_id,
                    enum mrp_appl_state appl_from, enum mrp_reg_state reg_from)
{
    struct mrp_priv *priv = priv_of(app);

    if (!priv->obs_fn) {
        return;
    }
    if (ai->appl == appl_from && ai->reg == reg_from) {
        return; /* the event changed nothing */
    }

    struct mrp_transition t = {
        .port_id   = port_id,
        .attr_type = ai->attr_type,
        .attr_val  = ai->attr_val,
        .event     = ev,
        .appl_from = appl_from,
        .appl_to   = ai->appl,
        .reg_from  = reg_from,
        .reg_to    = ai->reg,
    };
    priv->obs_fn(priv->obs_ctx, &t);
}

/* Deliver an event to both Applicant and Registrar SMs for one attribute. */
static int deliver_event_changed(struct mrp_app *app, struct mrp_port_state *ps,
                                 struct mrp_attr_inst *ai, enum mrp_event ev,
                                 uint8_t port_id, bool changed)
{
    enum mrp_appl_state appl_from = ai->appl;
    enum mrp_reg_state  reg_from  = ai->reg;

    enum tx_msg pending_from = ai->pending_tx;
    appl_event(ai, ev, ps->point_to_point);
    int r = reg_event(app, ai, ev, port_id, changed);
    if (r < 0) {
        ai->appl = appl_from;
        ai->pending_tx = pending_from;
        observe(app, ai, ev, port_id, appl_from, reg_from);
        return r;
    }
    // Table 10-3 note 6: receiving an event can request a transmit too.
    switch (ai->appl) {
    case MRP_APPL_STATE_VN: case MRP_APPL_STATE_AN:
    case MRP_APPL_STATE_AA: case MRP_APPL_STATE_LA:
    case MRP_APPL_STATE_VP: case MRP_APPL_STATE_AP:
    case MRP_APPL_STATE_LO:
        ps->tx_pending = true;
        break;
    default:
        break;
    }
    observe(app, ai, ev, port_id, appl_from, reg_from);
    return 0;
}

static void deliver_event(struct mrp_app *app, struct mrp_port_state *ps,
                          struct mrp_attr_inst *ai, enum mrp_event ev, uint8_t port_id)
{
    (void)deliver_event_changed(app, ps, ai, ev, port_id, false);
}

/* Broadcast an event to all attributes on a port. */
static void broadcast_event(struct mrp_app *app, struct mrp_port_state *ps,
                             enum mrp_event ev, uint8_t port_id)
{
    for (struct mrp_attr_inst *a = ps->attrs; a; a = a->next)
        deliver_event(app, ps, a, ev, port_id);
}

/*
 * 10.7.6.6: a committed sLA gives rise to rLA! against every Registrar of the
 * participant (Table 10-4). Each Applicant took that LeaveAll as its txLA! or
 * txLAF! (Table 10-3), so no Applicant takes it again (issue #20).
 */
static void sla_registrars(struct mrp_app *app, struct mrp_port_state *ps, uint8_t port_id)
{
    for (struct mrp_attr_inst *a = ps->attrs; a; a = a->next) {
        enum mrp_reg_state reg_from = a->reg;
        /* No rLA! cell indicates, so nothing is reserved and nothing can fail. */
        (void)reg_event(app, a, MRP_EVENT_RLA, port_id, false);
        observe(app, a, MRP_EVENT_RLA, port_id, a->appl, reg_from);
    }
}

/* ------------------------------------------------------------------ */
/* LeaveAll state machine — Table 10-5                                 */
/* ------------------------------------------------------------------ */

static uint32_t leaveall_draw(struct mrp_port_state *ps)
{
    ps->random = ps->random * 1664525u + 1013904223u;
    return ps->leaveall_cs + 1u + ps->random % (ps->leaveall_cs / 2u - 1u);
}

/* Table 10-5's tx! cell is mrp_transmit's commit of a LeaveAll PDU. */
static void la_event(struct mrp_port_state *ps, enum mrp_event ev)
{
    switch (ev) {
    case MRP_EVENT_BEGIN:
        ps->la = MRP_LA_STATE_PASSIVE;
        shlan_timer_arm(&ps->la_timer, leaveall_draw(ps));
        break;

    case MRP_EVENT_RLA:
        ps->la = MRP_LA_STATE_PASSIVE;
        shlan_timer_arm(&ps->la_timer, leaveall_draw(ps));
        break;

    case MRP_EVENT_LEAVEALLTIMER:
        /* Timer expired → Active, request tx so sLA can fire */
        ps->la = MRP_LA_STATE_ACTIVE;
        shlan_timer_arm(&ps->la_timer, leaveall_draw(ps)); /* restart for next cycle */
        ps->tx_pending = true;
        break;

    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* PeriodicTransmission state machine — Table 10-6                     */
/* ------------------------------------------------------------------ */

static void pt_event(struct mrp_app *app, struct mrp_port_state *ps,
                     enum mrp_event ev, uint8_t port_id)
{
    switch (ev) {
    case MRP_EVENT_BEGIN:
        ps->pt = MRP_PT_STATE_ACTIVE;
        shlan_timer_arm(&ps->pt_timer, 100u);
        break;

    case MRP_EVENT_PERIODICTIMER:
        if (ps->pt == MRP_PT_STATE_ACTIVE) {
            shlan_timer_arm(&ps->pt_timer, 100u); /* restart */
            /* Generate periodic! for all Applicant SMs */
            if (ps->prepared_pdu) {
                ps->periodic_owed = true;
            } else {
                broadcast_event(app, ps, MRP_EVENT_PERIODIC, port_id);
            }
            ps->tx_pending = true;
        }
        break;

    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Timer callbacks                                                      */
/* ------------------------------------------------------------------ */

static void on_join_timer(void *arg)
{
    struct mrp_port_timer_arg *a = arg;
    struct mrp_port_state *ps = &priv_of(a->app)->ports[a->port_id];
    ps->join_wait = 0;
}

static void on_la_timer(void *arg)
{
    struct mrp_port_timer_arg *a  = (struct mrp_port_timer_arg *)arg;
    struct mrp_port_state     *ps = &priv_of(a->app)->ports[a->port_id];
    la_event(ps, MRP_EVENT_LEAVEALLTIMER);
}

static void on_pt_timer(void *arg)
{
    struct mrp_port_timer_arg *a  = (struct mrp_port_timer_arg *)arg;
    struct mrp_port_state     *ps = &priv_of(a->app)->ports[a->port_id];
    pt_event(a->app, ps, MRP_EVENT_PERIODICTIMER, a->port_id);
}

static void on_leave_timer(void *arg)
{
    struct mrp_attr_timer_arg *a = (struct mrp_attr_timer_arg *)arg;
    enum mrp_appl_state appl_from = a->ai->appl;
    enum mrp_reg_state  reg_from  = a->ai->reg;

    (void)reg_event(a->app, a->ai, MRP_EVENT_LEAVETIMER, a->port_id, false);
    observe(a->app, a->ai, MRP_EVENT_LEAVETIMER, a->port_id,
            appl_from, reg_from);
}

/* ------------------------------------------------------------------ */
/* Public API                                                           */
/* ------------------------------------------------------------------ */

struct mrp_app *mrp_app_create(const struct mrp_app_ops *ops, uint8_t n_ports)
{
    struct mrp_app     *app      = shlan_calloc(1, sizeof(*app));
    struct mrp_app_ops *ops_copy = shlan_calloc(1, sizeof(*ops_copy));
    struct mrp_priv    *priv     = shlan_calloc(1, sizeof(*priv) +
                               n_ports * sizeof(struct mrp_port_state));
    if (!app || !ops_copy || !priv) {
        shlan_free(app); shlan_free(ops_copy); shlan_free(priv); return NULL;
    }

    *ops_copy  = *ops;   /* deep-copy the vtable */
    app->ops   = ops_copy;
    app->priv  = priv;
    priv->n_ports = n_ports;

    /* Initialise each port's timers and state machines via Begin! */
    for (uint8_t p = 0; p < n_ports; p++) {
        struct mrp_port_state *ps = &priv->ports[p];
        ps->join_cs = MRP_JOIN_TIME_CS;
        ps->leave_cs = MRP_LEAVE_TIME_CS;
        ps->leaveall_cs = MRP_LEAVEALL_TIME_CS;
        ps->random = 1u + p;
        ps->timer_arg.app     = app;
        ps->timer_arg.port_id = p;
        shlan_timer_init(&ps->la_timer, on_la_timer, &ps->timer_arg);
        shlan_timer_init(&ps->pt_timer, on_pt_timer, &ps->timer_arg);
        shlan_timer_init(&ps->join_timer, on_join_timer, &ps->timer_arg);
        la_event(ps, MRP_EVENT_BEGIN);
        pt_event(app, ps, MRP_EVENT_BEGIN, p);
    }
    return app;
}

void mrp_app_destroy(struct mrp_app *app)
{
    if (!app) return;
    struct mrp_priv *priv = priv_of(app);
    for (uint8_t p = 0; p < priv->n_ports; p++) {
        shlan_timer_remove(&priv->ports[p].la_timer);
        shlan_timer_remove(&priv->ports[p].pt_timer);
        shlan_timer_remove(&priv->ports[p].join_timer);
        struct mrp_map_work *work = priv->ports[p].map_head;
        while (work) {
            struct mrp_map_work *next = work->next;
            shlan_free(work);
            work = next;
        }
        struct mrp_attr_inst *a = priv->ports[p].attrs;
        while (a) {
            struct mrp_attr_inst *next = a->next;
            shlan_timer_remove(&a->leave_timer);
            shlan_free(a);
            a = next;
        }
    }
    shlan_free(priv);
    shlan_free((void *)app->ops); /* free the ops_copy allocated in mrp_app_create */
    shlan_free(app);
}

/* 35.2.6: a replaced registration takes rLv! and then its leave timer's expiry. */
static int replace_leave(struct mrp_app *app, struct mrp_port_state *ps,
                         struct mrp_attr_inst *old, uint8_t port_id)
{
    int r = deliver_event_changed(app, ps, old, MRP_EVENT_RLV, port_id, false);
#if LWSRP_RAPID_REPLACE
    if (r >= 0 && old->reg != MRP_REG_STATE_MT) {
#else
    if (r >= 0) {
#endif
        r = deliver_event_changed(app, ps, old, MRP_EVENT_LEAVETIMER, port_id, false);
    }
    return r;
}

/* Callback context passed into mrpdu_parse() */
struct rx_ctx {
    struct mrp_app        *app;
    struct mrp_port_state *ps;
    uint8_t                port_id;
    int                    error;
};

/*
 * 35.2.6 for a registration the bridge does not declare on this port: the
 * old registration leaves and its instance takes the new value, so a change
 * of type needs no second instance. *ai stays NULL where no such instance exists.
 */
static int rx_retype_replaced(struct rx_ctx *rc, uint8_t type, const void *val,
                              struct mrp_attr_inst **ai)
{
    struct mrp_attr_inst *old = find_replaced(rc->ps, rc->app->ops, type, val);
    if (!old || old->flush_pending || appl_declares(old->appl)) {
        return 0;
    }
    if (old->reg != MRP_REG_STATE_MT) {
        int r = replace_leave(rc->app, rc->ps, old, rc->port_id);
        if (r < 0) {
            return r;
        }
        /* The leave can replay retained MAP work: it may declare either value here. */
        if (appl_declares(old->appl) || find_attr(rc->ps, rc->app->ops, type, val)) {
            return 0;
        }
    }
    attr_retype(rc->app->ops, old, type, val);
    old->appl = MRP_APPL_STATE_VO;
    old->pending_tx = TX_MSG_NONE;
    *ai = old;
    return 0;
}

/*
 * A host Join replaces the port's declaration of another type (35.2.6). MAP
 * propagation does not: each type follows its own registrations elsewhere.
 */
static int mad_join(struct mrp_app *app, uint8_t port_id, uint8_t attr_type,
                    const void *attr_val, bool is_new, bool replace)
{
    if (!app || port_id >= priv_of(app)->n_ports || (priv_of(app)->ports[port_id].in_send || priv_of(app)->ports[port_id].prepared_pdu)) {
        return -SHLAN_ERROR_INVALID;
    }

    struct mrp_priv       *priv = priv_of(app);
    struct mrp_port_state *ps   = &priv->ports[port_id];
    struct mrp_attr_inst  *old  = NULL;
    if (replace && !find_attr(ps, app->ops, attr_type, attr_val)) {
        old = find_replaced(ps, app->ops, attr_type, attr_val);
    }
    if (old && old->reg == MRP_REG_STATE_MT) {
        /* 35.2.6: the declaration changes its type in place, with no Leave of
         * the old type. Its Applicant restarts, so the new type is sent. */
        attr_retype(app->ops, old, attr_type, attr_val);
        old->appl = MRP_APPL_STATE_VO;
        old = NULL;
    }
    struct mrp_attr_inst  *ai   = get_or_create_attr(app, ps, port_id, attr_type, attr_val);
    if (!ai) {
        return -SHLAN_ERROR_NO_MEMORY;
    }
    if (old) {
        /* The old type stays registered here, so only its declaration ends. */
        deliver_event(app, ps, old, MRP_EVENT_LV, port_id);
    }

    deliver_event(app, ps, ai, is_new ? MRP_EVENT_NEW : MRP_EVENT_JOIN, port_id);
    ps->tx_pending = true;
    return 0;
}

int mrp_mad_join(struct mrp_app *app, uint8_t port_id,
                 uint8_t attr_type, const void *attr_val, bool is_new)
{
    return mad_join(app, port_id, attr_type, attr_val, is_new, true);
}

int mrp_mad_leave(struct mrp_app *app, uint8_t port_id,
                  uint8_t attr_type, const void *attr_val)
{
    if (!app || port_id >= priv_of(app)->n_ports || (priv_of(app)->ports[port_id].in_send || priv_of(app)->ports[port_id].prepared_pdu)) {
        return -SHLAN_ERROR_INVALID;
    }

    struct mrp_priv       *priv = priv_of(app);
    struct mrp_port_state *ps   = &priv->ports[port_id];
    struct mrp_attr_inst  *ai   = find_attr(ps, app->ops, attr_type, attr_val);
    if (!ai) return 0; /* nothing to withdraw */

    deliver_event(app, ps, ai, MRP_EVENT_LV, port_id);
    ps->tx_pending = true;
    return 0;
}

/*
 * 35.2.6 NOTE: when one PDU declares both Talker types for a StreamID, Talker
 * Failed takes precedence. Generally, of two values that replace each other
 * in one PDU, the higher attribute type stands, whatever the Message order.
 */
static bool rx_superseded(const struct rx_ctx *rc, uint8_t type, const void *val)
{
    const struct mrp_attr_inst *a = find_replaced(rc->ps, rc->app->ops, type, val);
    return a && a->rx_pdu == rc->ps->rx_pdu && a->attr_type > type &&
           a->reg != MRP_REG_STATE_MT;
}

static void rx_on_attr(void *raw_ctx, uint8_t attr_type,
                       enum mrp_attr_event attr_event, const void *attr_val)
{
    struct rx_ctx        *rc = (struct rx_ctx *)raw_ctx;
    struct mrp_priv *priv = priv_of(rc->app);
    if (rc->error || priv->map_error) {
        return;
    }
    if (rc->app->ops->rx_value) {
        /* The parser's own buffer, filled again for each value. */
        rc->app->ops->rx_value(rc->app, rc->port_id, attr_type, (void *)(uintptr_t)attr_val);
    }
    if (priv->filter && !priv->filter(priv->filter_ctx,rc->port_id,attr_type,attr_val)) {
        return;
    }
    struct mrp_attr_inst *previous = find_attr(rc->ps, rc->app->ops, attr_type, attr_val);
    if (previous && previous->flush_pending) {
        /* Withdraw the saved value before any receive can refresh it. */
        int r = deliver_event_changed(rc->app, rc->ps, previous,
                                      MRP_EVENT_FLUSH, rc->port_id, false);
        if (r < 0) {
            rc->error = r;
            return;
        }
    }
    bool changed_in = previous && previous->reg != MRP_REG_STATE_MT &&
        memcmp(previous->attr_val, attr_val, attr_store_len(rc->app->ops, attr_type)) != 0;
    uint8_t previous_value[sizeof(((struct mrp_attr_inst *)0)->attr_val)];
#if LWSRP_LEAN_COPY
    /* A restore rewrites only what the refresh may have written: the value's stored length. */
    const size_t kept = previous ? attr_store_len(rc->app->ops, attr_type) : 0u;
#define RX_KEPT kept
#else
    /* The whole value, with no local: with LWSRP_LEAN_COPY at 0 the restore compiles as it did before the option (kebag-logic/milan-fpga#977). */
#define RX_KEPT sizeof(previous_value)
#endif
    if (previous) {
        memcpy(previous_value, previous->attr_val, RX_KEPT);
    }
    bool declares = attr_event == MRP_ATTR_EVENT_NEW || attr_event == MRP_ATTR_EVENT_JOININ ||
                    attr_event == MRP_ATTR_EVENT_JOINMT;
    if (!previous && !declares) {
        /* Table 10-3 note 11: no state and no message for a value never declared or registered. */
        return;
    }
    if (declares && rx_superseded(rc, attr_type, attr_val)) {
        return;
    }
    struct mrp_attr_inst *ai = previous;
    if (!previous) {
        int r = rx_retype_replaced(rc, attr_type, attr_val, &ai);
        if (r < 0) {
            rc->error = r;
            return;
        }
    }
    if (!ai || declares) {
        ai = get_or_create_attr(rc->app, rc->ps, rc->port_id, attr_type, attr_val);
    }
    if (!ai) {
        rc->error = -SHLAN_ERROR_NO_MEMORY;
        return;
    }

    /* 35.2.6 changes a registration atomically in event order, for New too.
     * A replaced registration the bridge does not declare changed its type in
     * place above. Otherwise the new instance is allocated first, so
     * exhaustion cannot discard the old reservation.
     */
    if (declares && rc->app->ops->attr_replaces) {
#if !LWSRP_ATTR_BUCKETS
        for (struct mrp_attr_inst *old = rc->ps->attrs; old; old = old->next) {
#else
        for (struct mrp_attr_inst *old = *bucket_of(rc->ps, ai->key); old; old = old->key_next) {
#endif
#if LWSRP_ATTR_KEY
            if (old != ai && old->reg != MRP_REG_STATE_MT && old->key == ai->key &&
#else
            if (old != ai && old->reg != MRP_REG_STATE_MT &&
#endif
                rc->app->ops->attr_replaces(old->attr_type,old->attr_val,attr_type,attr_val)) {
                int r = replace_leave(rc->app, rc->ps, old, rc->port_id);
                if (r < 0) {
                    if (previous) {
                        memcpy(ai->attr_val, previous_value, RX_KEPT);
                    }
                    rc->error = r;
                    return;
                }
            }
        }
    }

    /* Map wire AttributeEvent → internal MRP event */
    enum mrp_event ev;
    switch (attr_event) {
    case MRP_ATTR_EVENT_NEW:    ev = MRP_EVENT_RNEW;    break;
    case MRP_ATTR_EVENT_JOININ: ev = MRP_EVENT_RJOININ; break;
    case MRP_ATTR_EVENT_IN:     ev = MRP_EVENT_RIN;     break;
    case MRP_ATTR_EVENT_JOINMT: ev = MRP_EVENT_RJOINMT; break;
    case MRP_ATTR_EVENT_MT:     ev = MRP_EVENT_RMT;     break;
    case MRP_ATTR_EVENT_LV:     ev = MRP_EVENT_RLV;     break;
    default: return;
    }
    int r = deliver_event_changed(rc->app, rc->ps, ai, ev, rc->port_id, changed_in);
    if (r < 0 && previous) {
        memcpy(ai->attr_val, previous_value, RX_KEPT);
    }
    if (r >= 0 && declares) {
        ai->rx_pdu = rc->ps->rx_pdu;
    }
#undef RX_KEPT
}

static void rx_on_leaveall(void *raw_ctx, uint8_t attr_type)
{
    struct rx_ctx *rc = (struct rx_ctx *)raw_ctx;
    la_event(rc->ps, MRP_EVENT_RLA);
    for (struct mrp_attr_inst *a = rc->ps->attrs; a; a = a->next) {
        if (a->attr_type == attr_type) {
            deliver_event(rc->app, rc->ps, a, MRP_EVENT_RLA, rc->port_id);
        }
    }
}

int mrp_rx(struct mrp_app *app, uint8_t port_id,
           const uint8_t *pdu, size_t pdu_len)
{
    if (!app || port_id >= priv_of(app)->n_ports || (priv_of(app)->ports[port_id].in_send || priv_of(app)->ports[port_id].prepared_pdu)) {
        return -SHLAN_ERROR_INVALID;
    }

    struct mrp_priv       *priv = priv_of(app);
    struct mrp_port_state *ps   = &priv->ports[port_id];

    priv->map_error = 0;
    ps->rx_pdu = (uint16_t)(ps->rx_pdu + 1u);
    if (ps->rx_pdu == 0u) {
        ps->rx_pdu = 1u;
    }
    struct rx_ctx ctx = { .app = app, .ps = ps, .port_id = port_id };
    int r = mrpdu_parse(pdu, pdu_len, app->ops,
                        rx_on_attr, rx_on_leaveall, &ctx);
    return r < 0 ? r : ctx.error ? ctx.error : priv->map_error;
}

void mrp_set_rx_filter(struct mrp_app *app, mrp_rx_filter_fn filter, void *ctx)
{
    priv_of(app)->filter = filter;
    priv_of(app)->filter_ctx = ctx;
}

unsigned mrp_reclaim(struct mrp_app *app, uint8_t port_id)
{
    struct mrp_port_state *ps = &priv_of(app)->ports[port_id];
    if (ps->in_send || ps->prepared_pdu) {
        return 0;
    }
    unsigned count = 0;
    struct mrp_attr_inst **link = &ps->attrs;
    while (*link) {
        struct mrp_attr_inst *a = *link;
        if (a->reg == MRP_REG_STATE_MT &&
            (a->appl == MRP_APPL_STATE_VO || a->appl == MRP_APPL_STATE_AO || a->appl == MRP_APPL_STATE_QO)) {
            *link = a->next;
#if LWSRP_ATTR_BUCKETS
            struct mrp_attr_inst **in = &ps->by_key[a->key % LWSRP_ATTR_BUCKETS];
            while (*in != a) {
                in = &(*in)->key_next;
            }
            *in = a->key_next;
#endif
            shlan_timer_remove(&a->leave_timer);
            shlan_free(a);
            ++count;
        } else {
            link = &a->next;
        }
    }
    return count;
}

void mrp_tick(struct mrp_app *app, uint8_t port_id)
{
    (void)app;
    (void)port_id;
    shlan_timer_tick();
}

void mrp_port_role_change(struct mrp_app *app, uint8_t port_id, bool flush)
{
    struct mrp_priv       *priv = priv_of(app);
    struct mrp_port_state *ps   = &priv->ports[port_id];
    enum mrp_event    ev   = flush ? MRP_EVENT_FLUSH : MRP_EVENT_REDECLARE;
    broadcast_event(app, ps, ev, port_id);
    if (flush)
        la_event(ps, MRP_EVENT_LEAVEALLTIMER); /* §10.7.5.22 */
}

void mrp_set_periodic(struct mrp_app *app, uint8_t port_id, bool enable)
{
    struct mrp_priv       *priv = priv_of(app);
    struct mrp_port_state *ps   = &priv->ports[port_id];
    if (enable && ps->pt == MRP_PT_STATE_PASSIVE) {
        ps->pt = MRP_PT_STATE_ACTIVE;
        shlan_timer_arm(&ps->pt_timer, 100u);
    } else if (!enable && ps->pt == MRP_PT_STATE_ACTIVE) {
        ps->pt = MRP_PT_STATE_PASSIVE;
        shlan_timer_disarm(&ps->pt_timer);
    }
}

/* ------------------------------------------------------------------ */
/* Introspection and observability                                      */
/* ------------------------------------------------------------------ */

void mrp_set_observer(struct mrp_app *app,
                      void (*fn)(void *ctx, const struct mrp_transition *t),
                      void *ctx)
{
    struct mrp_priv *priv = priv_of(app);

    priv->obs_fn  = fn;
    priv->obs_ctx = ctx;
}

int mrp_attr_visit(const struct mrp_app *app, uint8_t port_id,
                   void (*visit)(void *ctx, const struct mrp_attr_status *st),
                   void *ctx)
{
    const struct mrp_priv *priv = priv_of((struct mrp_app *)app);
    int count = 0;

    if (port_id >= priv->n_ports) {
        return -SHLAN_ERROR_INVALID;
    }

    for (const struct mrp_attr_inst *a = priv->ports[port_id].attrs;
         a; a = a->next) {
        if (visit) {
            struct mrp_attr_status st = {
                .port_id   = port_id,
                .attr_type = a->attr_type,
                .attr_val  = a->attr_val,
                .appl      = a->appl,
                .reg       = a->reg,
            };
            visit(ctx, &st);
        }
        count++;
    }
    return count;
}

int mrp_port_status(const struct mrp_app *app, uint8_t port_id,
                    enum mrp_la_state *la, enum mrp_pt_state *pt)
{
    const struct mrp_priv *priv = priv_of((struct mrp_app *)app);

    if (port_id >= priv->n_ports) {
        return -SHLAN_ERROR_INVALID;
    }
    if (la) {
        *la = priv->ports[port_id].la;
    }
    if (pt) {
        *pt = priv->ports[port_id].pt;
    }
    return 0;
}

/* §10.7.7 / §10.7.8 state abbreviations and §10.7.5 event names */
static const char *const appl_state_names[MRP_APPL_STATE_COUNT] = {
    "VO", "VP", "VN", "AN", "AA", "QA", "LA", "AO", "QO", "AP", "QP", "LO",
};

static const char *const reg_state_names[MRP_REG_STATE_COUNT] = {
    "IN", "LV", "MT",
};

static const char *const event_names[MRP_EVENT_COUNT] = {
    "Begin!", "New!", "Join!", "Lv!", "tx!", "txLA!", "txLAF!",
    "rNew!", "rJoinIn!", "rJoinMt!", "rIn!", "rMt!", "rLv!", "rLA!",
    "Flush!", "Re-declare!", "periodic!", "leavetimer!", "leavealltimer!",
    "periodictimer!",
};

const char *mrp_appl_state_name(enum mrp_appl_state s)
{
    if ((unsigned int)s >= MRP_APPL_STATE_COUNT) {
        return "?";
    }
    return appl_state_names[s];
}

const char *mrp_reg_state_name(enum mrp_reg_state s)
{
    if ((unsigned int)s >= MRP_REG_STATE_COUNT) {
        return "?";
    }
    return reg_state_names[s];
}

const char *mrp_event_name(enum mrp_event ev)
{
    if ((unsigned int)ev >= MRP_EVENT_COUNT) {
        return "?";
    }
    return event_names[ev];
}


int mrp_port_configure(struct mrp_app *app, uint8_t port_id,
                        uint32_t join_cs, uint32_t leave_cs,
                        uint32_t leaveall_cs, uint32_t seed, bool point_to_point)
{
    if (!app || port_id >= priv_of(app)->n_ports || join_cs == 0 ||
        leave_cs < join_cs * 2u + 6u || leaveall_cs < 4u ||
        leaveall_cs > 0x7fffffffu || join_cs > 100000u) {
        return -SHLAN_ERROR_INVALID;
    }
    struct mrp_port_state *ps = &priv_of(app)->ports[port_id];
    if (ps->attrs || ps->in_send) {
        return -SHLAN_ERROR_INVALID;
    }
    ps->join_cs = join_cs;
    ps->leave_cs = leave_cs;
    ps->leaveall_cs = leaveall_cs;
    ps->random = seed;
    ps->point_to_point = point_to_point;
    shlan_timer_arm(&ps->la_timer, leaveall_draw(ps));
    return 0;
}

static enum mrp_attr_event wire_event(enum tx_msg msg, enum mrp_reg_state reg)
{
    switch (msg) {
    case TX_MSG_NEW: return MRP_ATTR_EVENT_NEW;
    case TX_MSG_LEAVE: return MRP_ATTR_EVENT_LV;
    case TX_MSG_JOIN: return reg == MRP_REG_STATE_IN ? MRP_ATTR_EVENT_JOININ : MRP_ATTR_EVENT_JOINMT;
    default: return reg == MRP_REG_STATE_IN ? MRP_ATTR_EVENT_IN : MRP_ATTR_EVENT_MT;
    }
}

/* 10.8.1.2: AttributeType and AttributeLength open a Message; MSRP adds the
 * two-octet AttributeListLength (10.8.2.4, 35.2.2.6). */
static size_t tx_header_len(const struct mrp_app_ops *ops)
{
    return ops->ethertype == MRP_ETHERTYPE_MSRP ? 4u : 2u;
}

/* One VectorAttribute (10.8.2.8): NumberOfValues 1, or 0 for LeaveAll alone. */
static size_t tx_vector_len(const struct mrp_app_ops *ops, uint8_t type, bool empty)
{
    bool subtype = ops->attr_has_subtype && ops->attr_has_subtype(type);
    return 2u + ops->attr_len(type) + (empty ? 0u : 1u + subtype);
}

/* AttributeTypes with a Message, and those flagged LeaveAll, in one MRPDU. */
struct tx_types {
    uint32_t open[8];
    uint32_t leave_all[8];
};

static bool tx_type_in(const uint32_t *set, unsigned type)
{
    return (set[type / 32u] >> (type % 32u)) & 1u;
}

static void tx_type_add(uint32_t *set, unsigned type)
{
    set[type / 32u] |= 1u << (type % 32u);
}

static uint8_t *tx_open(const struct mrp_app_ops *ops, uint8_t type, uint8_t *message)
{
    message[0] = type;
    message[1] = ops->attr_len(type);
    return message + tx_header_len(ops);
}

/* The AttributeList ends with its EndMark (10.8.2.9). */
static uint8_t *tx_close(const struct mrp_app_ops *ops, uint8_t *message, uint8_t *end)
{
    end[0] = 0; end[1] = 0;
    end += 2;
    if (tx_header_len(ops) == 4u) {
        size_t list = (size_t)(end - message) - 4u;
        message[2] = (uint8_t)(list >> 8); message[3] = (uint8_t)list;
    }
    return end;
}

#if !LWSRP_TX_MERGE
static void tx_swap(uint8_t *a, uint8_t *b, size_t n)
{
    while (n--) {
        uint8_t t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

/*
 * One Message for every selected value of a type: an optional LeaveAll vector
 * first, then one single-value vector per value in ascending FirstValue order
 * (10.8.2.7). Returns the end of the Message, or NULL if encoding fails.
 */
static uint8_t *tx_message(const struct mrp_app_ops *ops, struct mrp_port_state *ps,
                           enum mrp_event event, uint8_t type, bool la, uint8_t *buf)
{
    uint8_t len = ops->attr_len(type);
    bool subtype = ops->attr_has_subtype && ops->attr_has_subtype(type);
    size_t size = tx_vector_len(ops, type, false);
    uint8_t *v = tx_open(ops, type, buf);
    if (la) {
        v[0] = 0x20; v[1] = 0;
        memset(v + 2, 0, len);
        v += 2u + len;
    }
    uint8_t *first = v;
    for (struct mrp_attr_inst *a = ps->attrs; a; a = a->next) {
        const struct appl_entry *e = &appl_table[event][a->appl];
        if (!a->tx_selected || a->attr_type != type || e->tx == TX_MSG_NONE) {
            continue;
        }
        v[0] = 0; v[1] = 1;
        int r = ops->encode_attr(type, a->attr_val, v + 2, len);
        if (r != len) {
            return NULL;
        }
        v[2u + len] = mrp_three_pack((uint8_t)wire_event(e->tx, a->reg), 0, 0);
        if (subtype) {
            const uint8_t *bytes = a->attr_val;
            v[3u + len] = mrp_four_pack(bytes[len], 0, 0, 0);
        }
        for (uint8_t *at = v; at > first && memcmp(at - size + 2, at + 2, len) > 0; at -= size) {
            tx_swap(at - size, at, size);
        }
        v += size;
    }
    return tx_close(ops, buf, v);
#else
/* One single-value VectorAttribute (10.8.2.8) for a at v: its FirstValue,
 * its ThreePackedEvent and, for a subtype, its FourPackedEvent. */
static bool tx_vector(const struct mrp_app_ops *ops, const struct mrp_attr_inst *a, enum tx_msg tx,
                      uint8_t type, uint8_t len, bool subtype, uint8_t *v)
{
    v[0] = 0; v[1] = 1;
    int r = ops->encode_attr(type, a->attr_val, v + 2, len);
    if (r != len) {
        return false;
    }
    v[2u + len] = mrp_three_pack((uint8_t)wire_event(tx, a->reg), 0, 0);
    if (subtype) {
        const uint8_t *bytes = a->attr_val;
        v[3u + len] = mrp_four_pack(bytes[len], 0, 0, 0);
    }
    return true;
}

/* Whether a's encoded FirstValue orders after b's (10.8.2.7). */
static bool tx_after(const struct mrp_attr_inst *a, const struct mrp_attr_inst *b, uint8_t len)
{
    return memcmp(a->tx_key, b->tx_key, len) > 0;
}

/* Two chosen lists, each in FirstValue order, as one; a ties ahead of b. */
static struct mrp_attr_inst *tx_merge(struct mrp_attr_inst *a, struct mrp_attr_inst *b, uint8_t len)
{
    struct mrp_attr_inst *head = NULL, **tail = &head;
    while (a && b) {
        struct mrp_attr_inst **from = tx_after(a, b, len) ? &b : &a;
        *tail = *from;
        tail = &(*from)->tx_next;
        *from = (*from)->tx_next;
    }
    *tail = a ? a : b;
    return head;
}

/*
 * The chosen vectors, encoded at first in the list's order, placed in
 * ascending FirstValue order, equal values in the list's order: the order
 * the encoder once reached by swapping each vector backwards past every
 * greater one. The list is cut into runs, each non-descending or strictly
 * descending and then reversed, and the runs are merged pairwise, earlier
 * runs ahead on ties. Each vector whose place changed is encoded again
 * there; the sort needs no FirstValue once it is done.
 */
static void tx_order(const struct mrp_app_ops *ops, enum mrp_event event, uint8_t type,
                     struct mrp_attr_inst *list, uint8_t *first, size_t size)
{
    uint8_t len = ops->attr_len(type);
    bool subtype = ops->attr_has_subtype && ops->attr_has_subtype(type);
    struct mrp_attr_inst *pending[8] = {NULL};
    while (list) {
        struct mrp_attr_inst *run = list;
        list = list->tx_next;
        run->tx_next = NULL;
        if (list && tx_after(run, list, len)) {
            while (list && tx_after(run, list, len)) {
                struct mrp_attr_inst *next = list->tx_next;
                list->tx_next = run;
                run = list;
                list = next;
            }
        } else {
            struct mrp_attr_inst *last = run;
            while (list && !tx_after(last, list, len)) {
                last->tx_next = list;
                last = list;
                list = list->tx_next;
                last->tx_next = NULL;
            }
        }
        unsigned k = 0;
        while (k + 1u < sizeof(pending) / sizeof(pending[0]) && pending[k]) {
            run = tx_merge(pending[k], run, len);
            pending[k++] = NULL;
        }
        pending[k] = pending[k] ? tx_merge(pending[k], run, len) : run;
    }
    struct mrp_attr_inst *sorted = NULL;
    for (unsigned k = 0; k < sizeof(pending) / sizeof(pending[0]); ++k) {
        if (pending[k]) {
            sorted = sorted ? tx_merge(pending[k], sorted, len) : pending[k];
        }
    }
    uint8_t *v = first;
    for (const struct mrp_attr_inst *a = sorted; a; a = a->tx_next, v += size) {
        if (a->tx_key != v + 2) {
            (void)tx_vector(ops, a, appl_table[event][a->appl].tx, type, len, subtype, v);
        }
    }
}

/*
 * The vectors of size octets in [first, end), encoded in strictly descending
 * FirstValue order, placed in ascending order by swapping them end for end:
 * the order tx_order gives such a list, one descending run reversed, each
 * vector's octets as its encoding there, which depends only on its attribute
 * and its event. False, with nothing moved, where a vector is longer than the
 * swap's buffer, which holds the longest one a stored value encodes.
 */
static bool tx_reverse(uint8_t *first, uint8_t *end, size_t size)
{
    uint8_t held[4u + sizeof(((struct mrp_attr_inst *)0)->attr_val)];
    if (size > sizeof(held)) {
        return false;
    }
    for (uint8_t *lo = first, *hi = end - size; lo < hi; lo += size, hi -= size) {
        memcpy(held, lo, size);
        memcpy(lo, hi, size);
        memcpy(hi, held, size);
    }
    return true;
}

/*
 * One Message for every selected value of a type: an optional LeaveAll vector
 * first, then one single-value vector per value in ascending FirstValue order
 * (10.8.2.7). Returns the end of the Message, or NULL if encoding fails; the
 * vectors encoded before the failure are left in order.
 */
static uint8_t *tx_message(const struct mrp_app_ops *ops, struct mrp_port_state *ps,
                           enum mrp_event event, uint8_t type, bool la, uint8_t *buf)
{
    uint8_t len = ops->attr_len(type);
    bool subtype = ops->attr_has_subtype && ops->attr_has_subtype(type);
    size_t size = tx_vector_len(ops, type, false);
    uint8_t *v = tx_open(ops, type, buf);
    if (la) {
        v[0] = 0x20; v[1] = 0;
        memset(v + 2, 0, len);
        v += 2u + len;
    }
    uint8_t *first = v;
    struct mrp_attr_inst *chosen = NULL, **tail = &chosen;
    /* Vectors encoded in ascending order already stand where the sort would put them; ones encoded in strictly
     * descending order, as the list holds the values one vector declared, stand there reversed, no two equal. */
    bool ordered = true, descending = true;
    for (struct mrp_attr_inst *a = ps->attrs; a; a = a->next) {
        const struct appl_entry *e = &appl_table[event][a->appl];
        if (!a->tx_selected || a->attr_type != type || e->tx == TX_MSG_NONE) {
            continue;
        }
        if (!tx_vector(ops, a, e->tx, type, len, subtype, v)) {
            if (!ordered) {
                tx_order(ops, event, type, chosen, first, size);
            }
            return NULL;
        }
        if ((ordered || descending) && v != first) {
            int c = memcmp(v - size + 2, v + 2, len);
            ordered = ordered && c <= 0;
            descending = descending && c > 0;
        }
        a->tx_key = v + 2;
        a->tx_next = NULL;
        *tail = a;
        tail = &a->tx_next;
        v += size;
    }
    if (!ordered && !(descending && tx_reverse(first, v, size))) {
        tx_order(ops, event, type, chosen, first, size);
    }
    return tx_close(ops, buf, v);
#endif
}

/* Messages follow in AttributeType order, then the MRPDU EndMark (10.8.1.2). */
static int tx_assemble(const struct mrp_app_ops *ops, struct mrp_port_state *ps,
                       enum mrp_event event, const struct tx_types *types,
                       uint8_t *pdu, size_t *len)
{
    size_t off = 1;
    pdu[0] = ops->proto_version;
    for (unsigned type = 0; type < 256u; ++type) {
#if LWSRP_LEAN_TX
        /* A word of the open set with no type left from this one on holds no Message: on to the next word. */
        if ((types->open[type / 32u] >> (type % 32u)) == 0u) {
            type |= 31u;
            continue;
        }
#endif
        if (!tx_type_in(types->open, type)) {
            continue;
        }
        uint8_t *end = tx_message(ops, ps, event, (uint8_t)type,
                                  tx_type_in(types->leave_all, type), pdu + off);
        if (!end) {
            return -SHLAN_ERROR_INVALID;
        }
        off = (size_t)(end - pdu);
    }
    pdu[off++] = 0; pdu[off++] = 0; /* MRPDU EndMark */
    *len = off;
    return 0;
}

int mrp_transmit(struct mrp_app *app, uint8_t port_id,
                 uint8_t *pdu, size_t capacity, mrp_send_fn send, void *ctx)
{
    if (!app || port_id >= priv_of(app)->n_ports || !pdu || !send || capacity < 3) {
        return -SHLAN_ERROR_INVALID;
    }
    struct mrp_port_state *ps = &priv_of(app)->ports[port_id];
    if (ps->in_send) {
        return -SHLAN_ERROR_INVALID;
    }
    map_replay(app, port_id);
    if (!ps->prepared_pdu && (!ps->tx_pending || ps->join_wait)) {
        return 0;
    }
    bool la = ps->prepared_pdu ? ps->prepared_la : ps->la == MRP_LA_STATE_ACTIVE;
    enum mrp_event event = la ? MRP_EVENT_TXLA : MRP_EVENT_TX;
    if (!ps->prepared_pdu) {
        const struct mrp_app_ops *ops = app->ops;
        size_t hdr = tx_header_len(ops);
        /* No Message may outgrow its two-octet AttributeListLength (10.8.2.4). */
        size_t room = hdr == 4u && capacity > 0xFFFFu ? 0xFFFFu : capacity;
        size_t used = 3; /* ProtocolVersion and the MRPDU EndMark */
        struct tx_types types = {{0}, {0}};
        if (la) {
            unsigned last = ops->ethertype == MRP_ETHERTYPE_MSRP ? 4u :
                            ops->ethertype == MRP_ETHERTYPE_MMRP ? 2u : 1u;
            for (unsigned type = 1; type <= last; ++type) {
                size_t n = hdr + tx_vector_len(ops, (uint8_t)type, true) + 2u;
                if (ops->attr_len((uint8_t)type) == 0 || used + n > room) {
                    return -SHLAN_ERROR_NO_BUFFER;
                }
                used += n;
                tx_type_add(types.open, type);
                tx_type_add(types.leave_all, type);
            }
        }
        for (struct mrp_attr_inst *a = ps->attrs; a; a = a->next) {
            a->tx_selected = false;
        }
        bool full = false;
        // Carry attributes omitted by a full earlier PDU ahead of repeats.
        for (unsigned priority = 0; priority < 2; ++priority) {
            if (priority && full) {
                break;
            }
            for (struct mrp_attr_inst *a = ps->attrs; a; a = a->next) {
                if (a->tx_selected || a->tx_deferred != (priority == 0)) {
                    continue;
                }
                const struct appl_entry *e = &appl_table[event][a->appl];
                if (e->tx == TX_MSG_NONE) {
                    a->tx_selected = true;
                    continue;
                }
                // The first vector of a type also pays for its Message.
                size_t n = tx_vector_len(ops, a->attr_type, false);
                if (!tx_type_in(types.open, a->attr_type)) {
                    n += hdr + 2u;
                }
                if (ops->attr_len(a->attr_type) == 0 || used + n > room) {
                    a->tx_deferred = true;
                    full = true;
                    continue;
                }
                tx_type_add(types.open, a->attr_type);
                a->tx_selected = true;
                used += n;
            }
        }
        if (used == 3) {
            if (full) {
                return -SHLAN_ERROR_NO_BUFFER;
            }
            ps->tx_pending = false;
            return 0;
        }
        size_t len = 0;
        int built = tx_assemble(ops, ps, event, &types, pdu, &len);
        if (built < 0) {
            return built;
        }
        ps->prepared_pdu = pdu;
        ps->prepared_len = len;
        ps->prepared_la = la;
    }
    ps->in_send = true;
    int r = send(ctx, port_id, ps->prepared_pdu, ps->prepared_len);
    ps->in_send = false;
    if (r != 0) {
        return r;
    }
    ps->prepared_pdu = NULL;
    ps->prepared_len = 0;
    ps->tx_pending = false;
    for (struct mrp_attr_inst *a = ps->attrs; a; a = a->next) {
        if (a->tx_selected) {
            a->tx_deferred = false;
#if LWSRP_LEAN_TX
            const struct appl_entry *row = &appl_table[event][a->appl];
            if (event != MRP_EVENT_TX || row->ns != MRP_APPL_STATE_COUNT || row->tx != TX_MSG_NONE) {
                deliver_event(app, ps, a, event, port_id);
            }
#else
            deliver_event(app, ps, a, event, port_id);
#endif
        } else if (la) {
            deliver_event(app, ps, a, MRP_EVENT_TXLAF, port_id);
        }
        if (a->tx_deferred) {
            ps->tx_pending = true;
        }
        switch (a->appl) {
        case MRP_APPL_STATE_VN: case MRP_APPL_STATE_AN:
        case MRP_APPL_STATE_AA: case MRP_APPL_STATE_LA:
        case MRP_APPL_STATE_VP: case MRP_APPL_STATE_AP:
        case MRP_APPL_STATE_LO:
            ps->tx_pending = true;
            break;
        default:
            break;
        }
    }
    if (la) {
        ps->la = MRP_LA_STATE_PASSIVE;
        // 10.7.6.6: the committed sLA also signals rLA to every Registrar.
        sla_registrars(app, ps, port_id);
    }
    if (ps->periodic_owed) {
        ps->periodic_owed = false;
        broadcast_event(app, ps, MRP_EVENT_PERIODIC, port_id);
        ps->tx_pending = true;
    }
    if (ps->la == MRP_LA_STATE_ACTIVE) {
        ps->tx_pending = true;
    }
    map_replay(app, port_id);
    ps->join_wait = ps->join_cs;
    shlan_timer_arm(&ps->join_timer, ps->join_cs);
    return 1;
}

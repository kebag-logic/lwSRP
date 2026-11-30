/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Stateful record driver; the contract is in mrp_driver.h.
 * Issue: kebag-logic/lwSRP#24.
 */
#include "mrp_driver.h"

#include <stdbool.h>
#include <string.h>

#include "fuzz_alloc.h"
#include "fuzz_record.h"
#include "shish_lan/error.h"
#include "shish_lan/mrp_pdu.h"

/* IEEE 802.1Q-2018 Table 10-7 defaults, in centiseconds. */
#define FUZZ_JOIN_CS 20u
#define FUZZ_LEAVE_CS 60u
#define FUZZ_LEAVEALL_CS 1000u
/* One TICK record advances (argument + 1) times this many centiseconds, so
 * up to 1024 cs. The LeaveAll timer is drawn from 1001 to 1499 cs
 * (mrp_mad.c, leaveall_draw), so one record reaches it only for the shorter
 * draws, and two records always do. */
#define FUZZ_TICKS_PER_STEP 4u
/* An Ethernet payload; the CAPACITY record selects smaller buffers. */
#define FUZZ_TX_MAX 1500u
/* What the fake send port returns to refuse; mrp_transmit() passes it on. */
#define FUZZ_SEND_REFUSED (-1)

static const size_t capacities[] = { FUZZ_TX_MAX, 512u, 128u, 64u, 32u, 16u };

struct driver {
    const struct mrp_fuzz_target *target;
    struct mrp_app *app;
    bool send_refuses;
    bool refused;
    size_t capacity[MRP_FUZZ_PORTS];
    /* mrp.h: a refused PDU stays in its buffer until a send accepts it. */
    bool retained[MRP_FUZZ_PORTS];
    uint8_t tx[MRP_FUZZ_PORTS][FUZZ_TX_MAX];
};

void mrp_fuzz_check_port(uint8_t port_id)
{
    FUZZ_REQUIRE(port_id < MRP_FUZZ_PORTS, "indication names a configured port");
}

static bool documented_result(int r)
{
    return r >= 0 || r == -SHLAN_ERROR_NO_MEMORY || r == -SHLAN_ERROR_INVALID ||
           r == -SHLAN_ERROR_RANGE || r == -SHLAN_ERROR_NO_BUFFER;
}

static int fake_send(void *ctx, uint8_t port_id, const uint8_t *pdu, size_t len)
{
    struct driver *d = ctx;
    FUZZ_REQUIRE(port_id < MRP_FUZZ_PORTS, "send names a configured port");
    FUZZ_REQUIRE(pdu == d->tx[port_id], "send offers the caller's buffer");
    FUZZ_REQUIRE(len <= d->capacity[port_id], "sent MRPDU fits its buffer");
    FUZZ_REQUIRE(mrpdu_parse(pdu, len, d->app->ops, NULL, NULL, NULL) == 0,
                 "sent MRPDU is one the parser accepts");
    d->refused = d->send_refuses;
    return d->refused ? FUZZ_SEND_REFUSED : 0;
}

static void receive(struct driver *d, uint8_t port, const struct fuzz_record *r)
{
    uint8_t *pdu = fuzz_pdu_copy(r);
    int result = mrp_rx(d->app, port, pdu, r->len);
    free(pdu);
    FUZZ_REQUIRE(documented_result(result), "mrp_rx returns a documented result");
    FUZZ_REQUIRE(!d->retained[port] || result == -SHLAN_ERROR_INVALID,
                 "a port holding a refused PDU refuses receive");
}

static void transmit(struct driver *d, uint8_t port)
{
    d->refused = false;
    int result = mrp_transmit(d->app, port, d->tx[port], d->capacity[port], fake_send, d);
    FUZZ_REQUIRE(d->refused ? result == FUZZ_SEND_REFUSED : documented_result(result),
                 "mrp_transmit returns a documented result or the port's refusal");
    if (result > 0 || d->refused) {
        d->retained[port] = d->refused;
    }
}

static void tick(struct driver *d, uint8_t port, uint8_t arg)
{
    unsigned ticks = ((unsigned)arg + 1u) * FUZZ_TICKS_PER_STEP;
    for (unsigned i = 0; i < ticks; ++i) {
        mrp_tick(d->app, port);
    }
}

/* Declare or withdraw a well-formed value; the argument picks its type. */
static void declaration(struct driver *d, uint8_t port, const struct fuzz_record *r, bool declare)
{
    uint8_t arg = fuzz_arg(r);
    uint8_t type = d->target->types[arg % d->target->n_types];
    uint8_t value[MRP_FUZZ_VALUE_MAX];
    size_t len = r->len > 1u ? r->len - 1u : 0u;
    d->target->make_value(type, r->len > 1u ? r->payload + 1 : NULL, len, value);
    int result = declare ? mrp_mad_join(d->app, port, type, value, (arg & 0x80u) != 0u)
                         : mrp_mad_leave(d->app, port, type, value);
    FUZZ_REQUIRE(documented_result(result), "a declaration returns a documented result");
    FUZZ_REQUIRE(!d->retained[port] || result == -SHLAN_ERROR_INVALID,
                 "a port holding a refused PDU refuses local declarations");
}

/* A buffer holding a refused PDU keeps its capacity until it is sent. */
static void set_capacity(struct driver *d, uint8_t port, uint8_t arg)
{
    if (!d->retained[port]) {
        d->capacity[port] = capacities[arg % (sizeof capacities / sizeof capacities[0])];
    }
}

static void play(struct driver *d, const struct fuzz_record *r)
{
    /* Taking each nibble modulo a count that does not divide 16 weights the
     * selection (fuzz_record.h); every operation and port stays reachable. */
    uint8_t port = (uint8_t)((r->op >> 4) % MRP_FUZZ_PORTS);
    uint8_t arg = fuzz_arg(r);
    bool on = (arg & 1u) != 0u;
    switch ((enum mrp_fuzz_op)((r->op & 0x0Fu) % MRP_FUZZ_OP_COUNT)) {
    case MRP_FUZZ_OP_RX:           receive(d, port, r); break;
    case MRP_FUZZ_OP_TICK:         tick(d, port, arg); break;
    case MRP_FUZZ_OP_TRANSMIT:     transmit(d, port); break;
    case MRP_FUZZ_OP_SEND_REFUSES: d->send_refuses = on; break;
    case MRP_FUZZ_OP_DECLARE:      declaration(d, port, r, true); break;
    case MRP_FUZZ_OP_WITHDRAW:     declaration(d, port, r, false); break;
    case MRP_FUZZ_OP_ROLE_CHANGE:  mrp_port_role_change(d->app, port, on); break;
    case MRP_FUZZ_OP_PERIODIC:     mrp_set_periodic(d->app, port, on); break;
    case MRP_FUZZ_OP_RECLAIM:      (void)mrp_reclaim(d->app, port); break;
    case MRP_FUZZ_OP_ALLOC_FAIL:   fuzz_alloc_fail_after(arg); break;
    case MRP_FUZZ_OP_CAPACITY:     set_capacity(d, port, arg); break;
    /* Unreachable: the selector is taken modulo MRP_FUZZ_OP_COUNT above;
     * the label keeps -Wswitch quiet about MRP_FUZZ_OP_COUNT itself. */
    default:                       break;
    }
}

static void configure(struct driver *d)
{
    for (uint8_t port = 0; port < MRP_FUZZ_PORTS; ++port) {
        d->capacity[port] = FUZZ_TX_MAX;
        /* Port 0 is point-to-point and the others shared media, so both rule
         * sets run when the build has more than one port. */
        int r = mrp_port_configure(d->app, port, FUZZ_JOIN_CS, FUZZ_LEAVE_CS, FUZZ_LEAVEALL_CS,
                                   0x5eed0000u + port, port == 0u);
        FUZZ_REQUIRE(r == 0, "the default timers configure");
    }
}

int mrp_fuzz_run(const struct mrp_fuzz_target *target, const uint8_t *data, size_t size)
{
    /* Static: the transmit buffers make the state too large for a stack frame. */
    static struct driver d;
    memset(&d, 0, sizeof d);
    d.target = target;
    fuzz_alloc_fail_after(0u);
    d.app = target->create(MRP_FUZZ_PORTS);
    FUZZ_REQUIRE(d.app != NULL, "the application is created");
    configure(&d);
    struct fuzz_input in = { data, size };
    struct fuzz_record r;
    while (fuzz_next(&in, &r)) {
        play(&d, &r);
    }
    fuzz_alloc_fail_after(0u);
    target->destroy(d.app);
    FUZZ_REQUIRE(fuzz_alloc_live() == 0u, "destroy frees every allocation");
    return 0;
}

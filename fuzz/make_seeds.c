/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Write the seed corpora of the MRP receive-path harnesses.
 *
 * Usage: make_seeds OUTPUT_DIR
 * Creates OUTPUT_DIR/mrpdu, OUTPUT_DIR/msrp, OUTPUT_DIR/mvrp and
 * OUTPUT_DIR/mmrp. Every PDU comes from the library's own encoder: a talker
 * side application declares values on one port, and each MRPDU that
 * mrp_transmit() offers is kept once, through Join, LeaveAll and Leave. The PDUs
 * are written as mrpdu seeds (an application octet, then the PDU) and as
 * receive records (fuzz_record.h, mrp_driver.h) for the stateful harness.
 * Exits non-zero, naming the path, if a file cannot be written.
 * Issue: kebag-logic/lwSRP#24.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "fuzz_record.h"
#include "mrp_driver.h"
#include "shish_lan/mmrp.h"
#include "shish_lan/msrp.h"
#include "shish_lan/mvrp.h"

#define SEED_PDUS 16u
#define SEED_PDU_MAX 1500u
/* Linux's PATH_MAX, spelled here because ISO C does not declare it; a
 * longer seed path is refused (seed_path). */
#define SEED_PATH_MAX 4096u
/* Past one LeaveAll period of 1000 cs (IEEE 802.1Q-2018 Table 10-7). */
#define SEED_TICKS 1600u

struct captured {
    size_t count;
    size_t len[SEED_PDUS];
    uint8_t pdu[SEED_PDUS][SEED_PDU_MAX];
};

static const char *output_dir;

static void fail_path(const char *what, const char *path)
{
    fprintf(stderr, "make_seeds: cannot %s %s: %s\n", what, path, strerror(errno));
    exit(1);
}

/* OUTPUT_DIR/DIR, or OUTPUT_DIR/DIR/NAME when name is not NULL. A path that
 * does not fit is refused, not cut: cut paths would merge seeds silently. */
static void seed_path(char path[SEED_PATH_MAX], const char *dir, const char *name)
{
    int n = name != NULL ? snprintf(path, SEED_PATH_MAX, "%s/%s/%s", output_dir, dir, name)
                         : snprintf(path, SEED_PATH_MAX, "%s/%s", output_dir, dir);
    if (n < 0 || (size_t)n >= SEED_PATH_MAX) {
        fprintf(stderr, "make_seeds: path too long: %s/%s%s%s\n", output_dir, dir, name != NULL ? "/" : "",
                name != NULL ? name : "");
        exit(1);
    }
}

static void make_dir(const char *name)
{
    char path[SEED_PATH_MAX];
    seed_path(path, name, NULL);
    if (mkdir(path, 0777) != 0 && errno != EEXIST) {
        fail_path("create", path);
    }
}

static void write_file(const char *dir, const char *name, const uint8_t *head, size_t head_len,
                       const uint8_t *body, size_t body_len)
{
    char path[SEED_PATH_MAX];
    seed_path(path, dir, name);
    FILE *f = fopen(path, "wb");
    if (f == NULL || fwrite(head, 1, head_len, f) != head_len || fwrite(body, 1, body_len, f) != body_len ||
        fclose(f) != 0) {
        fail_path("write", path);
    }
}

static bool kept_already(const struct captured *c, const uint8_t *pdu, size_t len)
{
    for (size_t i = 0; i < c->count; ++i) {
        if (c->len[i] == len && memcmp(c->pdu[i], pdu, len) == 0) {
            return true;
        }
    }
    return false;
}

/* Keep each distinct PDU once: the periodic repeats add nothing. */
static int keep_pdu(void *ctx, uint8_t port_id, const uint8_t *pdu, size_t len)
{
    struct captured *c = ctx;
    (void)port_id;
    if (c->count < SEED_PDUS && !kept_already(c, pdu, len)) {
        memcpy(c->pdu[c->count], pdu, len);
        c->len[c->count++] = len;
    }
    return 0;
}

/* Offer an opportunity every centisecond, as a port at line rate would. */
static void run_ticks(struct mrp_app *app, struct captured *c, unsigned ticks)
{
    static uint8_t buffer[SEED_PDU_MAX];
    for (unsigned i = 0; i < ticks; ++i) {
        (void)mrp_transmit(app, 0u, buffer, sizeof buffer, keep_pdu, c);
        mrp_tick(app, 0u);
    }
}

/* Each kept PDU as an mrpdu seed and as a one-record receive seed. */
static void write_pdus(const char *app_dir, uint8_t app_octet, const struct captured *c)
{
    for (size_t i = 0; i < c->count; ++i) {
        char name[32];
        snprintf(name, sizeof name, "%s-%02zu", app_dir, i);
        write_file("mrpdu", name, &app_octet, 1u, c->pdu[i], c->len[i]);
        uint8_t header[FUZZ_RECORD_HEADER] = { MRP_FUZZ_OP_RX, (uint8_t)(c->len[i] >> 8), (uint8_t)c->len[i] };
        snprintf(name, sizeof name, "received-%02zu", i);
        write_file(app_dir, name, header, sizeof header, c->pdu[i], c->len[i]);
    }
}

static void put_record(FILE *f, const char *path, uint8_t op, const uint8_t *payload, size_t len)
{
    uint8_t header[FUZZ_RECORD_HEADER] = { op, (uint8_t)(len >> 8), (uint8_t)len };
    if (fwrite(header, 1, sizeof header, f) != sizeof header || (len != 0u && fwrite(payload, 1, len, f) != len)) {
        fail_path("write", path);
    }
}

/* Every kept PDU in order on port 1 (port 0 when the build has one port, as
 * the driver takes the port nibble modulo MRP_FUZZ_PORTS), each followed by
 * time and a transmit. */
static void write_exchange(const char *app_dir, const struct captured *c)
{
    char path[SEED_PATH_MAX];
    seed_path(path, app_dir, "exchange");
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        fail_path("open", path);
    }
    const uint8_t on_port_1 = 0x10u;
    const uint8_t ticks = 63u;
    for (size_t i = 0; i < c->count; ++i) {
        put_record(f, path, on_port_1 | MRP_FUZZ_OP_RX, c->pdu[i], c->len[i]);
        put_record(f, path, on_port_1 | MRP_FUZZ_OP_TICK, &ticks, 1u);
        put_record(f, path, on_port_1 | MRP_FUZZ_OP_TRANSMIT, NULL, 0u);
    }
    if (fclose(f) != 0) {
        fail_path("close", path);
    }
}

static struct mrp_app *configured(struct mrp_app *app)
{
    if (app == NULL || mrp_port_configure(app, 0u, 20u, 60u, 1000u, 0x5eedu, true) != 0) {
        fprintf(stderr, "make_seeds: the seed application did not start\n");
        exit(1);
    }
    return app;
}

static void seed_msrp(void)
{
    static struct msrp_ctx ctx;
    static struct captured c;
    struct mrp_app *app = configured(msrp_app_create(1u, &ctx));
    struct msrp_talker_adv talker = {
        .stream_id = { { 0x02, 0x00, 0x00, 0xff, 0xfe, 0x00, 0x00, 0x01 } },
        .dest_mac = { 0x91, 0xe0, 0xf0, 0x00, 0x01, 0x00 },
        .vlan_id = 2u, .max_frame_size = 224u, .max_interval_frames = 1u, .priority_and_rank = 0x70u,
        .accumulated_latency = 125000u,
    };
    struct msrp_stream_id listened = { { 0x02, 0x00, 0x00, 0xff, 0xfe, 0x00, 0x00, 0x02 } };
    struct msrp_domain domain = { .class_id = 6u, .priority = 3u, .vid = 2u };
    (void)msrp_declare_talker(app, 0u, &talker, true);
    (void)msrp_declare_listener(app, 0u, &listened, MSRP_LISTENER_DECL_READY);
    (void)mrp_mad_join(app, 0u, MSRP_ATTR_TYPE_DOMAIN, &domain, true);
    run_ticks(app, &c, SEED_TICKS);
    (void)msrp_withdraw_talker(app, 0u, &talker.stream_id);
    (void)msrp_withdraw_listener(app, 0u, &listened);
    run_ticks(app, &c, 100u);
    msrp_app_destroy(app);
    make_dir("msrp");
    write_pdus("msrp", 0u, &c);
    write_exchange("msrp", &c);
}

/* Several VIDs, up to the last valid one (mvrp.h). */
static void seed_mvrp(void)
{
    static struct mvrp_ctx ctx;
    static struct captured c;
    struct mrp_app *app = configured(mvrp_app_create(1u, &ctx));
    static const uint16_t vids[] = { 2u, 3u, 4u, 100u, MVRP_VID_MAX };
    for (size_t i = 0; i < sizeof vids / sizeof vids[0]; ++i) {
        (void)mvrp_declare(app, 0u, vids[i]);
    }
    run_ticks(app, &c, SEED_TICKS);
    (void)mvrp_withdraw(app, 0u, 3u);
    run_ticks(app, &c, 100u);
    mvrp_app_destroy(app);
    make_dir("mvrp");
    write_pdus("mvrp", 1u, &c);
    write_exchange("mvrp", &c);
}

static void seed_mmrp(void)
{
    static struct mmrp_ctx ctx;
    static struct captured c;
    struct mrp_app *app = configured(mmrp_app_create(1u, &ctx));
    struct mmrp_mac mac = { { 0x01, 0x00, 0x5e, 0x00, 0x00, 0x01 } };
    (void)mmrp_declare_mac(app, 0u, &mac);
    (void)mmrp_declare_svc(app, 0u, MMRP_SVC_FORWARD_UNREGISTERED);
    run_ticks(app, &c, SEED_TICKS);
    (void)mmrp_withdraw_mac(app, 0u, &mac);
    run_ticks(app, &c, 100u);
    mmrp_app_destroy(app);
    make_dir("mmrp");
    write_pdus("mmrp", 2u, &c);
    write_exchange("mmrp", &c);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: make_seeds OUTPUT_DIR\n");
        return 2;
    }
    output_dir = argv[1];
    if (mkdir(output_dir, 0777) != 0 && errno != EEXIST) {
        fail_path("create", output_dir);
    }
    make_dir("mrpdu");
    seed_msrp();
    seed_mvrp();
    seed_mmrp();
    return 0;
}

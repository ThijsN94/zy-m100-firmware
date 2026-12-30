/* Host test of route_watch.c: a lost APS ack resends the occupancy, from the second one on over a new route. */
#include <stdio.h>
#include <string.h>
#include "app_main.h"
#include "route_watch.h"

static int fails, checks;
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); checks++; \
    if (_a != _b) { fails++; printf("FAIL %s:%d: %s == %ld, expected %ld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

zcl_radarAttr_t g_zcl_radarAttrs;
static bool joined = true, idle = true, ack, send_ok = true;
static int sends, dels;
static uint8_t sent_occ, sent_opt;
static uint32_t now, due;
static ev_timer_cb_t cb;
static int slot;

bool zb_isDeviceJoinedNwk(void) { return joined; }
bool bdb_isIdle(void) { return idle; }
void *host_timer_schedule(ev_timer_cb_t c, void *arg, uint32_t ms) {
    (void)arg;
    CHECK_EQ(cb == NULL, 1);            /* never two timers */
    cb = c; due = now + ms;
    return &slot;
}
void host_timer_cancel(void **e) { cb = NULL; *e = NULL; }
void nwkRoutingTabEntryDstDel(uint16_t a) { CHECK_EQ(a, 0); dels++; }
uint8_t tl_zbShortAddrByExtAddr(uint16_t *addr, uint8_t *ext, uint16_t *idx) {
    *idx = 0; *addr = ext[0]; return ext[7] ? 1 : SUCCESS;
}

static void confirm(uint8_t mode, uint8_t first, uint16_t cluster, uint8_t status) {
    apsdeDataConf_t c;
    memset(&c, 0, sizeof(c));
    c.dstAddrMode = mode;
    c.dstAddr.addr_long[0] = first;
    c.clusterId = cluster;
    c.status = status;
    route_watch_dataCnf(&c);
}
static int pending_confirm;
static uint32_t confirm_at;
int host_send_report(uint8_t ep, epInfo_t *dst, uint8_t d, uint8_t dir, uint16_t cl, uint16_t at, uint8_t ty, uint8_t *data) {
    (void)ep; (void)d; (void)dir; (void)ty;
    if (!send_ok) return 1;
    CHECK_EQ(cl, 0x0406); CHECK_EQ(at, 0); CHECK_EQ(dst->dstAddr.shortAddr, 0);
    sends++; sent_occ = *data; sent_opt = dst->txOptions;
    pending_confirm = 1; confirm_at = now + 6000;
    return 0;
}
static void run(uint32_t ms) {
    for (uint32_t end = now + ms; now < end; now += 100) {
        if (cb && now >= due) {
            ev_timer_cb_t c = cb;
            int32_t r = c(NULL);
            if (r < 0) { cb = NULL; } else { due = now + r; }
        }
        if (pending_confirm && now >= confirm_at) {
            pending_confirm = 0;
            confirm(2, 0, 0x0406, ack ? APS_STATUS_SUCCESS : APS_STATUS_NO_ACK);
        }
    }
}

int main(void) {
    /* nothing happens while reports are acked, and frames to others or on other clusters don't count */
    confirm(3, 0, 0x0406, APS_STATUS_SUCCESS);
    confirm(2, 5, 0x0406, APS_STATUS_NO_ACK);
    confirm(1, 0, 0x0406, APS_STATUS_NO_ACK);
    confirm(2, 0, 0x0019, APS_STATUS_NO_ACK);
    run(100000);
    CHECK_EQ(sends, 0); CHECK_EQ(g_route_watch.no_ack, 0); CHECK_EQ(route_watch_suspect(), 0);

    /* one lost report: resend at once, route untouched */
    ack = true; g_zcl_radarAttrs.occupancy = 1;
    confirm(3, 0, 0x0406, APS_STATUS_NO_ACK);
    CHECK_EQ(route_watch_suspect(), 1);
    run(10000);
    CHECK_EQ(sends, 1); CHECK_EQ(sent_occ, 1); CHECK_EQ(sent_opt, APS_TX_OPT_ACK_TX); CHECK_EQ(dels, 0);
    CHECK_EQ(route_watch_suspect(), 0); CHECK_EQ(cb == NULL, 1);

    /* a confirm that only says "via the binding table" counts too */
    confirm(0, 0, 0x0400, APS_STATUS_NO_ACK);
    run(10000);
    CHECK_EQ(sends, 2); CHECK_EQ(route_watch_suspect(), 0);

    /* lost route: the second loss renews it, within 15 s of the first */
    ack = false; sends = 0;
    confirm(2, 0, 0x0406, APS_STATUS_NO_ACK);
    run(15000);
    CHECK_EQ(dels, 1); CHECK_EQ(g_route_watch.repairs, 1);
    ack = true;
    run(60000);
    CHECK_EQ(route_watch_suspect(), 0); CHECK_EQ(cb == NULL, 1);

    /* coordinator away for an hour: about one try a minute, heartbeats don't add any */
    ack = false; dels = 0; sends = 0;
    for (int i = 0; i < 120; i++) { confirm(2, 0, 0x0406, APS_STATUS_NO_ACK); run(30000); }
    CHECK_EQ(dels >= 45 && dels <= 65, 1);

    /* a new occupancy doesn't wait for the long interval */
    dels = 0;
    run(1000);
    g_zcl_radarAttrs.occupancy = 0;
    confirm(2, 0, 0x0406, APS_STATUS_NO_ACK);
    pending_confirm = 0;
    run(1000);
    CHECK_EQ(dels, 1); CHECK_EQ(sent_occ, 0);
    ack = true; run(10000);
    CHECK_EQ(route_watch_suspect(), 0);

    /* not joined or no buffer: wait, don't stop trying */
    joined = false; sends = 0;
    confirm(2, 0, 0x0406, APS_STATUS_NO_ACK);
    run(20000); CHECK_EQ(sends, 0);
    joined = true; send_ok = false; run(20000); CHECK_EQ(sends, 0);
    send_ok = true; run(20000); CHECK_EQ(sends, 1); CHECK_EQ(route_watch_suspect(), 0);

    printf("route_watch: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

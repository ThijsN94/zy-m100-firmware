/* Host test of route_watch.c: a missing APS ack resends the occupancy to the coordinator; only when that
 * gets no ack either the route is renewed. */
#include <stdio.h>
#include <string.h>
#include "app_main.h"
#include "route_watch.h"

static int fails, checks;
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); checks++; \
    if (_a != _b) { fails++; printf("FAIL %s:%d: %s == %ld, expected %ld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

zcl_radarAttr_t g_zcl_radarAttrs;
static bool joined = true, idle = true, ack, send_ok = true;
static int sends, dels, states;
static uint8_t sent_occ, sent_opt, sent_state;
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
    (void)ep; (void)d; (void)dir;
    if (!send_ok) return 1;
    CHECK_EQ(cl, 0x0406); CHECK_EQ(dst->dstAddr.shortAddr, 0); CHECK_EQ(dst->dstAddrMode, 2);
    sent_opt = dst->txOptions;
    if (at == ATTRID_RADAR_STATE) { CHECK_EQ(ty, 0x30); states++; sent_state = *data; }
    else { CHECK_EQ(at, 0); CHECK_EQ(ty, 0x18); sends++; sent_occ = *data; }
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
    /* nothing happens while reports are acked, and other devices, groups and clusters don't count */
    confirm(0, 0, 0x0406, APS_STATUS_SUCCESS);
    confirm(3, 0, 0x0406, APS_STATUS_SUCCESS);
    confirm(2, 5, 0x0406, APS_STATUS_NO_ACK);
    confirm(3, 5, 0x0406, APS_STATUS_NO_ACK);
    confirm(1, 0, 0x0406, APS_STATUS_NO_ACK);
    confirm(2, 0, 0x0019, APS_STATUS_NO_ACK);
    run(100000);
    CHECK_EQ(sends + states, 0); CHECK_EQ(g_route_watch.no_ack, 0); CHECK_EQ(route_watch_suspect(), 0);

    /* one missing ack: ask the coordinator, route untouched, presence state again afterwards */
    ack = true; g_zcl_radarAttrs.occupancy = 1; g_zcl_radarAttrs.state = 2;
    confirm(3, 0, 0x0406, APS_STATUS_NO_ACK);
    CHECK_EQ(route_watch_suspect(), 1);
    run(20000);
    CHECK_EQ(sends, 1); CHECK_EQ(sent_occ, 1); CHECK_EQ(sent_opt, APS_TX_OPT_ACK_TX); CHECK_EQ(dels, 0);
    CHECK_EQ(states, 1); CHECK_EQ(sent_state, 2);
    CHECK_EQ(route_watch_suspect(), 0); CHECK_EQ(cb == NULL, 1);

    /* a bound light that is off: every report through the binding table fails, the coordinator answers.
     * The route is never cleared, and each report costs one extra occupancy and state at most */
    sends = states = 0;
    for (int i = 0; i < 50; i++) { confirm(0, 0, 0x0406, APS_STATUS_NO_ACK); run(30000); }
    CHECK_EQ(dels, 0); CHECK_EQ(g_route_watch.repairs, 0);
    CHECK_EQ(sends, 50); CHECK_EQ(states, 50); CHECK_EQ(route_watch_suspect(), 0);

    /* a bound light that does answer doesn't hide that the coordinator is unreachable */
    ack = false; sends = 0;
    confirm(0, 0, 0x0406, APS_STATUS_NO_ACK);
    confirm(0, 0, 0x0406, APS_STATUS_SUCCESS);
    CHECK_EQ(route_watch_suspect(), 1);
    run(3000);
    confirm(0, 0, 0x0406, APS_STATUS_SUCCESS);
    run(12000);
    CHECK_EQ(dels, 1); CHECK_EQ(g_route_watch.repairs, 1);      /* within 15 s of the first loss */
    ack = true; states = 0; g_zcl_radarAttrs.state = 0;
    run(60000);
    CHECK_EQ(route_watch_suspect(), 0); CHECK_EQ(cb == NULL, 1);
    CHECK_EQ(states, 1); CHECK_EQ(sent_state, 0);

    /* many failed reports through the binding table alone never clear the route */
    dels = 0; joined = false;
    for (int i = 0; i < 10; i++) { confirm(0, 0, 0x0406, APS_STATUS_NO_ACK); }
    joined = true; run(20000);
    CHECK_EQ(dels, 0); CHECK_EQ(route_watch_suspect(), 0);

    /* coordinator away for an hour: about one try a minute, heartbeats don't add any */
    ack = false; dels = 0;
    for (int i = 0; i < 120; i++) { confirm(0, 0, 0x0406, APS_STATUS_NO_ACK); run(30000); }
    CHECK_EQ(dels >= 45 && dels <= 65, 1);

    /* a new occupancy doesn't wait for the long interval */
    dels = 0;
    run(1000);
    g_zcl_radarAttrs.occupancy = 0;
    confirm(0, 0, 0x0406, APS_STATUS_NO_ACK);
    pending_confirm = 0;
    run(1000);
    CHECK_EQ(dels, 1); CHECK_EQ(sent_occ, 0);
    ack = true; run(20000);
    CHECK_EQ(route_watch_suspect(), 0);

    /* the ack of the presence state goes missing: start over, and stop once it is through */
    states = sends = 0;
    confirm(0, 0, 0x0406, APS_STATUS_NO_ACK);
    run(7000);                          /* occupancy acked, state sent */
    CHECK_EQ(states, 1); ack = false; run(6000); ack = true; run(30000);
    CHECK_EQ(states, 2); CHECK_EQ(route_watch_suspect(), 0); CHECK_EQ(cb == NULL, 1);

    /* not joined or no buffer: wait, don't stop trying */
    joined = false; sends = 0;
    confirm(2, 0, 0x0406, APS_STATUS_NO_ACK);
    run(20000); CHECK_EQ(sends, 0);
    joined = true; send_ok = false; run(20000); CHECK_EQ(sends, 0);
    send_ok = true; run(20000); CHECK_EQ(sends, 1); CHECK_EQ(route_watch_suspect(), 0);

    printf("route_watch: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

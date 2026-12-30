#include "app_main.h"
#include "route_watch.h"

/*
 * The SDK only gives up a route when the NEXT hop stops answering (MAC ack). When a hop further on
 * loses the frame, the sensor keeps using that route, although no report arrives any more. Reports
 * are sent with an APS ack (app_report.c), so the missing ack tells us:
 *
 *  1st report without ack: send the occupancy again;
 *  2nd and later: forget the route to the coordinator first. The stack then discovers a new one for
 *  the next frame. The waits grow to 1 min, so a coordinator that is off doesn't cause a flood of
 *  route requests; a new occupancy starts again with the short ones.
 *
 * Every report was already retried by the APS layer (APS_MAX_FRAME_RETRIES) before it counts here.
 */

/* SDK, nwk_routing.o (3.7.2.0): clears every routing entry with this destination or next hop */
extern void nwkRoutingTabEntryDstDel(uint16_t dstAddr);

#define COORDINATOR_ADDR    0x0000

route_watch_t g_route_watch;

static uint8_t fails;                       /* reports without ack since the last ack */
static uint8_t step;                        /* next wait in retry_ms */
static uint8_t last_occupancy;
static ev_timer_event_t *retryTimerEvt = NULL;

static const uint32_t retry_ms[] = { 500, 3000, 10000, 30000, 60000 };
#define RETRY_STEPS         (sizeof(retry_ms) / sizeof(retry_ms[0]))

bool route_watch_suspect(void) {
    return fails != 0;
}

static void retry_cancel(void) {
    if (retryTimerEvt) {
        TL_ZB_TIMER_CANCEL(&retryTimerEvt);
        retryTimerEvt = NULL;
    }
}

static bool occupancy_send(void) {
    epInfo_t dst;

    memset(&dst, 0, sizeof(dst));
    dst.dstAddrMode = APS_SHORT_DSTADDR_WITHEP;
    dst.dstAddr.shortAddr = COORDINATOR_ADDR;
    dst.dstEp = APP_ENDPOINT1;
    dst.profileId = HA_PROFILE_ID;
    dst.txOptions = APS_TX_OPT_ACK_TX;

    return zcl_sendReportCmd(APP_ENDPOINT1, &dst, TRUE, ZCL_FRAME_SERVER_CLIENT_DIR,
                             ZCL_CLUSTER_MS_OCCUPANCY_SENSING, ZCL_ATTRID_OCCUPANCY, ZCL_DATA_TYPE_BITMAP8,
                             (uint8_t *)&g_zcl_radarAttrs.occupancy) == ZCL_STA_SUCCESS;
}

static int32_t retryTimerCb(void *arg) {
    (void)arg;

    if (!zb_isDeviceJoinedNwk() || !bdb_isIdle()) {
        return 5000;
    }
    if (fails >= 2) {
        nwkRoutingTabEntryDstDel(COORDINATOR_ADDR);
        g_route_watch.repairs++;
    }
    if (!occupancy_send()) {
        return 5000;        /* no buffer: no confirm will come, so try again from here */
    }
    retryTimerEvt = NULL;   /* the confirm decides what happens next */
    return -1;
}

void route_watch_result(bool acked) {
    if (acked) {
        fails = 0;
        retry_cancel();
        return;
    }
    if (fails < 0xFF) {
        fails++;
    }
    g_route_watch.no_ack++;
    if (fails == 1 || g_zcl_radarAttrs.occupancy != last_occupancy) {
        last_occupancy = g_zcl_radarAttrs.occupancy;
        step = 0;
        retry_cancel();
    }
    if (!retryTimerEvt) {
        retryTimerEvt = TL_ZB_TIMER_SCHEDULE(retryTimerCb, NULL, retry_ms[step]);
        if (step < RETRY_STEPS - 1) {
            step++;
        }
    }
}

static bool is_coordinator(const apsdeDataConf_t *cnf) {
    uint16_t addr, idx;

    switch (cnf->dstAddrMode) {
    case APS_DSTADDR_EP_NOTPRESETNT:
        return true;        /* sent through the binding table, normally the coordinator */
    case APS_SHORT_DSTADDR_WITHEP:
        return cnf->dstAddr.addr_short == COORDINATOR_ADDR;
    case APS_LONG_DSTADDR_WITHEP:
        return tl_zbShortAddrByExtAddr(&addr, (uint8_t *)cnf->dstAddr.addr_long, &idx) == SUCCESS &&
               addr == COORDINATOR_ADDR;
    default:
        return false;
    }
}

/* af_endpointRegister() confirm callback: every frame this endpoint sent */
void route_watch_dataCnf(void *arg) {
    const apsdeDataConf_t *cnf = (const apsdeDataConf_t *)arg;

    if (cnf->clusterId != ZCL_CLUSTER_MS_OCCUPANCY_SENSING &&
        cnf->clusterId != ZCL_CLUSTER_MS_ILLUMINANCE_MEASUREMENT) {
        return;
    }
    if (is_coordinator(cnf)) {
        route_watch_result(cnf->status == APS_STATUS_SUCCESS);
    }
}

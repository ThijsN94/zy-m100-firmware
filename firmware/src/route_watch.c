#include "app_main.h"
#include "route_watch.h"

/*
 * The SDK only gives up a route when the NEXT hop stops answering (MAC ack). When a hop further on
 * loses the frame, the sensor keeps using that route, although no report arrives any more. Reports
 * are sent with an APS ack (app_report.c), so a missing ack tells us something is wrong:
 *
 *  - The reporting engine sends through the binding table, and the confirm may not say to which
 *    entry. So a missing ack there is only a reason to ask the coordinator itself: the occupancy
 *    goes out again, addressed to 0x0000.
 *  - Only frames addressed to the coordinator decide. An ack means the route works. Without one the
 *    route to the coordinator is forgotten, and the stack discovers a new one for the next frame.
 *    A bound light that is off (or one that does answer) can't be mistaken for the coordinator.
 *  - The waits grow to 1 min, so a coordinator that is off doesn't cause a flood of route requests.
 *    A new occupancy starts again with the short ones.
 *  - Afterwards the presence state is sent again too: its report may have been lost as well, and it
 *    only goes out on a change.
 *
 * Every report was already retried by the APS layer (APS_MAX_FRAME_RETRIES) before it counts here.
 */

/* SDK, nwk_routing.o (3.7.2.0): clears every routing entry with this destination or next hop */
extern void nwkRoutingTabEntryDstDel(uint16_t dstAddr);

#define COORDINATOR_ADDR    0x0000

route_watch_t g_route_watch;

static uint8_t lost;                        /* 0: route works, 1: ask the coordinator, 2+: it didn't answer */
static uint8_t step;                        /* next wait in retry_ms */
static uint8_t last_occupancy;
static bool state_stale;                    /* send the presence state again once the route works */
static ev_timer_event_t *retryTimerEvt = NULL;

static const uint32_t retry_ms[] = { 500, 3000, 10000, 30000, 60000 };
#define RETRY_STEPS         (sizeof(retry_ms) / sizeof(retry_ms[0]))
#define STATE_RESEND_MS     200

bool route_watch_suspect(void) {
    return lost != 0;
}

static void retry_cancel(void) {
    if (retryTimerEvt) {
        TL_ZB_TIMER_CANCEL(&retryTimerEvt);
        retryTimerEvt = NULL;
    }
}

static bool send_to_coordinator(uint16_t attr, uint8_t type, uint8_t *value) {
    epInfo_t dst;

    memset(&dst, 0, sizeof(dst));
    dst.dstAddrMode = APS_SHORT_DSTADDR_WITHEP;
    dst.dstAddr.shortAddr = COORDINATOR_ADDR;
    dst.dstEp = APP_ENDPOINT1;
    dst.profileId = HA_PROFILE_ID;
    dst.txOptions = APS_TX_OPT_ACK_TX;

    return zcl_sendReportCmd(APP_ENDPOINT1, &dst, TRUE, ZCL_FRAME_SERVER_CLIENT_DIR,
                             ZCL_CLUSTER_MS_OCCUPANCY_SENSING, attr, type, value) == ZCL_STA_SUCCESS;
}

static int32_t retryTimerCb(void *arg) {
    bool sent;

    (void)arg;

    if (!zb_isDeviceJoinedNwk() || !bdb_isIdle()) {
        return 5000;
    }
    if (lost) {
        if (lost >= 2) {
            nwkRoutingTabEntryDstDel(COORDINATOR_ADDR);
            g_route_watch.repairs++;
        }
        sent = send_to_coordinator(ZCL_ATTRID_OCCUPANCY, ZCL_DATA_TYPE_BITMAP8,
                                   (uint8_t *)&g_zcl_radarAttrs.occupancy);
    } else {
        sent = send_to_coordinator(ATTRID_RADAR_STATE, ZCL_DATA_TYPE_ENUM8,
                                   (uint8_t *)&g_zcl_radarAttrs.state);
        state_stale = !sent;
    }
    if (!sent) {
        return 5000;        /* no buffer: no confirm will come, so try again from here */
    }
    retryTimerEvt = NULL;   /* the confirm decides what happens next */
    return -1;
}

static void on_ack(void) {
    if (!lost) {
        return;
    }
    lost = 0;
    retry_cancel();
    if (state_stale) {
        retryTimerEvt = TL_ZB_TIMER_SCHEDULE(retryTimerCb, NULL, STATE_RESEND_MS);
    }
}

static void on_no_ack(bool coordinator) {
    bool first = !lost;

    g_route_watch.no_ack++;
    state_stale = true;
    if (first) {
        lost = 1;
    } else if (coordinator && lost < 0xFF) {
        lost++;
    }
    if (first || g_zcl_radarAttrs.occupancy != last_occupancy) {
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

/* af_endpointRegister() confirm callback: every frame this endpoint sent */
void route_watch_dataCnf(void *arg) {
    const apsdeDataConf_t *cnf = (const apsdeDataConf_t *)arg;
    bool acked = cnf->status == APS_STATUS_SUCCESS;
    bool coordinator = false;
    uint16_t addr, idx;

    if (cnf->clusterId != ZCL_CLUSTER_MS_OCCUPANCY_SENSING &&
        cnf->clusterId != ZCL_CLUSTER_MS_ILLUMINANCE_MEASUREMENT) {
        return;
    }
    switch (cnf->dstAddrMode) {
    case APS_DSTADDR_EP_NOTPRESETNT:        /* binding table, some entry of it */
        break;
    case APS_SHORT_DSTADDR_WITHEP:
        coordinator = cnf->dstAddr.addr_short == COORDINATOR_ADDR;
        break;
    case APS_LONG_DSTADDR_WITHEP:
        coordinator = tl_zbShortAddrByExtAddr(&addr, (uint8_t *)cnf->dstAddr.addr_long, &idx) == SUCCESS &&
                      addr == COORDINATOR_ADDR;
        break;
    default:
        return;                             /* groups have no ack */
    }
    if (!coordinator && cnf->dstAddrMode != APS_DSTADDR_EP_NOTPRESETNT) {
        return;                             /* another bound device */
    }
    if (!acked) {
        on_no_ack(coordinator);
    } else if (coordinator) {
        on_ack();
    }
}

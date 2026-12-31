#include "app_main.h"

/*
 * The SDK's reporting engine (zcl_reporting.c) sends attribute reports without an APS ack, so a
 * report lost on the way to the coordinator is never sent again. Occupancy only goes out on a
 * change, which leaves a stale state behind until the next heartbeat. Ask for the ack: the APS
 * layer then retries (APS_MAX_FRAME_RETRIES).
 *
 * The SDK stays unmodified: the linker sends its calls to zcl_reportAttrs() here
 * (--wrap=zcl_reportAttrs in the makefile).
 */
status_t __real_zcl_reportAttrs(u8 srcEp, epInfo_t *pDstEpInfo, u8 disableDefaultRsp, u8 direction, u8 seqNo,
                                u16 manuCode, u16 clusterId, zclReportCmd_t *pReportAttrs);

status_t __wrap_zcl_reportAttrs(u8 srcEp, epInfo_t *pDstEpInfo, u8 disableDefaultRsp, u8 direction, u8 seqNo,
                                u16 manuCode, u16 clusterId, zclReportCmd_t *pReportAttrs) {
    pDstEpInfo->txOptions |= APS_TX_OPT_ACK_TX;
    return __real_zcl_reportAttrs(srcEp, pDstEpInfo, disableDefaultRsp, direction, seqNo, manuCode, clusterId,
                                  pReportAttrs);
}

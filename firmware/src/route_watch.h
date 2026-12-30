#ifndef SRC_ROUTE_WATCH_H_
#define SRC_ROUTE_WATCH_H_

typedef struct {
    uint16_t no_ack;            /* reports without an APS ack since the start */
    uint16_t repairs;           /* times the route to the coordinator was forgotten */
} route_watch_t;

extern route_watch_t g_route_watch;

void route_watch_dataCnf(void *arg);
void route_watch_result(bool acked);
/* true while the last report got no ack: everything we send must then ask for one */
bool route_watch_suspect(void);

#endif /* SRC_ROUTE_WATCH_H_ */

#ifndef SRC_ROUTE_WATCH_H_
#define SRC_ROUTE_WATCH_H_

typedef struct {
    uint16_t no_ack;            /* no APS ack received; the report itself may still have arrived */
    uint16_t repairs;           /* times the route to the coordinator was forgotten */
} route_watch_t;

extern route_watch_t g_route_watch;

void route_watch_dataCnf(void *arg);
/* true while an ack is missing: everything we send to the coordinator must then ask for one */
bool route_watch_suspect(void);

#endif /* SRC_ROUTE_WATCH_H_ */

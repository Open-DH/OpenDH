/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
#ifndef ARCADE_ROUTE_H
#define ARCADE_ROUTE_H
#include <sys/types.h>
typedef struct {
    pid_t monitor;
    int fd, current, baseline, holding, signal_pending;
    char line[2048];
    unsigned used;
} arcade_route;
void ar_init(arcade_route *r);
int ar_start(arcade_route *r);
void ar_poll(arcade_route *r);
/* Feed one dbus-monitor line (also the offline parser test seam). */
void ar_line(arcade_route *r, const char *line);
int ar_acquire(arcade_route *r, int inherited_baseline);
void ar_close(arcade_route *r);
/* Yield using the installed launcher's native source API, never stop CarPlay. */
int ar_yield_carplay(arcade_route *r);
int ar_factory_preempted(void);
int ar_frontend_present(void);
#endif

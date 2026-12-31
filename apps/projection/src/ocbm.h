/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ocbm.h - a minimal OCBM management client (hello, status, reconnect policy).
 * Written from the protocol notes of github.com/enigy/ocbm at 6c4c9b86 (Unlicense);
 * no code is copied. Only ever exercised against tests/ocbm_sim.py: SIMULATED.
 */
#ifndef CPS_OCBM_H
#define CPS_OCBM_H
#include <stddef.h>
#include <stdint.h>

#define OCBM_CAP_PHONE_POLICY 0x40u
enum { OCBM_OK = 0, OCBM_EIO = -1, OCBM_EVERSION = -2, OCBM_ENAK = -3, OCBM_EUNSUPPORTED = -4, OCBM_ETOOBIG = -5 };
#define OCBM_INFO_MAX 65536    /* a frame's largest payload */

typedef struct {
    int fd;              /* -1 when closed */
    uint32_t seq, caps;
    int timeout_ms;
} ocbm_link;

int ocbm_open_unix(ocbm_link *l, const char *path);       /* simulated peer only */
void ocbm_attach(ocbm_link *l, int fd);
int ocbm_hello(ocbm_link *l, uint32_t instance);           /* must be first */
int ocbm_get_info(ocbm_link *l, char *json, size_t cap);
int ocbm_set_autoconnect(ocbm_link *l, int on);
void ocbm_close(ocbm_link *l);
const char *ocbm_error(int rc);
#endif

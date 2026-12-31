/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * prefs.h - "Review desktop choices": the optional OpenDH/selection.json a
 * computer writes next to a package. It is an untrusted suggestion: it can tick
 * boxes for a package gdh has already verified, and nothing else.
 * Contract: usb_creator/docs/selection-preferences.md. No X, no gdh.
 */
#ifndef ODH_MANAGER_PREFS_H
#define ODH_MANAGER_PREFS_H

#include <stddef.h>
#include "model.h"

#define PF_NAME "selection.json"
#define PF_MAX_BYTES 4096

typedef struct {
    char digest[65];
    int count;
    char id[MG_MAX_APPS][64];
} pf_hint;

typedef struct {
    unsigned char picked[MG_MAX_APPS];  /* indexed like the catalog's apps */
    int chosen;                         /* how many will be installed or updated */
    int current;                        /* asked for and already installed */
} pf_choice;

/* 0 when the bytes are exactly one well formed hint. */
int pf_parse(const char *buf, size_t n, pf_hint *h);
int pf_sidecar(const char *package, char *out, size_t n);
/* 1 when something called selection.json sits next to the package. */
int pf_present(const char *package);
/* 0 read and well formed. */
int pf_load(const char *package, pf_hint *h);
/* Lower-case SHA-256 of a regular file; 0 on success. */
int pf_digest(const char *path, char out[65]);
/* 0: `out` holds the ticks. -1: why[] says, in plain words, why the whole hint
 * is refused. Nothing is ever added that the hint did not ask for. */
int pf_select(const mg_catalog *c, const char *package, const char *digest,
              const pf_hint *h, pf_choice *out, char *why, size_t n);

#endif

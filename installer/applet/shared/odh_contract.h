/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/*
 * odh_contract.h - versions and exit codes of the app contract (App Kit 0.2).
 *
 * Minor versions add things old readers ignore safely; a major version changes a
 * meaning, and the old major stays readable. Values here are the ones installed
 * apps already use.
 */
#ifndef ODH_CONTRACT_H
#define ODH_CONTRACT_H

#define ODH_KIT_VERSION "0.2.0"

/* lifecycle 1.0 */
#define ODH_LIFECYCLE_VERSION_MAJOR 1
#define ODH_LIFECYCLE_VERSION_MINOR 0
#define ODH_EXIT_BACK     0   /* return to whoever started us (dashboard remaps)        */
#define ODH_EXIT_ERROR    1   /* failed; caller remaps and may show the error           */
#define ODH_EXIT_FACTORY 20   /* HOME, factory button, camera or factory screen: the
                               * caller must NOT come back over the factory screen      */
/* The reason travels in the app's log/state line ("leave=home|button|camera|covered"),
 * never in a new exit code: v1 callers treat every code but 20 as "remap". */

/* app manifest 2: adds keys that version 1 readers ignore. A manifest without
 * `manifest=` is version 1. */
#define ODH_MANIFEST_VERSION_MAX 2

/* key events 1.1: datagram lines on ODH_PATHS_KEY_SOCKET. */
#define ODH_KEYEV_VERSION_MAJOR 1
#define ODH_KEYEV_VERSION_MINOR 1
#define ODH_KEYEV_MAGIC "ODHK1"

/* Environment a dashboard gives the apps it starts. */
#define ODH_ENV_STARTED_BY_DASHBOARD "AO_DRIVE"
#define ODH_ENV_APP_ID               "AO_APPLET_ID"
#define ODH_ENV_PANEL                "AO_PANEL"
#define ODH_ENV_ROOT                 "AO_ROOT"
#define ODH_ENV_STATE_FILE           "AO_STATE_FILE"

#endif

/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Explicit audio-source intent, independent of UI visibility (--native-source).
 * Caller serialises access. No adapter phase events are required. */
#ifndef GENESIS_SOURCE_POLICY_H
#define GENESIS_SOURCE_POLICY_H
typedef struct {
    int selected, acquired, pending, pause_pending, resume_pending;
    unsigned long observed;
} source_policy;
void source_select(source_policy *p, unsigned long observed);
void source_yield(source_policy *p);
/* Only a NEW, non-CarPlay channel observation revokes selection. */
int source_observe(source_policy *p, unsigned long seq, int channel);
int source_needs_acquire(const source_policy *p, int live);
void source_acquired(source_policy *p);
void source_disconnected(source_policy *p);
#endif

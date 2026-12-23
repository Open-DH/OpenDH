/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
#include "source_policy.h"
#include "audio_route.h"
void source_select(source_policy *p, unsigned long observed)
{
    /* A newer factory channel may have arrived just before this explicit
     * selection, before the route loop had time to revoke its old lease. */
    if (observed > p->observed) p->acquired = 0;
    p->observed = observed;
    p->selected = 1;
    if (!p->acquired) p->pending = 1;
    p->resume_pending = p->resume_pending || p->pause_pending == 2;
    p->pause_pending = 0;
}
void source_yield(source_policy *p)
{
    if (p->selected || p->acquired) p->pause_pending = 1;
    p->selected = p->acquired = p->pending = 0;
    p->resume_pending = 0;
}
int source_observe(source_policy *p, unsigned long seq, int channel)
{
    if (seq <= p->observed) return 0;
    p->observed = seq;
    if (p->selected && channel >= 0 && channel != AUDIO_ROUTE_IPOD_SPDIF) {
        source_yield(p);
        return 1;
    }
    return 0;
}
int source_needs_acquire(const source_policy *p, int live)
{
    return p->selected && p->pending && live;
}
void source_acquired(source_policy *p) { p->acquired = 1; p->pending = 0; }
void source_disconnected(source_policy *p)
{
    /* Losing the phone/USB transport is not a factory source selection. Keep
     * an acquired lease until a user choice or process shutdown; restoring
     * an amp channel here would look like a user takeover to our observer. */
    p->pending = p->selected && !p->acquired;
}

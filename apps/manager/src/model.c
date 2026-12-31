/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* model.c - see model.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "model.h"

void mg_copy(char *dst, size_t n, const char *src)
{
    size_t len;
    if (!n) return;
    len = src ? strlen(src) : 0;
    if (len >= n) {
        len = n - 1;
        while (len && ((unsigned char)src[len] & 0xC0) == 0x80) len--;  /* whole UTF-8 */
    }
    if (len) memcpy(dst, src, len);
    dst[len] = 0;
}

/* Fields of one record line (modified in place): value of `key` or "". */
#define MAX_FIELDS 32
typedef struct { char *key[MAX_FIELDS], *val[MAX_FIELDS]; int n; } rec;

static const char *get(const rec *r, const char *key)
{
    int i;
    for (i = 0; i < r->n; i++)
        if (!strcmp(r->key[i], key)) return r->val[i];
    return "";
}

#define COPY(field, key) mg_copy(field, sizeof(field), get(&r, key))

static int yes(const rec *r, const char *key) { return !strcmp(get(r, key), "yes"); }

static void parse_line(mg_catalog *c, char *line, int *seen_header, int *seen_end)
{
    rec r;
    char *kind = line, *p = strchr(line, '\t');
    r.n = 0;
    if (p) *p++ = 0;
    while (p && r.n < MAX_FIELDS) {
        char *next = strchr(p, '\t'), *eq;
        if (next) *next++ = 0;
        eq = strchr(p, '=');
        if (eq) { *eq = 0; r.key[r.n] = p; r.val[r.n] = eq + 1; r.n++; }
        p = next;
    }
    if (!strcmp(kind, "catalog")) {
        *seen_header = !strcmp(get(&r, "v"), "1");
        COPY(c->gdh, "gdh");
    } else if (!strcmp(kind, "end")) {
        *seen_end = 1;
    } else if (!strcmp(kind, "unit")) {
        COPY(c->software, "software");
        COPY(c->kernel, "kernel");
        c->mounted = yes(&r, "mounted");
        c->drive = yes(&r, "drive");
        c->free_kib = atol(get(&r, "free_kib"));
    } else if (!strcmp(kind, "state")) {
        c->installed = yes(&r, "installed");
        c->undo = yes(&r, "undo");
        COPY(c->pending, "pending");
        COPY(c->staged, "staged");
        COPY(c->staged_apps, "staged_apps");
        COPY(c->interrupted, "interrupted");
    } else if (!strcmp(kind, "problem")) {
        if (c->problem_count < MG_MAX_PROBLEMS)
            COPY(c->problems[c->problem_count++], "text");
    } else if (!strcmp(kind, "package") && c->pkg_count < MG_MAX_PKGS) {
        mg_package *k = &c->pkgs[c->pkg_count++];
        COPY(k->sha256, "sha256");
        COPY(k->path, "path");     COPY(k->file, "file");
        COPY(k->id, "id");         COPY(k->version, "version");
        COPY(k->key, "key");       COPY(k->status, "status");
        COPY(k->title, "title");   COPY(k->reason, "reason");
    } else if (!strcmp(kind, "app")) {
        mg_app *a;
        if (!mg_safe_id(get(&r, "id"))) return;
        if (c->app_count >= MG_MAX_APPS) { c->apps_dropped++; return; }
        a = &c->apps[c->app_count++];
        COPY(a->id, "id");                 COPY(a->status, "status");
        COPY(a->installed, "installed");   COPY(a->available, "available");
        COPY(a->package, "package");       COPY(a->why, "why");
        COPY(a->requires, "requires");     COPY(a->conflicts, "conflicts");
        COPY(a->required_by, "required_by");
        COPY(a->name, "name");             COPY(a->summary, "summary");
        COPY(a->description, "description"); COPY(a->notes, "notes");
        COPY(a->icon, "icon");             COPY(a->category, "category");
        a->compatible = yes(&r, "compatible");
        a->home = yes(&r, "home");
        a->protected_ = yes(&r, "protected");
        a->size_kib = atol(get(&r, "size_kib"));
        a->installed_kib = atol(get(&r, "installed_kib"));
        if (!a->name[0]) mg_copy(a->name, sizeof(a->name), a->id);
    } else if (!strcmp(kind, "history")) {
        mg_event *e;
        if (c->event_count == MG_MAX_HISTORY) {
            memmove(c->events, c->events + 1, sizeof(c->events[0]) * (MG_MAX_HISTORY - 1));
            c->event_count--;
        }
        e = &c->events[c->event_count++];
        COPY(e->time, "time");       COPY(e->event, "event");
        COPY(e->bundle, "bundle");   COPY(e->version, "version");
        COPY(e->apps, "apps");       COPY(e->detail, "detail");
    }
}

int mg_parse_catalog(const char *text, mg_catalog *c)
{
    char *buf, *line, *next;
    int header = 0, end = 0;
    memset(c, 0, sizeof(*c));
    if (!text || !(buf = strdup(text))) return 0;
    for (line = buf; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        parse_line(c, line, &header, &end);
    }
    free(buf);
    c->valid = header && end;
    return c->valid;
}

int mg_find(const mg_catalog *c, const char *id)
{
    int i;
    for (i = 0; i < c->app_count; i++)
        if (!strcmp(c->apps[i].id, id)) return i;
    return -1;
}

int mg_version_cmp(const char *a, const char *b)
{
    while (*a || *b) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        while (*a && *a != '.') a++;
        while (*b && *b != '.') b++;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    return 0;
}

int mg_installed(const mg_app *a) { return a->installed[0] != 0; }
int mg_has_update(const mg_app *a) { return !strcmp(a->status, "update") && a->compatible; }
int mg_can_get(const mg_app *a)
{
    return a->compatible && a->package[0] &&
           (!strcmp(a->status, "available") || !strcmp(a->status, "update"));
}

mg_category mg_app_category(const mg_app *a)
{
    const char *c = a->category;
    if (c && c[0]) {
        if (!strcmp(c, "app")) return MG_CAT_APP;
        if (!strcmp(c, "core")) return MG_CAT_CORE;
        if (!strcmp(c, "system")) return MG_CAT_SYSTEM;
        if (!strcmp(c, "dev")) return MG_CAT_DEV;
        if (!strcmp(c, "hidden")) return MG_CAT_HIDDEN;
    }
    /* Bundles built before display.category: the frozen 8-component fixture. */
    if (!strcmp(a->id, "hello") || !strcmp(a->id, "screensavers")) return MG_CAT_APP;
    if (!strcmp(a->id, "manager") || !strcmp(a->id, "installer") ||
        !strcmp(a->id, "dashboard") || !strcmp(a->id, "home-route")) return MG_CAT_CORE;
    if (!strcmp(a->id, "qemu-gles")) return MG_CAT_DEV;
    if (!strcmp(a->id, "opendh-carplay-candidate")) return MG_CAT_HIDDEN;
    return MG_CAT_APP;
}

const char *mg_category_name(mg_category cat)
{
    switch (cat) {
    case MG_CAT_CORE:   return "core";
    case MG_CAT_SYSTEM: return "system";
    case MG_CAT_DEV:    return "dev";
    case MG_CAT_HIDDEN: return "hidden";
    default:            return "app";
    }
}

int mg_is_user_app(const mg_app *a) { return mg_app_category(a) == MG_CAT_APP; }

int mg_matches(const mg_app *a, mg_filter f)
{
    switch (f) {
    case MG_INSTALLED: return mg_installed(a);
    case MG_ON_DRIVE:  return a->available[0] && !mg_installed(a);
    case MG_UPDATES:   return mg_has_update(a);
    default:           return 1;
    }
}

int mg_count(const mg_catalog *c, mg_filter f)
{
    int i, n = 0;
    for (i = 0; i < c->app_count; i++) n += mg_matches(&c->apps[i], f);
    return n;
}

int mg_count_user_apps(const mg_catalog *c)
{
    int i, n = 0;
    for (i = 0; i < c->app_count; i++)
        if (mg_is_user_app(&c->apps[i]) && mg_installed(&c->apps[i])) n++;
    return n;
}

int mg_count_user_available(const mg_catalog *c)
{
    int i, n = 0;
    for (i = 0; i < c->app_count; i++)
        if (mg_is_user_app(&c->apps[i]) && c->apps[i].compatible && mg_matches(&c->apps[i], MG_ON_DRIVE)) n++;
    return n;
}

int mg_count_user_choices(const mg_catalog *c)
{
    int i, n = 0;
    for (i = 0; i < c->app_count; i++) {
        const mg_app *a = &c->apps[i];
        if (mg_is_user_app(a) && mg_can_get(a) &&
            (!mg_installed(a) || mg_has_update(a))) n++;
    }
    return n;
}

int mg_count_owner_updates(const mg_catalog *c)
{
    int i, n = 0;
    for (i = 0; i < c->app_count; i++) {
        const mg_app *a = &c->apps[i];
        mg_category cat = mg_app_category(a);
        if (mg_has_update(a) && cat != MG_CAT_DEV && cat != MG_CAT_HIDDEN) n++;
    }
    return n;
}

const char *mg_change_blocker(const mg_catalog *c)
{
    if (c->interrupted[0])
        return "A previous change was interrupted. Open Recovery and recover it first.";
    if (c->staged[0]) return "A change is waiting for a restart. Turn the car off and on again first.";
    if (c->pending[0]) return "The last update is still being checked. Restart, then try again.";
    if (c->problem_count) return "Some installed files have changed. Open Recovery and check OpenDH.";
    return NULL;
}

int mg_restore_set(const mg_catalog *c, char *package, size_t pn, char *ids, size_t in,
                   char *names, size_t nn, char *why, size_t wn)
{
    size_t used = 0, named = 0;
    int i;
    package[0] = ids[0] = names[0] = why[0] = 0;
    if (c->interrupted[0] || c->staged[0]) {
        mg_copy(why, wn, mg_change_blocker(c));
        return 0;
    }
    for (i = 0; i < c->problem_count; i++) {       /* "id: path is modified, ..." */
        const char *colon = strchr(c->problems[i], ':');
        char id[64], seen[68], list[1024];
        const mg_app *a;
        size_t len = colon ? (size_t)(colon - c->problems[i]) : 0;
        int j;
        if (!len || len >= sizeof(id)) continue;
        memcpy(id, c->problems[i], len);
        id[len] = 0;
        j = mg_find(c, id);
        if (j < 0 || !mg_safe_id(id)) continue;
        a = &c->apps[j];
        snprintf(list, sizeof(list), ",%s,", ids);
        snprintf(seen, sizeof(seen), ",%s,", id);
        if (strstr(list, seen)) continue;
        if (!a->compatible || !a->package[0] || strcmp(a->available, a->installed) ||
            (package[0] && strcmp(package, a->package))) {
            snprintf(why, wn, "To restore %s, insert the drive with version %s. "
                     "Nothing is changed until then.", a->name, a->installed);
            continue;
        }
        if (!package[0]) mg_copy(package, pn, a->package);
        if (used + len + 2 >= in) break;
        used += (size_t)snprintf(ids + used, in - used, "%s%s", used ? "," : "", id);
        if (named < nn)
            named += (size_t)snprintf(names + named, nn - named, "%s%s", named ? ", " : "",
                                      a->name);
    }
    if (ids[0]) return 1;
    if (!why[0])
        mg_copy(why, wn, "These files cannot be restored from here. Nothing is changed.");
    return 0;
}

/* "id:min,id:min" or "id,id": next entry; returns 0 at the end. */
static int next_item(const char **list, char *id, size_t ni, char *min, size_t nm)
{
    const char *p = *list, *end, *colon;
    size_t len;
    if (!p || !*p) return 0;
    end = strchr(p, ',');
    if (!end) end = p + strlen(p);
    colon = memchr(p, ':', (size_t)(end - p));
    len = (size_t)((colon ? colon : end) - p);
    if (len >= ni) len = ni - 1;
    memcpy(id, p, len);
    id[len] = 0;
    if (min && nm) {
        len = colon ? (size_t)(end - colon - 1) : 0;
        if (len >= nm) len = nm - 1;
        if (len) memcpy(min, colon + 1, len);
        min[len] = 0;
    }
    *list = *end ? end + 1 : end;
    return 1;
}

static int names(const char *list, const char *id)
{
    char other[64];
    while (next_item(&list, other, sizeof(other), NULL, 0))
        if (!strcmp(other, id)) return 1;
    return 0;
}

/* Declared on either side. */
static int clash(const mg_app *a, const mg_app *b)
{
    return names(a->conflicts, b->id) || names(b->conflicts, a->id);
}

static int in_plan(const mg_plan *p, int i)
{
    int k;
    for (k = 0; k < p->count; k++)
        if (p->app[k] == i) return 1;
    return 0;
}

static void plan_add(mg_plan *p, int i, int for_app)
{
    if (in_plan(p, i) || p->count >= MG_MAX_APPS) return;
    p->app[p->count] = i;
    p->added_for[p->count] = for_app;
    p->count++;
}

static void block(mg_plan *p, const char *fmt, const char *a, const char *b)
{
    if (!p->blocker[0]) snprintf(p->blocker, sizeof(p->blocker), fmt, a, b);
}

void mg_resolve(const mg_catalog *c, const unsigned char *picked, mg_plan *p)
{
    int i, k;
    memset(p, 0, sizeof(*p));
    for (i = 0; i < c->app_count; i++)
        if (picked[i] && mg_can_get(&c->apps[i])) plan_add(p, i, -1);
    /*
     * Missing OpenDH core from the same update file is included automatically:
     * an installed app needs its launcher, dashboard and Home entries to be
     * reachable. Already-installed core is left alone (updates are chosen on
     * the Updates screen or picked explicitly).
     */
    if (p->count) {
        mg_copy(p->package, sizeof(p->package), c->apps[p->app[0]].package);
        for (i = 0; i < c->app_count; i++) {
            const mg_app *a = &c->apps[i];
            if (mg_app_category(a) == MG_CAT_CORE && !mg_installed(a) && mg_can_get(a) &&
                p->package[0] && !strcmp(a->package, p->package))
                plan_add(p, i, -2);
        }
    }
    for (k = 0; k < p->count; k++) {          /* the list grows as needs appear */
        const mg_app *a = &c->apps[p->app[k]];
        const char *list = a->requires;
        char id[64], min[32];
        while (next_item(&list, id, sizeof(id), min, sizeof(min))) {
            int j = mg_find(c, id);
            const mg_app *d = j < 0 ? NULL : &c->apps[j];
            if (d && in_plan(p, j)) continue;
            if (d && mg_installed(d) && (!min[0] || mg_version_cmp(d->installed, min) >= 0))
                continue;
            if (d && mg_can_get(d) && (!min[0] || mg_version_cmp(d->available, min) >= 0))
                plan_add(p, j, p->app[k]);
            else
                block(p, "%s needs %s, which is not available on this drive.",
                      a->name, d ? d->name : id);
        }
    }
    for (k = 0; k < p->count; k++) {
        const mg_app *a = &c->apps[p->app[k]];
        /* A hidden component is never offered, but another app may depend on it. */
        if (mg_app_category(a) == MG_CAT_DEV ||
            (mg_app_category(a) == MG_CAT_HIDDEN && p->added_for[k] == -1))
            block(p, "%s%s is unavailable in this catalog.", a->name, "");
        if (!p->package[0]) mg_copy(p->package, sizeof(p->package), a->package);
        else if (strcmp(p->package, a->package))
            block(p, "%s%s is in a different update file. Install it on its own.", a->name, "");
        p->size_kib += a->size_kib;
        p->home |= a->home;
        for (i = 0; i < c->app_count; i++) {
            const mg_app *o = &c->apps[i];
            if (i != p->app[k] && (mg_installed(o) || in_plan(p, i)) && clash(a, o))
                block(p, "%s cannot be used together with %s.", a->name, o->name);
        }
    }
    p->restart = p->count && c->mounted;
    if (p->count && c->free_kib && p->size_kib * 2 + 2048 > c->free_kib)
        block(p, "%s%s", "There is not enough free space for this.", "");
}

int mg_pick_blocked(const mg_catalog *c, const unsigned char *picked, int i, char *why, size_t n)
{
    unsigned char trial[MG_MAX_APPS];
    mg_plan p;
    if (n) why[0] = 0;
    if (i < 0 || i >= c->app_count) return 1;
    if (!mg_can_get(&c->apps[i])) return 1;
    memcpy(trial, picked, sizeof(trial));
    trial[i] = 1;
    mg_resolve(c, trial, &p);
    if (p.blocker[0]) mg_copy(why, n, p.blocker);
    return p.blocker[0] != 0;
}

int mg_readiness(const mg_catalog *c, int drives, int restart_due, mg_ready_row rows[6])
{
    static const char *const CORE_IDS[4] = { "manager", "installer", "dashboard",
                                             "home-route" };
    int n = 0, have = 0, missing = 0, missing_avail = 0, i, good_pkg = -1, bad_pkg = -1;
    int choices = mg_count_user_choices(c), updates = mg_count_owner_updates(c);
    long need = 0;

    memset(rows, 0, sizeof(mg_ready_row) * 6);
    /*
     * 1. This car's software. The only thing that can be verified is whether the
     * signed update file accepts it; kernel and version strings are Advanced
     * details (catalog `software` names the wrong region on a US unit).
     */
    {
        mg_ready_row *r = &rows[n++];
        int fits = 0, other = 0;
        for (i = 0; i < c->pkg_count; i++) {
            fits |= !strcmp(c->pkgs[i].status, "ok");
            other |= !strcmp(c->pkgs[i].status, "incompatible");
        }
        mg_copy(r->label, sizeof(r->label), "Car software");
        if (fits) {
            r->state = MG_READY_PASS;
            mg_copy(r->value, sizeof(r->value), "Matches the update file");
        } else if (other) {
            r->state = MG_READY_REFUSE;
            mg_copy(r->value, sizeof(r->value), "Does not match the update file");
        } else {
            r->state = MG_READY_WARN;
            mg_copy(r->value, sizeof(r->value), "Could not be checked");
            mg_copy(r->why, sizeof(r->why), "That needs a readable OpenDH update file.");
        }
    }
    /* 2. OpenDH core software. */
    for (i = 0; i < 4; i++) {
        int j = mg_find(c, CORE_IDS[i]);
        const mg_app *a = j < 0 ? NULL : &c->apps[j];
        if (a && mg_app_category(a) == MG_CAT_CORE && mg_installed(a)) {
            have++;
        } else {
            missing++;
            if (a && mg_app_category(a) == MG_CAT_CORE && mg_can_get(a)) missing_avail++;
        }
    }
    {
        mg_ready_row *r = &rows[n++];
        mg_copy(r->label, sizeof(r->label), "OpenDH core");
        if (!have) {
            r->state = MG_READY_REFUSE;
            mg_copy(r->value, sizeof(r->value), "OpenDH is not set up");
            mg_copy(r->why, sizeof(r->why),
                    "Open Recovery or use an OpenDH USB drive with the full software.");
        } else if (missing) {
            r->state = MG_READY_WARN;
            snprintf(r->value, sizeof(r->value), "%d of %d core pieces installed", have, 4);
            if (missing_avail)
                mg_copy(r->why, sizeof(r->why),
                        "The rest is included automatically when you choose apps.");
            else
                mg_copy(r->why, sizeof(r->why),
                        "Some OpenDH core software is missing. A full package can add it.");
        } else {
            r->state = MG_READY_PASS;
            mg_copy(r->value, sizeof(r->value), "All 4 core pieces installed");
        }
    }
    /* 3. USB drive. */
    {
        mg_ready_row *r = &rows[n++];
        mg_copy(r->label, sizeof(r->label), "USB drive");
        if (drives > 0) {
            r->state = MG_READY_PASS;
            mg_copy(r->value, sizeof(r->value), "Connected");
        } else {
            r->state = MG_READY_REFUSE;
            mg_copy(r->value, sizeof(r->value), "Not found");
            mg_copy(r->why, sizeof(r->why),
                    "Plug the OpenDH USB drive into the front USB port, then check again.");
        }
    }
    /* 4. Signed package and compatibility. */
    for (i = 0; i < c->pkg_count; i++) {
        if (!strcmp(c->pkgs[i].status, "ok")) {
            if (good_pkg < 0) good_pkg = i;
        } else if (bad_pkg < 0) {
            bad_pkg = i;
        }
    }
    {
        mg_ready_row *r = &rows[n++];
        mg_copy(r->label, sizeof(r->label), "Signed package");
        if (!c->pkg_count) {
            r->state = MG_READY_REFUSE;
            mg_copy(r->value, sizeof(r->value), "No update file found");
            mg_copy(r->why, sizeof(r->why),
                    "Put the .gdhb file in an OpenDH folder on the drive, then check again.");
        } else if (good_pkg < 0) {
            const mg_package *p = &c->pkgs[bad_pkg < 0 ? 0 : bad_pkg];
            r->state = MG_READY_REFUSE;
            mg_copy(r->value, sizeof(r->value),
                    p->title[0] ? p->title : "This update file cannot be used");
            if (!strcmp(p->status, "incompatible"))
                mg_copy(r->why, sizeof(r->why),
                        "Check the model, region and software version of this car.");
            else if (!strcmp(p->status, "damaged"))
                mg_copy(r->why, sizeof(r->why), "Copy the file to the drive again.");
            else if (!strcmp(p->status, "unreadable"))
                mg_copy(r->why, sizeof(r->why), "Reconnect the drive and try again.");
            else
                mg_copy(r->why, sizeof(r->why),
                        "This file was not accepted on this car. Nothing has been changed.");
        } else if (choices > 0) {
            r->state = MG_READY_PASS;
            snprintf(r->value, sizeof(r->value), "Signed and ready \xC2\xB7 %d app%s to choose",
                     choices, choices == 1 ? "" : "s");
        } else if (updates > 0) {
            r->state = MG_READY_WARN;
            mg_copy(r->value, sizeof(r->value), "Signed and ready");
            mg_copy(r->why, sizeof(r->why),
                    "Nothing new for your apps. OpenDH updates are on Updates.");
        } else {
            r->state = MG_READY_WARN;
            mg_copy(r->value, sizeof(r->value), "Signed and ready");
            mg_copy(r->why, sizeof(r->why),
                    "Nothing new for your apps or OpenDH core on this drive.");
        }
    }
    /* 5. Free space (against everything the drive offers). */
    if (good_pkg >= 0) {
        const char *path = c->pkgs[good_pkg].path;
        for (i = 0; i < c->app_count; i++) {
            const mg_app *a = &c->apps[i];
            mg_category cat = mg_app_category(a);
            if (!mg_can_get(a) || strcmp(a->package, path)) continue;
            if (cat == MG_CAT_APP || (cat == MG_CAT_CORE && !mg_installed(a)))
                need += a->size_kib;
        }
    }
    {
        mg_ready_row *r = &rows[n++];
        char free_s[32], need_s[32];
        mg_copy(r->label, sizeof(r->label), "Free space");
        if (c->free_kib <= 0) {
            r->state = MG_READY_WARN;
            mg_copy(r->value, sizeof(r->value), "Free space not reported");
            mg_copy(r->why, sizeof(r->why),
                    "OpenDH could not read the free space on this car.");
        } else {
            mg_size_text(c->free_kib, free_s, sizeof(free_s));
            mg_size_text(need, need_s, sizeof(need_s));
            if (c->free_kib < 2048) {
                r->state = MG_READY_REFUSE;
                snprintf(r->value, sizeof(r->value), "%s free", free_s);
                mg_copy(r->why, sizeof(r->why),
                        "There is not enough free space to install an app.");
            } else if (need > 0 && c->free_kib < need * 2 + 2048) {
                r->state = MG_READY_WARN;
                snprintf(r->value, sizeof(r->value), "%s free", free_s);
                mg_copy(r->why, sizeof(r->why),
                        "May not fit every app. Choose fewer apps if needed.");
            } else {
                r->state = MG_READY_PASS;
                if (need > 0) snprintf(r->value, sizeof(r->value),
                                       "%s free \xC2\xB7 %s needed", free_s, need_s);
                else snprintf(r->value, sizeof(r->value), "%s free", free_s);
            }
        }
    }
    /* 6. Restart / recovery state before a new change. */
    {
        mg_ready_row *r = &rows[n++];
        mg_copy(r->label, sizeof(r->label), "Restart needed");
        if (c->interrupted[0]) {
            r->state = MG_READY_REFUSE;
            mg_copy(r->value, sizeof(r->value), "An unfinished change needs finishing");
            mg_copy(r->why, sizeof(r->why), "Open Recovery and recover it first.");
        } else if (c->problem_count) {
            r->state = MG_READY_REFUSE;
            mg_copy(r->value, sizeof(r->value), "Some installed files have changed");
            mg_copy(r->why, sizeof(r->why), "Open Recovery and check OpenDH first.");
        } else if (c->staged[0] || restart_due) {
            r->state = MG_READY_REFUSE;
            mg_copy(r->value, sizeof(r->value), "Waiting for a restart");
            mg_copy(r->why, sizeof(r->why),
                    "Turn the car off and on again to finish the last change first.");
        } else if (c->pending[0]) {
            r->state = MG_READY_REFUSE;
            mg_copy(r->value, sizeof(r->value), "The last update is still being checked");
            mg_copy(r->why, sizeof(r->why),
                    "Restart the car, wait for the home screen, then try again.");
        } else {
            r->state = MG_READY_PASS;
            mg_copy(r->value, sizeof(r->value), "No restart pending");
        }
    }
    return n;
}

int mg_readiness_ok(const mg_ready_row *rows, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (rows[i].state == MG_READY_REFUSE) return 0;
    return 1;
}

int mg_needed_by(const mg_catalog *c, int i, char *out, size_t n)
{
    const char *list = c->apps[i].required_by;
    char id[64];
    int count = 0;
    size_t used = 0;
    if (n) out[0] = 0;
    while (next_item(&list, id, sizeof(id), NULL, 0)) {
        int j = mg_find(c, id);
        if (used < n)
            used += (size_t)snprintf(out + used, n - used, "%s%s", count ? ", " : "",
                                     j < 0 ? id : c->apps[j].name);
        count++;
    }
    return count;
}

int mg_safe_id(const char *id)
{
    size_t i;
    if (!id || !id[0] || id[0] == '-' || id[0] == '.') return 0;
    for (i = 0; id[i]; i++) {
        char ch = id[i];
        if (i >= 63 || !((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                         (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-'))
            return 0;
    }
    return 1;
}

int mg_components(const mg_catalog *c, const mg_plan *p, char *out, size_t n)
{
    int k;
    size_t used = 0;
    if (!n || !p->count) return 0;
    out[0] = 0;
    for (k = 0; k < p->count; k++) {
        const char *id = c->apps[p->app[k]].id;
        if (!mg_safe_id(id)) return 0;
        used += (size_t)snprintf(out + used, n - used, "%s%s", k ? "," : "", id);
        if (used >= n) return 0;
    }
    return 1;
}

void mg_size_text(long kib, char *out, size_t n)
{
    if (kib >= 1024 * 1024) snprintf(out, n, "%.1f GB", kib / (1024.0 * 1024.0));
    else if (kib >= 1024) snprintf(out, n, "%.1f MB", kib / 1024.0);
    else snprintf(out, n, "%ld KB", kib < 1 ? 1 : kib);
}

/* Note lines: "action <name>", "after <newest history time>", "app <id> <version|->". */
int mg_expect_write(const mg_catalog *c, const mg_plan *p, const char *action,
                    const char *app_id, const char *now, char *out, size_t n)
{
    size_t used;
    int k;
    used = (size_t)snprintf(out, n, "action %s\nafter %s\n", action, now);
    for (k = 0; p && k < p->count && used < n; k++) {
        const mg_app *a = &c->apps[p->app[k]];
        used += (size_t)snprintf(out + used, n - used, "app %s %s\n", a->id, a->available);
    }
    if (app_id && used < n)
        used += (size_t)snprintf(out + used, n - used, "app %s -\n", app_id);
    return used < n;
}

int mg_rolled_back(const mg_catalog *c)
{
    /* gdh records why it put a version back by itself. */
    int i;
    for (i = c->event_count - 1; i >= 0 && i >= c->event_count - 3; i--) {
        const mg_event *e = &c->events[i];
        if (!strcmp(e->event, "rolled-back") &&
            (strstr(e->detail, "health check") || strstr(e->detail, "not confirmed")))
            return 1;
    }
    return 0;
}

int mg_expect_check(const mg_catalog *c, const char *note)
{
    const char *line = note;
    char action[16] = "", after[24] = "";
    int apps = 0, good = 0, i;
    if (!c->valid || !note || !note[0]) return 0;
    if (c->staged[0]) return 0;
    while (line && *line) {
        char id[64], ver[32];
        if (sscanf(line, "action %15s", action) == 1) {
        } else if (sscanf(line, "after %23s", after) == 1) {
        } else if (sscanf(line, "app %63s %31s", id, ver) == 2) {
            int j = mg_find(c, id);
            const char *have = j < 0 ? "" : c->apps[j].installed;
            apps++;
            good += !strcmp(ver, "-") ? !have[0] : !strcmp(have, ver);
        }
        line = strchr(line, '\n');
        if (line) line++;
    }
    if (c->interrupted[0] || c->problem_count) return -1;
    if (c->pending[0]) return 0;          /* installed, not yet confirmed: ask later */
    for (i = c->event_count - 1; i >= 0; i--)
        if (!strcmp(c->events[i].event, "staged-failed") && strcmp(c->events[i].time, after) >= 0)
            return -1;
    if (!strcmp(action, "remove-all")) return c->installed ? -1 : 1;
    if (apps) return good == apps ? 1 : -1;
    for (i = c->event_count - 1; i >= 0; i--) {
        const mg_event *e = &c->events[i];
        if (strcmp(e->time, after) < 0) break;
        if (!strcmp(action, "undo") && !strcmp(e->event, "rolled-back")) return 1;
        if (!strcmp(action, "repair") &&
            (!strcmp(e->event, "recovering") || !strcmp(e->event, "rolled-back"))) return 1;
    }
    return -1;
}

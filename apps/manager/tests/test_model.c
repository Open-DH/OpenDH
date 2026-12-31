/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Host tests of the catalog parser and planner (no X, no gdh). */
#include <stdio.h>
#include <string.h>
#include "model.h"

static int checks, failed;
#define CHECK(x) do { checks++; if (!(x)) { failed++; \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

#define APP(id, status, extra) "app\tid=" id "\tstatus=" status "\tname=" id extra "\n"
#define USB "\tavailable=1.1.0\tpackage=/media/u/a.gdhb\tcompatible=yes\tsize_kib=1000"

static const char HEAD[] =
    "catalog\tv=1\tgdh=0.3.0\n"
    "unit\tkernel=2.6.37\tsoftware=DH\tmounted=no\tfree_kib=100000\tdrive=yes\n";

#define PKG(name, status, title) \
    "package\tpath=/media/u/" name "\tfile=" name "\tid=opendh-consumer\tversion=0.3.0" \
    "\tkey=0123456789abcdef\tstatus=" status "\ttitle=" title "\treason=\n"

static mg_catalog cat;

static int load(const char *state, const char *apps)
{
    static char text[16384];
    snprintf(text, sizeof(text), "%sstate\t%s\n%send\n", HEAD, state, apps);
    return mg_parse_catalog(text, &cat);
}

static const char APPS[] =
    APP("launcher", "available", USB)
    APP("dash", "available", USB "\trequires=launcher:")
    APP("classic", "available", USB "\tconflicts=launcher")
    APP("car", "update", "\tinstalled=1.0.0" USB)
    APP("old", "installed", "\tinstalled=2.0.0")
    APP("other", "available", "\tavailable=1.0.0\tpackage=/media/u/b.gdhb\tcompatible=yes")
    APP("needsother", "available", USB "\trequires=other:")
    APP("wrongcar", "available", "\tavailable=1.0.0\tpackage=/media/u/a.gdhb\tcompatible=no");

static void pick(unsigned char *p, const char *id)
{
    int i = mg_find(&cat, id);
    CHECK(i >= 0);
    if (i >= 0) p[i] = 1;
}

static void test_parse(void)
{
    CHECK(!mg_parse_catalog("", &cat));
    CHECK(!mg_parse_catalog("catalog\tv=1\n", &cat));            /* no end: truncated */
    CHECK(!mg_parse_catalog("catalog\tv=2\nend\n", &cat));       /* unknown format */
    CHECK(load("installed=yes\tundo=yes", APPS));
    CHECK(cat.app_count == 8);
    CHECK(cat.installed && cat.undo && cat.drive && !cat.mounted);
    CHECK(mg_count(&cat, MG_INSTALLED) == 2);
    CHECK(mg_count(&cat, MG_UPDATES) == 1);
    CHECK(mg_count(&cat, MG_ALL) == 8);
    CHECK(!mg_change_blocker(&cat));
}

static void test_requirements(void)
{
    unsigned char p[MG_MAX_APPS];
    mg_plan plan;
    char ids[256], why[MG_TEXT];
    load("installed=yes", APPS);

    memset(p, 0, sizeof(p));
    pick(p, "dash");
    mg_resolve(&cat, p, &plan);
    CHECK(plan.count == 2 && !plan.blocker[0]);
    CHECK(plan.added_for[0] == -1);
    CHECK(!strcmp(cat.apps[plan.app[1]].id, "launcher"));
    CHECK(plan.added_for[1] == mg_find(&cat, "dash"));
    CHECK(mg_components(&cat, &plan, ids, sizeof(ids)));
    CHECK(!strcmp(ids, "dash,launcher"));
    CHECK(plan.size_kib == 2000);

    /* Nothing is added for an app that was not chosen. */
    memset(p, 0, sizeof(p));
    mg_resolve(&cat, p, &plan);
    CHECK(plan.count == 0);

    /* A requirement that only another file has cannot go in the same change. */
    pick(p, "needsother");
    mg_resolve(&cat, p, &plan);
    CHECK(plan.blocker[0]);

    /* Conflicts refuse the pair, whichever side declares it. */
    memset(p, 0, sizeof(p));
    pick(p, "launcher");
    CHECK(mg_pick_blocked(&cat, p, mg_find(&cat, "classic"), why, sizeof(why)));
    memset(p, 0, sizeof(p));
    pick(p, "classic");
    CHECK(mg_pick_blocked(&cat, p, mg_find(&cat, "launcher"), why, sizeof(why)));
    pick(p, "dash");
    mg_resolve(&cat, p, &plan);
    CHECK(plan.blocker[0]);
    CHECK(!mg_can_get(&cat.apps[mg_find(&cat, "wrongcar")]));
}

static void test_blockers_and_space(void)
{
    unsigned char p[MG_MAX_APPS];
    mg_plan plan;
    static const char BIG[] = APP("big", "available", "\tavailable=1.0.0\tpackage=/media/u/a.gdhb"
                                  "\tcompatible=yes\tsize_kib=900000");
    load("installed=yes\tinterrupted=install", APPS);
    CHECK(mg_change_blocker(&cat) != NULL);
    load("installed=yes\tstaged=uninstall", APPS);
    CHECK(mg_change_blocker(&cat) != NULL);
    load("installed=yes\tpending=x 1.0", APPS);
    CHECK(mg_change_blocker(&cat) != NULL);
    load("installed=no", BIG);
    memset(p, 0, sizeof(p));
    pick(p, "big");
    mg_resolve(&cat, p, &plan);
    CHECK(plan.blocker[0]);
}

static void test_text(void)
{
    char s[8], big[32];
    CHECK(mg_version_cmp("1.10.0", "1.9.9") > 0);
    CHECK(mg_version_cmp("1.0", "1.0.0") <= 0);
    CHECK(mg_version_cmp("2.0.0", "2.0.0") == 0);
    mg_copy(s, 6, "abcd\xC3\xA9");              /* never cut a character in half */
    CHECK(!strcmp(s, "abcd"));
    CHECK(mg_safe_id("my-app"));
    CHECK(!mg_safe_id("-x") && !mg_safe_id("a b") && !mg_safe_id("../x") && !mg_safe_id(""));
    mg_size_text(2048, big, sizeof(big));
    CHECK(!strcmp(big, "2.0 MB"));
}

static void test_after_restart(void)
{
    unsigned char p[MG_MAX_APPS];
    mg_plan plan;
    char note[1024];
    static const char DONE[] = APP("launcher", "installed", "\tinstalled=1.1.0")
                               APP("dash", "installed", "\tinstalled=1.1.0");
    load("installed=yes", APPS);
    memset(p, 0, sizeof(p));
    pick(p, "dash");
    mg_resolve(&cat, p, &plan);
    CHECK(mg_expect_write(&cat, &plan, "install", NULL, "2000-01-01T00:00:00Z", note, sizeof(note)));
    load("installed=yes\tstaged=install", APPS);
    CHECK(mg_expect_check(&cat, note) == 0);     /* still waiting */
    load("installed=yes", APPS);
    CHECK(mg_expect_check(&cat, note) == -1);    /* did not take effect */
    load("installed=yes", DONE);
    CHECK(mg_expect_check(&cat, note) == 1);
    CHECK(mg_expect_write(&cat, NULL, "remove", "dash", "2000-01-01T00:00:00Z", note, sizeof(note)));
    CHECK(mg_expect_check(&cat, note) == -1);
    load("installed=yes", APP("launcher", "installed", "\tinstalled=1.1.0"));
    CHECK(mg_expect_check(&cat, note) == 1);
    CHECK(mg_expect_check(&cat, "") == 0);
}

static void test_restore_set(void)
{
    static const char SAME[] =
        APP("launcher", "installed", "\tinstalled=1.1.0\tavailable=1.1.0\tcompatible=yes\tpackage=/media/u/a.gdhb")
        APP("dash", "installed", "\tinstalled=1.0.0\tavailable=1.1.0\tpackage=/media/u/a.gdhb");
    char package[MG_PATH], ids[128], names[128], why[MG_TEXT];
#define SET() mg_restore_set(&cat, package, sizeof(package), ids, sizeof(ids), \
                             names, sizeof(names), why, sizeof(why))
    load("installed=yes",
         "problem\ttext=launcher: /a is modified, state.json says 1\n"
         "problem\ttext=launcher: /b is missing, state.json says 2\n"
         "problem\ttext=dash: /c is modified, state.json says 3\n");
    CHECK(SET() == 0);                                  /* no such apps listed */
    load("installed=yes", SAME);
    CHECK(SET() == 0);                                  /* nothing changed */
    cat.problem_count = 3;
    strcpy(cat.problems[0], "launcher: /a is modified");
    strcpy(cat.problems[1], "launcher: /b is missing");
    strcpy(cat.problems[2], "dash: /c is modified");
    CHECK(SET() == 1);
    CHECK(!strcmp(ids, "launcher") && !strcmp(package, "/media/u/a.gdhb"));
    cat.problem_count = 1;
    strcpy(cat.problems[0], "dash: /c is modified");    /* only a newer version */
    CHECK(SET() == 0 && strstr(why, "version 1.0.0"));
    strcpy(cat.problems[0], "launcher: /a is modified");
    mg_copy(cat.interrupted, sizeof(cat.interrupted), "install");
    CHECK(SET() == 0 && strstr(why, "Recovery") != NULL);
#undef SET
}

/* ------------------------------------------------ consumer classification --- */

static void test_categories(void)
{
    /* The frozen 8-component fixture has no display.category: ids fall back. */
    static const char PLAIN[] =
        APP("hello", "installed", "\tinstalled=0.1.0")
        APP("screensavers", "installed", "\tinstalled=0.2.0")
        APP("manager", "installed", "\tinstalled=0.3.0")
        APP("installer", "installed", "\tinstalled=0.1.1")
        APP("dashboard", "installed", "\tinstalled=0.2.0")
        APP("home-route", "installed", "\tinstalled=0.1.2")
        APP("qemu-gles", "installed", "\tinstalled=0.1.0")
        APP("opendh-carplay-candidate", "installed", "\tinstalled=0.2.1")
        APP("other-thing", "installed", "\tinstalled=1.0.0");
    load("installed=yes", PLAIN);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "hello")]) == MG_CAT_APP);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "screensavers")]) == MG_CAT_APP);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "manager")]) == MG_CAT_CORE);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "installer")]) == MG_CAT_CORE);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "dashboard")]) == MG_CAT_CORE);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "home-route")]) == MG_CAT_CORE);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "qemu-gles")]) == MG_CAT_DEV);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "opendh-carplay-candidate")]) == MG_CAT_HIDDEN);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "other-thing")]) == MG_CAT_APP);
    CHECK(mg_is_user_app(&cat.apps[mg_find(&cat, "hello")]));
    CHECK(!mg_is_user_app(&cat.apps[mg_find(&cat, "manager")]));
    /* hello, screensavers and the unknown id count as apps; raw counts keep all. */
    CHECK(mg_count_user_apps(&cat) == 3);
    CHECK(mg_count_user_available(&cat) == 0);
    CHECK(mg_count(&cat, MG_INSTALLED) == 9);

    /* An explicit display.category overrides the id fallback. */
    static const char EXPLICIT[] =
        APP("hello", "installed", "\tinstalled=0.1.0\tcategory=hidden")
        APP("dashboard", "installed", "\tinstalled=0.2.0\tcategory=app")
        APP("thing", "installed", "\tinstalled=1.0.0\tcategory=system")
        APP("weird", "installed", "\tinstalled=1.0.0\tcategory=something-else");
    load("installed=yes", EXPLICIT);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "hello")]) == MG_CAT_HIDDEN);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "dashboard")]) == MG_CAT_APP);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "thing")]) == MG_CAT_SYSTEM);
    CHECK(mg_app_category(&cat.apps[mg_find(&cat, "weird")]) == MG_CAT_APP);
    CHECK(mg_count_user_apps(&cat) == 2);            /* dashboard and weird */
    CHECK(!strcmp(mg_category_name(MG_CAT_CORE), "core"));
}

static void test_owner_counts(void)
{
    /* hello installed; screensavers new; upd is an app update; mgr a core
     * update; devupd/hidupd are updates the owner must not be shown. */
    load("installed=yes",
         APP("hello", "installed", "\tinstalled=0.1.0\tcategory=app")
         APP("screensavers", "available", USB "\tcategory=app")
         APP("upd", "update", "\tinstalled=1.0.0" USB "\tcategory=app")
         APP("mgr", "update", "\tinstalled=0.2.0" USB "\tcategory=core")
         APP("devupd", "update", "\tinstalled=0.0.1" USB "\tcategory=dev")
         APP("hidupd", "update", "\tinstalled=0.0.1" USB "\tcategory=hidden"));
    CHECK(mg_count_user_apps(&cat) == 2);            /* hello + upd */
    CHECK(mg_count_user_available(&cat) == 1);       /* screensavers */
    CHECK(mg_count_user_choices(&cat) == 2);         /* screensavers + upd */
    CHECK(mg_count_owner_updates(&cat) == 2);        /* upd + mgr; no dev/hidden */
    CHECK(mg_count(&cat, MG_UPDATES) == 4);          /* raw count is unchanged */
}

/* --------------------------------------------------------- readiness flow --- */

static const char CORE4[] =
    APP("dashboard", "installed", "\tinstalled=0.2.0\tcategory=core")
    APP("home-route", "installed", "\tinstalled=0.1.2\tcategory=core");

static const char READY_APPS[] =
    APP("hello", "installed", "\tinstalled=0.1.0\tcategory=app")
    APP("screensavers", "available", USB "\tcategory=app")
    APP("manager", "installed", "\tinstalled=0.3.0\tcategory=core")
    APP("installer", "installed", "\tinstalled=0.1.1\tcategory=core")
    APP("dashboard", "installed", "\tinstalled=0.2.0\tcategory=core")
    APP("home-route", "installed", "\tinstalled=0.1.2\tcategory=core")
    APP("qemu-gles", "installed", "\tinstalled=0.1.0\tcategory=dev")
    APP("opendh-carplay-candidate", "installed", "\tinstalled=0.2.1\tcategory=hidden");

static void test_readiness(void)
{
    mg_ready_row r[6];
    int n;
    static const char UNIT_GOOD[] =
        "unit\tkernel=2.6.37\tsoftware=DH.USA.SOP.10.031\tmounted=no\tfree_kib=100000\tdrive=yes\n"
        "state\tinstalled=yes\n";

    /* All green: full core, good signed package with one new app. */
    {
        static char text[16384];
        snprintf(text, sizeof(text), "%s%s%s%s%s",
                 "catalog\tv=1\tgdh=0.3.0\n", UNIT_GOOD, PKG("a.gdhb", "ok", ""),
                 READY_APPS, "end\n");
        CHECK(mg_parse_catalog(text, &cat));
        n = mg_readiness(&cat, 1, 0, r);
        CHECK(n == 6);
        CHECK(mg_readiness_ok(r, n));
        /* Only what was checked: the signed file accepts this unit. Version strings
         * stay in Advanced details. */
        CHECK(r[0].state == MG_READY_PASS && strstr(r[0].value, "Matches"));
        CHECK(!strstr(r[0].value, "2.6.37") && !strstr(r[0].value, "DH."));
        CHECK(r[1].state == MG_READY_PASS && strstr(r[1].value, "All 4"));
        CHECK(r[2].state == MG_READY_PASS);
        CHECK(r[3].state == MG_READY_PASS && strstr(r[3].value, "1 app to choose"));
        CHECK(r[4].state == MG_READY_PASS && strstr(r[4].value, "needed"));
        CHECK(r[5].state == MG_READY_PASS && strstr(r[5].value, "No restart"));

        /* No drive refuses on the USB row. */
        n = mg_readiness(&cat, 0, 0, r);
        CHECK(!mg_readiness_ok(r, n));
        CHECK(r[2].state == MG_READY_REFUSE);
    }
    {
        /* A damaged package refuses with the plain gdh title, no install. */
        static char text[16384];
        snprintf(text, sizeof(text),
                 "catalog\tv=1\tgdh=0.3.0\n"
                 "unit\tkernel=2.6.37\tsoftware=DH\tmounted=no\tfree_kib=100000\tdrive=yes\n"
                 "state\tinstalled=yes\n%s%s%s",
                 PKG("bad.gdhb", "damaged", "This update file is damaged or not genuine"),
                 CORE4,
                 APP("manager", "installed", "\tinstalled=0.3.0\tcategory=core")
                 APP("installer", "installed", "\tinstalled=0.1.1\tcategory=core")
                 "end\n");
        CHECK(mg_parse_catalog(text, &cat));
        n = mg_readiness(&cat, 1, 0, r);
        CHECK(!mg_readiness_ok(r, n));
        CHECK(r[3].state == MG_READY_REFUSE);
        CHECK(strstr(r[3].value, "damaged or not genuine") != NULL);
        CHECK(strstr(r[3].why, "Copy the file") != NULL);
    }
    {
        /* An incompatible package refuses too. */
        static char text[16384];
        snprintf(text, sizeof(text),
                 "catalog\tv=1\tgdh=0.3.0\n"
                 "unit\tkernel=2.6.37\tsoftware=DH\tmounted=no\tfree_kib=100000\tdrive=yes\n"
                 "state\tinstalled=yes\n%s%s%s",
                 PKG("wrong.gdhb", "incompatible", "This update does not match your head unit"),
                 CORE4,
                 APP("manager", "installed", "\tinstalled=0.3.0\tcategory=core")
                 APP("installer", "installed", "\tinstalled=0.1.1\tcategory=core")
                 "end\n");
        CHECK(mg_parse_catalog(text, &cat));
        n = mg_readiness(&cat, 1, 0, r);
        CHECK(!mg_readiness_ok(r, n));
        CHECK(r[3].state == MG_READY_REFUSE && strstr(r[3].why, "model") != NULL);
    }
    {
        /* A cut-off change refuses until it is finished. */
        static char text[16384];
        static const char APPS[] =
            APP("manager", "installed", "\tinstalled=0.3.0\tcategory=core")
            APP("installer", "installed", "\tinstalled=0.1.1\tcategory=core")
            APP("dashboard", "installed", "\tinstalled=0.2.0\tcategory=core")
            APP("home-route", "installed", "\tinstalled=0.1.2\tcategory=core");
        snprintf(text, sizeof(text),
                 "catalog\tv=1\tgdh=0.3.0\n"
                 "unit\tkernel=2.6.37\tsoftware=DH\tmounted=no\tfree_kib=100000\tdrive=yes\n"
                 "state\tinstalled=yes\tinterrupted=install\n%s%s", APPS, "end\n");
        CHECK(mg_parse_catalog(text, &cat));
        n = mg_readiness(&cat, 1, 0, r);
        CHECK(!mg_readiness_ok(r, n));
        CHECK(r[5].state == MG_READY_REFUSE && strstr(r[5].why, "Recovery") != NULL);
        /* ... and a staged change does too. */
        snprintf(text, sizeof(text),
                 "catalog\tv=1\tgdh=0.3.0\n"
                 "unit\tkernel=2.6.37\tsoftware=DH\tmounted=yes\tfree_kib=100000\tdrive=yes\n"
                 "state\tinstalled=yes\tstaged=install\n%s%s", APPS, "end\n");
        CHECK(mg_parse_catalog(text, &cat));
        n = mg_readiness(&cat, 1, 0, r);
        CHECK(!mg_readiness_ok(r, n));
        CHECK(r[5].state == MG_READY_REFUSE && strstr(r[5].value, "restart") != NULL);
    }
    {
        /* Two core pieces installed, the other two on the drive: warn, still
         * allowed, because choosing apps includes them automatically. */
        static char text[16384];
        static const char APPS[] =
            APP("manager", "installed", "\tinstalled=0.3.0\tcategory=core")
            APP("installer", "installed", "\tinstalled=0.1.1\tcategory=core")
            APP("screensavers", "available", USB "\tcategory=app")
            APP("dashboard", "available", "\tavailable=0.2.0\tpackage=/media/u/a.gdhb"
                "\tcompatible=yes\tsize_kib=100\tcategory=core")
            APP("home-route", "available", "\tavailable=0.1.2\tpackage=/media/u/a.gdhb"
                "\tcompatible=yes\tsize_kib=100\thome=yes\tcategory=core");
        snprintf(text, sizeof(text),
                 "%s%s%s%s%s",
                 "catalog\tv=1\tgdh=0.3.0\n", UNIT_GOOD, PKG("a.gdhb", "ok", ""),
                 APPS, "end\n");
        CHECK(mg_parse_catalog(text, &cat));
        n = mg_readiness(&cat, 1, 0, r);
        CHECK(mg_readiness_ok(r, n));
        CHECK(r[1].state == MG_READY_WARN);
        CHECK(strstr(r[1].value, "2 of 4"));
        CHECK(strstr(r[1].why, "included automatically") != NULL);
    }
    {
        /* No core at all is a refusal. */
        static char text[4096];
        snprintf(text, sizeof(text),
                 "catalog\tv=1\tgdh=0.3.0\n"
                 "unit\tkernel=2.6.37\tsoftware=DH\tmounted=no\tfree_kib=100000\tdrive=yes\n"
                 "state\tinstalled=no\n"
                 "app\tid=extra\tstatus=installed\tinstalled=1.0.0\tcategory=app\tname=Extra\n"
                 "end\n");
        CHECK(mg_parse_catalog(text, &cat));
        n = mg_readiness(&cat, 1, 0, r);
        CHECK(!mg_readiness_ok(r, n));
        CHECK(r[1].state == MG_READY_REFUSE);
    }
    {
        /* Low space: refuse under 2 MB, warn when it will not fit everything. */
        static char text[8192];
        static const char APPS[] =
            APP("manager", "installed", "\tinstalled=0.3.0\tcategory=core")
            APP("installer", "installed", "\tinstalled=0.1.1\tcategory=core")
            APP("dashboard", "installed", "\tinstalled=0.2.0\tcategory=core")
            APP("home-route", "installed", "\tinstalled=0.1.2\tcategory=core")
            APP("hello", "available", "\tavailable=0.1.0\tpackage=/media/u/a.gdhb"
                "\tcompatible=yes\tsize_kib=4000\tcategory=app");
        snprintf(text, sizeof(text),
                 "catalog\tv=1\tgdh=0.3.0\n"
                 "unit\tkernel=2.6.37\tsoftware=DH\tmounted=no\tfree_kib=1500\tdrive=yes\n"
                 "state\tinstalled=yes\n%s%s%s",
                 PKG("a.gdhb", "ok", ""), APPS, "end\n");
        CHECK(mg_parse_catalog(text, &cat));
        n = mg_readiness(&cat, 1, 0, r);
        CHECK(!mg_readiness_ok(r, n));
        CHECK(r[4].state == MG_READY_REFUSE);
        cat.free_kib = 5000;                          /* 5000 < 4000*2+2048 */
        n = mg_readiness(&cat, 1, 0, r);
        CHECK(mg_readiness_ok(r, n));
        CHECK(r[4].state == MG_READY_WARN);
        cat.free_kib = 100000;
        n = mg_readiness(&cat, 1, 0, r);
        CHECK(r[4].state == MG_READY_PASS);
    }
}

static void test_included_core(void)
{
    static const char APPS[] =
        APP("manager", "installed", "\tinstalled=0.3.0\tcategory=core")
        APP("installer", "installed", "\tinstalled=0.1.1\tcategory=core")
        APP("screensavers", "available", USB "\tcategory=app")
        APP("dashboard", "available", "\tavailable=0.2.0\tpackage=/media/u/a.gdhb"
            "\tcompatible=yes\tsize_kib=100\tcategory=core")
        APP("home-route", "available", "\tavailable=0.1.2\tpackage=/media/u/a.gdhb"
            "\tcompatible=yes\tsize_kib=100\thome=yes\tcategory=core")
        APP("other-src", "available", "\tavailable=0.2.0\tpackage=/media/u/other.gdhb"
            "\tcompatible=yes\tsize_kib=100\tcategory=core");
    unsigned char p[MG_MAX_APPS];
    mg_plan plan;
    char ids[256];
    load("installed=yes", APPS);

    /* Picking a user app includes missing core from the same package, visible
     * as added_for == -2 (never the other package's core, never installed core). */
    memset(p, 0, sizeof(p));
    pick(p, "screensavers");
    mg_resolve(&cat, p, &plan);
    CHECK(!plan.blocker[0]);
    CHECK(plan.count == 3);
    CHECK(plan.added_for[0] == -1);
    CHECK(plan.added_for[1] == -2 && plan.added_for[2] == -2);
    CHECK(plan.home == 1);                           /* home-route is included */
    CHECK(plan.size_kib == 1200);                    /* 1000 + 100 + 100 */
    CHECK(mg_components(&cat, &plan, ids, sizeof(ids)));
    CHECK(strstr(ids, "screensavers") && strstr(ids, "dashboard") && strstr(ids, "home-route"));
    CHECK(strstr(ids, "other-src") == NULL);

    /* Picking an installed component is ignored (not an update here). */
    memset(p, 0, sizeof(p));
    pick(p, "manager");
    mg_resolve(&cat, p, &plan);
    CHECK(plan.count == 0);

    /* Picking the dashboard itself still pulls in the missing home-route. */
    memset(p, 0, sizeof(p));
    pick(p, "dashboard");
    mg_resolve(&cat, p, &plan);
    CHECK(plan.count == 2);
    CHECK(plan.added_for[0] == -1 && plan.added_for[1] == -2);
    CHECK(!strcmp(cat.apps[plan.app[1]].id, "home-route"));
}

int main(void)
{
    test_parse();
    test_requirements();
    test_blockers_and_space();
    test_text();
    test_after_restart();
    test_restore_set();
    test_categories();
    test_owner_counts();
    test_readiness();
    test_included_core();
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}

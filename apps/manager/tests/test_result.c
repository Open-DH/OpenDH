/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Exercise the actual controller without a display or a target. */
#include "../src/ui.c"
#include <assert.h>
#include <sys/stat.h>
#include <unistd.h>
static ui u;
static backend b;
int main(void)
{
    sv_state s;
    u.be = &b;
    u.now = 42;
    b.op = OP_CHECK;
    enter(&u, SC_REVIEW);
    u.now += 8;
    printf("review Close: %d\n", slow_read(&u));
    b.op = OP_NONE;
    b.res.outcome = RES_OK;
    strcpy(b.res.title, "Files restored");
    /* No executable means starting the refresh fails. */
    ui_op_done(&u, OP_RESTORE);
    result_state(&u, &s);
    printf("after failed catalog start: %s, verified=%d\n", s.title, s.verified);
    fflush(stdout);
    assert(!s.verified && s.stage == SV_FAILED && !strstr(s.title, "Files restored"));
    u.post_check = 1;
    b.op = OP_CATALOG;
    u.now += 8;
    assert(slow_read(&u) && !ui_guarded(&u));
    result_state(&u, &s);
    assert(!s.verified && s.stage == SV_VERIFYING && s.usb != SV_USB_REMOVE);
    b.res.outcome = RES_FAILED;
    ui_op_done(&u, OP_CATALOG);
    result_state(&u, &s);
    assert(!s.verified && s.stage == SV_FAILED);
    u.post_check = 1;
    b.res.outcome = RES_OK;
    b.cat.installed = 1;
    b.cat.problem_count = 1;
    strcpy(b.cat.problems[0], "hello: missing file");
    b.cat.app_count = 1;
    strcpy(b.cat.apps[0].id, "hello");
    strcpy(b.cat.apps[0].name, "Hello");
    strcpy(b.cat.apps[0].installed, "1.2.3");
    ui_op_done(&u, OP_CATALOG);
    result_state(&u, &s);
    assert(!s.verified && s.change == SV_CHANGE_PARTIAL && strstr(s.todo,"Hello") && strstr(s.todo,"1.2.3"));
    strcpy(b.cat.interrupted, "install");
    result_state(&u, &s);
    assert(s.stage == SV_RECOVERY && !s.verified);
    b.cat.interrupted[0] = 0; b.cat.problem_count = 0;
    result_state(&u, &s);
    assert(s.stage == SV_SUCCESS && s.verified);
    b.op = OP_CHECK;
    enter(&u, SC_REVIEW);
    u.now += 8;
    assert(slow_read(&u));
    b.op = OP_APPLY;
    assert(!slow_read(&u));
    u.quit = 1;
    u.checked = 0;
    ui_op_done(&u, OP_CHECK);
    assert(!u.checked);
    /* Approval needs the list of what stays: none, no change starts. */
    u.quit = 0;
    b.op = OP_NONE;
    memset(&b.retained, 0, sizeof(b.retained));
    assert(be_remove(&b, "carplay") == -1 && be_remove_all(&b) == -1 && be_undo(&b) == -1);
    assert(!strcmp(b.res.title, "Review this again"));
    u.scr = SC_CONFIRM;
    u.confirm = CF_REMOVE_APP;
    assert(confirm_pages(&u) == 0);
    {
        static char rows[4096];
        int i, used;
        used = snprintf(rows, sizeof(rows), "installed-sha256 %064d\n", 0);
        for (i = 0; i < 12; i++)
            used += snprintf(rows + used, sizeof(rows) - used,
                             "final\tkeep\ta%d\t1\tApp %d\trequired by Other %d\n", i, i, i);
        installer_parse_retained(rows, &b.retained);
    }
    assert(confirm_pages(&u) == 3);
    u.kept_page = u.kept_seen = 0;
    b.res.title[0] = 0;
    confirm(&u);                          /* pages 2 and 3 not shown yet */
    assert(b.op == OP_NONE && !b.res.title[0]);
    /* A long review adds its own pages; a short one fits under the apps. */
    u.scr = SC_REVIEW;
    u.checked = 1;
    u.plan.count = 1;
    assert(review_pages(&u) == 3);        /* one page of apps, two of the list */
    b.retained.count = 2;
    assert(review_pages(&u) == 1);
    puts("result and review passed");
    {
        /* The updated engine's own launcher is damaged: Manager has fallen back to an
         * old base (core is off), which cannot preview. Send the owner to Repair. */
        static backend old;
        int changed, i;
        FILE *f = fopen("/tmp/odh-test-oldbase", "w");
        assert(f && fputs("#!/bin/sh\necho 'gdh: unknown command'\nexit 2\n", f) >= 0);
        fclose(f);
        chmod("/tmp/odh-test-oldbase", 0755);
        setenv("ODH_GDH", "/tmp/odh-test-oldbase", 1);
        be_init(&old);                        /* core stays off */
        old.have_cat = 1;
        old.cat.app_count = 1;
        strcpy(old.cat.apps[0].id, "engine");
        strcpy(old.cat.apps[0].installed, "0.3.9");
        strcpy(old.cat.gdh, "0.3.6");
        assert(be_preview(&old, "rollback", NULL) == 0);
        for (i = 0; i < 2000 && be_poll(&old, i * 0.01, &changed) == OP_NONE; ++i) usleep(2000);
        assert(!strcmp(old.res.title, "Repair OpenDH first") && strstr(old.res.detail, "Repair"));
        remove("/tmp/odh-test-oldbase");
        puts("old base behind a damaged launcher: sent to Repair");
    }
}

/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * Host-side tests for the Installer applet's pure C core.
 * Build and run: make -C opendh_apps/installer test
 * (No X11, no gdh, no car; this is NOT a substitute for simulator conformance.)
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "installer_core.h"

static int failures;
static int checks;

#define CHECK(cond, ...) do { \
    checks++; \
    if (!(cond)) { \
        failures++; \
        fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
        fprintf(stderr, __VA_ARGS__); \
        fputc('\n', stderr); \
    } \
} while (0)

static void test_paths(void)
{
    char buf[INSTALLER_PATH_MAX];
    CHECK(installer_path_absolute("/home/meego/x"), "absolute");
    CHECK(!installer_path_absolute("home/meego/x"), "relative");
    CHECK(!installer_path_absolute(""), "empty");
    CHECK(!installer_path_absolute("/app/x\001y"), "control char");
    CHECK(installer_path_is_media("/media/front_usb/ODH/a.gdhb"), "front usb");
    CHECK(installer_path_is_media("/media"), "media exact");
    CHECK(installer_path_is_media("/mnt/sd/a.gdhb"), "mnt");
    CHECK(installer_path_is_media("/run/media/a.gdhb"), "run media");
    CHECK(installer_path_is_media("/rw_data/media/front_usb/a.gdhb"), "rw_data media");
    CHECK(!installer_path_is_media("/mediafoo/a.gdhb"), "prefix boundary");
    CHECK(installer_path_safe("/home/meego/opendh/gdh/bin/gdh"), "safe gdh");
    CHECK(!installer_path_safe("/home/meego/../etc/passwd"), "dotdot");
    CHECK(!installer_path_safe("/home/./meego"), "dot segment");
    CHECK(installer_gdh_path_valid("/home/meego/opendh/gdh/bin/gdh"), "valid gdh");
    CHECK(installer_gdh_path_valid("/tmp/fake-gdh"), "tmp test gdh");
    CHECK(!installer_gdh_path_valid("/media/front_usb/ODH/gdh"), "media gdh refused");
    CHECK(!installer_gdh_path_valid("/mnt/sd/gdh"), "mnt gdh refused");
    CHECK(!installer_gdh_path_valid("gdh"), "relative gdh refused");
    CHECK(installer_status_path_valid("/home/meego/.gdh/logs/update-status.json"), "status path");
    CHECK(!installer_status_path_valid("/media/front_usb/status.json"), "media status refused");

    installer_default_gdh_path(NULL, buf, sizeof(buf));
    CHECK(!strcmp(buf, INSTALLER_GDH_DEFAULT), "default gdh path: %s", buf);
    installer_default_gdh_path("/tmp/fake", buf, sizeof(buf));
    CHECK(!strcmp(buf, "/tmp/fake"), "override gdh path: %s", buf);
    installer_default_status_path(NULL, buf, sizeof(buf));
    CHECK(!strcmp(buf, INSTALLER_STATUS_DEFAULT), "default status path: %s", buf);
    installer_default_status_path("/tmp/status.json", buf, sizeof(buf));
    CHECK(!strcmp(buf, "/tmp/status.json"), "override status path: %s", buf);
}

static int argv_has_forbidden(const char **argv)
{
    static const char *const bad[] = {
        "--allow-unproven", "--allow-root", "--keys", "--root", "--media", NULL
    };
    int i, j;
    for (i = 0; argv[i]; i++)
        for (j = 0; bad[j]; j++)
            if (strstr(argv[i], bad[j])) return 1;
    return 0;
}

static void test_argv(void)
{
    const char *gdh = "/home/meego/opendh/gdh/bin/gdh";
    const char *bundle = "/media/front_usb/ODH/hello-0.1.0.gdhb";
    const char *argv[11];
    const char *sha = "abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd";

    CHECK(installer_argv_scan(gdh, argv, 8) == 2, "scan argc");
    CHECK(!strcmp(argv[0], gdh) && !strcmp(argv[1], "scan-media") && !argv[2], "scan argv");
    CHECK(!argv_has_forbidden(argv), "scan forbidden flag");

    CHECK(installer_argv_check(gdh, bundle, argv, 8) == 4, "check argc");
    CHECK(!strcmp(argv[0], gdh) && !strcmp(argv[1], "check") && !strcmp(argv[2], bundle) &&
          !strcmp(argv[3], "--keep-selection") && !argv[4], "check argv");
    CHECK(!argv_has_forbidden(argv), "check forbidden flag");

    CHECK(installer_argv_update(gdh, bundle, sha, sha, argv, 11) == 10, "update argc");
    CHECK(!strcmp(argv[0], gdh) && !strcmp(argv[1], "update") &&
          !strcmp(argv[2], "--bundle") && !strcmp(argv[3], bundle) &&
          !strcmp(argv[4], "--yes") && !strcmp(argv[5], "--keep-selection") &&
          !strcmp(argv[6], "--expected-sha256") && !strcmp(argv[7], sha) &&
          !strcmp(argv[8], "--expected-selection") && !strcmp(argv[9], sha) && !argv[10],
          "update argv");
    CHECK(!argv_has_forbidden(argv), "update forbidden flag");

    CHECK(installer_argv_scan("/media/front_usb/gdh", argv, 8) == -1, "media gdh argv");
    CHECK(installer_argv_check(gdh, "relative.gdhb", argv, 8) == -1, "relative bundle");
    CHECK(installer_argv_check(gdh, "--allow-unproven", argv, 8) == -1, "option bundle");
    CHECK(installer_argv_update(gdh, "/media/x\001y", sha, sha, argv, 11) == -1, "control bundle");
    CHECK(installer_argv_update(gdh, bundle, sha, sha, argv, 10) == -1, "small argv buffer");

    CHECK(installer_argv_update(gdh, bundle, "bad", sha, argv, 11) == -1, "invalid digest");
    CHECK(installer_argv_rollback(gdh, sha, argv, 8) == 6, "rollback argc");
    CHECK(!strcmp(argv[0], gdh) && !strcmp(argv[1], "rollback") &&
          !strcmp(argv[2], "--yes") && !strcmp(argv[3], "--at-restart") &&
          !strcmp(argv[4], "--expected-installed") && !strcmp(argv[5], sha) && !argv[6],
          "rollback argv");
    CHECK(installer_argv_rollback(gdh, "", argv, 8) == -1, "rollback without a reviewed set");
    CHECK(!argv_has_forbidden(argv), "rollback forbidden flag");
    CHECK(installer_argv_rollback("/mnt/sd/gdh", sha, argv, 8) == -1, "media gdh rollback");
    CHECK(installer_argv_rollback(gdh, sha, argv, 6) == -1, "small argv buffer rollback");

    CHECK(installer_argv_uninstall(gdh, sha, argv, 8) == 7, "uninstall argc");
    CHECK(!strcmp(argv[0], gdh) && !strcmp(argv[1], "uninstall") &&
          !strcmp(argv[2], "--all") && !strcmp(argv[3], "--yes") &&
          !strcmp(argv[4], "--at-restart") && !strcmp(argv[5], "--expected-installed") &&
          !strcmp(argv[6], sha) && !argv[7],
          "uninstall argv");
    CHECK(installer_argv_uninstall(gdh, "short", argv, 8) == -1, "remove without a reviewed set");
    CHECK(installer_argv_preview(gdh, "remove", argv, 8) == 4 && !strcmp(argv[2], "uninstall") &&
          !strcmp(argv[3], "--all") && !argv[4], "preview remove");
    CHECK(!argv_has_forbidden(argv), "preview forbidden flag");
    CHECK(installer_argv_preview(gdh, "rollback", argv, 8) == 3, "preview rollback");
    CHECK(installer_argv_preview(gdh, "--all", argv, 8) == -1, "preview of anything else");
    CHECK(!argv_has_forbidden(argv), "uninstall forbidden flag");
    CHECK(installer_argv_uninstall("/media/front_usb/gdh", sha, argv, 8) == -1, "media gdh uninstall");
    CHECK(installer_argv_uninstall(gdh, sha, argv, 7) == -1, "small argv buffer uninstall");

    CHECK(installer_argv_recover(gdh, argv, 8) == 3, "recover argc");
    CHECK(!strcmp(argv[0], gdh) && !strcmp(argv[1], "recover") &&
          !strcmp(argv[2], "--at-restart") && !argv[3], "recover argv");
    CHECK(!argv_has_forbidden(argv), "recover forbidden flag");
    CHECK(installer_argv_recover("/mnt/sd/gdh", argv, 8) == -1, "media gdh recover");
    CHECK(installer_argv_recover(gdh, argv, 3) == -1, "small argv buffer recover");
}

static void test_envp(void)
{
    char storage[4096];
    char *envp[16];
    int n, i, has_path = 0, has_home = 0;
    setenv("PATH", "/tmp/test-path", 1);
    setenv("HOME", "/tmp/test-home", 1);
    setenv("LD_LIBRARY_PATH", "/tmp/test-lib", 1);
    setenv("PYTHONPATH", "/media/front_usb/evil", 1);
    setenv("GDH_TRUSTED_KEYS", "/media/front_usb/keys", 1);
    setenv("GDH_FAULT", "verify", 1);
    setenv("GDH_DEBUG", "1", 1);
    setenv("ODH_GDH", "/tmp/override", 1);
    setenv("LANG", "C", 1);
    n = installer_envp_build(envp, 16, storage, sizeof(storage));
    CHECK(n > 0, "envp built (%d)", n);
    for (i = 0; i < n; i++) {
        CHECK(strncmp(envp[i], "PYTHONPATH=", 11) != 0, "PYTHONPATH leaked: %s", envp[i]);
        CHECK(strncmp(envp[i], "GDH_TRUSTED_KEYS=", 17) != 0, "GDH_TRUSTED_KEYS leaked");
        CHECK(strncmp(envp[i], "GDH_FAULT=", 10) != 0, "GDH_FAULT leaked");
        CHECK(strncmp(envp[i], "GDH_DEBUG=", 10) != 0, "GDH_DEBUG leaked");
        CHECK(strncmp(envp[i], "ODH_GDH=", 8) != 0, "ODH_GDH leaked");
        if (!strcmp(envp[i], "PATH=/tmp/test-path")) has_path = 1;
        if (!strcmp(envp[i], "HOME=/tmp/test-home")) has_home = 1;
    }
    CHECK(has_path, "PATH preserved");
    CHECK(has_home, "HOME preserved");
    CHECK(envp[n] == NULL, "envp terminated");
    CHECK(installer_envp_build(envp, 2, storage, sizeof(storage)) == -1, "small max_out");
    CHECK(installer_envp_build(envp, 16, storage, 8) == -1, "small storage");
    unsetenv("PYTHONPATH");
    unsetenv("GDH_TRUSTED_KEYS");
    unsetenv("GDH_FAULT");
    unsetenv("GDH_DEBUG");
    unsetenv("ODH_GDH");
}

static void test_scan(void)
{
    installer_candidate c[INSTALLER_MAX_CANDIDATES];
    int total = -1, n;
    const char *text =
        "/media/front_usb/ODH/hello-0.1.0.gdhb\t4096\n"
        "/media/front_usb/ODH/My Update.gdhb\t1024\n"
        "no *.gdhb bundles found\n"
        "relative.gdhb\t10\n"
        "/media/front_usb/ODH/bad\tnot-a-size\n"
        "/media/front_usb/ODH/neg.gdhb\t-2\n"
        "/media/front_usb/ODH/hello-0.1.0.gdhb\t4096\n";
    n = installer_parse_scan(text, c, INSTALLER_MAX_CANDIDATES, &total);
    CHECK(n == 2, "scan stored %d", n);
    CHECK(total == 2, "scan total %d", total);
    CHECK(!strcmp(c[0].path, "/media/front_usb/ODH/hello-0.1.0.gdhb"), "scan path 0");
    CHECK(c[0].size == 4096, "scan size 0");
    CHECK(!strcmp(c[1].path, "/media/front_usb/ODH/My Update.gdhb"), "scan path 1 with space");
    CHECK(c[1].size == 1024, "scan size 1");

    {
        char six[1024];
        int i;
        six[0] = 0;
        for (i = 0; i < 6; i++) {
            char line[128];
            snprintf(line, sizeof(line), "/media/front_usb/ODH/u%d.gdhb\t%d\n", i, i + 1);
            strncat(six, line, sizeof(six) - strlen(six) - 1);
        }
        n = installer_parse_scan(six, c, INSTALLER_MAX_CANDIDATES, &total);
        CHECK(n == 5, "scan caps at 5 (%d)", n);
        CHECK(total == 6, "scan counts 6 (%d)", total);
        n = installer_parse_scan(six, c, 2, &total);
        CHECK(n == 2 && total == 6, "scan respects max=2 (%d/%d)", n, total);
    }
    n = installer_parse_scan("", c, INSTALLER_MAX_CANDIDATES, &total);
    CHECK(n == 0 && total == 0, "empty scan");
}

static void test_retained(void)
{
    static char out[8192], lines[INSTALLER_RETAIN_LINES][INSTALLER_LINE_MAX];
    installer_retained r;
    size_t used = 0;
    int i, n, named = 0;
    installer_parse_retained(
        "final\tkeep\ta\t1\tAndroid Auto\tinstalled by you\n"
        "final\tremove\tb\t1\tCarPlay\t\n"
        "final\tkeep\tc\t1\tHello\tinstalled by you\n"
        "final\tkeep\td\t1\tProjection support\tshared dependency; required by Android Auto\n"
        "installed-sha256 abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd\n", &r);
    CHECK(r.count == 4 && !r.dropped && strlen(r.installed) == 64, "retained parse %d", r.count);
    n = installer_retained_lines(&r, 120, lines, INSTALLER_RETAIN_LINES);
    CHECK(n == 3, "retained lines %d", n);
    CHECK(!strcmp(lines[0], "Removes: CarPlay"), "removed first: %s", lines[0]);
    CHECK(!strcmp(lines[1], "Stays (installed by you): Android Auto, Hello"), "grouped: %s", lines[1]);
    CHECK(strstr(lines[2], "Projection support") && strstr(lines[2], "shared dependency"),
          "shared: %s", lines[2]);
    for (i = 0; i < 47; i++)
        used += (size_t)snprintf(out + used, sizeof(out) - used,
                                 "final\tkeep\tx%d\t1\tLong name of app %02d\tinstalled by you\n", i, i);
    installer_parse_retained(out, &r);
    n = installer_retained_lines(&r, 60, lines, INSTALLER_RETAIN_LINES);
    CHECK(r.count == 47 && n > 12, "long list %d lines", n);
    for (i = 0; i < n; i++) {
        const char *p = lines[i];
        while ((p = strstr(p, "Long")) != NULL) { named++; p++; }
    }
    CHECK(named == 47, "every component named (%d)", named);
    CHECK(installer_retained_lines(&r, 60, lines, 4) == -1, "a truncated list is not shown");
    installer_parse_retained("final\tteleport\ta\t1\tA\tx\n", &r);
    CHECK(installer_retained_lines(&r, 60, lines, 8) == -1, "unknown action is not dropped");
}

static void test_check_ok(void)
{
    const char *out =
        "bundle hello 0.1.0 (2000-01-01T00:00:00Z), signed by key 0123456789abcdef\n"
        "  component hello 0.1.0: 1 file(s), 0 overlay(s), 0 hook(s)\n"
        "gate: kernel 2.6.37; matched profiles: usa-sop-10.031\n"
        "  READY    hello\n"
        "install component hello 0.1.0\n"
        "  write    file     /home/meego/opendh/apps/hello/hello\n"
        "  enable hook (last) /home/meego/myip.sh\n"
        "backups: factory snapshot (first install) + rollback slot 1\n"
        "selection-sha256 abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd\n"
        "archive-sha256 abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd\n"
        "final\tinstall\thello\t0.1.0\tHello\tchosen now\n"
        "installed-sha256 abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd\n"
        "check OK: no writes were made\n";
    installer_check c;
    installer_parse_check(out, 0, 0, &c);
    CHECK(c.ok == 1 && !strcmp(c.archive_sha256, "abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd"), "checked digest");
    CHECK(c.have_bundle == 1, "have bundle");
    CHECK(!strcmp(c.bundle.id, "hello"), "bundle id: %s", c.bundle.id);
    CHECK(!strcmp(c.bundle.version, "0.1.0"), "bundle version: %s", c.bundle.version);
    CHECK(!strcmp(c.bundle.created, "2000-01-01T00:00:00Z"), "bundle created: %s", c.bundle.created);
    CHECK(!strcmp(c.bundle.key_id, "0123456789abcdef"), "key id: %s", c.bundle.key_id);
    CHECK(strstr(c.gate_line, "matched profiles: usa-sop-10.031") != NULL, "gate line");
    CHECK(c.verdict_count == 1 && !strncmp(c.verdicts[0], "READY", 5), "verdict: %s",
          c.verdict_count ? c.verdicts[0] : "(none)");
    CHECK(c.plan_total == 4, "plan total %d", c.plan_total);
    CHECK(c.plan_count == 4, "plan count %d", c.plan_count);
    CHECK(!strncmp(c.plan[0], "install component ", 18), "plan 0: %s", c.plan[0]);
    CHECK(!strncmp(c.plan[1], "write ", 6), "plan 1: %s", c.plan[1]);
    CHECK(!strncmp(c.plan[2], "enable hook ", 12), "plan 2: %s", c.plan[2]);
    CHECK(!strncmp(c.plan[3], "backups:", 8), "plan 3: %s", c.plan[3]);
    CHECK(c.error[0] == 0, "no error");
}

static void test_check_refused(void)
{
    const char *out =
        "bundle bad 9.9.9 (2000-01-01T00:00:00Z), signed by key fedcba9876543210\n"
        "gate: kernel other; matched profiles: none\n"
        "  UNKNOWN  bad\n"
        "  - no embedded profile matches this unit exactly (unsupported build)\n"
        "  - component bad is UNKNOWN: exact dependency /x is not covered\n"
        "gdh: unsupported or unproven unit: nothing was changed\n";
    installer_check c;
    installer_parse_check(out, 4, 0, &c);
    CHECK(c.ok == 0, "refused not ok");
    CHECK(c.have_bundle == 1, "refused bundle info");
    CHECK(c.reason_count == 2, "reason count %d", c.reason_count);
    CHECK(strstr(c.reasons[0], "no embedded profile") != NULL, "reason 0: %s", c.reasons[0]);
    CHECK(strstr(c.error, "unsupported or unproven") != NULL, "error: %s", c.error);
    CHECK(c.verdict_count == 1 && !strncmp(c.verdicts[0], "UNKNOWN", 7), "verdict");
    CHECK(c.plan_total == 0, "no plan on refusal");
}

static void test_check_errors(void)
{
    installer_check c;
    installer_parse_check("gdh: signature verification failed\n", 3, 0, &c);
    CHECK(c.ok == 0 && c.have_bundle == 0, "bad sig");
    CHECK(strstr(c.error, "signature") != NULL, "bad sig error: %s", c.error);

    installer_parse_check("", 0, 9, &c);
    CHECK(c.ok == 0, "signal not ok");
    CHECK(strstr(c.error, "signal 9") != NULL, "signal error: %s", c.error);

    installer_parse_check("bundle x 1.0 (2000-01-01T00:00:00Z), signed by key abcdef0123456789\n"
                          "check OK: no writes were made\n", 0, 0, &c);
    CHECK(!c.ok && strstr(c.error, "identity"), "missing digest refused");
    installer_parse_check("", 0, 0, &c);
    CHECK(c.ok == 0 && strstr(c.error, "Unexpected") != NULL, "empty output: %s", c.error);

    installer_parse_check(
        "bundle x 1.0 (2000-01-01T00:00:00Z), signed by key abcdef0123456789\n"
        "gate: kernel k; matched profiles: p\n"
        "  READY    x\n"
        "install component x 1.0\n"
        "check OK: no writes were made\n", 2, 0, &c);
    CHECK(c.ok == 0, "nonzero exit overrides check OK");
    CHECK(strstr(c.error, "exit 2") != NULL, "nonzero error: %s", c.error);

    {
        installer_parse_check(
            "bundle x 1.0 (2000-01-01T00:00:00Z), signed by key abcdef0123456789\n"
            "gate: kernel k; matched profiles: none\n"
            "  - r1\n  - r2\n  - r3\n  - r4\n  - r5\n  - r6\n", 4, 0, &c);
        CHECK(c.reason_count == 4, "capped reasons");
        CHECK(c.reasons_more == 2, "more reasons %d", c.reasons_more);
    }
}

static void test_lifecycle(void)
{
    installer_lifecycle lc;

    installer_parse_lifecycle("rolled back to the previous slot\n", 0, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_DONE, "rollback done kind %d", lc.kind);
    CHECK(!strcmp(lc.message, "rolled back to the previous slot"), "rollback done msg: %s", lc.message);

    installer_parse_lifecycle(
        "uninstalled; tracked files were verified against their pre-install records\n",
        0, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_DONE, "uninstall done kind %d", lc.kind);

    installer_parse_lifecycle("nothing is installed; nothing to do\n", 0, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_DONE, "nothing-to-do done kind %d", lc.kind);

    installer_parse_lifecycle(
        "the previous version will be restored at the next start; restart the unit\n",
        0, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_STAGED, "rollback staged kind %d", lc.kind);

    installer_parse_lifecycle("will be removed at the next start; restart the unit\n", 0, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_STAGED, "uninstall staged kind %d", lc.kind);

    installer_parse_lifecycle("gdh: no rollback slot available\n", 2, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_REFUSED, "refused kind %d", lc.kind);
    CHECK(!strcmp(lc.message, "no rollback slot available"), "refused msg: %s", lc.message);

    installer_parse_lifecycle("gdh: nothing is installed (no state.json)\n", 2, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_REFUSED, "refused no state kind %d", lc.kind);

    installer_parse_lifecycle("gdh: internal error: ValueError: boom\n", 1, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_FAILED, "internal error treated as failed %d", lc.kind);

    installer_parse_lifecycle("", 0, 9, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_FAILED, "signaled kind %d", lc.kind);
    CHECK(strstr(lc.message, "signal 9") != NULL, "signaled msg: %s", lc.message);

    installer_parse_lifecycle("", 0, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_FAILED, "empty ok exit kind %d", lc.kind);
    CHECK(strstr(lc.message, "Unexpected") != NULL, "empty ok exit msg: %s", lc.message);

    installer_parse_lifecycle("", 2, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_REFUSED, "refusal with no gdh: line kind %d", lc.kind);
    CHECK(strstr(lc.message, "exit 2") != NULL, "refusal with no gdh: line msg: %s", lc.message);

    /* A gdh: diagnostic line that happens to precede a genuine success line on
     * exit 0 must never be reported as a success - and the real success line
     * is what wins. */
    installer_parse_lifecycle(
        "gdh: note: journal from a prior run was present\n"
        "rolled back to the previous slot\n", 0, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_DONE, "note line does not block real success %d", lc.kind);

    /* A success-looking line is never trusted on a nonzero exit. */
    installer_parse_lifecycle("rolled back to the previous slot\n", 1, 0, &lc);
    CHECK(lc.kind != INSTALLER_LIFECYCLE_DONE, "success line ignored on nonzero exit %d", lc.kind);
}

static void test_recover(void)
{
    installer_lifecycle lc;

    installer_parse_recover("nothing to recover\n", 0, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_DONE, "nothing to recover kind %d", lc.kind);
    CHECK(strstr(lc.message, "Nothing needed repair") != NULL, "nothing to recover msg: %s",
          lc.message);

    installer_parse_recover("recovered from an interrupted transaction (state is consistent)\n",
                            5, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_DONE, "recovered kind %d", lc.kind);
    CHECK(strstr(lc.message, "finished safely") != NULL, "recovered msg: %s", lc.message);

    installer_parse_recover("recovery abandoned after verification failure; "
                            "manual restoration required\n", 3, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_FAILED, "abandoned kind %d", lc.kind);
    CHECK(strstr(lc.message, "manual recovery") != NULL, "abandoned msg: %s", lc.message);

    /* The abandoned line has no "gdh: " prefix; a line that happens to have one
     * must not be mistaken for it (exact match only). */
    installer_parse_recover("gdh: recovery abandoned after verification failure; "
                            "manual restoration required\n", 3, 0, &lc);
    CHECK(lc.kind != INSTALLER_LIFECYCLE_DONE, "prefixed abandoned line not a success %d", lc.kind);

    installer_parse_recover("", 0, 9, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_FAILED, "recover signaled kind %d", lc.kind);
    CHECK(strstr(lc.message, "signal 9") != NULL, "recover signaled msg: %s", lc.message);

    installer_parse_recover("", 1, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_FAILED, "recover unexpected exit kind %d", lc.kind);
    CHECK(strstr(lc.message, "exit 1") != NULL, "recover unexpected exit msg: %s", lc.message);

    /* Exit code and line must agree; a mismatched pair is never trusted. */
    installer_parse_recover("nothing to recover\n", 5, 0, &lc);
    CHECK(lc.kind != INSTALLER_LIFECYCLE_DONE, "mismatched exit/line not trusted %d", lc.kind);

    /* --at-restart while mounted: gdh stages the repair for the next start
     * instead of refusing outright (same shape as
     * rollback/uninstall's STAGED outcome). */
    installer_parse_recover("the interrupted transaction will be finished or undone at the next "
                            "start; restart the unit\n", 0, 0, &lc);
    CHECK(lc.kind == INSTALLER_LIFECYCLE_STAGED, "staged repair kind %d", lc.kind);
    CHECK(strstr(lc.message, "Restart the unit") != NULL, "staged repair msg: %s", lc.message);

    installer_parse_recover("the interrupted transaction will be finished or undone at the next "
                            "start; restart the unit\n", 2, 0, &lc);
    CHECK(lc.kind != INSTALLER_LIFECYCLE_STAGED, "staged line at the wrong exit code not trusted %d",
          lc.kind);
}

static void test_status(void)
{
    installer_status st;
    const char *installed =
        "{\n"
        " \"action\": \"You can remove the drive.\",\n"
        " \"bundle\": \"hello\",\n"
        " \"done\": true,\n"
        " \"message\": \"The update is installed.\",\n"
        " \"ok\": true,\n"
        " \"percent\": 100,\n"
        " \"phase\": \"installed\",\n"
        " \"safe_to_remove\": true,\n"
        " \"title\": \"Update installed\",\n"
        " \"version\": \"0.2.0\"\n"
        "}\n";
    CHECK(installer_parse_status(installed, &st) == 1, "installed JSON parsed");
    CHECK(st.valid == 1, "valid");
    {
        installer_status other;
        CHECK(installer_parse_status("{\"writer_pid\":4321,\"phase\":\"installed\",\"done\":false}", &other),
              "writer progress");
        CHECK(other.writer_pid == 4321 && installer_status_result(&other) == INSTALLER_RESULT_NONE,
              "a phase without a successful terminal result cannot verify the writer");
    }
    CHECK(!strcmp(st.phase, "installed"), "phase");
    CHECK(!strcmp(st.title, "Update installed"), "title");
    CHECK(!strcmp(st.message, "The update is installed."), "message");
    CHECK(!strcmp(st.action, "You can remove the drive."), "action");
    CHECK(!strcmp(st.bundle, "hello") && !strcmp(st.version, "0.2.0"), "bundle/version");
    CHECK(st.percent == 100 && st.done == 1 && st.ok == 1 && st.safe_to_remove == 1, "flags");
    CHECK(st.have_pending == 0, "pending absent");
    CHECK(installer_status_result(&st) == INSTALLER_RESULT_INSTALLED, "result installed");
    CHECK(installer_phase_in_progress(st.phase) == 0, "installed terminal");
    CHECK(strlen(installer_phase_label(st.phase)) > 0, "label");

    CHECK(installer_parse_status(
        "{\"phase\":\"restart-needed\",\"percent\":100,\"done\":true,\"ok\":true,\"pending\":true}",
        &st) == 1, "restart-needed parse");
    CHECK(st.pending == 1 && st.have_pending == 1, "pending true");
    CHECK(installer_status_result(&st) == INSTALLER_RESULT_RESTART_FINISH, "restart finish");

    CHECK(installer_parse_status(
        "{\"phase\":\"restart-to-install\",\"percent\":50,\"done\":true,\"ok\":true,"
        "\"safe_to_remove\":true}", &st) == 1, "restart-to-install parse");
    CHECK(installer_status_result(&st) == INSTALLER_RESULT_RESTART_INSTALL, "restart install");

    CHECK(installer_parse_status("{\"phase\":\"up-to-date\",\"done\":true,\"ok\":true}", &st) == 1,
          "up-to-date parse");
    CHECK(installer_status_result(&st) == INSTALLER_RESULT_UP_TO_DATE, "up-to-date result");

    CHECK(installer_parse_status(
        "{\"phase\":\"failed\",\"done\":true,\"ok\":false,\"safe_to_remove\":true,"
        "\"reason\":\"health-failed\",\"title\":\"The update \\\"did not\\\" work\","
        "\"message\":\"Bad \\\\ path\",\"action\":\"Report it.\",\"detail\":\"x\"}", &st) == 1,
        "failed parse");
    CHECK(st.ok == 0 && st.done == 1, "failed flags");
    CHECK(!strcmp(st.title, "The update \"did not\" work"), "unescaped title: %s", st.title);
    CHECK(!strcmp(st.message, "Bad \\ path"), "unescaped backslash: %s", st.message);
    CHECK(installer_status_result(&st) == INSTALLER_RESULT_FAILED, "failed result");

    CHECK(installer_parse_status(
        "{\"nested\":{\"phase\":\"installed\"},\"arr\":[1,2,\"x\"],"
        "\"phase\":\"copying\",\"percent\":45,\"done\":false,\"ok\":null,\"safe_to_remove\":true}",
        &st) == 1, "nested/unknown parse");
    CHECK(!strcmp(st.phase, "copying") && st.percent == 45 && st.done == 0 && st.ok == -1,
          "in-progress fields");
    CHECK(st.safe_to_remove == 1, "safe to remove");
    CHECK(installer_status_result(&st) == INSTALLER_RESULT_NONE, "in-progress result");
    CHECK(installer_phase_in_progress(st.phase) == 1, "in progress");
    CHECK(st.detail[0] == 0, "detail empty");

    CHECK(installer_parse_status("{\"phase\":\"copying\",\"percent\":150}", &st) == 1, "clamp high");
    CHECK(st.percent == 100, "percent high %d", st.percent);
    CHECK(installer_parse_status("{\"phase\":\"copying\",\"percent\":-5}", &st) == 1, "clamp low");
    CHECK(st.percent == 0, "percent low %d", st.percent);

    CHECK(installer_parse_status("{\"phase\":\"installed\"", &st) == 0, "truncated JSON");
    CHECK(st.valid == 0, "invalid valid flag");
    CHECK(installer_parse_status("[]", &st) == 0, "non-object JSON");
    CHECK(installer_parse_status("", &st) == 0, "empty JSON");
    CHECK(installer_status_result(NULL) == INSTALLER_RESULT_NONE, "NULL result");

    {
        char s[64];
        int v = 0;
        CHECK(installer_json_get_string(installed, "phase", s, sizeof(s)) == 1 &&
              !strcmp(s, "installed"), "json string");
        CHECK(installer_json_get_int(installed, "percent", &v) == 1 && v == 100, "json int");
        CHECK(installer_json_get_bool(installed, "done", &v) == 1 && v == 1, "json bool");
        CHECK(installer_json_get_bool(installed, "ok", &v) == 1 && v == 1, "json bool ok");
        CHECK(installer_json_get_string(installed, "missing", s, sizeof(s)) == 0,
              "json missing");
        CHECK(installer_json_get_int(installed, "done", &v) == 0, "json wrong type");
        CHECK(installer_json_get_bool("{\"ok\":null}", "ok", &v) == 0, "json null bool");
    }
}

static void test_status_file(void)
{
    char path[] = "/tmp/odh-installer-core-status-XXXXXX";
    char buf[256];
    int fd = mkstemp(path);
    int exists = -1;
    const char *body = "{\"phase\":\"installed\"}\n";
    CHECK(fd >= 0, "mkstemp");
    if (fd < 0) return;
    CHECK(write(fd, body, strlen(body)) == (ssize_t)strlen(body), "write temp status");
    close(fd);
    CHECK(installer_read_status_file(path, buf, sizeof(buf), &exists) == 1, "read status");
    CHECK(exists == 1 && !strcmp(buf, body), "status contents: %s", buf);
    unlink(path);
    CHECK(installer_read_status_file(path, buf, sizeof(buf), &exists) == 0, "absent status");
    CHECK(exists == 0, "absent exists flag");
    CHECK(installer_read_status_file(path, buf, 4, &exists) == 0, "small buffer absent");
}

static void test_wrap(void)
{
    char lines[8][INSTALLER_LINE_MAX];
    int n, i;
    n = installer_wrap_text("one two three four five", 10, lines, 8);
    CHECK(n >= 2, "wrapped lines %d", n);
    for (i = 0; i < n && i < 8; i++) {
        CHECK(strlen(lines[i]) <= 10, "line %d too long: %s", i, lines[i]);
        CHECK(strstr(lines[i], "one") != NULL || strstr(lines[i], "two") != NULL ||
              strstr(lines[i], "three") != NULL || strstr(lines[i], "four") != NULL ||
              strstr(lines[i], "five") != NULL, "word lost: %s", lines[i]);
    }
    n = installer_wrap_text("abcdefghijklmnopqrstuvwxyz", 8, lines, 8);
    CHECK(n == 4, "long word split into %d", n);
    for (i = 0; i < n && i < 8; i++) CHECK(strlen(lines[i]) <= 8, "long word line %d", i);
    n = installer_wrap_text("a\n\nb", 20, lines, 8);
    CHECK(n == 3 && !strcmp(lines[0], "a") && !strcmp(lines[1], "") &&
          !strcmp(lines[2], "b"), "explicit newlines (%d)", n);
    n = installer_wrap_text("one two three four five six seven eight", 8, lines, 2);
    CHECK(n > 2, "truncation returns total (%d)", n);
    {
        char out[32];
        installer_fit_text("short", out, sizeof(out), 20);
        CHECK(!strcmp(out, "short"), "fit short: %s", out);
        installer_fit_text("this is a much longer name", out, sizeof(out), 12);
        CHECK(!strcmp(out, "this is a..."), "fit long: %s", out);
        CHECK(strlen(out) == 12, "fit length %d", (int)strlen(out));
        installer_fit_text("abcdef", out, 5, 4);
        CHECK(!strcmp(out, "abcd"), "fit tiny: %s", out);
    }
    CHECK(!strcmp(installer_basename("/media/front_usb/ODH/x.gdhb"), "x.gdhb"), "basename");
    CHECK(!strcmp(installer_basename("plain"), "plain"), "basename plain");
}

static void test_phases(void)
{
    static const char *const phases[] = {
        "starting", "finding", "copying", "verifying", "checking", "installing",
        "checking-health", "installed", "up-to-date", "restart-needed",
        "restart-to-install", "failed", NULL
    };
    int i;
    for (i = 0; phases[i]; i++) {
        CHECK(installer_phase_label(phases[i]) != NULL && installer_phase_label(phases[i])[0],
              "label %s", phases[i]);
        CHECK(installer_phase_detail(phases[i]) != NULL && installer_phase_detail(phases[i])[0],
              "detail %s", phases[i]);
    }
    CHECK(installer_phase_in_progress("copying") == 1, "copying in progress");
    CHECK(installer_phase_in_progress("restart-to-install") == 0, "restart terminal");
    CHECK(!strcmp(installer_phase_label("unknown-phase"), "Working..."), "unknown label");
}

/* A base installation older than the applet: the repair tool still works. */
static void test_legacy_engine(void)
{
    const char *argv[12], *digest =
        "0000000000000000000000000000000000000000000000000000000000000000";
    char dir[] = "/tmp/odh-legacyXXXXXX", path[256], gdh[256];
    static installer_retained r;
    FILE *f;
    CHECK(mkdtemp(dir) != NULL, "temp dir");
    snprintf(path, sizeof(path), "%s/gdh", dir);
    CHECK(mkdir(path, 0700) == 0, "package dir");
    snprintf(path, sizeof(path), "%s/gdh/__init__.py", dir);
    snprintf(gdh, sizeof(gdh), "%s/bin/gdh", dir);
    f = fopen(path, "w");
    fputs("VERSION = \"0.3.6\"\n", f);
    fclose(f);
    CHECK(installer_engine_legacy(gdh) == 1, "0.3.6 is legacy");
    f = fopen(path, "w");
    fputs("VERSION = \"0.3.7\"\n", f);
    fclose(f);
    CHECK(installer_engine_legacy(gdh) == 0, "0.3.7 is not");
    installer_set_legacy(1);
    CHECK(installer_argv_rollback(gdh, digest, argv, 8) == 4, "legacy rollback");
    CHECK(installer_argv_uninstall(gdh, digest, argv, 8) == 5 && !argv[5], "legacy uninstall");
    installer_set_legacy(0);
    CHECK(installer_argv_rollback(gdh, digest, argv, 8) == 6, "current rollback");
    installer_legacy_retained(&r);
    CHECK(r.count == 1 && r.installed[0], "legacy list");
    {
        static char note[INSTALLER_RETAIN_LINES][INSTALLER_LINE_MAX];
        int got = installer_retained_lines(&r, 88, note, INSTALLER_RETAIN_LINES);
        CHECK(got > 0 && !strstr(note[0], "Stays:") && strstr(note[0], "cannot list"),
              "a legacy list claims nothing stays");
    }
    remove(path);
    snprintf(path, sizeof(path), "%s/gdh", dir);
    rmdir(path);
    rmdir(dir);
}

static void test_resume_request(void)
{
    char dir[] = "/tmp/resumeXXXXXX", path[256], other[256];
    struct stat st;
    CHECK(mkdtemp(dir) != NULL, "resume request");
    snprintf(path, sizeof(path), "%s/resume_request", dir);
    snprintf(other, sizeof(other), "%s/other", dir);
    CHECK(installer_request_resume(path) == 0, "resume request");
    CHECK(lstat(path, &st) == 0 && S_ISREG(st.st_mode), "resume request");
    CHECK(installer_request_resume(path) == 0, "resume request");          /* asking twice is fine */
    CHECK(unlink(path) == 0 && symlink(other, path) == 0, "resume request");
    CHECK(installer_request_resume(path) == 0, "resume request");          /* a link is replaced */
    CHECK(lstat(path, &st) == 0 && S_ISREG(st.st_mode) && lstat(other, &st) != 0, "resume request");
    CHECK(installer_request_resume("relative") != 0, "resume request");
    CHECK(installer_request_resume("/nonexistent/dir/x") != 0, "resume request");
    unlink(path);
    rmdir(dir);
}

int main(void)
{
    test_resume_request();
    test_legacy_engine();
    test_paths();
    test_argv();
    test_envp();
    test_scan();
    test_retained();
    test_check_ok();
    test_check_refused();
    test_check_errors();
    test_lifecycle();
    test_recover();
    test_status();
    test_status_file();
    test_wrap();
    test_phases();
    printf("test_core: %d checks, %d failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}

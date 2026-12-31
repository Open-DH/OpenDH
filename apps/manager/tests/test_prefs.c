/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Host tests of "Review desktop choices": the parser, the digest and the rules. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "prefs.h"

static int checks, failed;
#define CHECK(x) do { checks++; if (!(x)) { failed++; \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

#define ABC "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
#define PKG "/media/u/OpenDH/package.gdhb"
#define APP(id, status, extra) "app\tid=" id "\tstatus=" status "\tname=" id extra "\n"
#define NEW "\tavailable=1.1.0\tpackage=" PKG "\tcompatible=yes\tsize_kib=10"

static mg_catalog cat;
static pf_hint hint;
static pf_choice choice;
static char why[MG_TEXT];

static int parse(const char *text) { return pf_parse(text, strlen(text), &hint); }

static void test_parse(void)
{
    CHECK(parse("{\"format\":\"opendh-selection/1\",\"bundle_sha256\":\"" ABC
                "\",\"requested\":[\"field-notes\"]}\n") == 0);
    CHECK(hint.count == 1 && !strcmp(hint.id[0], "field-notes") && !strcmp(hint.digest, ABC));
    CHECK(parse(" { \"requested\" : [ \"a\" , \"b\" ] , \"bundle_sha256\" : \"" ABC
                "\" , \"format\" : \"opendh-selection/1\" } ") == 0 && hint.count == 2);
#define H "{\"format\":\"opendh-selection/1\",\"bundle_sha256\":\"" ABC "\","
    CHECK(parse("") != 0);
    CHECK(parse("{}") != 0);
    CHECK(parse(H "\"requested\":[]}") != 0);
    CHECK(parse(H "\"requested\":[\"a\",\"a\"]}") != 0);
    CHECK(parse(H "\"requested\":[\"../a\"]}") != 0);
    CHECK(parse(H "\"requested\":[\"-a\"]}") != 0);
    CHECK(parse(H "\"requested\":[\"a\",]}") != 0);
    CHECK(parse(H "\"requested\":[\"a\\u0062\"]}") != 0);
    CHECK(parse(H "\"requested\":[\"a\"],\"confirm\":\"yes\"}") != 0);
    CHECK(parse(H "\"requested\":[\"a\"],\"requested\":[\"b\"]}") != 0);
    CHECK(parse(H "\"requested\":[\"a\"]} {}") != 0);
    CHECK(parse("{\"format\":\"opendh-selection/2\",\"bundle_sha256\":\"" ABC
                "\",\"requested\":[\"a\"]}") != 0);
    CHECK(parse("{\"format\":\"opendh-selection/1\",\"bundle_sha256\":\"AB\",\"requested\":[\"a\"]}") != 0);
    {
        static char big[PF_MAX_BYTES + 64];
        memset(big, ' ', sizeof(big));
        memcpy(big, H "\"requested\":[\"a\"]}", strlen(H "\"requested\":[\"a\"]}"));
        CHECK(pf_parse(big, PF_MAX_BYTES, &hint) == 0);
        CHECK(pf_parse(big, PF_MAX_BYTES + 1, &hint) != 0);
    }
}

static void put(const char *path, const char *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    CHECK(fwrite(data, 1, n, f) == n);
    fclose(f);
}

static void test_files(void)
{
    char dir[] = "/tmp/odh-prefs-XXXXXX", pkg[128], side[128], other[128], got[65];
    static char million[1000000];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(pkg, sizeof(pkg), "%s/package.gdhb", dir);
    snprintf(side, sizeof(side), "%s/" PF_NAME, dir);
    snprintf(other, sizeof(other), "%s/other", dir);
    put(pkg, "abc", 3);
    CHECK(pf_digest(pkg, got) == 0 && !strcmp(got, ABC));
    put(pkg, "", 0);
    CHECK(pf_digest(pkg, got) == 0 &&
          !strcmp(got, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    memset(million, 'a', sizeof(million));
    put(pkg, million, sizeof(million));
    CHECK(pf_digest(pkg, got) == 0 &&
          !strcmp(got, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    CHECK(!pf_present(pkg) && pf_load(pkg, &hint) != 0);
    {
        static const char one[] = "{\"format\":\"opendh-selection/1\",\"bundle_sha256\":\""
                                  ABC "\",\"requested\":[\"a\"]}";
        put(other, one, sizeof(one) - 1);
    }
    CHECK(symlink(other, side) == 0);
    CHECK(pf_present(pkg) && pf_load(pkg, &hint) != 0);      /* never through a link */
    CHECK(unlink(side) == 0 && mkfifo(side, 0600) == 0);
    CHECK(pf_load(pkg, &hint) != 0);                          /* and never blocks */
    CHECK(unlink(side) == 0 && rename(other, side) == 0);
    CHECK(pf_load(pkg, &hint) == 0 && hint.count == 1);
    unlink(side);
    unlink(pkg);
    rmdir(dir);
}

static int load(const char *state, const char *apps)
{
    static char text[16384];
    snprintf(text, sizeof(text),
             "catalog\tv=1\tgdh=0.3.0\nunit\tmounted=no\tfree_kib=100000\n"
             "state\t%s\npackage\tpath=" PKG "\tstatus=ok\tsha256=" ABC "\n%send\n", state, apps);
    return mg_parse_catalog(text, &cat);
}

static const char APPS[] =
    APP("base", "available", NEW)
    APP("needs", "available", NEW "\trequires=base:")
    APP("car", "update", "\tinstalled=1.0.0" NEW)
    APP("same", "installed", "\tinstalled=1.1.0" NEW)
    APP("newer", "older", "\tinstalled=2.0.0" NEW)
    APP("gone", "installed", "\tinstalled=1.0.0")
    APP("elsewhere", "available", "\tavailable=1.0.0\tpackage=/media/u/b.gdhb\tcompatible=yes")
    APP("wrongcar", "available", "\tavailable=1.0.0\tpackage=" PKG "\tcompatible=no")
    APP("enemy", "available", NEW "\tconflicts=same");

static int select_ids(const char *a, const char *b)
{
    memset(&hint, 0, sizeof(hint));
    strcpy(hint.digest, ABC);
    strcpy(hint.id[hint.count++], a);
    if (b) strcpy(hint.id[hint.count++], b);
    return pf_select(&cat, PKG, ABC, &hint, &choice, why, sizeof(why));
}

static int ticked(const char *id)
{
    int i = mg_find(&cat, id);
    return i >= 0 && choice.picked[i];
}

static void test_select(void)
{
    CHECK(load("installed=yes", APP("devtool", "available", NEW "\tcategory=dev")
                                APP("hidden", "available", NEW "\tcategory=hidden")));
    CHECK(select_ids("devtool", NULL) != 0 && select_ids("hidden", NULL) != 0);
    CHECK(load("installed=yes", APPS));
    CHECK(select_ids("base", "car") == 0 && choice.chosen == 2 && ticked("base") && ticked("car"));
    cat.pkgs[0].sha256[0] = '0';
    CHECK(select_ids("base", NULL) != 0);
    cat.pkgs[0].sha256[0] = ABC[0];
    CHECK(!ticked("needs") && !ticked("same"));
    CHECK(select_ids("same", "car") == 0 && choice.chosen == 1 && choice.current == 1);
    CHECK(select_ids("needs", "base") == 0 && choice.chosen == 2);
    CHECK(select_ids("needs", NULL) != 0 && strstr(why, "did not choose"));   /* never adds */
    CHECK(select_ids("same", NULL) != 0 && strstr(why, "already installed"));
    CHECK(select_ids("newer", NULL) != 0 && strstr(why, "newer"));
    CHECK(select_ids("gone", NULL) != 0);
    CHECK(select_ids("elsewhere", NULL) != 0);
    CHECK(select_ids("wrongcar", NULL) != 0 && strstr(why, "cannot be installed"));
    CHECK(select_ids("enemy", NULL) != 0 && strstr(why, "together"));
    CHECK(select_ids("unknown", "base") != 0);                /* one bad id refuses all */
    CHECK(select_ids("base", NULL) == 0);
    hint.digest[0] = hint.digest[0] == '0' ? '1' : '0';
    CHECK(pf_select(&cat, PKG, ABC, &hint, &choice, why, sizeof(why)) != 0);
    hint.digest[0] = ABC[0];
    CHECK(pf_select(&cat, "/media/u/b.gdhb", ABC, &hint, &choice, why, sizeof(why)) != 0);
    CHECK(load("installed=yes\tstaged=uninstall", APPS) && select_ids("base", NULL) != 0);
    CHECK(load("installed=yes\tinterrupted=update", APPS) && select_ids("base", NULL) != 0);
}

int main(void)
{
    test_parse();
    test_files();
    test_select();
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}

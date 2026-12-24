/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Offline tests for cluster_nav.c (v5: times are doubles). Build with -DCN_TEST (output hooks, no socket).
 *   test_cluster_nav VECTORS.txt FAKE_MONITOR_METRES_FILE
 * 1. Core vs the reference-model vectors (gen_vectors.py), line by line.
 * 2. Parser robustness, output guard.
 * 3. Threaded layer: arbitration through a fake dbus-monitor, crash marker, session end,
 *    stop, queue overflow without blocking the caller, rate cap, subtype filter.
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define _BSD_SOURCE
#include "cluster_nav.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern int (*cn_test_can_hook)(unsigned id, const uint8_t *d);
extern int (*cn_test_tp_hook)(const uint8_t *d, int len);
extern void cluster_nav_test_bus(unsigned id, const uint8_t d[8]);
extern int cluster_nav_test_moves(void);

static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void hex(const uint8_t *d, int n, char *out)
{
    int i;
    for (i = 0; i < n; i++) sprintf(out + 2 * i, "%02X", d[i]);
    out[2 * n] = 0;
}

static void fmt_outs(const cn_outs_t *o, char *buf, size_t cap)
{
    int i;
    size_t n = 0;
    buf[0] = 0;
    for (i = 0; i < o->n; i++) {
        char h[2 * CN_FRAME_MAX + 1];
        hex(o->f[i].data, o->f[i].len, h);
        if (o->f[i].kind == CN_CAN) n += snprintf(buf + n, cap - n, "O can %03X %s\n", o->f[i].id, h);
        else n += snprintf(buf + n, cap - n, "O tp %s\n", h);
    }
}

static void test_vectors(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[4096], want[8192], got[8192], name[128] = "";
    cn_adapter_t a;
    cn_outs_t o;
    int have_step = 0, nd = 0, ne = 0, nf = 0, steps = 0;
    size_t wn = 0;
    if (!f) { CHECK(0, "cannot open %s", path); return; }
    want[0] = 0;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = 0;
        if (line[0] == 'U' && line[1] == ' ') {          /* units for the lines that follow */
            cluster_nav_set_metric(atoi(line + 2));
        } else if (line[0] == 'D' && line[1] == ' ') {
            long m, whole, ew;
            int unit, tenths, eu, et;
            sscanf(line + 2, "%ld %d %ld %d", &m, &eu, &ew, &et);
            cn_format_distance(m, &unit, &whole, &tenths);
            CHECK(unit == eu && whole == ew && tenths == et, "%s -> %d %ld %d", line, unit, whole, tenths);
            nd++;
        } else if (line[0] == 'E' && line[1] == ' ') {
            long man, m;
            char exp[32], h[17];
            uint8_t fr[8];
            sscanf(line + 2, "%ld %ld %31s", &man, &m, exp);
            if (cn_encode_115(man, m, fr)) { hex(fr, 8, h); CHECK(!strcmp(h, exp), "%s -> %s", line, h); }
            else CHECK(!strcmp(exp, "-"), "%s -> unmapped", line);
            ne++;
        } else if (line[0] == 'F' && line[1] == ' ') {
            long dm, eta;
            char exp[32], h[17];
            uint8_t fr[8];
            sscanf(line + 2, "%ld %ld %31s", &dm, &eta, exp);
            cn_encode_506(dm, eta, fr);
            hex(fr, 8, h);
            CHECK(!strcmp(h, exp), "%s -> %s", line, h);
            nf++;
        } else if (!strncmp(line, "SEQ ", 4)) {
            strncpy(name, line + 4, sizeof(name) - 1);
            name[sizeof(name) - 1] = 0;
            cn_adapter_init(&a);
            have_step = 0;
        } else if (line[0] == 'M' || line[0] == 'A' || line[0] == 'X' || line[0] == 'T' || line[0] == 'B'
                   || line[0] == 'P' || line[0] == 'H' || line[0] == 'W') {
            o.n = 0;
            if (line[0] == 'P') {
                double now;
                char h[2 * CN_FRAME_MAX + 1];
                uint8_t d[CN_FRAME_MAX];
                int j, n;
                sscanf(line + 2, "%lf %144s", &now, h);
                n = (int)strlen(h) / 2;
                for (j = 0; j < n; j++) sscanf(h + 2 * j, "%2hhx", &d[j]);
                cn_tp_call(&a, d, n, now, &o);
            } else if (line[0] == 'T') {
                cn_tick(&a, strtod(line + 2, NULL), &o);
            } else if (line[0] == 'B') {
                double now;
                unsigned id, j;
                char h[32];
                uint8_t d[8];
                sscanf(line + 2, "%lf %x %31s", &now, &id, h);
                for (j = 0; j < 8; j++) sscanf(h + 2 * j, "%2hhx", &d[j]);
                cn_bus_frame(&a, id, d, now, &o);
            } else if (line[0] == 'M') {
                double now = strtod(line + 2, NULL);
                const char *js = strchr(line + 2, ' ') + 1;
                cn_msg_t m;
                CHECK(cn_parse(js, strlen(js), &m) == 0, "%s: parse %s", name, js);
                cn_update(&a, &m, now, now, &o);
            } else if (line[0] == 'W') {        /* v5.2: steady clock and wall clock apart */
                char *e;
                double now = strtod(line + 2, &e), wall = strtod(e, &e);
                const char *js = e + 1;
                cn_msg_t m;
                CHECK(cn_parse(js, strlen(js), &m) == 0, "%s: parse %s", name, js);
                cn_update(&a, &m, now, wall, &o);
            } else if (line[0] == 'H') {        /* v5.2: heading reported by the shim */
                char *e;
                double now = strtod(line + 2, &e);
                cn_factory_heading(&a, (int)strtol(e, NULL, 10), now);
            } else if (line[0] == 'A') {
                cn_set_factory_active(&a, atoi(line + 2), &o);
            } else {
                cn_disconnect(&a, &o);
            }
            fmt_outs(&o, got, sizeof(got));
            want[0] = 0;
            wn = 0;
            have_step = 1;
            steps++;
        } else if (line[0] == 'O' && have_step) {
            wn += snprintf(want + wn, sizeof(want) - wn, "%s\n", line);
        } else if (line[0] == 'N' && have_step) {
            CHECK(!strcmp(want, got), "%s step %d:\nwant:\n%sgot:\n%s", name, steps, want, got);
            have_step = 0;
        }
    }
    fclose(f);
    printf("vectors: %d distance, %d 0x115, %d 0x506, %d sequence steps\n", nd, ne, nf, steps);
    CHECK(nd > 500 && ne > 2000 && nf > 5 && steps > 300, "too few vectors");
}

static void test_parser(void)
{
    cn_msg_t m;
    static const char *bad[] = {"", "{", "[1]", "{\"NaviStatus\":}", "{\"NaviStatus\":1,}", "{\"a\":\"unterminated}",
                                "{\"NaviRoadName\":\"x\\q\"}", "{\"x\":{\"y\":[1,2}", "{\"NaviStatus\":1} trailing",
                                "{\"NaviStatus\" 1}", "{\"NaviRoadName\":\"\\u12\"}"};
    unsigned i;
    char big[3000];
    for (i = 0; i < sizeof(bad) / sizeof(*bad); i++) CHECK(cn_parse(bad[i], strlen(bad[i]), &m) == -1, "accepted %s", bad[i]);
    static const char nested[] = "{\"NaviStatus\":1,\"x\":{\"y\":[1,{\"z\":\"}\"}]},\"NaviRemainDistance\":-5}\0\0";
    static const char esc[] = "{\"NaviRoadName\":\"a\\\"b\\\\c\\u00e9\"}";
    CHECK(cn_parse(nested, sizeof(nested) - 1, &m) == 0
          && m.has_status && m.status == 1 && m.has_remain && m.remain == -5, "nested skip / trailing NULs");
    CHECK(cn_parse("{\"NaviStatus\":\"1\",\"NaviRoadName\":7}", strlen("{\"NaviStatus\":\"1\",\"NaviRoadName\":7}"), &m) == 0 && !m.has_status && !m.has_road,
          "wrong value types ignored");
    CHECK(cn_parse(esc, sizeof(esc) - 1, &m) == 0 && m.road_len == 6 && m.road[1] == '"' && m.road[3] == '\\'
          && m.road[4] == 'c' && m.road[5] == 0xE9, "escapes");
    CHECK(cn_parse("{\"NaviRoadName\":\"\xff\xfe\"}", strlen("{\"NaviRoadName\":\"\xff\xfe\"}"), &m) == 0 && m.road_len == 2 && m.road[0] == 0xFFFD,
          "invalid UTF-8 -> U+FFFD");
    memcpy(big, "{\"NaviRoadName\":\"", 17);
    memset(big + 17, 'x', 2900);
    memcpy(big + 2917, "\"}", 3);
    CHECK(cn_parse(big, strlen(big), &m) == 0 && m.road_len == CN_TEXT_MAX, "long string capped");
    {
        static const char dup[] = "{\"NaviRoadName\":\"Oak\",\"NaviRoadName\":\"Turn left\",\"NaviRemainDistance\":5,"
                                  "\"NaviRemainDistance\":9,\"NaviDestinationName\":\"W\",\"NaviDestinationName\":\"X\"}";
        CHECK(cn_parse(dup, sizeof(dup) - 1, &m) == 0 && m.road_len == 3 && m.road[0] == 'O' && m.remain == 5
              && m.dest_len == 1 && m.dest[0] == 'W', "repeated keys keep the first value");
    }
    printf("parser: malformed rejected, nested/escapes/UTF-8/caps handled\n");
}

static void test_guard(void)
{
    cn_out_t f;
    static const struct { unsigned id; const char *hex; int ok; } can[] = {
        {0x115, "0D00000C00002072", 1}, {0x115, "46000024000020A5", 1}, {0x115, "08000000000A00F0", 1},
        {0x115, "41000000000020A0", 1}, {0x115, "0D00000600002072", 0}, {0x115, "0D01000C00002072", 0},
        /* v4: the sweep-proven pairs pass, the same codes with another angle do not */
        {0x115, "0D00000000003040", 1}, {0x115, "0D00002A00003040", 1}, {0x115, "1900000C012C3020", 1},
        {0x115, "2C00000C012C3020", 1}, {0x115, "0300000C00283010", 1}, {0x115, "5100000C000020A6", 1},
        {0x115, "5200002A000020A6", 1}, {0x115, "9000000C000020A5", 1}, {0x115, "9100002A000020A5", 1},
        {0x115, "7000000C000020A5", 1}, {0x115, "7100000C000020A5", 1}, {0x115, "7200000C000020A5", 1},
        {0x115, "1900002400003040", 0}, {0x115, "0300000000003040", 0}, {0x115, "0D00001800003040", 0},
        {0x115, "4100000C000020A0", 0}, {0x115, "5400000C000020A5", 0}, {0x115, "1F00000C00003040", 1}, {0x115, "1F00002400003040", 0}, {0x115, "4800000C000020A5", 1},
        {0x115, "48000000000020A5", 0}, {0x115, "4900000C000020A5", 0},
        {0x115, "0900000C00003040", 0},
        {0x115, "0D00000C00004072", 0}, {0x506, "2011210200050500", 1}, {0x506, "FFFFFF02FFFF0F00", 1},
        {0x506, "2011210200050501", 0}, {0x123, "000000C0FFFF0F64", 1}, {0x123, "000000C0FFFF0F45", 1},
        {0x123, "000000C0FFFF0F00", 1}, {0x123, "000000C0FFFF0FFF", 1}, {0x123, "000000C0FFFF0F65", 0},
        {0x123, "000000C1FFFF0F45", 0}, {0x123, "010000C0FFFF0F45", 0},
        {0x197, "0000000000000000", 0}, {0x1E5, "FFF01F0F030F9928", 0}};
    unsigned i, j;
    for (i = 0; i < sizeof(can) / sizeof(*can); i++) {
        f.kind = CN_CAN; f.id = can[i].id; f.len = 8; f.key = 0;
        for (j = 0; j < 8; j++) sscanf(can[i].hex + 2 * j, "%2hhx", &f.data[j]);
        CHECK(cn_guard(&f) == can[i].ok, "guard can %03X %s", can[i].id, can[i].hex);
    }
    {
        static const uint8_t ok1[] = {4, 0x9B, 3, 0xF0, 0, 0}, ok2[] = {4, 0x9B, 4, 0xF4, 0, 0, 0},
                             bad1[] = {4, 0x8F, 3, 0xF0, 0, 0}, bad2[] = {4, 0x9B, 3, 0xF1, 0, 0},
                             bad3[] = {4, 0x9B, 9, 0xF0, 0, 0};
        const uint8_t *tp[] = {ok1, ok2, bad1, bad2, bad3};
        int len[] = {6, 7, 6, 6, 6}, ok[] = {1, 1, 0, 0, 0};
        for (i = 0; i < 5; i++) {
            f.kind = CN_TP; f.len = len[i]; memcpy(f.data, tp[i], (size_t)len[i]);
            CHECK(cn_guard(&f) == ok[i], "guard tp %u", i);
        }
        f.kind = 3;
        CHECK(!cn_guard(&f), "unknown kind");
    }
    {   /* units: km/m frames pass only in metric mode, miles/feet only in miles mode */
        static const struct { const char *hex; unsigned id; int ok_mi, ok_km; } u[] = {
            {"46000024000020A5", 0x115, 1, 0}, {"0D00000C012C3020", 0x115, 1, 0},
            {"46000024000110A5", 0x115, 0, 1}, {"0D00000C01900072", 0x115, 0, 1},
            {"2011210200050500", 0x506, 1, 0}, {"1511210200050500", 0x506, 0, 1},
            {"0011210203840500", 0x506, 0, 1}, {"FFFFFF02FFFF0F00", 0x506, 1, 1},
            {"08000000000A00F0", 0x115, 1, 1}, {"3011210200050500", 0x506, 0, 0}};
        int metric;
        for (metric = 0; metric <= 1; metric++) {
            cluster_nav_set_metric(metric);
            for (i = 0; i < sizeof(u) / sizeof(*u); i++) {
                f.kind = CN_CAN; f.id = u[i].id; f.len = 8; f.key = 0;
                for (j = 0; j < 8; j++) sscanf(u[i].hex + 2 * j, "%2hhx", &f.data[j]);
                CHECK(cn_guard(&f) == (metric ? u[i].ok_km : u[i].ok_mi), "guard %s %03X %s",
                      metric ? "km" : "mi", u[i].id, u[i].hex);
            }
        }
        cluster_nav_set_metric(0);
    }
    printf("guard: allowed layouts pass, everything else refused, units by mode\n");
}

/* ---------------- threaded layer ---------------- */
static pthread_mutex_t g_lk = PTHREAD_MUTEX_INITIALIZER;
static char g_log[65536];
static size_t g_logn;
static int g_can_n, g_tp_n, g_slow_ms;

static int can_hook(unsigned id, const uint8_t *d)
{
    char h[17];
    if (g_slow_ms) usleep((useconds_t)g_slow_ms * 1000);
    hex(d, 8, h);
    pthread_mutex_lock(&g_lk);
    g_logn += (size_t)snprintf(g_log + g_logn, sizeof(g_log) - g_logn, "can %03X %s\n", id, h);
    g_can_n++;
    pthread_mutex_unlock(&g_lk);
    return 0;
}

static int tp_hook(const uint8_t *d, int len)
{
    char h[2 * CN_FRAME_MAX + 1];
    hex(d, len, h);
    pthread_mutex_lock(&g_lk);
    g_logn += (size_t)snprintf(g_log + g_logn, sizeof(g_log) - g_logn, "tp %s\n", h);
    g_tp_n++;
    pthread_mutex_unlock(&g_lk);
    return 0;
}

static void reset_log(void)
{
    pthread_mutex_lock(&g_lk);
    g_log[0] = 0; g_logn = 0; g_can_n = g_tp_n = 0;
    pthread_mutex_unlock(&g_lk);
}

static int log_count(const char *s)
{
    int n = 0;
    const char *p;
    pthread_mutex_lock(&g_lk);
    for (p = g_log; (p = strstr(p, s)) != NULL; p += strlen(s)) n++;
    pthread_mutex_unlock(&g_lk);
    return n;
}

static int log_has(const char *s)
{
    int r;
    pthread_mutex_lock(&g_lk);
    r = strstr(g_log, s) != NULL;
    pthread_mutex_unlock(&g_lk);
    return r;
}

static void ms(int n) { usleep((useconds_t)n * 1000); }

static void push_json(const char *js)
{
    uint8_t buf[1100];
    uint32_t sub = 200, n = (uint32_t)strlen(js);
    memcpy(buf, &sub, 4);
    memcpy(buf + 4, js, n);
    cluster_nav_push(buf, n + 4);
}

static void set_metres(const char *file, int metres)
{
    FILE *f = fopen(file, "w");
    fprintf(f, "%d\n", metres);
    fclose(f);
}

static void test_threads(const char *metres_file)
{
    struct timespec t0, t1;
    long el;
    int i;
    char js[200];
    cn_test_can_hook = can_hook;
    cn_test_tp_hook = tp_hook;

    /* 1. factory idle (AppNavi heard, metres 0): a route draws; session end clears */
    set_metres(metres_file, 0);
    unlink(CLUSTER_NAV_MARKER);
    reset_log();
    CHECK(cluster_nav_start() == 0, "start");
    ms(1500);                                     /* first SetETAInfo arrives */
    push_json("{\"NaviStatus\":1,\"NaviDistanceToDestination\":5000,\"NaviTimeToDestination\":600}");
    push_json("{\"NaviManeuverType\":2,\"NaviRoadName\":\"Main St\",\"NaviRemainDistance\":320}");
    ms(400);
    CHECK(log_has("can 115 0D00000C00002072"), "right turn drawn:\n%s", g_log);
    CHECK(access(CLUSTER_NAV_MARKER, F_OK) == 0, "marker written while showing");
    {   /* v5.2: the heartbeat advances about once a second; the shim's heading file counts as moves */
        long b1 = -1, b2 = -1;
        FILE *sf = fopen(CLUSTER_NAV_STATE, "r");
        if (sf) { if (fscanf(sf, "beat %ld", &b1) != 1) b1 = -1; fclose(sf); }
        ms(1600);
        sf = fopen(CLUSTER_NAV_STATE, "r");
        if (sf) { if (fscanf(sf, "beat %ld", &b2) != 1) b2 = -1; fclose(sf); }
        CHECK(b1 > 0 && b2 >= b1 + 900, "heartbeat refreshed while showing: %ld -> %ld", b1, b2);
        for (i = 1; i <= 3; i++) {
            FILE *hf = fopen(CLUSTER_NAV_HEADING, "w");
            if (hf) { fprintf(hf, "%x %d\n", 0x10 + 3 * i, i); fclose(hf); }
            ms(200);
        }
        CHECK(cluster_nav_test_moves() == 3, "shim heading changes counted: %d", cluster_nav_test_moves());
        unlink(CLUSTER_NAV_HEADING);
    }
    {   /* v5: the shim's state file names us and holds what we show */
        char st[1024] = "", want[64];
        FILE *sf = fopen(CLUSTER_NAV_STATE, "r");
        size_t sn = sf ? fread(st, 1, sizeof(st) - 1, sf) : 0;
        if (sf) fclose(sf);
        st[sn] = 0;
        snprintf(want, sizeof(want), "pid %ld\n", (long)getpid());
        CHECK(!strncmp(st, "beat ", 5) && strstr(st, want) && strstr(st, "can 115 0D00000C00002072\n")
              && strstr(st, "tp 049B0FF04D00610069006E00200053007400\n"),
              "state file while showing:\n%s", st);
    }
    {   /* non-navigation subtype and short payloads ignored */
        uint8_t media[20] = {1, 0, 0, 0, '{', '}'};
        int before = g_can_n;
        cluster_nav_push(media, 6);
        cluster_nav_push(media, 3);
        ms(300);
        CHECK(g_can_n == before, "subtype 1 ignored");
    }
    reset_log();
    cluster_nav_session_end();
    ms(400);
    CHECK(log_has("can 123 000000C0FFFF0F64") && log_has("can 115 08000000000A00F0") && log_has("tp 049B03F00000"),
          "session end clears:\n%s", g_log);
    CHECK(access(CLUSTER_NAV_MARKER, F_OK) != 0, "marker removed after clear");
    CHECK(access(CLUSTER_NAV_STATE, F_OK) != 0, "v5: state file removed after clear");

    /* 2. factory starts guiding: ours clears and stays silent */
    push_json("{\"NaviStatus\":1,\"NaviManeuverType\":1,\"NaviRemainDistance\":100}");
    ms(400);
    CHECK(log_has("can 115 0D000024"), "left drawn");
    reset_log();
    set_metres(metres_file, 6000);
    ms(1800);
    CHECK(log_has("can 115 08000000000A00F0"), "factory route -> clear:\n%s", g_log);
    reset_log();
    push_json("{\"NaviRemainDistance\":90}");
    ms(400);
    CHECK(g_can_n == 0 && g_tp_n == 0, "silent while factory guides:\n%s", g_log);
    set_metres(metres_file, 0);
    ms(1800);
    push_json("{\"NaviRemainDistance\":80}");
    ms(400);
    CHECK(log_has("can 115 0D000024"), "resumes when factory idle:\n%s", g_log);

    /* 2b. v2: the factory's idle frames are answered with ours; a guidance frame holds us off */
    ms(300);
    reset_log();
    {
        static const uint8_t idle115[8] = {0x08, 0, 0, 0x0F, 0, 0x0A, 0, 0xF0};
        static const uint8_t guid115[8] = {0x0D, 0, 0, 0x0C, 0x01, 0x5E, 0x30, 0x30};
        static const uint8_t other[8] = {0};
        cluster_nav_test_bus(0x115, idle115);
        ms(150);
        CHECK(g_can_n == 1 && log_has("can 115 0D000024"), "factory idle 0x115 answered within 150 ms:\n%s", g_log);
        cluster_nav_test_bus(0x1E5, other);
        ms(150);
        CHECK(g_can_n == 1, "other IDs ignored");
        cluster_nav_test_bus(0x115, guid115);
        ms(150);
        reset_log();
        push_json("{\"NaviRemainDistance\":70}");
        cluster_nav_test_bus(0x115, idle115);
        ms(300);
        CHECK(g_can_n == 0, "held after a factory guidance frame:\n%s", g_log);
        ms(5600);
        push_json("{\"NaviRemainDistance\":60}");
        ms(300);
        CHECK(log_has("can 115 0D000024") && log_has("can 123 000000C0FFFF0F"), "redraw after the hold:\n%s", g_log);
    }

    /* 2c. v2: NaviStatus 0 clears only if the route does not come back (reroute) */
    reset_log();
    push_json("{\"NaviStatus\":2}");
    push_json("{\"NaviStatus\":0}");
    push_json("{\"NaviStatus\":2}");
    push_json("{\"NaviStatus\":1,\"NaviManeuverType\":1,\"NaviRemainDistance\":60}");
    ms(4500);
    CHECK(!log_has("08000000000A00F0"), "reroute: no clear:\n%s", g_log);
    push_json("{\"NaviStatus\":0}");
    ms(1500);
    CHECK(!log_has("08000000000A00F0"), "route end: not cleared at once");
    ms(3000);
    CHECK(log_has("can 115 08000000000A00F0") && log_has("tp 049B03F00000"), "route end: cleared after the delay:\n%s", g_log);
    push_json("{\"NaviStatus\":1,\"NaviManeuverType\":1,\"NaviRemainDistance\":80}");
    ms(300);

    /* 2d. v3: AppNavi's empty DestInfo on D-Bus (fake dbus-monitor) is answered with our destination */
    {
        char tpf[600];
        FILE *f;
        snprintf(tpf, sizeof(tpf), "%s", metres_file);
        strcpy(strrchr(tpf, '/') + 1, "tp");
        push_json("{\"NaviDestinationName\":\"101\"}");
        ms(300);
        reset_log();
        f = fopen(tpf, "w");
        fclose(f);
        ms(1300);
        unlink(tpf);
        CHECK(log_count("tp 049B08F4003100300031") >= 2, "empty DestInfo answered with ours:\n%s", g_log);
        ms(600);
        reset_log();
        ms(900);
        CHECK(g_tp_n == 0, "no answers once AppNavi stops:\n%s", g_log);
    }

    /* 2e. v4: a restore dropped by the TP rate cap is kept and answered again (v3 forgot it) */
    {
        char tpf[600];
        FILE *f;
        snprintf(tpf, sizeof(tpf), "%s", metres_file);
        strcpy(strrchr(tpf, '/') + 1, "tp");
        push_json("{\"NaviDestinationName\":\"101\"}");
        ms(1100);
        reset_log();
        f = fopen(tpf, "w");
        fclose(f);
        {
            unsigned long before = cluster_nav_dropped();
            for (i = 0; i < 12; i++) {             /* road names fill the 2-per-second TP budget */
                snprintf(js, sizeof(js), "{\"NaviManeuverType\":1,\"NaviRoadName\":\"R%d\",\"NaviRemainDistance\":%d}",
                         i, 300 - i);                /* v5: a road goes out with its own arrow */
                push_json(js);
                ms(250);
            }
            CHECK(cluster_nav_dropped() > before + 3 && log_count("tp 049B08F4003100300031") < 6,
                  "TP budget full: restores dropped (%lu drops):\n%s", cluster_nav_dropped() - before, g_log);
        }
        reset_log();
        ms(2500);
        unlink(tpf);
        CHECK(log_count("tp 049B08F4003100300031") >= 2, "destination still restored after the drop:\n%s", g_log);
        ms(600);
    }

    /* 3. rate cap: 20 distinct updates at once -> at most 10 CAN frames in a second */
    ms(1100);
    reset_log();
    for (i = 0; i < 20; i++) {
        snprintf(js, sizeof(js), "{\"NaviRemainDistance\":%d}", 400 - i * 10);
        push_json(js);
    }
    ms(600);
    CHECK(g_can_n <= 10, "rate cap: %d frames", g_can_n);

    /* 4. the USB thread never waits: a slow output path, 200 pushes */
    g_slow_ms = 200;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (i = 0; i < 200; i++) {
        snprintf(js, sizeof(js), "{\"NaviRemainDistance\":%d}", 1000 + i);
        push_json(js);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    el = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    CHECK(el < 100 && cluster_nav_dropped() > 0, "push took %ld ms, dropped %lu", el, cluster_nav_dropped());
    g_slow_ms = 0;

    /* 5. stop clears what is showing */
    ms(1500);
    reset_log();
    cluster_nav_stop();
    CHECK(log_has("can 115 08000000000A00F0"), "stop clears:\n%s", g_log);
    CHECK(access(CLUSTER_NAV_MARKER, F_OK) != 0, "no marker after stop");

    /* 6. crash leftover: marker present at start -> clear first */
    { FILE *f = fopen(CLUSTER_NAV_MARKER, "w"); fclose(f); }
    reset_log();
    CHECK(cluster_nav_start() == 0, "restart");
    ms(200);
    CHECK(log_has("can 123 000000C0FFFF0F64") && access(CLUSTER_NAV_MARKER, F_OK) != 0, "crash marker cleared:\n%s", g_log);
    cluster_nav_stop();

    /* 7. AppNavi never heard (monitor gives nothing): nothing is drawn */
    set_metres(metres_file, -1);                  /* fake monitor prints no SetETAInfo */
    reset_log();
    CHECK(cluster_nav_start() == 0, "start without AppNavi");
    ms(1200);
    push_json("{\"NaviStatus\":1,\"NaviManeuverType\":2,\"NaviRemainDistance\":100}");
    ms(500);
    CHECK(g_can_n == 0, "unknown factory state blocks drawing:\n%s", g_log);
    cluster_nav_stop();
    printf("threads: arbitration, factory idle frames answered, factory guidance hold, delayed clear, "
           "D-Bus empty DestInfo answered, clears, "
           "marker, rate cap, non-blocking push, stop\n");
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: %s VECTORS METRES_FILE\n", argv[0]); return 2; }
    setenv("TZ", "PST8", 1);
    tzset();
    test_vectors(argv[1]);
    test_parser();
    test_guard();
    if (strcmp(argv[2], "-")) test_threads(argv[2]);
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}

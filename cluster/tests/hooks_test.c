/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* The frontend's side of the cluster component: main.c with a scripted adapter. What reaches
 * cluster_nav.c, when guidance is ended, and that nothing at all is called when it is off. */
#define cpc_usb_init fake_usb_init
#define cpc_usb_exit fake_usb_exit
#define cpc_usb_open_with_retry fake_usb_open
#define cpc_usb_close fake_usb_close
#define cpc_usb_ep_in fake_ep
#define cpc_usb_ep_out fake_ep
#define cpc_session_create fake_create
#define cpc_session_init fake_init
#define cpc_session_run fake_run
#define cpc_session_destroy fake_destroy
#define cpc_session_send_command fake_command
#define cpc_session_stop fake_stop
#define cpc_session_request_keyframe fake_keyframe
#define main frontend_main
#include "main.c"
#undef main
#include <assert.h>

static char trace[256];
static int script, optin, units_km;
static void note(const char *s) { strncat(trace, s, sizeof(trace) - strlen(trace) - 1); }

int cluster_nav_optin_present(void) { note("optin? "); return optin; }
int cluster_nav_start(void) { note("start "); return script == 'f' ? -1 : 0; }
int cluster_nav_units_file_metric(void) { note("units? "); return units_km; }
void cluster_nav_set_metric(int metric) { note(metric ? "km " : "mi "); }
void cluster_nav_push(const uint8_t *p, uint32_t n) { assert(n == 3 && p[0] == 200); note("push "); }
void cluster_nav_session_end(void) { note("end "); }
void cluster_nav_stop(void) { note("stop "); }

int fake_usb_init(void) { return 0; }
void fake_usb_exit(void) {}
cpc_usb *fake_usb_open(double t) { (void)t; return (cpc_usb *)1; }
void fake_usb_close(cpc_usb *u) { (void)u; note("closed "); }
uint8_t fake_ep(const cpc_usb *u) { (void)u; return 1; }
cpc_session *fake_create(cpc_usb *u, const cpc_session_config *c) { (void)u; (void)c; return (cpc_session *)1; }
int fake_init(cpc_session *s) { (void)s; return 0; }
void fake_destroy(cpc_session *s) { (void)s; }
int fake_command(cpc_session *s, uint32_t c) { (void)s; (void)c; return 0; }
void fake_stop(cpc_session *s) { (void)s; }
int fake_keyframe(cpc_session *s) { (void)s; return 0; }

static void event(cpc_event_type type, uint32_t type_id, int a)
{
    static const uint8_t data[3] = {200, 1, 2};
    cpc_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type; ev.type_id = type_id; ev.a = a; ev.data = data; ev.data_len = 3;
    on_event(NULL, &ev);
}

/* One USB session. 'p' the phone ends it, 'u' it is unplugged, anything else: the adapter just vanishes. */
int fake_run(cpc_session *s, double t)
{
    (void)s; (void)t;
    event(CPC_EV_RAW, 0x2A, 0);
    event(CPC_EV_RAW, 0x2B, 0);                  /* not dashboard data */
    if (script == 'p') event(CPC_EV_PHASE, 0, CPC_PHASE_ENDED);
    if (script == 'u') event(CPC_EV_UNPLUGGED, 0, 0);
    g_stop = 1;
    return 5;
}

int main(int argc, char **argv)
{
    /* script, opt-in file, --cluster-nav value or NULL, units file says km, --cluster-units value
     * or NULL, the calls it must cause */
    static const struct { char script; int optin; const char *flag; int km; const char *units, *want; } cases[] = {
        {'v', 1, NULL, 0, NULL, "optin? units? mi start push end closed stop "},
        {'p', 1, NULL, 0, NULL, "optin? units? mi start push end end closed stop "},
        {'u', 0, "1", 0, NULL, "units? mi start push end end closed stop "},
        {'v', 0, NULL, 1, NULL, "optin? closed "},
        {'p', 1, "0", 1, "km", "closed "},
        {'f', 1, NULL, 0, NULL, "optin? units? mi start closed "},
        {'v', 1, NULL, 1, NULL, "optin? units? km start push end closed stop "},
        {'v', 1, NULL, 0, "km", "optin? km start push end closed stop "},
        {'v', 1, NULL, 1, "mi", "optin? mi start push end closed stop "},
    };
    char *args[10] = {"hooks-test", "--no-video", "--no-audio", "--no-touch"};
    int n = 4, i = argc == 2 ? atoi(argv[1]) : -1;
    assert(i >= 0 && i < (int)(sizeof(cases) / sizeof(cases[0])));
    script = cases[i].script; optin = cases[i].optin; units_km = cases[i].km;
    if (cases[i].flag) { args[n++] = "--cluster-nav"; args[n++] = (char *)cases[i].flag; }
    if (cases[i].units) { args[n++] = "--cluster-units"; args[n++] = (char *)cases[i].units; }
    frontend_main(n, args);
    if (strcmp(trace, cases[i].want)) { printf("FAIL case %d: got '%s' want '%s'\n", i, trace, cases[i].want); return 1; }
    printf("PASS case %d: %s\n", i, trace);
    return 0;
}

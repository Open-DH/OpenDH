/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Production handshake tested with a deterministic fake USB transport. */
#define clock_gettime fake_clock_gettime
#define nanosleep fake_nanosleep
#define sleep fake_sleep
#define pthread_join fake_pthread_join
#define pthread_create fake_pthread_create
#include "cpc200_session.c"
#undef clock_gettime
#undef nanosleep
#undef pthread_create
#undef pthread_join
#undef sleep
#include <assert.h>
static int writes, fail_at, thread_failure, fail_during_settle;
static cpc_session *settling_session;
static int read_mode, reads, events;
static int fake_seconds;
int fake_clock_gettime(clockid_t clock, struct timespec *ts)
{ (void)clock; ts->tv_sec = fake_seconds; ts->tv_nsec = 0;
  if (read_mode == 4) fake_seconds += 2; return 0; }
static cp_header_t test_header;
static cpc_session *test_session;
int fake_pthread_join(pthread_t t, void **v) { (void)t; (void)v; return 0; }
unsigned int fake_sleep(unsigned int t) { (void)t; return 0; }
int fake_nanosleep(const struct timespec *a, struct timespec *b)
{ (void)b; if (fail_during_settle && a->tv_sec == 3) cpc_heartbeat_thread(settling_session); return 0; }
int fake_pthread_create(pthread_t *t, const pthread_attr_t *a,
                       void *(*f)(void *), void *u)
{ (void)t; (void)a; (void)f; (void)u; return thread_failure; }
int cpc_usb_bulk_write(cpc_usb *u, const void *b, int n, int timeout)
{ (void)u; (void)b; (void)n; (void)timeout; return ++writes == fail_at ? CPC_USB_ERROR_IO : 0; }
int cpc_usb_bulk_read(cpc_usb *u, void *b, int n, int timeout, int *got)
{
    (void)u; (void)timeout; *got = 0;
    if (!read_mode) return CPC_USB_ERROR_TIMEOUT;
    ++reads;
    if (read_mode == 1 || read_mode == 2) {
        if (reads == 1) { assert(n == 16); memcpy(b, &test_header, 7); *got = 7; return CPC_USB_ERROR_TIMEOUT; }
        if (reads == 2) { assert(n == 9); memcpy(b, (char *)&test_header + 7, 9); *got = 9; return 0; }
    }
    if (read_mode == 4 || read_mode == 5) {
        if (reads == 1) { memcpy(b, &test_header, 7); *got = 7;
            if (read_mode == 5) cpc_session_stop(test_session); return 0; }
        return CPC_USB_ERROR_TIMEOUT;
    }
    if (read_mode == 3 && reads == 1) { memcpy(b, &test_header, 16); *got = 16; return 0; }
    return CPC_USB_ERROR_NO_DEVICE;
}
static void observe(void *u, const cpc_event_t *e)
{ (void)u; assert(e->type_id == CPC_TYPE_HEARTBEAT); ++events; cpc_session_stop(test_session); }
int main(void)
{
    int i;
    for (i=1; i<=7; ++i) {
        cpc_session *s = cpc_session_create((cpc_usb *)1, NULL);
        writes=0; fail_at=i;
        assert(cpc_session_init(s) == CPC_USB_ERROR_IO);
        assert(writes == i && !s->running);
        cpc_session_destroy(s);
    }
    { cpc_session *s=cpc_session_create((cpc_usb *)1,NULL);
      writes=0; fail_at=0;
      assert(cpc_session_init(s)==0 && writes==7);
      cpc_session_destroy(s); }
    { cpc_session *s=cpc_session_create((cpc_usb *)1,NULL);
      writes=0; fail_at=1; s->running=1;
      cpc_heartbeat_thread(s);
      assert(!s->running && cpc_session_run(s,0)==CPC_USB_ERROR_IO);
      cpc_session_destroy(s); }
    { cpc_session *s=cpc_session_create((cpc_usb *)1,NULL);
      thread_failure=1; writes=0;
      assert(cpc_session_init(s)==CPC_USB_ERROR_OTHER && writes==0 && !s->running);
      cpc_session_destroy(s); }
    { settling_session = cpc_session_create((cpc_usb *)1, NULL);
      thread_failure = 0; writes = 0; fail_at = 1; fail_during_settle = 1;
      assert(cpc_session_init(settling_session) == CPC_USB_ERROR_IO && writes == 1);
      fail_during_settle = 0; cpc_session_destroy(settling_session);
    }
    { cpc_session_config cfg = {0}; cfg.on_event = observe;
      test_session = cpc_session_create((cpc_usb *)1, &cfg);
      cp_header_init(&test_header, CPC_TYPE_HEARTBEAT, 0);
      read_mode = 1; reads = events = 0; test_session->running = 1;
      assert(cpc_session_run(test_session, 0) == 0 && events == 1 && reads == 2);
      test_header.magic = 0; read_mode = 2; reads = 0; test_session->running = 1;
      assert(cpc_session_run(test_session, 0) == CPC_USB_ERROR_IO && reads == 2);
      cp_header_init(&test_header, CPC_TYPE_HEARTBEAT, 4);
      read_mode = 3; reads = 0; test_session->running = 1;
      assert(cpc_session_run(test_session, 0) == CPC_USB_ERROR_NO_DEVICE && reads == 2);
      cp_header_init(&test_header, CPC_TYPE_HEARTBEAT, 0);
      read_mode = 4; reads = fake_seconds = 0; test_session->running = 1;
      assert(cpc_session_run(test_session, 0) == CPC_USB_ERROR_IO && reads == 1);
      read_mode = 5; reads = 0; test_session->running = 1;
      assert(cpc_session_run(test_session, 0) == 0 && reads == 1);
      cpc_session_destroy(test_session);
    }
    puts("production fragmented-header/invalid-header/payload fault: PASS");
    puts("production handshake: first error retained at all seven steps: PASS");
    return 0;
}

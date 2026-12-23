/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* The cooperative input loan (input_lease.h) against the real grab logic of keys.c.
 * Only the relay backend and the session/audio calls are mocked. */
#include "uinput_relay.c"
/* The host's newer features.h rewrites these after the first included .c.
 * Restore the declarations expected by the second translation-unit fixture. */
#undef _POSIX_C_SOURCE
#undef _DEFAULT_SOURCE
#include "keys.c"
#include <assert.h>
static int grab_state, fail_grab, release_all;
static long test_now=1000;
static volatile sig_atomic_t server_running=1;
static void server_stop(int sig) { (void)sig;server_running=0; }
int cpc_session_send_command(cpc_session *s,uint32_t c) { (void)s;(void)c;return 0; }
void audio_set_gain(float gain) { (void)gain; }
static int streaming(void) { return 1; }
static int grab(int fd,int on) { (void)fd;if(on && fail_grab)return -1;grab_state=on;return 0; }
static long now(void) { return test_now; }
static int verify(const int *codes,int n) { (void)codes;(void)n;return 0; }
static int key(int code,int value) { (void)code;(void)value;return 0; }
static void flush(void) {}
static void release(void) { release_all++; }
int main(int argc,char **argv)
{
    relay_backend backend=*relay_default_backend();
    keys_forward_ops forward={verify,key,flush,release,"test-xtest"};
    int i;
    backend.grab=grab; backend.now_ms=now;
    relay_set_backend(&backend); keys_set_forward_ops(&forward);
    g_hk_fd=5; g_streaming=streaming; g_opt_grab=1; g_grab_mech=0;
    g_grab_test_secs=0;
    snprintf(g_release_file,sizeof g_release_file,"%s.emergency",ARCADE_INPUT_LEASE_PATH);
    unlink(g_release_file);
    grab_tick(); assert(grab_state && g_grab_attempts==1);
    if(argc>1) {
        struct timespec delay={0,20000000};
        (void)argv;
        setvbuf(stdout,NULL,_IOLBF,0);
        signal(SIGTERM,server_stop);
        while(server_running) { grab_tick(); nanosleep(&delay,NULL); }
        grab_release("test server exit"); return 0;
    }
    for(i=0;i<12;i++) {
        assert(ai_take()==0); grab_tick();
        assert(!grab_state && !g_grabbed && g_arcade_lent && !ai_wait_ack(0));
        ai_release(); grab_tick();
        assert(grab_state && g_grabbed && !g_arcade_lent && g_grab_attempts==1 && !g_grab_done);
    }
    /* A loan cannot extend an originally bounded diagnostic session. */
    g_grab_test_secs=1; g_grab_deadline=2000;
    assert(!ai_take()); grab_tick(); ai_release(); test_now=2100; grab_tick();
    assert(!g_grabbed && g_grab_done);
    /* Emergency release remains latched across a loan and is never deleted. */
    g_grab_done=0; g_grab_test_secs=0; grab_tick(); assert(g_grabbed);
    assert(!ai_take()); grab_tick();
    { FILE *f=fopen(g_release_file,"w"); assert(f);fclose(f); }
    grab_tick(); ai_release(); grab_tick();
    assert(!g_grabbed && g_grab_done && access(g_release_file,F_OK)==0);
    unlink(g_release_file);
    /* Repeated failed resumptions still exhaust the existing six-attempt cap. */
    g_grab_done=0; g_grab_attempts=5; g_arcade_lent=1; fail_grab=1;
    grab_tick(); assert(g_grab_attempts==6 && g_grab_done && !g_grabbed);
    printf("CarPlay loan: 12 handoffs restore wheel grab; bound/emergency/six-failure cap PASS; release_all=%d\n",release_all);
    return 0;
}

/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* The real mic.c workers and cpc200_session.c encoder, between a timed fake ALSA capture
 * device and a fake (sometimes slow) USB endpoint. The FIFO overruns like the 2048-frame
 * target one and keeps filling while a USB write blocks. Known samples go in on the left
 * lane, a loud wrong signal on the right; every packet that leaves is checked. */
#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#undef _POSIX_C_SOURCE
#ifndef MIC_IMPL
#define MIC_IMPL "mic.c"
#endif
#include MIC_IMPL
#include "cpc200_session.c"
static pthread_mutex_t fake_lock = PTHREAD_MUTEX_INITIALIZER;
static double produced_from;
static unsigned consumed, packet_count, calls, prepare_calls, open_calls, close_calls;
static unsigned last_peak, write_started, fifo_overruns, max_peak, rate_override = 16000, period_override = 32;
static int scenario, force_xruns, fail_prepare, busy, signal_mode;
static unsigned forced_count;
static unsigned channel_count;
static double usb_delay;
static int stale_send, detached;
static unsigned session_b_packets;
static double clock_now(void) {
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;
}
static void sleep_ms(unsigned ms) {
    struct timespec t={ms/1000,(long)(ms%1000)*1000000};nanosleep(&t,NULL);
}
static unsigned value(unsigned *p) { unsigned v;pthread_mutex_lock(&fake_lock);v=*p;pthread_mutex_unlock(&fake_lock);return v; }
static int await(unsigned *p,unsigned n,unsigned ms) {
    double deadline=clock_now()+ms/1000.0;
    while(clock_now()<deadline) {if(value(p)>=n)return 1;sleep_ms(1);}return value(p)>=n;
}
int snd_pcm_open(snd_pcm_t **p,const char *name,snd_pcm_stream_t stream,int flags) {
    assert(!strcmp(name,"hw:1,0,3") && stream==SND_PCM_STREAM_CAPTURE && flags==SND_PCM_NONBLOCK);
    pthread_mutex_lock(&fake_lock);++open_calls;pthread_mutex_unlock(&fake_lock);
    if(busy)return -EBUSY;*p=(snd_pcm_t *)1;return 0;
}
int snd_pcm_close(snd_pcm_t *p) { assert(p);pthread_mutex_lock(&fake_lock);++close_calls;pthread_mutex_unlock(&fake_lock);return 0; }
int snd_pcm_drop(snd_pcm_t *p) { assert(p);return 0; }
int snd_pcm_prepare(snd_pcm_t *p) {
    assert(p);pthread_mutex_lock(&fake_lock);++prepare_calls;produced_from=clock_now();consumed=0;pthread_mutex_unlock(&fake_lock);
    return fail_prepare && prepare_calls>1 ? -EIO:0;
}
const char *snd_strerror(int err) { (void)err;return "ALSA double"; }
int snd_pcm_hw_params_malloc(snd_pcm_hw_params_t **p) { *p=(snd_pcm_hw_params_t *)2;return 0; }
void snd_pcm_hw_params_free(snd_pcm_hw_params_t *p) { assert(p); }
int snd_pcm_hw_params_any(snd_pcm_t *p,snd_pcm_hw_params_t *h) { (void)p;(void)h;return 0; }
int snd_pcm_hw_params_current(snd_pcm_t *p,snd_pcm_hw_params_t *h) { (void)p;(void)h;return 0; }
int snd_pcm_hw_params(snd_pcm_t *p,snd_pcm_hw_params_t *h) { (void)p;(void)h;return 0; }
int snd_pcm_hw_params_set_access(snd_pcm_t *p,snd_pcm_hw_params_t *h,snd_pcm_access_t a) { (void)p;(void)h;assert(a==SND_PCM_ACCESS_RW_INTERLEAVED);return 0; }
int snd_pcm_hw_params_set_format(snd_pcm_t *p,snd_pcm_hw_params_t *h,snd_pcm_format_t f) { (void)p;(void)h;assert(f==SND_PCM_FORMAT_S16_LE);return 0; }
int snd_pcm_hw_params_set_rate_near(snd_pcm_t *p,snd_pcm_hw_params_t *h,unsigned *r,int *d) { (void)p;(void)h;(void)d;assert(*r==16000);return 0; }
int snd_pcm_hw_params_set_channels(snd_pcm_t *p,snd_pcm_hw_params_t *h,unsigned c) { (void)p;(void)h;channel_count=c;return 0; }
int snd_pcm_hw_params_set_period_size_near(snd_pcm_t *p,snd_pcm_hw_params_t *h,snd_pcm_uframes_t *n,int *d) { (void)p;(void)h;(void)d;*n=period_override;return 0; }
int snd_pcm_hw_params_get_rate(const snd_pcm_hw_params_t *h,unsigned *r,int *d) { (void)h;(void)d;*r=rate_override;return 0; }
int snd_pcm_hw_params_get_channels(const snd_pcm_hw_params_t *h,unsigned *c) { (void)h;*c=channel_count;return 0; }
int snd_pcm_hw_params_get_format(const snd_pcm_hw_params_t *h,snd_pcm_format_t *f) { (void)h;*f=SND_PCM_FORMAT_S16_LE;return 0; }
int snd_pcm_hw_params_get_access(const snd_pcm_hw_params_t *h,snd_pcm_access_t *a) { (void)h;*a=SND_PCM_ACCESS_RW_INTERLEAVED;return 0; }
int snd_pcm_hw_params_get_period_size(const snd_pcm_hw_params_t *h,snd_pcm_uframes_t *n,int *d) { (void)h;(void)d;*n=period_override;return 0; }
int snd_pcm_hw_params_get_buffer_size(const snd_pcm_hw_params_t *h,snd_pcm_uframes_t *n) { (void)h;*n=2048;return 0; }
snd_pcm_sframes_t snd_pcm_readi(snd_pcm_t *p,void *buf,snd_pcm_uframes_t requested) {
    int16_t *b=buf;unsigned available,n,i;(void)p;
    pthread_mutex_lock(&fake_lock);++calls;
    if(force_xruns && (force_xruns<0 || forced_count<(unsigned)force_xruns)) {++forced_count;pthread_mutex_unlock(&fake_lock);return -EPIPE;}
    if(scenario==1) {pthread_mutex_unlock(&fake_lock);return -EAGAIN;}
    available=(unsigned)((clock_now()-produced_from)*16000)-consumed;
    if(available>2048) {++fifo_overruns;pthread_mutex_unlock(&fake_lock);return -EPIPE;}
    n=available>requested?(unsigned)requested:available;
    if(n>127)n=127; /* nonmultiple of320: partial-frame accumulator is exercised */
    for(i=0;i<n;++i) {
        double t=(consumed+i)/16000.0;
        int left=20+(int)(60*sin(2*3.141592653589793*1000*t));
        if(signal_mode==1)left=1000;
        if(signal_mode==2)left=((consumed+i)&1)?32767:-32768;
        b[i*channel_count]=(int16_t)left;
        if(channel_count==2)b[i*2+1]=-12345; /* wrong lane would dominate output */
    }
    consumed+=n;pthread_mutex_unlock(&fake_lock);return n?(snd_pcm_sframes_t)n:-EAGAIN;
}
int cpc_usb_bulk_write(cpc_usb *u,const void *buf,int len,int timeout) {
    const cp_header_t *h=buf;const cp_audio_hdr_t *a=(const void *)(h+1);
    const int16_t *b=(const void *)(a+1);unsigned i;double delay;
    assert(timeout==2000 && len==16+12+640 && h->length==652 && h->type==CPC_TYPE_AUDIO);
    assert(h->magic==CPC_MAGIC_CLEAR && h->type_check==(h->type^0xffffffffu));
    assert(a->decode_type==5 && a->audio_type==3);
    pthread_mutex_lock(&fake_lock);++write_started;delay=usb_delay;
    if(u==(cpc_usb *)2)++session_b_packets;
    if(detached && u==(cpc_usb *)1)++stale_send;
    last_peak=0;
    for(i=0;i<320;++i) {int v=b[i];unsigned x=(unsigned)(v<0?-v:v);if(x>max_peak)max_peak=x;if(x>last_peak)last_peak=x;}
    pthread_mutex_unlock(&fake_lock);
    if(delay)sleep_ms((unsigned)(delay*1000));
    pthread_mutex_lock(&fake_lock);++packet_count;pthread_mutex_unlock(&fake_lock);return 0;
}
static cpc_session first_session, second_session;
static void init_case(void) {
    memset(&first_session,0,sizeof(first_session));first_session.usb=(cpc_usb *)1;
    memset(&second_session,0,sizeof(second_session));second_session.usb=(cpc_usb *)2;
    consumed=packet_count=calls=prepare_calls=open_calls=close_calls=write_started=fifo_overruns=max_peak=session_b_packets=0;
    scenario=force_xruns=forced_count=fail_prepare=busy=signal_mode=detached=stale_send=0;
    usb_delay=0;rate_override=16000;period_override=32;
    mic_set_format(16000,2);mic_set_gain(64);
}
static void start(void) { assert(!mic_start("hw:1,0,3",&first_session));mic_set_active(1); }
static int backpressure(void) {
    unsigned before;double elapsed;
    init_case();usb_delay=0.25;start();assert(await(&write_started,1,1000));
    before=mic_frames();elapsed=clock_now();sleep_ms(180);
    /* Capture/stat access must not wait for the250ms OUT transfer. */
    before=mic_frames()-before;elapsed=clock_now()-elapsed;
    if(before<2000 || elapsed>0.23) {fprintf(stderr,"BACKPRESSURE FAILURE frames_while_usb_stalled=%u elapsed=%.3f\n",before,elapsed);mic_stop();return 1;}
    sleep_ms(650);mic_stop();assert(!value(&fifo_overruns));
#ifndef BASELINE_CONTROL
    assert(dropped>0 && sent>0);
#endif
    puts("PASS:250ms USB stalls do not stop capture or overrun2048-frame FIFO; queue drops old audio");return 0;
}
int main(int argc,char **argv) {
    double t;
    if(argc>1 && !strcmp(argv[1],"--backpressure-only"))return backpressure();
    assert(!backpressure());
    init_case();assert(!mic_start("hw:1,0,3",&first_session));sleep_ms(5);assert(!value(&open_calls));
    mic_set_active(1);assert(await(&packet_count,8,1000));mic_stop();
    assert(mic_peak()<=80 && value(&max_peak)>2500 && value(&max_peak)<6500); /* boost real quiet signal; ignore loud right lane */
    assert(mic_bytes()==mic_frames()*2 && mic_sent()>0);
    init_case();signal_mode=1;start();assert(await(&packet_count,12,1000));mic_stop();
#ifndef BASELINE_CONTROL
    /* HPF state converges on DC without erasing the raw evidence. */
    assert(peak==1000 && output_peak<=30000 && last_peak<5);
#endif
    init_case();signal_mode=2;start();assert(await(&packet_count,3,1000));mic_stop();assert(value(&max_peak)<=30000 && value(&max_peak)>25000);
    init_case();force_xruns=1;start();assert(await(&packet_count,3,1000));mic_stop();assert(value(&prepare_calls)==2);
    init_case();force_xruns=-1;start();assert(await(&close_calls,1,300));mic_stop();assert(value(&prepare_calls)==4 && value(&forced_count)==4);
    init_case();force_xruns=1;fail_prepare=1;start();assert(await(&close_calls,1,300));mic_stop();assert(!value(&packet_count));
    init_case();scenario=1;start();assert(await(&calls,1,300));t=clock_now();mic_stop();assert(clock_now()-t<0.1);
    init_case();scenario=1;start();assert(await(&close_calls,1,800));mic_stop();assert(!value(&packet_count));
    init_case();busy=1;start();assert(await(&open_calls,1,100));sleep_ms(20);assert(value(&open_calls)==1);mic_set_active(0);mic_set_active(1);assert(await(&open_calls,2,100));mic_stop();
    init_case();rate_override=8000;start();assert(await(&close_calls,1,100));mic_stop();assert(!value(&calls));
    init_case();period_override=512;start();assert(await(&close_calls,1,100));mic_stop();assert(!value(&calls));
    init_case();usb_delay=0.20;start();assert(await(&write_started,1,300));mic_set_session(NULL);
    pthread_mutex_lock(&fake_lock);detached=1;usb_delay=0;pthread_mutex_unlock(&fake_lock);
    mic_set_session(&second_session);mic_set_active(1);assert(await(&session_b_packets,3,1000));mic_stop();assert(!stale_send);
    init_case();mic_set_format(16000,1);period_override=64;start();assert(await(&packet_count,3,1000));mic_stop();
    puts("PASS: quiet voice/DC/limiter, left lane, mono, short reads, idle, nonblocking stop, no-data cutoff, busy latch, bounded xrun recovery, parameter refusal, stalled detach/reconnect");
    return 0;
}

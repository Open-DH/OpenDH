/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* One thread keeps sending while another keeps replacing and freeing the session object.
 * A send must never touch a freed session. Built once with -DRETIRE_KEYS, once without. */
#define _GNU_SOURCE
#ifdef RETIRE_KEYS
#include "keys.c"
#else
#include "mic.c"
#endif
#include <assert.h>
#include <stdlib.h>
#define MAGIC 0x12345678u
#define ROUNDS 20000
static volatile unsigned long sends;
int cpc_session_send_command(cpc_session *s, uint32_t c)
{ (void)c; assert(*(volatile unsigned *)s == MAGIC); sends++; return 0; }
int cpc_session_send_audio_uplink(cpc_session *s, uint32_t d, uint32_t a, float v, const void *p, uint32_t n)
{ (void)d; (void)a; (void)v; (void)p; (void)n; assert(*(volatile unsigned *)s == MAGIC); sends++; return 0; }

#ifdef RETIRE_KEYS
static volatile int stop;
static void *worker(void *u) { (void)u; while (!stop) keys_send_command(1); return NULL; }
#define ATTACH(p) keys_set_session(p)
#else
static void *worker(void *u) { return send_thread(u); }     /* the real USB sender */
static void attach(cpc_session *s)
{
    static mic_packet p;
    mic_set_session(s); mic_set_active(1);
    pthread_mutex_lock(&state_lock); p.epoch = generation; pthread_mutex_unlock(&state_lock);
    p.time = monotonic(); enqueue(&p);
}
#define ATTACH(p) attach(p)
#define keys_set_session mic_set_session
#endif

int main(void)
{
    pthread_t t;
    int i;
#ifndef RETIRE_KEYS
    running = 1;
#endif
    assert(!pthread_create(&t, NULL, worker, NULL));
    for (i = 0; i < ROUNDS; i++) {
        unsigned *p = malloc(sizeof(*p));
        *p = MAGIC;
        ATTACH((cpc_session *)p);
        if (i % 4 == 0) usleep(20);           /* let the sender in */
        keys_set_session(NULL);
        *(volatile unsigned *)p = 0;
        free(p);
    }
#ifdef RETIRE_KEYS
    stop = 1;
#else
    pthread_mutex_lock(&state_lock); running = 0; pthread_cond_signal(&ready); pthread_mutex_unlock(&state_lock);
#endif
    pthread_join(t, NULL);
    assert(sends > 0);
    printf("PASS %d session replacements against %lu sends\n", ROUNDS, sends);
    return 0;
}

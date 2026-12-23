/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ringbuf.h — tiny bounded byte ring buffer with whole-record semantics.
 *
 * Used to decouple the CPC200 USB read thread (producer) from the video/audio
 * consumer threads. A record that does not fit is DROPPED (never partially
 * written, never blocks the producer) so the USB/session thread can never stall.
 */
#ifndef GENESIS_RINGBUF_H
#define GENESIS_RINGBUF_H

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned char  *buf;
    size_t          cap;
    size_t          head;   /* read position */
    size_t          tail;   /* write position */
    size_t          len;
    int             stop;
    unsigned long   dropped;   /* records dropped because the buffer was full */
    unsigned long   pushed;
    pthread_mutex_t m;
    pthread_cond_t  cv;
} ringbuf_t;

static inline int rb_init(ringbuf_t *r, size_t cap)
{
    r->buf = (unsigned char *)malloc(cap);
    if (!r->buf) return -1;
    r->cap = cap; r->head = r->tail = r->len = 0;
    r->stop = 0; r->dropped = 0; r->pushed = 0;
    pthread_mutex_init(&r->m, NULL);
    pthread_cond_init(&r->cv, NULL);
    return 0;
}

static inline void rb_free(ringbuf_t *r)
{
    pthread_mutex_destroy(&r->m);
    pthread_cond_destroy(&r->cv);
    free(r->buf);
    r->buf = NULL;
}

/* Append a whole record. Returns 1 on success, 0 if dropped (buffer full). */
static inline int rb_write_record(ringbuf_t *r, const void *data, size_t n)
{
    int ok = 0;
    if (n == 0) return 1;
    pthread_mutex_lock(&r->m);
    if (r->stop) {
        pthread_mutex_unlock(&r->m);
        return 0;
    }
    if (n <= r->cap - r->len) {
        size_t first = r->cap - r->tail;
        if (first > n) first = n;
        memcpy(r->buf + r->tail, data, first);
        if (n > first) memcpy(r->buf, (const unsigned char *)data + first, n - first);
        r->tail = (r->tail + n) % r->cap;
        r->len += n;
        r->pushed++;
        ok = 1;
        pthread_cond_signal(&r->cv);
    } else {
        r->dropped++;
    }
    pthread_mutex_unlock(&r->m);
    return ok;
}

/* Read up to n bytes. Blocks until data is available or the buffer is stopped.
 * Returns 0 only when stopped and drained. */
static inline size_t rb_read(ringbuf_t *r, void *out, size_t n)
{
    size_t got = 0;
    pthread_mutex_lock(&r->m);
    while (r->len == 0 && !r->stop)
        pthread_cond_wait(&r->cv, &r->m);
    if (r->len > 0) {
        got = r->len < n ? r->len : n;
        size_t first = r->cap - r->head;
        if (first > got) first = got;
        memcpy(out, r->buf + r->head, first);
        if (got > first) memcpy((unsigned char *)out + first, r->buf, got - first);
        r->head = (r->head + got) % r->cap;
        r->len -= got;
        pthread_cond_broadcast(&r->cv);
    }
    pthread_mutex_unlock(&r->m);
    return got;
}

/* For consumers that must hold another short-lived lifecycle lock while taking
 * a record. A nonblocking read keeps that lock out of the condition wait. */
static inline size_t rb_try_read(ringbuf_t *r, void *out, size_t n)
{
    size_t got = 0, first;
    pthread_mutex_lock(&r->m);
    if (r->len > 0) {
        got = r->len < n ? r->len : n;
        first = r->cap - r->head;
        if (first > got) first = got;
        memcpy(out, r->buf + r->head, first);
        if (got > first) memcpy((unsigned char *)out + first, r->buf, got - first);
        r->head = (r->head + got) % r->cap;
        r->len -= got;
    }
    pthread_mutex_unlock(&r->m);
    return got;
}

static inline void rb_stop(ringbuf_t *r)
{
    pthread_mutex_lock(&r->m);
    r->stop = 1;
    pthread_cond_broadcast(&r->cv);
    pthread_mutex_unlock(&r->m);
}

/* Drop everything currently queued (used on stream restart). */
static inline void rb_reset(ringbuf_t *r)
{
    pthread_mutex_lock(&r->m);
    r->head = r->tail = r->len = 0;
    pthread_mutex_unlock(&r->m);
}

#endif /* GENESIS_RINGBUF_H */

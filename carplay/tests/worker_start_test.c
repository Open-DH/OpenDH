/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Exercise production main's partial worker-start cleanup without hardware. */
#define main frontend_main
#define pthread_create fake_worker_create
#define pthread_join fake_worker_join
#include "main.c"
#undef main
#undef pthread_create
#undef pthread_join
#include <assert.h>
static int calls, fail_at, joined;
int fake_worker_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *u)
{ (void)a; (void)fn; (void)u; *t = ++calls; return calls == fail_at ? EAGAIN : 0; }
int fake_worker_join(pthread_t t, void **value)
{ (void)value; assert(t >= 1 && t <= 3 && t != (pthread_t)fail_at); ++joined; return 0; }
int main(int argc, char **argv)
{
    char *args[] = {"worker-test", "--no-video", "--no-audio", "--no-touch", NULL};
    assert(argc == 2); fail_at = atoi(argv[1]); assert(fail_at >= 1 && fail_at <= 3);
    assert(frontend_main(4, args) == 1);
    assert(calls == 3 && joined == 2);
    puts("production partial worker-start cleanup: PASS"); return 0;
}

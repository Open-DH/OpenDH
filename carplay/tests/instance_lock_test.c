/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* One frontend per head unit: the lifetime lock with competing processes. */
#include "instance_lock.c"
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>

static void ms(long v) { struct timespec t = { v / 1000, (v % 1000) * 1000000L }; nanosleep(&t, NULL); }

int main(int argc, char **argv)
{
    char lock[512], target[512], byte;
    int p[2], i, owners = 0, st, fd;
    pid_t kid[12], owner = 0;
    assert(argc == 2);
    snprintf(lock, sizeof(lock), "%s/race.lock", argv[1]);

    assert(!pipe(p));
    for (i = 0; i < 12; i++) if (!(kid[i] = fork())) {
        if (instance_lock_acquire(lock) < 0) _exit(73);
        assert(write(p[1], "x", 1) == 1);
        pause(); _exit(0);
    }
    assert(read(p[0], &byte, 1) == 1);
    ms(300);
    for (i = 0; i < 12; i++) {
        if (waitpid(kid[i], &st, WNOHANG) == kid[i]) assert(WEXITSTATUS(st) == 73);
        else { owners++; owner = kid[i]; }
    }
    assert(owners == 1 && instance_lock_acquire(lock) < 0);
    puts("PASS twelve simultaneous starts, one owner");
    kill(owner, SIGKILL); waitpid(owner, &st, 0);
    fd = instance_lock_acquire(lock);
    assert(fd >= 0 && !access(lock, F_OK));
    puts("PASS a killed owner releases the lock");
    if (!(owner = fork())) { execl("/bin/sleep", "sleep", "5", (char *)0); _exit(1); }
    ms(200); close(fd);
    assert((fd = instance_lock_acquire(lock)) >= 0);
    kill(owner, SIGKILL); waitpid(owner, &st, 0);
    puts("PASS a decoder child does not inherit the lock");
    snprintf(target, sizeof(target), "%s/link.lock", argv[1]);
    assert(!symlink(lock, target) && instance_lock_acquire(target) < 0);
    puts("PASS a symlink is refused");
    return 0;
}

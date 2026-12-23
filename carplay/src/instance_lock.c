/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
#define _GNU_SOURCE
#include "instance_lock.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

int instance_lock_acquire(const char *path)
{
    struct stat st;
    int fd = open(path, O_CREAT | O_RDWR | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    if (fstat(fd, &st) < 0) goto fail;
    if (!S_ISREG(st.st_mode) || st.st_uid != geteuid()) {
        errno = EACCES;
        goto fail;
    }
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
        flock(fd, LOCK_EX | LOCK_NB) < 0) goto fail;
    return fd;
fail:
    {
        int saved = errno;
        close(fd);
        errno = saved;
    }
    return -1;
}

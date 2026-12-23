/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Rotate only the frontend's two owned regular-file streams, under stdio lock.
 * Pipes/terminals and arbitrary redirected files are left alone. Checked every
 * status interval: 1 MiB plus one interval's output, with one backup. */
#ifndef GENESIS_OWNED_LOG_H
#define GENESIS_OWNED_LOG_H
#include <fcntl.h>
static int rotate_owned_log(FILE *stream)
{
    char link[64], path[1024], backup[1028];
    struct stat st;
    ssize_t n;
    int fd = fileno(stream), fresh, result = 0;
    flockfile(stream);
    fflush(stream);
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 1048576) goto done;
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    n = readlink(link, path, sizeof(path) - 1);
    if (n <= 0 || n >= (ssize_t)sizeof(path) - 1) goto done;
    path[n] = 0;
    { const char *base = strrchr(path, '/');
      if (!base || (strcmp(base + 1, "run.log") && strcmp(base + 1, "alsa.log"))) goto done;
    }
    snprintf(backup, sizeof(backup), "%s.1", path);
    if (rename(path, backup) != 0) goto done;
    fresh = open(path, O_WRONLY | O_CREAT | O_APPEND, st.st_mode & 0777);
    if (fresh < 0) { rename(backup, path); goto done; }
    if (dup2(fresh, fd) >= 0) result = 1;
    else { unlink(path); rename(backup, path); }
    close(fresh);
done:
    funlockfile(stream);
    return result;
}
#endif

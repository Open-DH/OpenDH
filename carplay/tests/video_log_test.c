/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* The decoder's log is capped at 1 MiB, keeping its first 8 KiB (which hold PLAYING). */
static char gst_log[512];
#define GST_LOG_PATH gst_log
#include "video.c"
#include <assert.h>
int main(int argc, char **argv)
{
    static char block[4096];
    struct stat st;
    char old[520];
    int fd, i;
    assert(argc == 2);
    snprintf(gst_log, sizeof(gst_log), "%s/gst.log", argv[1]);
    fd = open(gst_log, O_CREAT | O_WRONLY | O_APPEND, 0600);
    assert(fd >= 0 && write(fd, "PLAYING", 7) == 7);
    memset(block, 'x', sizeof(block));
    for (i = 0; i < 256; i++) assert(write(fd, block, sizeof(block)) == (ssize_t)sizeof(block));
    video_bound_log(); assert(!fstat(fd, &st) && st.st_size == 8192);
    assert(write(fd, "after", 5) == 5 && !fstat(fd, &st) && st.st_size == 8197);
    snprintf(old, sizeof(old), "%s.1", gst_log);
    assert(!stat(old, &st));
    g_pipeline_started = 1; assert(video_playing());
    close(fd);
    puts("PASS decoder log cap");
    return 0;
}

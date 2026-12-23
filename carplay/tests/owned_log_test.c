/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* run.log rotates at 1 MiB with one backup; pipes and other files are left alone. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "owned_log.h"
int main(int argc, char **argv)
{
    char path[512], other[512];
    struct stat st;
    FILE *f;
    int i;
    assert(argc == 2);
    snprintf(path, sizeof(path), "%s/run.log", argv[1]);
    snprintf(other, sizeof(other), "%s/other.txt", argv[1]);
    f = fopen(path, "a"); assert(f);
    for (i = 0; i < 1048576; ++i) fputc('x', f);
    assert(rotate_owned_log(f) == 1); fputs("after", f); fflush(f);
    assert(!fstat(fileno(f), &st) && st.st_size == 5);
    for (i = 0; i < 1048576; ++i) fputc('y', f);
    assert(rotate_owned_log(f) == 1); fclose(f);
    assert(!stat(path, &st) && st.st_size == 0);
    strcat(path, ".1"); assert(!stat(path, &st) && st.st_size == 1048581);
    f = fopen(other, "a"); assert(f);
    for (i = 0; i < 1048577; ++i) fputc('z', f);
    assert(rotate_owned_log(f) == 0); fclose(f);
    puts("PASS log rotation");
    return 0;
}

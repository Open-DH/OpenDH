/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* EVIOCGRAB takes its flag as the ioctl argument itself: non-zero grabs, 0 releases. Passing
 * a pointer makes every "release" a second grab, and the factory never gets its keys back. */
#define ioctl fake_ioctl
#include "uinput_relay.c"
#undef ioctl
#include <assert.h>
#include <stdarg.h>
static unsigned long last_arg = 99;
int fake_ioctl(int fd, unsigned long req, ...)
{ va_list a; (void)fd; (void)req; va_start(a, req); last_arg = va_arg(a, unsigned long); va_end(a); return 0; }
int main(void)
{
    assert(linux_grab(3, 1) == 0 && last_arg == 1);
    assert(linux_grab(3, 0) == 0 && last_arg == 0);
    assert(linux_grab(-1, 0) == -1);
    puts("PASS grab and release arguments");
    return 0;
}

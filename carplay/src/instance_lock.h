/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
#ifndef GENESIS_INSTANCE_LOCK_H
#define GENESIS_INSTANCE_LOCK_H

/* Returns a lifetime-held, close-on-exec fd, or -1 (errno explains why).
 * Never unlink the lock path, including on exit. Kernel locks release on death.
 */
int instance_lock_acquire(const char *path);

#endif

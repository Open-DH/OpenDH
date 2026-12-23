#!/bin/sh
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# Per-boot sequence for a PROVISIONED development unit (template; it has
# run in an emulator, never in a car).  Run as root, once, from the startup hook:
#
#   1. gdh boot     (as meego) finish an interrupted transaction, or roll back an
#                   update that was never confirmed healthy
#   2. guard mount  (root)     apply signed UI overlays, fail closed
#   3. hooks        (as meego) start installed components
#   4. wait for the factory UI, then gdh health (as meego); only on success the
#                   root guard records this boot as healthy
#
# Configuration (root-owned, optional): $B/glue.conf sets UI_PROCS (process names
# that must be running), UI_TIMEOUT and SETTLE (seconds).
R=${GDH_ROOT:-}
B=${GDH_BOOT_STATE:-$R/rw_data/opendh}
GDH_HOME=${GDH_HOME:-/home/meego/opendh/gdh}
PY=${GDH_PYTHON:-/usr/bin/python2.6}
OWNER=${GDH_OWNER:-meego}
UI_PROCS="UIStateManagerDaemon AppHomeMenu"
UI_TIMEOUT=90
SETTLE=5
[ -f "$B/glue.conf" ] && . "$B/glue.conf"
LOG=$B/boot_glue.log

boot_id() { cat /proc/sys/kernel/random/boot_id; }
say() { echo "$(date -u +%Y-%m-%dT%H:%M:%SZ) $*" >> "$LOG"; }
# The factory `su` reports success when its command dies on a signal; `exit $?`
# keeps the shell in between so a killed gdh is never read as healthy.
as_owner() { su "$OWNER" -c "$1; exit \$?" >> "$LOG" 2>&1; }
gdh() { as_owner "$PY -E $GDH_HOME/bin/gdh $1"; }

: > "$LOG"
rm -f "$B/boot_done"
say "boot glue start"

gdh boot
rc=$?
say "gdh boot: $rc"
if [ "$rc" = 5 ] && [ ! -e "$B/hold" ]; then
    # The interrupted or unconfirmed version is gone, so the latch it caused
    # no longer describes what is installed.
    sh "$B/boot_guard.sh" resume >> "$LOG" 2>&1
    say "guard latch cleared after recovery"
fi

sh "$B/boot_guard.sh" mount >> "$LOG" 2>&1
say "guard mount: $?"

if [ ! -e "$B/safe_mode" ]; then
    gdh "boot --start-hooks"
    say "hooks: $?"
fi

ui_up() {
    for p in $UI_PROCS; do
        pidof "$p" > /dev/null 2>&1 || return 1
    done
    return 0
}
n=0
while ! ui_up; do
    n=$((n + 1))
    if [ "$n" -gt "$UI_TIMEOUT" ]; then
        say "UI not observed within ${UI_TIMEOUT}s; boot left unacknowledged"
        boot_id > "$B/boot_done"
        exit 0
    fi
    sleep 1
done
sleep "$SETTLE"

if [ -e "$B/safe_mode" ]; then
    say "safe mode: no health acknowledgement"
else
    gdh health
    rc=$?
    say "gdh health: $rc"
    if [ "$rc" = 0 ]; then
        sh "$B/boot_guard.sh" healthy >> "$LOG" 2>&1
        say "boot acknowledged healthy"
    fi
fi
boot_id > "$B/boot_done"

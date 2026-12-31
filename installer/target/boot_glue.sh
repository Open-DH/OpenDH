#!/bin/sh
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# Per-boot sequence for a PROVISIONED development unit (template; it has
# run in an emulator, never in a car).  Run as root, once, from the startup hook:
#
#   1. gdh boot     (as meego) finish an interrupted transaction, or roll back an
#                   update that was never confirmed healthy
#   2. guard mount  (root)     apply signed UI overlays, fail closed
#      guard home   (root)     then the signed HOME wheel entries, if installed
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
guard_rc=$?
say "guard mount: $guard_rc"
# 3: the guard is in safe mode but could not record why.
paused() { [ -e "$B/safe_mode" ] || [ "$guard_rc" = 3 ]; }

if ! paused; then
    sh "$B/boot_guard.sh" home >> "$LOG" 2>&1
    say "guard home: $?"
fi

if ! paused; then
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

if paused; then
    say "safe mode: no health acknowledgement"
    # Missed boots latched it: tell the owner and offer to turn OpenDH back on.
    # Every other reason needs repair first, so nothing is offered for those.
    NOTICE=${GDH_NOTICE:-/home/meego/opendh/apps/installer/installer}
    case "$(cat "$B/safe_mode" 2>/dev/null)" in
    boot_pending=*)
        # An applet from before this mode would open its normal screen at once.
        # A start that ended without the applet closing by itself is counted: the
        # car was switched off first, or the applet hung or crashed. After three in
        # a row it opens only every fifth start, so a broken one is rarely over the
        # factory screens and the owner never loses the way back.
        ANSWERED=$R/home/meego/.gdh/notice_closed
        TRIES=$B/notice_tries
        if [ -e "$ANSWERED" ] || [ -L "$ANSWERED" ]; then rm -f "$ANSWERED" "$TRIES"; fi
        t=$(cat "$TRIES" 2>/dev/null)
        case "$t" in ''|0*|*[!0-9]*|???*) t=0 ;; esac
        t=$((t + 1))
        if [ -x "$NOTICE" ] && grep -q -- --paused "$NOTICE" 2>/dev/null; then
            if [ "$t" -ge 95 ]; then echo 5; else echo "$t"; fi > "$TRIES"
            sync
            if [ "$t" -le 3 ] || [ $((t % 5)) = 0 ]; then
                as_owner "HOME=/home/meego DISPLAY=:0 XAUTHORITY=/home/meego/.Xauthority setsid $NOTICE --paused </dev/null >/tmp/opendh-paused.log 2>&1 & :"
                say "paused notice: $?"
            else
                say "paused notice: not opened on unanswered start $t"
            fi
        fi
        ;;
    esac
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

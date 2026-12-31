#!/bin/sh
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# ao-launchd.start.sh - start the AO Home tile launcher service on the head unit.
#
#   sh /home/meego/ao_mods/ao-launchd.start.sh
#
# The service binds 127.0.0.1:8899 only (see the SECURITY note in ao-launchd.py).
# Safe to run twice: it refuses to start a second copy.
D=/home/meego/ao_mods
PIDF="$D/ao-launchd.pid"
LOGF="$D/ao-launchd.log"
PY=/usr/bin/python2
[ -x "$PY" ] || PY=/usr/bin/python

mkdir -p "$D"

# The persistent PID file is a hint, never process identity. A normal boot can
# reuse its number for an unrelated factory process; zombies are not services.
launcher_alive() {
    case "$1" in ''|*[!0-9]*) return 1 ;; esac
    [ -r "/proc/$1/cmdline" ] && [ -r "/proc/$1/stat" ] || return 1
    state=$(awk '{print $3}' "/proc/$1/stat" 2>/dev/null)
    [ "$state" != Z ] && [ -n "$state" ] || return 1
    tr '\000' '\n' < "/proc/$1/cmdline" 2>/dev/null | grep -Fxq "$D/ao-launchd.py"
}

if [ -f "$PIDF" ]; then
    OLD=$(cat "$PIDF" 2>/dev/null)
    if launcher_alive "$OLD"; then
        echo "ao-launchd already running (pid $OLD)"
        exit 0
    fi
fi

if [ ! -f "$D/ao-launchd.py" ]; then
    echo "ERROR: $D/ao-launchd.py not found" >&2
    exit 1
fi

cd "$D" || exit 1
# The daemon owns its PID file after bind, and its lifetime lock arbitrates
# concurrent starters. Do not overwrite that PID with an unready child's PID.
# log() opens/rotates LOGF itself. Redirecting its stdout back to LOGF doubled
# every record and kept an old, potentially unlinked log inode open forever.
nohup "$PY" "$D/ao-launchd.py" </dev/null 3>&- >/dev/null 2>> "$LOGF" &
NEW=$!
sleep 1
ACTUAL=$(cat "$PIDF" 2>/dev/null)
if launcher_alive "$ACTUAL"; then
    echo "ao-launchd running (pid $ACTUAL) on http://127.0.0.1:8899/"
    echo "log: $LOGF"
else
    echo "ERROR: ao-launchd died immediately - see $LOGF" >&2
    tail -20 "$LOGF" 2>/dev/null
    exit 1
fi

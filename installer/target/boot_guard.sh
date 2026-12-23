#!/bin/sh
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# Privileged boot guard template. An integration must call mount before the UI,
# run the launcher as meego, and acknowledge healthy only after observing the UI.
# hold suppresses activation across reboots until the operator calls resume.
R=${GDH_ROOT:-}
if [ -n "$R" ] && [ "$R" != "/" ]; then
    S=$R/home/meego/.gdh
    HOME_TREE=$R/home
    B=${GDH_BOOT_STATE:-$R/rw_data/opendh}
    MOUNT=${GDH_MOUNT:-/bin/mount}
    UMOUNT=${GDH_UMOUNT:-/bin/umount}
    SHA=${GDH_SHA256:-sha256sum}
    TMO=${GDH_TIMEOUT:-10}
    PY=${GDH_PYTHON:-python2.6}
    VERIFY=${GDH_VERIFY:-$B/verify_pins.py}
    TRUST=${GDH_TRUSTED_PUB:-$B/trusted_ed25519.pub}
else
    R=
    S=/rw_data/home/meego/.gdh
    HOME_TREE=/rw_data/home
    B=/rw_data/opendh
    MOUNT=/bin/mount
    UMOUNT=/bin/umount
    SHA=sha256sum
    TMO=10
    PY=/usr/bin/python2.6
    VERIFY=$B/verify_pins.py
    TRUST=$B/trusted_ed25519.pub
    PATH=/bin:/usr/bin:/sbin:/usr/sbin
    export PATH
    unset PYTHONHOME PYTHONPATH PYTHONSTARTUP PYTHONUSERBASE
    cd / || exit 0
fi
ACT=$S/activations

log() { echo "gdh-guard: $*"; }
hash_of() { "$SHA" "$1" 2>/dev/null | cut -d' ' -f1; }
hash_is() { [ "$(hash_of "$1")" = "$2" ]; }
run_bounded() {
    "$PY" $python_options "$VERIFY" --run "$TMO" "$@"
}
is_mounted() {
    awk -v target="$1" '$2 == target { found = 1 } END { exit !found }' "$R/proc/mounts" 2>/dev/null
}
safe_mode() {
    log "SAFE MODE: $1 (factory UI requested)"
    printf '%s\n' "$1" > "$B/safe_mode"
    exit 0
}
protected() {
    [ ! -L "$1" ] && [ "$(stat -c '%u:%a' "$1" 2>/dev/null)" = "$2" ]
}

case "${1:-}" in
mount|healthy|hold|resume) ;;
*) echo "usage: boot_guard.sh mount|healthy|hold|resume" >&2; exit 2 ;;
esac
[ -d "$B" ] || { log "SKIP: root boot-state dir missing ($B)"; exit 0; }
[ ! -L "$B" ] || { log "SKIP: boot-state dir is a symlink"; exit 0; }
if [ -z "$R" ]; then
    parent_mode=$(stat -c '%a' /rw_data 2>/dev/null)
    [ "$(id -u)" = 0 ] && protected "$B" 0:700 &&
        [ ! -L /rw_data ] && [ "$(stat -c '%u' /rw_data 2>/dev/null)" = 0 ] &&
        [ -n "$parent_mode" ] && [ "$((0$parent_mode & 022))" = 0 ] || {
        log "SKIP: boot-state directory must be root-owned mode 0700"
        exit 0
    }
fi
case "$1" in
healthy)
    [ -f "$B/boot_pending" ] && [ ! -e "$B/safe_mode" ] && [ ! -e "$B/hold" ] &&
        rm -f "$B/boot_pending"
    exit 0
    ;;
hold)
    : > "$B/hold" || exit 1
    sync
    exit 0
    ;;
resume)
    # Explicit operator action after checking the installed state in maintenance.
    rm -f "$B/boot_pending" "$B/safe_mode" "$B/hold" || exit 1
    sync
    exit 0
    ;;
esac

[ ! -e "$B/hold" ] || safe_mode "operator maintenance hold"
[ ! -e "$S/journal.json" ] || safe_mode "interrupted transaction (journal.json present)"
[ ! -e "$B/safe_mode" ] || safe_mode "latched until operator resumes"
[ -d "$ACT" ] && [ ! -L "$S" ] && [ ! -L "$ACT" ] || exit 0
set -- "$ACT"/*.json
[ -f "$1" ] || exit 0
[ "$#" -le 8 ] || safe_mode "too many activations"
[ -f "$VERIFY" ] && [ -f "$TRUST" ] || safe_mode "verifier or trust anchor missing"
if [ -z "$R" ]; then
    protected "$VERIFY" 0:600 && protected "$TRUST" 0:600 ||
        safe_mode "verifier and anchor must be root-owned mode 0600"
    [ -r /proc/mounts ] || safe_mode "mount table unavailable"
fi
command -v "$PY" >/dev/null 2>&1 || safe_mode "Python verifier unavailable"

n=0
[ -f "$B/boot_pending" ] && n=$(cat "$B/boot_pending" 2>/dev/null)
case "$n" in ''|*[!0-9]*|????*) n=2 ;; esac
n=$((n + 1))
# On target the trusted interpreter uses the factory standard library.
if [ -z "$R" ]; then
    python_options="-E -s -B"
else
    python_options=
fi
run_bounded "$PY" $python_options "$VERIFY" --pending "$B" "$n" ||
    safe_mode "could not persist boot attempt"
[ "$n" -lt 2 ] || safe_mode "boot_pending=$n (previous boot did not become healthy)"

# Remove old private snapshots only with no project overlay already mounted.
if [ -z "$R" ] && awk '$2 ~ "^/app/share/AppHomeMenu/qml/" {found=1} END {exit !found}' /proc/mounts; then
    safe_mode "factory UI overlay is already mounted"
fi
rm -f "$B"/overlay-* || safe_mode "snapshot cleanup failed"
for f in "$@"; do
    if ! pins=$(run_bounded "$PY" $python_options "$VERIFY" --stage "$TRUST" "$HOME_TREE" "$B" "${f##*/}"); then
        log "SKIP $f: signature, activation schema or overlay file hash mismatch"
        continue
    fi
    printf '%s\n' "$pins" | while read -r target stock result source; do
        [ -n "$target" ] || continue
        t=$R$target
        if is_mounted "$target"; then
            if hash_is "$t" "$result"; then log "ok (already mounted) $target"
            else log "SKIP $target: mounted content does not match pin"; fi
            continue
        fi
        if [ -z "$R" ] && [ "$(readlink -f "$t")" != "$t" ]; then
            log "SKIP $target: factory target is a symlink or unavailable"
            continue
        fi
        if [ -L "$t" ] || ! hash_is "$t" "$stock"; then log "SKIP $target: stock hash mismatch"; continue; fi
        [ ! -e "$S/journal.json" ] || break
        if run_bounded "$MOUNT" --bind "$source" "$t"; then
            if hash_is "$t" "$result"; then
                log "mounted $target"
                continue
            fi
            log "SKIP $target: post-mount hash mismatch"
        else
            log "SKIP $target: mount failed or timed out"
        fi
        # A failed or terminated mount process may already have installed the bind.
        if is_mounted "$target" || ! hash_is "$t" "$stock"; then
            if run_bounded "$UMOUNT" "$t" && ! is_mounted "$target" && hash_is "$t" "$stock"; then
                log "restored stock $target after failed mount"
            else
                safe_mode "could not confirm stock after failed mount $target"
            fi
        fi
    done
    [ ! -e "$B/safe_mode" ] || exit 0
done
exit 0

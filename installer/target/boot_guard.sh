#!/bin/sh
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# Privileged boot guard template. An integration must call mount before the UI,
# run the launcher as meego, and acknowledge healthy only after observing the UI.
# hold suppresses activation across reboots until the operator calls resume.
# One boot without a healthy factory UI changes nothing; two in a row latch safe
# mode. The owner can lift that latch (only that one) from the screen, which
# leaves a request in .gdh for the next start.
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
latched_by_boots() {
    case "$(cat "$B/safe_mode" 2>/dev/null)" in boot_pending=*) return 0 ;; esac
    return 1
}
safe_mode() {
    log "SAFE MODE: $1 (factory UI requested)"
    # Written aside and renamed: a power cut never leaves an empty reason.
    if printf '%s\n' "$1" > "$B/safe_mode.new" && sync &&
        mv -f "$B/safe_mode.new" "$B/safe_mode" && sync; then
        exit 0
    fi
    rm -f "$B/safe_mode.new"
    log "could not record safe mode"
    exit 3                                   # the glue treats this as paused
}
protected() {
    [ ! -L "$1" ] && [ "$(stat -c '%u:%a' "$1" 2>/dev/null)" = "$2" ]
}

case "${1:-}" in
mount|home|healthy|hold|resume|keeper) ;;
*) echo "usage: boot_guard.sh mount|home|healthy|hold|resume" >&2; exit 2 ;;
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
        rm -f "$B/boot_pending" && sync
    exit 0
    ;;
hold)
    : > "$B/hold" || exit 1
    sync
    exit 0
    ;;
resume)
    # Explicit operator action after checking the installed state in maintenance.
    rm -f "$B/boot_pending" "$B/safe_mode" "$B/hold" "$B/notice_tries" || exit 1
    sync
    exit 0
    ;;
esac

# Root, started by `home`. Keeps a HOME on screen. The factory does not restart a
# HOME that dies at once, so if ours fails: remove the mount and make sure the
# factory program is running, starting it ourselves if need be. It does that once,
# then exits. The third failing boot in a row disables that release.
home_keeper() {
Z=$B/home_native
UILOG=$R/log_data/log/log.log
S=$R/tmp/opendh-home
R=$R/tmp/opendh-boot
YOUNG=180
ARGS="bg -vext_display :0.2 -l:7 -cv:1 -vv:0 -screen :front -pst:1 -lm:0 -evv:0 -bdv:0"
log() { echo "keeper $(cut -d. -f1 /proc/uptime)s: $*" >> $R/log; }
home_pid() { pidof -x AppHomeMenu | awk '{print $1}'; }

# Some other factory app is up, so the screen manager is starting apps and a
# missing HOME is HOME's own failure.
others_run() {
    ps -eo args= | awk '$1 ~ "^/app/bin/App" && $1 !~ "AppHomeMenu" { n = 1 } END { exit !n }'
}

# One failed boot. The count is replaced atomically and flushed, so that cutting
# power does not lose it; disabling restarts it, so deleting `disabled` gives
# three more boots.
strike() {
    [ -z "$struck" ] || return 0
    struck=1
    n=$(cat $Z/strikes 2>/dev/null)
    case "$n" in ''|*[!0-9]*) n=0 ;; esac
    n=$((n + 1))
    log "failed boot $n of 3 before the feature is disabled"
    rm -f $Z/strikes.new
    echo $n > $Z/strikes.new && sync && mv -f $Z/strikes.new $Z/strikes
    if [ $n -ge 3 ]; then
        rm -f $Z/disabled
        cat $R/release > $Z/disabled 2>/dev/null || touch $Z/disabled
        sync && rm -f $Z/strikes
        log "disabled: delete $Z/disabled to try again"
    fi
    sync
}

# Plain factory HOME: the program without our library.
plain() {
    case "$(readlink /proc/$1/exe)" in
    */AppHomeMenu) ! grep -q odh_homeicons /proc/$1/maps ;;
    *) return 1 ;;
    esac
}

# Healthy, or plain.
good() {
    [ "$(cat $S/healthy 2>/dev/null)" = "$1" ] || plain $1
}

# UISH's environment, for running something as it would (user meego, its bus).
uish_env() {
    u=$(pidof UIStateManagerDaemon | awk '{print $1}')
    [ -n "$u" ] || return 1
    tr '\0' '\n' < /proc/$u/environ | grep -E '^[A-Za-z_]+=' |
        sed "s/'/'\\\\''/g; s/^\([A-Za-z_]*\)=\(.*\)$/export \1='\2'/" > $R/env.sh
    chmod 644 $R/env.sh
}

# A replacement HOME draws nothing until told to. Only tell it when the last
# screen UISH asked for was HOME, so it never covers another app.
show_home() {
    sleep 5
    case "$(grep -a 'ID\[2\],S\[APP_UI_MANAGER\],T\[' $UILOG 2>/dev/null | tail -n 1)" in
    *'T[MAIN_MENU]'*) ;;
    *) log "another screen is in front: left as is"; return ;;
    esac
    uish_env && su meego -s /bin/sh -c ". $R/env.sh; python $R/show_home.py" &&
        log "asked HOME to draw"
}

# The factory's own fault, seen on a stock unit: its screen manager dereferences an
# unset field and HOME never comes up. That says nothing about our icons.
factory_crash() {
    dmesg 2>/dev/null | grep -q 'UIStateManager.*ip 0*817e7a5'
}

recover() {
    log "$*: removing the mount"
    umount -l /app/bin/AppHomeMenu
    if [ "$*" = "HOME is not running" ] && factory_crash; then
        log "the known factory crash: not counted against the icons"
    else
        strike
    fi
    for p in $(pidof -x AppHomeMenu); do kill -9 $p; done
    # A HOME that had been running is restarted by UISH; give it the chance.
    i=0
    while [ $i -lt 8 ]; do
        sleep 1
        i=$((i + 1))
        [ -n "$(home_pid)" ] && sleep 3 && [ -n "$(home_pid)" ] &&
            { log "UISH restarted factory HOME"; show_home; return; }
    done
    # Verified, and retried: early in a boot a start can fail.
    for try in 1 2 3 4 5 6; do
        if uish_env; then
            su meego -s /bin/sh -c ". $R/env.sh; cd /home/meego; setsid /app/bin/AppHomeMenu $ARGS </dev/null >/dev/null 2>&1 &"
            sleep 5
            [ -n "$(home_pid)" ] && { log "started factory HOME by hand, pid $(home_pid)"; show_home; return; }
        fi
        log "start $try gave no HOME"
        sleep 10
        [ -n "$(home_pid)" ] && { log "UISH started factory HOME"; show_home; return; }
    done
    log "could not start HOME; the next boot is factory"
}

echo $$ > $R/keeper.pid
uish= gone=0 bad=0 last= seen= cleared= struck= fell=0 mine= since=0 ours= young=0
while :; do
    sleep 2
    # No screen manager, or a new one: nothing here is HOME's doing. Start over.
    u=$(pidof UIStateManagerDaemon | awk '{print $1}')
    [ -n "$u" ] || { gone=0 bad=0 fell=0; continue; }
    [ "$u" = "$uish" ] || { uish=$u gone=0 bad=0 seen= mine= young=0; }
    p=$(home_pid)
    if [ -z "$p" ]; then
        if others_run; then gone=$((gone + 2)); else gone=0; fi
    else
        gone=0
        seen=1
        a=$(tr '\0' ' ' < /proc/$p/cmdline | sed -n 's/^.*AppHomeMenu \(bg .*\)$/\1/p')
        [ -n "$a" ] && ARGS=$a
        now=$(cut -d. -f1 /proc/uptime)
        if [ "$p" != "$mine" ]; then
            if [ -n "$ours" ] && [ $((now - since)) -lt $YOUNG ]; then
                young=$((young + 1))
                log "our HOME died after $((now - since))s ($young of 3 this boot)"
            fi
            mine=$p since=$now ours=
        fi
        if grep -q odh_homeicons /proc/$p/maps 2>/dev/null; then ours=1
        elif plain $p; then ours=; fi
        if [ -z "$cleared" ] && [ -n "$ours" ] && [ $((now - since)) -ge $YOUNG ] &&
            [ "$(cat $S/healthy 2>/dev/null)" = "$p" ]; then
            rm -f $Z/strikes
            cleared=1
        fi
    fi
    if [ $young -ge 3 ]; then
        recover "HOME keeps crashing"
        exit 0
    fi
    # Plain HOME although a start of ours was never healthy (the library removes
    # tries when it is): it was given up on for this boot.
    if [ -n "$p" ] && [ -s $S/tries ] && [ ! -e $Z/disabled ] && plain $p; then
        fell=$((fell + 2))
        if [ $fell -ge 10 ]; then strike; fi
    else
        fell=0
    fi
    # The factory restarts a crashed HOME within about 8 s. Before any HOME has
    # been seen, give a slow boot plenty of time.
    if { [ -n "$seen" ] && [ $gone -ge 20 ]; } || [ $gone -ge 90 ]; then
        recover "HOME is not running"
        exit 0
    fi
    # A HOME process that stays neither healthy nor plain factory is stuck.
    [ "$p" = "$last" ] || bad=0
    last=$p
    if [ -n "$p" ] && ! good $p; then bad=$((bad + 2)); else bad=0; fi
    if [ $bad -ge 60 ]; then
        recover "HOME never became healthy"
        exit 0
    fi
done
}
if [ "$1" = keeper ]; then      # internal: only `home` starts it
    home_keeper
    exit 0
fi

# OpenDH's own entries in the factory HOME wheel, from the signed component
# home-native. Anything unexpected leaves the factory wheel, where the Home screen
# draws OpenDH's buttons instead. Run after `mount`, before the factory UI.
home_wheel() {
    D=$HOME_TREE/meego/opendh/apps/home_native
    Z=$B/home_native               # root's: failure count and the disabled mark
    RUN=$R/tmp/opendh-boot         # root's: verified copies and the log
    STATE=$R/tmp/opendh-home       # HOME's (user meego): state and log
    t=/app/bin/AppHomeMenu
    qml=$R/app/share/AppHomeMenu/qml/DHAVN_AppHomeScreen_Main.qml
    [ ! -e "$B/safe_mode" ] && [ ! -e "$B/hold" ] && [ ! -e "$S/journal.json" ] || return 0
    [ -f "$D/home.manifest" ] && [ ! -L "$D" ] || return 0
    is_mounted "$t" && return 0
    rm -rf "$RUN" "$STATE"
    mkdir -m 755 "$RUN" && mkdir -m 755 "$STATE" || return 0
    [ -n "$R" ] || chown -h meego:meego "$STATE" || return 0
    skip() { echo "not mounted, HOME is factory: $*" >> "$RUN/log"; log "HOME wheel: $*"; return 0; }
    [ -f "$VERIFY" ] && [ -f "$TRUST" ] || { skip "verifier or trust anchor missing"; return 0; }
    if [ -z "$R" ]; then python_options="-E -s -B"; else python_options=; fi
    mkdir -m 755 "$RUN/stock" || return 0
    facts=$(run_bounded "$PY" $python_options "$VERIFY" --native "$TRUST" "$HOME_TREE" "$RUN") ||
        { skip "a file is missing or not the signed one"; return 0; }
    release=$(printf '%s\n' "$facts" | sed -n 's/^release //p')
    mkdir -p -m 700 "$Z" || { skip "no state folder"; return 0; }
    # The owner's request (Manager) to try the icons again: the name is removed, never read.
    req=$S/home_icons_request
    if [ ! -L "$S" ] && { [ -e "$req" ] || [ -L "$req" ]; }; then
        rm -f "$req" "$Z/disabled" "$Z/strikes" && log "HOME wheel: tried again at the owner's request"
    fi
    # Three failing boots disable one release; an update gets a fresh start.
    if [ -e "$Z/disabled" ]; then
        if [ "$(cat "$Z/disabled" 2>/dev/null)" = "$release" ]; then
            skip "disabled after failures: remove $Z/disabled"
            return 0
        fi
        rm -f "$Z/disabled" "$Z/strikes"
    fi
    echo "$release" > "$RUN/release"
    hash_is "$R$t" "$(printf '%s\n' "$facts" | sed -n 's/^home //p')" ||
        { skip "unknown HOME build"; return 0; }
    printf '%s\n' "$facts" | grep -q "^screen $(hash_of "$qml")\$" || { skip "unknown Home screen"; return 0; }
    for f in AppHomeMenu.wrapper slots.sh; do
        sh -n "$RUN/$f" || { skip "$f has a syntax error"; return 0; }
    done
    : > "$RUN/stock/AppHomeMenu"
    run_bounded "$MOUNT" --bind "$R$t" "$RUN/stock/AppHomeMenu" ||
        { skip "cannot keep the factory program"; return 0; }
    # Rehearsal, as the user HOME runs as. Only the factory program with our library
    # loaded answers 42 (the library exits before main).
    if [ -z "$R" ]; then
        run_bounded su meego -s /bin/sh -c "ODH_SELFTEST=1 exec $RUN/AppHomeMenu.wrapper" >/dev/null 2>&1
    else
        ODH_SELFTEST=1 run_bounded "${GDH_REHEARSE:-false}" "$RUN/AppHomeMenu.wrapper"
    fi
    rc=$?
    [ "$rc" = 42 ] || { skip "rehearsal ended with status $rc, not 42"; return 0; }
    if [ -z "$R" ]; then
        setsid sh "$0" keeper </dev/null >/dev/null 2>&1 &
        sleep 1
        [ -e "$RUN/keeper.pid" ] || { skip "keeper did not start"; return 0; }
    fi
    run_bounded "$MOUNT" --bind "$RUN/AppHomeMenu.wrapper" "$R$t" || { skip "mount failed"; return 0; }
    [ -n "$R" ] || ! pidof AppHomeMenu >/dev/null ||
        echo "HOME was already running: ours from its next start" >> "$RUN/log"
    echo "mounted after rehearsal" >> "$RUN/log"
    log "HOME wheel mounted"
}
if [ "$1" = home ]; then
    home_wheel
    exit 0
fi

# The owner's request lifts only the missed-boot latch, and is used once. The
# directory belongs to meego: remove the name itself, never follow or read it.
REQ=$S/resume_request
if [ ! -L "$S" ] && { [ -e "$REQ" ] || [ -L "$REQ" ]; }; then
    if [ ! -e "$B/hold" ] && latched_by_boots; then
        rm -f "$B/boot_pending" "$B/safe_mode" "$B/notice_tries" && log "resumed at the owner's request"
        sync
    fi
    rm -f "$REQ"
fi

[ ! -e "$B/hold" ] || safe_mode "operator maintenance hold"
[ ! -e "$S/journal.json" ] || safe_mode "interrupted transaction (journal.json present)"
# Keep the recorded reason: it decides what the owner is offered.
if [ -e "$B/safe_mode" ]; then
    log "SAFE MODE: latched until resumed ($(cat "$B/safe_mode" 2>/dev/null))"
    exit 0
fi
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
case "$n" in ''|*[!0-9]*|????*) n=2 ;; esac   # unreadable count: latch
n=$((n + 1))
# On target the trusted interpreter uses the factory standard library.
if [ -z "$R" ]; then
    python_options="-E -s -B"
else
    python_options=
fi
run_bounded "$PY" $python_options "$VERIFY" --pending "$B" "$n" ||
    safe_mode "could not persist boot attempt"
[ "$n" -lt 3 ] || safe_mode "boot_pending=$n (the last two boots did not become healthy)"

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
    [ "$?" != 3 ] || exit 3              # safe_mode left the loop's subshell unrecorded
    [ ! -e "$B/safe_mode" ] || exit 0
done
exit 0

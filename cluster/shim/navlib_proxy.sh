#!/bin/sh
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# Loads the navigation shim into AppNavi alone (option P). OFFLINE PROTOTYPE, NOT INSTALLED.
#   arm     before the UI starts AppNavi: put the shim in AppNavi's own library folder
#   settle  after arm, in the background: once AppNavi has loaded it, take both mounts away
#   disarm  take both mounts away now
# Only bind mounts: no write to the system partition or the SD card, AppNavi and its signature
# untouched. Any doubt leaves the factory's own start. After settle, an AppNavi restart is factory.
S=/home/meego/cnshim
APP=/navi/Bin/AppNavi
LIB=/navi/Lib/libredEngine3D.so
KEEP=$S/navlib
REAL=$KEEP/libredEngine3D.so
PROXY=$S/libredEngine3D.so
BAD=$S/navlib_failed
APPSHA=@APPSHA@
LIBSHA=@LIBSHA@
PROXYSHA=@PROXYSHA@
WAIT=180    # seconds settle waits for AppNavi
WATCH=20    # seconds AppNavi must then stay up, or the shim is not armed again

hash_is() { [ -f "$1" ] && [ "$(sha256sum < "$1" | cut -d' ' -f1)" = "$2" ]; }
mounted() { grep -q " $(readlink -f "$1") " /proc/mounts; }    # /home is a symlink; mounts list the real path
engines() { awk '/libredEngine3D\.so/ {print $4, $5}' "/proc/$1/maps" 2>/dev/null | sort -u | wc -l; }
navi_pid() {
 for p in /proc/[0-9]*; do
  [ "$(readlink "$p/exe" 2>/dev/null)" = "$APP" ] && { echo "${p#/proc/}"; return 0; }
 done
 return 1
}
# The proxy goes first: with the proxy in place and the real library gone, AppNavi cannot start.
disarm() {
 if mounted "$LIB"; then umount -l "$LIB" || return 1; sleep "${1:-0}"; fi
 if mounted "$KEEP"; then umount -l "$KEEP" || return 1; fi
 return 0
}
arm() {
 [ -f "$S/enable_navlib" ] || { echo 'not enabled'; return 1; }
 [ ! -e "$BAD" ] || { echo 'AppNavi did not stay up with it last time; not armed'; return 1; }
 if mounted "$LIB" || mounted "$KEEP"; then echo 'already mounted; left alone'; return 1; fi
 if navi_pid > /dev/null; then echo 'AppNavi already running; not armed'; return 1; fi
 hash_is "$APP" "$APPSHA" && hash_is "$LIB" "$LIBSHA" && hash_is "$PROXY" "$PROXYSHA" || { echo 'unknown file version; not armed'; return 1; }
 mkdir -p "$KEEP" && mount -n --bind /navi/Lib "$KEEP" || return 1
 if hash_is "$REAL" "$LIBSHA" && mount -n --bind "$PROXY" "$LIB" && hash_is "$LIB" "$PROXYSHA" && hash_is "$REAL" "$LIBSHA"; then
  echo armed; return 0
 fi
 disarm; echo 'mount failed; factory library restored'; return 1
}
settle() {
 mounted "$LIB" || { echo 'not armed'; return 1; }
 n=0; p=
 while [ $n -lt $WAIT ]; do
  if p=$(navi_pid) && [ "$(engines "$p")" -ge 2 ]; then break; fi
  p=; n=$((n+1)); sleep 1
 done
 disarm 2 || { echo 'unmount failed'; return 1; }
 [ -n "$p" ] || { echo 'AppNavi did not load it in time; factory library restored'; return 1; }
 n=0
 while [ $n -lt $WATCH ]; do
  [ -d "/proc/$p" ] || { : > "$BAD"; echo 'AppNavi stopped soon after loading it; not armed again'; return 1; }
  n=$((n+1)); sleep 1
 done
 echo 'loaded in AppNavi; mounts removed'
}
case "${1:-}" in arm) arm;; settle) settle;; disarm) disarm;; *) exit 2;; esac

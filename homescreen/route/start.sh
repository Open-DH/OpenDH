#!/bin/sh
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# Boot hook: the Home tiles' two loopback services.
D=/home/meego/opendh/home_route
export DISPLAY=:0 XAUTHORITY=/home/meego/.Xauthority
[ -f "$D/env" ] && . "$D/env"
setsid python "$D/opendh-repair.py" </dev/null >/dev/null 2>&1 3>&- &
sh /home/meego/ao_mods/ao-launchd.start.sh </dev/null >/dev/null 2>&1 3>&-
exit 0

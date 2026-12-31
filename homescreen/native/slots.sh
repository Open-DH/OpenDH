#!/bin/sh
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
# The HOME wheel entries for what is installed now. The last line is Apps (Blue Link's
# place), the one before it takes SiriusXM's at the front, and a third one SiriusXM
# Data's. Lowest priority first: a wheel with one free place keeps the last line.
#
#                               back left      front          back right
#   CarPlay and Android Auto    Android Auto   CarPlay        Apps
#   CarPlay only                Repair         CarPlay        Apps
#   Android Auto only           Repair         Android Auto   Apps
#   no projection app           Repair         Manager        Apps
#
# With both projection apps, Repair is reached through Apps (a card, or three taps).
O=${ODH_ROOT:-}/home/meego/opendh
R=${ODH_BOOT:-/tmp/opendh-boot}
E=/home/meego/ao_mods/home_route/env
entry() { echo "$1|$R/art/$2|[ -f $E ] && . $E; exec python -E $R/odh_open.py $3"; }
has() { [ -x $O/apps/$1/$1 ] && [ -x $O/apps/projection/projection ]; }
repair() { entry Repair repair repair; }
carplay() { entry CarPlay car carplay; }
auto() { entry "Android Auto" androidauto android-auto; }
if has carplay && has android-auto; then auto; carplay
elif has carplay; then repair; carplay
elif has android-auto; then repair; auto
else
    repair
    [ -x $O/apps/manager/manager ] &&
        entry Manager manager manager
fi
entry Apps apps apps

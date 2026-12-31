#!/bin/sh
# Installed as /home/meego/ao_drive/ao_drive; the existing Home tile targets it.
cd /home/meego/ao_drive || exit 2
export DISPLAY=${DISPLAY:-:0}
export HOME=/home/meego
exec ./ao_drive.bin --factory-session --xtest-forward "$@"

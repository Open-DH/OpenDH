#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Offline tests for the AppNavi shim (host build, private dbus-daemon, no vehicle).

    test_cnshim.py LIBCNSHIM.so TEST_CANWRITE TEST_RECEIVER TEST_SENDER SCRATCH_DIR

D-Bus: test_sender (libdbus, the three send calls AppNavi's QtDBus can use) runs with the shim
preloaded against a private session bus;
test_receiver owns com.lge.car.micom (a stand-in for micommanager) and prints what arrived. CAN: test_canwrite writes can_frame-shaped
datagrams through write() on sockets the test build treats as CAN.
"""
import os
import re
import signal
import subprocess
import sys
import time
from pathlib import Path

LIB, CANW, RECV, SEND, T = (Path(a) for a in sys.argv[1:6])
T.mkdir(parents=True, exist_ok=True)
STATE = Path(os.environ['CNSHIM_TEST_STATE'])        # v3: the test libraries are built with these paths
HEADING = Path(os.environ['CNSHIM_TEST_HEADING'])
CLEAR = ['123:000000C0FFFF0F64', '115:08000000000A00F0', '506:FFFFFF02FFFF0F00']   # the factory clear
DEST = '049B08F4003100300031 00'.replace(' ', '').lower()   # F4 00 + "101" (UTF-16LE)
CROSS = '049B09F04500200054004500'.lower()           # F0 "E TE" (any F0 text)
fails = []
# i686 run: CNSHIM_RUNNER = the HU loader command (libdbus from the HU sysroot)
RUNNER = os.environ.get('CNSHIM_RUNNER', '').split()


def check(ok, what):
    print(('PASS ' if ok else 'FAIL ') + what)
    if not ok:
        fails.append(what)


def bus():
    out = subprocess.run(['dbus-daemon', '--session', '--print-address=1', '--print-pid=1', '--fork'],
                         capture_output=True, text=True, check=True).stdout.split()
    return out[0], int(out[1])


def sent(addr, hexs, mode='send', any_exe=True):
    env = dict(os.environ, DBUS_SESSION_BUS_ADDRESS=addr, LD_PRELOAD=str(LIB))
    if any_exe:
        env['CNSHIM_TEST_ANY_EXE'] = '1'
    r = subprocess.run(RUNNER + [str(SEND), mode, hexs], env=env, capture_output=True, timeout=10)
    check(r.returncode == 0, 'sender %s rc=%d %s' % (mode, r.returncode, r.stderr[-200:]))


def write_state(pid, dest=True, cross=True, frames=True, beat_age_ms=0, beat=True):
    tmp = STATE.with_suffix('.tmp')
    lines = (['beat %d' % (int(time.monotonic() * 1000) - beat_age_ms)] if beat else []) + ['pid %d' % pid]
    if frames:
        lines += ['can 115 0D00000C00963010', 'can 123 000000C0FFFF0F0A', 'can 506 21102A0200030500']
    if dest:
        lines.append('tp ' + DEST.upper())
    if cross:
        lines.append('tp ' + CROSS.upper())
    tmp.write_text('\n'.join(lines) + '\n')
    os.replace(tmp, STATE)


def main():
    for f in (STATE, HEADING):
        if f.exists():
            f.unlink()
    addr, dpid = bus()
    mon = subprocess.Popen([str(RECV)], stdout=subprocess.PIPE, text=True,
                           env=dict(os.environ, DBUS_SESSION_BUS_ADDRESS=addr))
    assert mon.stdout.readline().strip() == 'READY'
    time.sleep(0.5)
    dead = subprocess.Popen(['true'])
    dead.wait()
    try:
        steps = []
        sent(addr, '049B04F4000000'); steps.append(('no state file: blank passes', '049b04f4000000'))
        write_state(os.getpid())
        sent(addr, '049B04F4000000'); steps.append(('live state: blank DestInfo -> ours', DEST))
        sent(addr, '049B04F4000000', 'block'); steps.append(('live state, blocking call: -> ours', DEST))
        sent(addr, '049B04F4000000', 'reply'); steps.append(('live state, call with reply: -> ours', DEST))
        sent(addr, '049B03F00000'); steps.append(('live state: CrossName clear -> ours', CROSS))
        sent(addr, '049B05F4004100'); steps.append(('a factory text passes unchanged', '049b05f4004100'))
        sent(addr, '049B04F4000000', any_exe=False); steps.append(('not AppNavi: inert', '049b04f4000000'))
        write_state(os.getpid(), dest=False)
        sent(addr, '049B04F4000000'); steps.append(('no destination of ours: blank passes', '049b04f4000000'))
        write_state(dead.pid)
        sent(addr, '049B04F4000000'); steps.append(('frontend dead: blank passes', '049b04f4000000'))
        write_state(os.getpid(), beat_age_ms=5000)
        sent(addr, '049B04F4000000'); steps.append(('v3: frontend hung (heartbeat 5 s old): blank passes', '049b04f4000000'))
        write_state(os.getpid(), beat=False)
        sent(addr, '049B04F4000000'); steps.append(('v3: no heartbeat (v5.1 frontend, live pid): judged by pid as v2 -> ours', DEST))
        time.sleep(0.5)
    finally:
        os.kill(dpid, signal.SIGTERM)
        text = mon.communicate(timeout=5)[0]
        (T / 'received.txt').write_text(text)
    calls = text.split()
    check(len(calls) == len(steps), 'every call reached the bus once (%d of %d)' % (len(calls), len(steps)))
    for (what, want), got in zip(steps, calls):
        check(got == want, '%s (%s)' % (what, got))

    env = dict(os.environ, LD_PRELOAD=str(LIB), CNSHIM_TEST_ANY_EXE='1', CNSHIM_TEST_UNIX_IS_CAN='1')
    frames = ['115:08000012000A00F0', '506:FFFFFF22FFFF0F00', '123:000000C0FFFF0F64', '115:0D00000C015E3030',
              '1E5:0000000000000000', '506:21102A0200040500']
    write_state(os.getpid())
    got = subprocess.run(RUNNER + [str(CANW), str(T)] + frames, env=env, capture_output=True, text=True).stdout.split()
    check(got == ['115:0D00000C00963010', '506:21102A0200030500', '123:000000C0FFFF0F0A', '115:0D00000C015E3030',
                  '1E5:0000000000000000', '506:21102A0200040500'],
          'CAN: idle 0x115/0x506/0x123 -> ours; factory guidance, other IDs untouched (%s)' % got)
    hd = HEADING.read_text().split() if HEADING.exists() else []
    check(hd == ['12', '1'], 'v3: heading of the swapped idle 0x115 reported for the frontend (%s)' % hd)
    write_state(dead.pid)
    got = subprocess.run(RUNNER + [str(CANW), str(T)] + frames[:3], env=env, capture_output=True, text=True).stdout.split()
    check(got == CLEAR + [f.upper() for f in frames[:3]],
          'v3: CAN: frontend crashed -> factory clear sent once, then idle frames pass (%s)' % got)
    write_state(os.getpid(), beat_age_ms=5000)
    got = subprocess.run(RUNNER + [str(CANW), str(T)] + frames[:3], env=env, capture_output=True, text=True).stdout.split()
    check(got == CLEAR + [f.upper() for f in frames[:3]],
          'v3: CAN: frontend hung (heartbeat 5 s old) -> factory clear once, idle frames pass (%s)' % got)
    write_state(os.getpid(), beat=False)
    got = subprocess.run(RUNNER + [str(CANW), str(T)] + frames[:3], env=env, capture_output=True, text=True).stdout.split()
    check(got == ['115:0D00000C00963010', '506:21102A0200030500', '123:000000C0FFFF0F0A'],
          'v3: CAN: no heartbeat (older frontend, live pid) -> swapped as v2, no clear sent (%s)' % got)
    write_state(dead.pid, beat=False)
    got = subprocess.run(RUNNER + [str(CANW), str(T)] + frames[:3], env=env, capture_output=True, text=True).stdout.split()
    check(got == CLEAR + [f.upper() for f in frames[:3]],
          'v3: CAN: no heartbeat, frontend crashed -> factory clear once (%s)' % got)
    STATE.unlink()
    got = subprocess.run(RUNNER + [str(CANW), str(T)] + frames[:3], env=env, capture_output=True, text=True).stdout.split()
    check(got == [f.upper() for f in frames[:3]], 'CAN: no state file (cleared on purpose) -> no clear sent, idle frames pass')
    env.pop('CNSHIM_TEST_ANY_EXE')
    write_state(os.getpid())
    got = subprocess.run(RUNNER + [str(CANW), str(T)] + frames[:1], env=env, capture_output=True, text=True).stdout.split()
    STATE.unlink()
    check(got == [frames[0].upper()], 'CAN: not AppNavi -> inert')
    print('%d failure(s)' % len(fails))
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Write test vectors from the reference model (cluster/model/adapter_model.py).

    gen_vectors.py OUT.txt

The C core (cluster_nav.c) must reproduce every line; test_cluster_nav.c checks it.
Line formats (times are epoch seconds, v5: Python repr of a float, read back exactly with strtod;
the C test runs with TZ=PST8 = the model's -8 h):
    U 0|1                            units for the lines below: 0 miles and feet, 1 km and metres
    D m unit whole tenths            format_distance
    E maneuver m hex|-               encode_115
    F dest_m eta_epoch hex           encode_506
    SEQ name                         start a sequence with a fresh adapter
    M now json                       one subtype-200 message (raw text: repeated keys kept)
    A 0|1                            factory guidance active
    X                                phone disconnected
    T now                            tick (the delayed clear)
    B now ID hex                     a frame another sender put on can0
    H now h                          v5.2: the factory heading byte reported by the shim
    W now wall json                  v5.2: a message with the wall clock apart from the steady clock
    P now hex                        an LgeDBus_CANTPSendMsg call seen on D-Bus (v3)
    O can ID hex | O tp hex          expected output of the step above, in order
    N                                end of that step's outputs
    END
"""
import importlib.util
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('adapter_model', ROOT / 'model/adapter_model.py')
am = importlib.util.module_from_spec(spec)
spec.loader.exec_module(am)
PST = -8 * 3600
T0 = 1800000000


def outs(lines, out):
    for o in out:
        if o[0] == 'can':
            lines.append('O can %03X %s' % (o[1], o[2].hex().upper()))
        else:
            lines.append('O tp %s' % o[1].hex().upper())
    lines.append('N')


def seq(lines, name, steps, metric=False):
    a = am.Adapter(tz_offset_s=PST, metric=metric)
    lines.append('SEQ ' + name)
    for i, st in enumerate(steps):
        now = T0 + i
        if st == 'X':
            lines.append('X')
            outs(lines, a.disconnect())
        elif isinstance(st, tuple) and st[0] == 'A':
            lines.append('A %d' % st[1])
            outs(lines, a.set_factory_active(bool(st[1])))
        elif st == 'T':
            lines.append('T %r' % now)
            outs(lines, a.tick(now))
        elif isinstance(st, tuple) and st[0] == 'B':
            lines.append('B %r %03X %s' % (now, st[1], st[2].upper()))
            outs(lines, a.bus_frame(st[1], bytes.fromhex(st[2]), now))
        elif isinstance(st, tuple) and st[0] == 'P':
            lines.append('P %r %s' % (now, st[1].upper()))
            outs(lines, a.tp_call(bytes.fromhex(st[1]), now))
        elif isinstance(st, tuple) and st[0] == 'at':          # (at, epoch, step): replay at a real time
            now = st[1]
            sub = st[2]
            if sub == 'T':
                lines.append('T %r' % now)
                outs(lines, a.tick(now))
            elif sub[0] == 'B':
                lines.append('B %r %03X %s' % (now, sub[1], sub[2].upper()))
                outs(lines, a.bus_frame(sub[1], bytes.fromhex(sub[2]), now))
            elif sub[0] == 'H':
                lines.append('H %r %d' % (now, sub[1]))
                a.factory_heading(sub[1], now)
                outs(lines, [])
            elif sub[0] == 'W':
                lines.append('W %r %r %s' % (now, sub[1], sub[2]))
                outs(lines, a.update(am.parse(sub[2]), now, sub[1]))
            else:
                lines.append('M %r %s' % (now, sub[1]))
                outs(lines, a.update(am.parse(sub[1]), now))
        elif isinstance(st, tuple) and st[0] == 'raw':
            lines.append('M %r %s' % (now, st[1]))
            outs(lines, a.update(am.parse(st[1]), now))
        else:
            msg, ascii_only = (st[0], st[1]) if isinstance(st, tuple) else (st, False)
            lines.append('M %r %s' % (now, json.dumps(msg, ensure_ascii=ascii_only)))
            outs(lines, a.update(msg, now))
    lines.append('END')


def encoders(lines, metric):
    lines.append('U %d' % metric)
    for m in list(range(0, 400)) + list(range(400, 3000, 7)) + [9999, 99949, 99950, 100499, 100500,
                                                                160949, 160950, 300000]:
        lines.append('D %d %d %d %d' % ((m,) + am.format_distance(m, metric)))
    for man in sorted(am.MANEUVERS) + [0, 7, 8, 11, 26]:      # v4: every mapped type, and unmapped ones
        for m in list(range(0, 700)) + list(range(700, 4000, 11)):
            f = am.encode_115(man, m, metric)
            lines.append('E %d %d %s' % (man, m, f.hex().upper() if f else '-'))
    for i, dm in enumerate([0, 10, 288, 289, 483, 999, 5000, 6422, 8120, 160949, 200000, 949, 950, 99950]):
        eta = T0 + 600 + i * 1931
        lines.append('F %d %d %s' % (dm, eta, am.encode_506(dm, eta, PST, metric=metric).hex().upper()))


def main():
    lines = []
    encoders(lines, True)
    encoders(lines, False)

    seq(lines, 'bench_apple', [
        {'NaviStatus': 0}, {'NaviStatus': 2}, {'NaviStatus': 0}, {'NaviStatus': 2},
        {'NaviAPPName': 'Apple Maps', 'NaviDestinationName': 'Home', 'NaviDistanceToDestination': 7527,
         'NaviStatus': 1, 'NaviTimeToDestination': 720},
        {'NaviRemainDistance': 48},
        {'NaviManeuverType': 11, 'NaviOrderType': 1, 'NaviRoadName': 'Start Rd'},
        {'NaviManeuverType': 2, 'NaviOrderType': 6, 'NaviRoadName': 'E Test St', 'NaviTurnAngle': 2, 'NaviTurnSide': 2},
        {'NaviRemainDistance': 48}, {'NaviRemainDistance': 30}, {'NaviStatus': 0}])
    google = [{'NaviStatus': 0}, {'NaviStatus': 2}, {'NaviStatus': 0},
              {'NaviAPPName': 'Google Maps', 'NaviDistanceToDestination': 6759, 'NaviStatus': 2,
               'NaviTimeToDestination': 840},
              {'NaviStatus': 1}, {'NaviManeuverType': 11, 'NaviOrderType': 1, 'NaviRoadName': 'Parking Lot Exit'},
              {'NaviManeuverType': 1, 'NaviOrderType': 6, 'NaviRoadName': 'Sample Ave', 'NaviTurnAngle': 2,
               'NaviTurnSide': 1}]
    google += [{'NaviRemainDistance': d, 'NaviDistanceToDestination': 6759 - (1500 - d), 'NaviTimeToDestination': 840 - i}
               for i, d in enumerate(range(1500, -1, -37))]
    google += [{'NaviStatus': 0}]
    seq(lines, 'bench_google_countdown', google)
    lines.append('U 1')
    seq(lines, 'metric_google_countdown', google, metric=True)
    lines.append('U 0')
    drive = [{'NaviStatus': 1, 'NaviDestinationName': 'Work', 'NaviDistanceToDestination': 9000,
              'NaviTimeToDestination': 900}, {'NaviManeuverType': 2, 'NaviRoadName': 'Main St'}]
    drive += [{'NaviRemainDistance': d} for d in range(2000, -1, -13)]
    drive += [{'NaviManeuverType': 1, 'NaviRoadName': 'Oak Ave', 'NaviRemainDistance': 900},
              {'NaviRemainDistance': 480}, {'NaviManeuverType': 7, 'NaviRoadName': 'Roundabout'},
              {'NaviRemainDistance': 200}, {'NaviManeuverType': 2, 'NaviRemainDistance': 150},
              {'NaviStatus': 2}, {'NaviRemainDistance': 100}, {'NaviStatus': 1}, ('A', 1),
              {'NaviRemainDistance': 50}, ('A', 0), {'NaviRemainDistance': 40}, 'X', {'NaviRemainDistance': 30},
              {'NaviStatus': 1, 'NaviManeuverType': 1, 'NaviRemainDistance': 60}, 'X', 'X']
    seq(lines, 'drive_like', drive)
    seq(lines, 'unicode_names', [
        {'NaviStatus': 1, 'NaviDestinationName': 'Café \U0001F600 ’s', 'NaviDistanceToDestination': 1200,
         'NaviTimeToDestination': 300},
        ({'NaviManeuverType': 2, 'NaviRoadName': 'Rue de l’Église', 'NaviRemainDistance': 250}, True),
        {'NaviManeuverType': 1, 'NaviRoadName': 'A' * 50, 'NaviRemainDistance': 240},
        ({'NaviDestinationName': '\U0001F697' * 20}, True), {'NaviRoadName': 'ignored without a maneuver'},
        {'NaviManeuverType': 2, 'NaviRoadName': '', 'NaviRemainDistance': 230}, {'NaviStatus': 0}])
    seq(lines, 'remain_before_maneuver', [
        {'NaviStatus': 1, 'NaviRemainDistance': 300}, {'NaviManeuverType': 2},
        {'NaviManeuverType': 11}, {'NaviRemainDistance': 290}, 'X'])
    rr = [{'NaviStatus': 1, 'NaviDestinationName': '100 Sample Ave', 'NaviDistanceToDestination': 6437,
           'NaviTimeToDestination': 720},
          ('raw', '{"NaviRoadName":"First Blvd","NaviRoadName":"Turn left","NaviOrderType":6,'
                  '"NaviTurnAngle":2,"NaviTurnSide":1,"NaviManeuverType":1}'),
          {'NaviRemainDistance': 15}, {'NaviStatus': 2}, {'NaviStatus': 0}, 'T', {'NaviStatus': 2},
          {'NaviStatus': 1, 'NaviTimeToDestination': 600, 'NaviDistanceToDestination': 7563,
           'NaviRemainDistance': 160}, 'T',
          {'NaviManeuverType': 2, 'NaviRoadName': 'Second Dr'}, 'T', 'T', 'T', 'T',
          {'NaviRemainDistance': 152}, {'NaviStatus': 0}, 'T', 'T', 'T', 'T', 'T', {'NaviRemainDistance': 100}, 'T']
    seq(lines, 'reroute_then_end', rr)
    bus = [{'NaviStatus': 1, 'NaviDistanceToDestination': 6437, 'NaviTimeToDestination': 720},
           {'NaviManeuverType': 1, 'NaviRemainDistance': 300},
           ('B', 0x115, '0800000F000A00F0'), ('B', 0x506, 'FFFFFF22FFFF0F00'), ('B', 0x123, '000000C0FFFF0F64'),
           ('B', 0x1E5, '0000000000000000'), ('B', 0x115, '0D00002400002072'),   # an echo of ours: ignored
           {'NaviRemainDistance': 290}, ('B', 0x115, '08000012000A00F0'),
           ('B', 0x115, '0D00000C015E3030'),                                    # factory guidance: hold
           ('B', 0x115, '08000018000A00F0'), {'NaviRemainDistance': 250}, 'T', {'NaviRemainDistance': 245},
           'T', 'T', {'NaviRemainDistance': 240}, ('B', 0x506, 'FFFFFF19FFFF0F00'),
           ('A', 1), ('B', 0x115, '0800001B000A00F0'), ('A', 0), {'NaviRemainDistance': 200},
           {'NaviManeuverType': 7}, ('B', 0x123, '000000C0FFFF0F64'), 'X', ('B', 0x115, '08000000000A00F0')]
    seq(lines, 'bus_frames', bus)
    tp = [{'NaviStatus': 1, 'NaviDestinationName': '101', 'NaviDistanceToDestination': 6598,
           'NaviTimeToDestination': 1200},
          ('P', '049B04F4000000'),                                         # trip page showing: answered
          {'NaviManeuverType': 2, 'NaviRoadName': 'E Third Dr', 'NaviRemainDistance': 150},
          ('P', '049B04F4000000'), ('P', '049B03F00000'), ('P', '049B09F400310030003100'),
          ('P', '049B05F4004100'), ('P', '0102'), ('A', 1), ('P', '049B04F4000000'), ('A', 0),
          {'NaviRemainDistance': 140}, ('B', 0x115, '0D00000C015E3030'), ('P', '049B04F4000000'),
          'T', 'T', 'T', 'T', 'T', 'T', {'NaviRemainDistance': 130}, ('P', '049B04F4000000'),
          {'NaviStatus': 0}, 'T', 'T', 'T', 'T', ('P', '049B04F4000000')]
    seq(lines, 'tp_calls', tp)
    same = [{'NaviStatus': 1, 'NaviDistanceToDestination': 6437, 'NaviTimeToDestination': 720},
            {'NaviManeuverType': 2, 'NaviRoadName': 'E Third Dr', 'NaviRemainDistance': 150},
            {'NaviStatus': 2}, {'NaviStatus': 0}, {'NaviStatus': 2},
            {'NaviStatus': 1, 'NaviTimeToDestination': 1200, 'NaviDistanceToDestination': 6437},
            {'NaviManeuverType': 11, 'NaviRoadName': 'E Third Dr'},
            {'NaviManeuverType': 2, 'NaviRoadName': 'E Third Dr'}, 'T', 'T', 'T', 'T',
            {'NaviStatus': 0}, {'NaviStatus': 1}, {'NaviManeuverType': 1, 'NaviRoadName': 'Sample Ave'},
            {'NaviRemainDistance': 60}, ('B', 0x115, '08000000000A00F0'), {'NaviManeuverType': 7},
            ('B', 0x115, '08000000000A00F0'), {'NaviManeuverType': 1, 'NaviRemainDistance': 50},
            ('B', 0x115, '08000000000A00F0'), {'NaviStatus': 0}, 'T', 'T', 'T', 'T',
            {'NaviStatus': 1, 'NaviManeuverType': 1}, 'X']
    seq(lines, 'reroute_same_turn', same)
    # v4: the highway sequence (straight, off-ramp right, arrival), far -> near each
    v4 = [{'NaviStatus': 1, 'NaviDestinationName': '101', 'NaviDistanceToDestination': 6437, 'NaviTimeToDestination': 1080},
          {'NaviManeuverType': 3, 'NaviRoadName': 'Highway 1 E', 'NaviTurnAngle': 0}, {'NaviRemainDistance': 900},
          {'NaviRemainDistance': 480}, {'NaviRemainDistance': 0},
          {'NaviManeuverType': 14, 'NaviRoadName': 'Keep right'}, {'NaviRemainDistance': 700}, {'NaviRemainDistance': 90},
          {'NaviManeuverType': 23, 'NaviRoadName': '6'}, {'NaviRemainDistance': 965}, {'NaviRemainDistance': 482},
          {'NaviRemainDistance': 15}, {'NaviManeuverType': 13}, {'NaviRemainDistance': 600}, {'NaviRemainDistance': 60},
          {'NaviManeuverType': 22}, {'NaviRemainDistance': 600}, {'NaviRemainDistance': 60},
          {'NaviManeuverType': 8, 'NaviRoadName': 'To Third Drive'}, {'NaviRemainDistance': 300},
          {'NaviManeuverType': 24, 'NaviRoadName': 'Home'}, {'NaviRemainDistance': 600}, {'NaviRemainDistance': 45},
          {'NaviManeuverType': 25}, {'NaviRemainDistance': 30}, {'NaviManeuverType': 12}, {'NaviRemainDistance': 600},
          {'NaviRemainDistance': 10}, ('B', 0x115, '08000000000A00F0'), {'NaviStatus': 0}, 'T', 'T', 'T', 'T']
    seq(lines, 'v4_maneuvers', v4)
    lines.append('U 1')
    seq(lines, 'metric_v4_maneuvers', v4, metric=True)
    lines.append('U 0')
    # v5: current + next maneuver (LIVE logs), at fractional times
    def at(t, x):
        return ('at', t, x)
    next_turn = [at(0.0, ('raw', '{"NaviStatus":1,"NaviDestinationName":"100 Sample Ave",'
                                 '"NaviDistanceToDestination":1770,"NaviTimeToDestination":180}')),
                at(0.1, ('raw', '{"NaviRoadName":"E Fifth Dr","NaviRoadName":"E Fifth Dr","NaviOrderType":6,'
                                 '"NaviTurnAngle":0,"NaviManeuverType":3}')),
                at(0.132, ('raw', '{"NaviRemainDistance":804}'))]
    next_turn += [at(1.0 + i, ('raw', '{"NaviRemainDistance":%d}' % d)) for i, d in enumerate([482, 160, 15, 0])]
    next_turn += [at(5.965, ('raw', '{"NaviRoadName":"Sample Ave","NaviRoadName":"Sample Ave","NaviOrderType":6,'
                                   '"NaviTurnAngle":2,"NaviTurnSide":2,"NaviManeuverType":2}')),
                 at(6.007, ('raw', '{"NaviRoadName":"Turn left","NaviOrderType":6,"NaviTurnAngle":2,'
                                   '"NaviTurnSide":1,"NaviManeuverType":1}')),
                 at(6.007, ('raw', '{"NaviRemainDistance":482}'))]
    next_turn += [at(7.0 + i, ('raw', '{"NaviRemainDistance":%d}' % d)) for i, d in enumerate([321, 45, 15, 0, 482, 30, 0])]
    next_turn += [at(14.1, ('raw', '{"NaviStatus":2}')), at(14.4, ('raw', '{"NaviStatus":0}')),
                 at(14.5, ('raw', '{"NaviStatus":1,"NaviTimeToDestination":60,"NaviDistanceToDestination":121,'
                                  '"NaviRemainDistance":30}')),
                 at(14.502, ('raw', '{"NaviRoadName":"Turn right","NaviManeuverType":2}')),
                 at(15.1, ('raw', '{"NaviRoadName":"Head west","NaviOrderType":1,"NaviManeuverType":11}')),
                 at(15.101, ('raw', '{"NaviRoadName":"Make a U-turn","NaviTurnAngle":4,"NaviManeuverType":4}')),
                 at(16.0, 'T'), at(17.0, 'T'), at(17.6, 'T'), at(17.7, ('raw', '{"NaviRemainDistance":45}')),
                 at(18.0, ('raw', '{"NaviRoadName":"Turn right","NaviManeuverType":2}')), at(20.0, 'T'),
                 at(20.6, 'T'), at(21.0, ('raw', '{"NaviRemainDistance":900}')),
                 at(22.0, ('raw', '{"NaviRoadName":"Fourth Cir","NaviManeuverType":2}')),
                 at(22.002, ('raw', '{"NaviRoadName":"Home","NaviManeuverType":24}')),
                 at(22.3, ('raw', '{"NaviRemainDistance":15}')), at(23.3, ('raw', '{"NaviRemainDistance":0}')),
                 at(24.3, ('raw', '{"NaviRemainDistance":137}')), at(25.0, ('raw', '{"NaviStatus":0}')),
                 at(26.0, 'T'), at(28.0, 'T')]
    seq(lines, 'v5_current_next', [(x[0], T0 + x[1], x[2]) for x in next_turn])
    # v5.1: route start, then a status burst with no new maneuver, then only distances (nothing drew)
    confirm = [at(0.0, ('raw', '{"NaviStatus":0}')), at(0.01, ('raw', '{"NaviStatus":2}')),
               at(0.1, ('raw', '{"NaviTimeToDestination":720,"NaviDistanceToDestination":5793,"NaviDestinationName":"Home"}')),
               at(0.3, ('raw', '{"NaviStatus":1}')),
               at(0.4, ('raw', '{"NaviRoadName":"E Third Dr","NaviOrderType":1,"NaviManeuverType":11}')),
               at(0.4, ('raw', '{"NaviRoadName":"E Third Dr","NaviManeuverType":2}')),
               at(0.44, ('raw', '{"NaviStatus":0}')), at(0.44, ('raw', '{"NaviStatus":2}')),
               at(0.44, ('raw', '{"NaviStatus":1,"NaviRemainDistance":320}')), at(1.0, 'T'), at(1.44, 'T'), at(2.0, 'T')]
    confirm += [at(3.0 + i, ('raw', '{"NaviRemainDistance":%d}' % d)) for i, d in enumerate([300, 150, 45, 0])]
    seq(lines, 'v51_reroute_without_maneuver', [(x[0], T0 + x[1], x[2]) for x in confirm])
    Path(sys.argv[1]).write_text('\n'.join(lines) + '\n')
    print('wrote %d vector lines' % len(lines))


if __name__ == '__main__':
    main()

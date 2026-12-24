#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Offline checks for the adapter reference model (adapter_model.py). No car.

1. Distance rounding = the factory engine's NA rules.
2. 0x115: the model reproduces reference factory right/left frames byte for byte.
3. State machine: start-route ignored, turns drawn, no resend on repeats, delayed clear, yield to
   factory guidance, unmapped maneuvers draw no arrow, disconnect clears, reroutes, next maneuvers.
Checks against private drive recordings are not part of this tree.
"""
import importlib.util
from pathlib import Path
import sys
import time

HERE = Path(__file__).resolve().parents[1] / 'model'


def load(name):
    spec = importlib.util.spec_from_file_location(name, HERE / (name + '.py'))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


am = load('adapter_model')
PST = -8 * 3600


def test_distance():
    assert am.format_distance(0) == (3, 0, 0) and am.format_distance(2) == (3, 10, 0)
    assert am.format_distance(10) == (3, 30, 0) and am.format_distance(15) == (3, 40, 0)
    assert am.format_distance(16) == (3, 50, 0) and am.format_distance(288) == (3, 900, 0)
    assert am.format_distance(289) == (2, 0, 2) and am.format_distance(6422) == (2, 4, 0)
    assert am.format_distance(8120) == (2, 5, 0) and am.format_distance(483) == (2, 0, 3)
    feet = {am.format_distance(m)[1] for m in range(0, 289)}
    assert {0, 10, 20, 30, 40} <= feet and all(v % 50 == 0 for v in feet if v >= 50) and max(feet) == 900
    print('PASS distance rounding: engine NA rules, feet 0-40 in 10s, 50-900 in 50s, miles from 289 m')


def test_distance_metric():
    """Factory metric rounding (read from the factory navigation and run on a laptop): 0 metres, 1 km."""
    f = lambda m: am.format_distance(m, metric=True)
    assert f(0) == (0, 0, 0) and f(1) == (0, 5, 0) and f(7) == (0, 5, 0) and f(8) == (0, 10, 0)
    assert f(10) == (0, 10, 0) and f(299) == (0, 290, 0) and f(300) == (0, 300, 0) and f(349) == (0, 300, 0)
    assert f(350) == (0, 400, 0) and f(949) == (0, 900, 0) and f(950) == (1, 1, 0) and f(1049) == (1, 1, 0)
    assert f(1050) == (1, 1, 1) and f(99949) == (1, 99, 9) and f(99950) == (1, 100, 0) and f(100500) == (1, 101, 0)
    assert am.format_distance(1500) == (2, 0, 9)                               # miles unchanged by default
    assert am.encode_115(2, 1500, metric=True) == bytes.fromhex('4300000C000110A5')   # far right, 1.5 km
    assert am.encode_115(1, 300, metric=True) == bytes.fromhex('0D000024012C0070')    # near left, 300 m
    assert am.encode_115(2, 1500) == bytes.fromhex('4300000C000020A9')                # 0.9 mi, as before
    assert am.encode_506(12345, 0, 0, metric=True)[0] == 0x13 and am.encode_506(12345, 0, 0, metric=True)[5] == 12
    assert am.encode_506(500, 0, 0, metric=True)[0] == 0x00 and am.encode_506(500, 0, 0, metric=True)[4:6] == b'\x01\xf4'
    a = am.Adapter(metric=True)
    out = a.update({'NaviStatus': 1, 'NaviManeuverType': 2, 'NaviRemainDistance': 2400}, 1000.0)
    assert ('can', am.ID115, bytes.fromhex('4300000C000210A4')) in out
    print('PASS metric rounding: 5/10 m, 10s to 290 m, 100s to 900 m, km with tenths from 950 m, whole km from 99.95 km')


def matches(frame):
    return [m for m in range(0, 700) for t in am.MANEUVERS if am.encode_115(t, m) == frame]


def test_115():
    for hexs in ('0D00000C00002072', '0D00002400002072'):  # LIVE, both displays, 0.2 mi
        assert matches(bytes.fromhex(hexs)), hexs
    print('PASS 0x115: reference right/left frames reproduced')



def frames(out):
    return [(k, i, d.hex().upper()) if k == 'can' else (k, d.hex().upper()) for k, i, d in
            [(o[0], o[1], o[2]) if o[0] == 'can' else (o[0], None, o[1]) for o in out]]


def can(out, ident=None):
    return [o[2].hex().upper() for o in out if o[0] == 'can' and (ident is None or o[1] == ident)]


def test_state_machine():
    a = am.Adapter(tz_offset_s=PST)
    t = 1800000000.0
    seq = [{'NaviStatus': 0}, {'NaviStatus': 2}, {'NaviStatus': 0}, {'NaviStatus': 2},
           {'NaviAPPName': 'Apple Maps', 'NaviDestinationName': 'Home', 'NaviDistanceToDestination': 7527,
            'NaviStatus': 1, 'NaviTimeToDestination': 720},
           {'NaviRemainDistance': 48},
           {'NaviManeuverType': 11, 'NaviOrderType': 1, 'NaviRoadName': 'Start Rd'}]
    out = []
    for msg in seq:
        out += a.update(msg, t)
    assert not can(out, am.ID115), out  # start route: no arrow
    out = a.update({'NaviManeuverType': 2, 'NaviOrderType': 6, 'NaviRoadName': 'E Test St', 'NaviTurnAngle': 2,
                    'NaviTurnSide': 2}, t)
    assert can(out)[:2] == ['000000C0FFFF0F0A', '0D00000C00963010'], out   # bar 10 % then right, 48 m = 150 ft
    assert [o[1] for o in out if o[0] == 'tp'][0] == am.tp_cross('E Test St')
    assert a.update({'NaviRemainDistance': 48}, t) == []  # unchanged: nothing resent
    out = a.update({'NaviRemainDistance': 30}, t)
    assert can(out) == ['000000C0FFFF0F06', '0D00000C00323010'], out  # 98 ft -> 50 ft (0x0032), bar 6 %
    out = a.update({'NaviManeuverType': 1, 'NaviRemainDistance': 800}, t)
    assert can(out)[:2] == ['000000C0FFFF0FFF', '46000024000020A5'], out  # far left 0.5 mi: no 0x123 bar
    out = a.update({'NaviManeuverType': 7}, t)  # unmapped (exit roundabout): no wrong arrow
    assert can(out) == ['08000000000A00F0'], out   # 0x123 already 0xFF
    b = am.Adapter(tz_offset_s=PST)
    assert b.update({'NaviAPPName': 'Google Maps', 'NaviDistanceToDestination': 6759, 'NaviStatus': 2,
                     'NaviTimeToDestination': 840}, t) == []           # loading: nothing shown yet
    out = b.update({'NaviStatus': 1}, t)
    assert [o[1] for o in out if o[0] == 'can'] == [am.ID506], out    # kept from the status-2 message
    out = a.set_factory_active(True)
    assert [o[2] for o in out if o[0] == 'can'] == [d for _, d in am.CLEAR]
    assert a.update({'NaviManeuverType': 2, 'NaviRemainDistance': 100}, t + 5) == []  # silent while factory guides
    a.set_factory_active(False)
    out = a.update({'NaviRemainDistance': 100}, t + 5)
    assert can(out, am.ID115) and can(out, am.ID123) == ['000000C0FFFF0F15'], out
    # NaviStatus 0: the clear waits CLEAR_DELAY_S
    assert a.update({'NaviStatus': 0}, t) == [] and a.tick(t + 2) == []
    assert [o[2] for o in a.tick(t + 3) if o[0] == 'can'] == [d for _, d in am.CLEAR]
    assert a.update({'NaviRemainDistance': 50}, t + 4) == [] and a.tick(t + 9) == []
    a.update({'NaviStatus': 1, 'NaviManeuverType': 1, 'NaviRemainDistance': 100}, t)
    out = a.disconnect()
    assert [o[2] for o in out if o[0] == 'can'] == [d for _, d in am.CLEAR] and a.disconnect() == []
    print('PASS state machine: start-route ignored, right/left near and far frames with the 0x123 bar, no resends, '
          'unmapped -> no arrow, yield to factory guidance, delayed clear on route end, clear on disconnect')


def test_reroute_keeps_display():
    """test drive, 160 s: Google rerouted; v1 cleared and redrew. v2 keeps the arrow up."""
    a = am.Adapter(tz_offset_s=PST)
    t = 1800000000.0
    a.update({'NaviStatus': 1, 'NaviDistanceToDestination': 6437, 'NaviTimeToDestination': 720}, t)
    a.update({'NaviManeuverType': 1, 'NaviRoadName': 'First Blvd'}, t)
    first = can(a.update({'NaviRemainDistance': 15}, t))
    assert first, first
    out = []
    for i, msg in enumerate([{'NaviStatus': 2}, {'NaviStatus': 0}, {'NaviStatus': 2},
                             {'NaviStatus': 1, 'NaviTimeToDestination': 600, 'NaviDistanceToDestination': 7563,
                              'NaviRemainDistance': 160}]):
        out += a.update(msg, t + 0.2 * i) + a.tick(t + 0.2 * i)
    assert am.IDLE_115.hex().upper() not in can(out) and '000000C0FFFF0F64' not in can(out), out  # no clear
    out = a.update({'NaviManeuverType': 2, 'NaviRoadName': 'Second Dr'}, t + 1)
    assert '0D00000C01F43040' in can(out), out    # new arrow straight over the old one
    assert a.tick(t + 10) == []
    print('PASS reroute (status 2 -> 0 -> 2 -> 1 within a second): no clear, the new maneuver replaces the arrow')


def test_bus_frames():
    """Factory idle frames while moving are answered with ours; factory guidance takes over."""
    a = am.Adapter(tz_offset_s=PST)
    t = 1800000000.0
    out = a.update({'NaviStatus': 1, 'NaviDistanceToDestination': 6437, 'NaviTimeToDestination': 720}, t)
    out += a.update({'NaviManeuverType': 1, 'NaviRemainDistance': 300}, t)
    mine = {o[1]: o[2] for o in out if o[0] == 'can'}
    for ident, hexs in ((am.ID115, '0800000F000A00F0'), (am.ID506, 'FFFFFF22FFFF0F00'),
                        (am.ID123, '000000C0FFFF0F64')):            # test drive end, factory idle
        assert a.bus_frame(ident, bytes.fromhex(hexs), t + 1) == [('can', ident, mine[ident])], ident
    assert a.bus_frame(0x1E5, bytes(8), t) == []
    assert a.bus_frame(am.ID115, mine[am.ID115], t + 1) == []        # an echo of ours: not the factory
    assert a.update({'NaviRemainDistance': 290}, t + 1)               # ... so no hold
    # factory guidance (0x115 0D right) -> hold, nothing sent, nothing reasserted
    assert a.bus_frame(am.ID115, bytes.fromhex('0D00000C015E3030'), t + 2) == []
    assert a.bus_frame(am.ID115, bytes.fromhex('08000000000A00F0'), t + 3) == []
    assert a.update({'NaviRemainDistance': 250}, t + 4) == []
    out = a.update({'NaviRemainDistance': 240}, t + 7.5)          # hold over: everything redrawn
    assert can(out, am.ID115) and can(out, am.ID506) and can(out, am.ID123), out
    b = am.Adapter(tz_offset_s=PST)
    assert b.bus_frame(am.ID115, am.IDLE_115, t) == []          # nothing shown: nothing to put back
    print('PASS bus frames: factory idle 0x115/0x506/0x123 answered with ours; factory guidance frame -> '
          'silent %d s, then a full redraw' % am.FACTORY_HOLD_S)


def test_first_road_name():
    m = am.parse('{"NaviRoadName":"Fourth Cir","NaviRoadName":"Turn left","NaviManeuverType":1}')
    assert m == {'NaviRoadName': 'Fourth Cir', 'NaviManeuverType': 1}, m
    print('PASS parse: a repeated NaviRoadName keeps the first (the road; Apple sends the instruction second)')


def is_clear(out):
    return int(('can', am.ID123, am.CLR_123) in out and ('can', am.ID115, am.IDLE_115) in out)


def test_reroute_keeps_route():
    """v3: a reroute keeps distance and turn; a changed turn waits for a fresh distance."""
    a = am.Adapter(tz_offset_s=PST)
    a.update({'NaviStatus': 1, 'NaviDistanceToDestination': 6437, 'NaviTimeToDestination': 720}, 0)
    a.update({'NaviManeuverType': 2, 'NaviRoadName': 'E Third Dr', 'NaviRemainDistance': 150}, 1)
    for i, m in enumerate([{'NaviStatus': 2}, {'NaviStatus': 0}, {'NaviStatus': 2}]):
        assert a.update(m, 2 + i * 0.1) == []
    out = a.update({'NaviStatus': 1, 'NaviTimeToDestination': 1200, 'NaviDistanceToDestination': 6437}, 2.4)
    out += a.update({'NaviManeuverType': 11, 'NaviRoadName': 'E Third Dr'}, 2.4)
    out += a.update({'NaviManeuverType': 2, 'NaviRoadName': 'E Third Dr'}, 2.4)   # same turn, no distance
    assert not any(f[0] == 'can' and f[1] == am.ID115 and f[2] == am.IDLE_115 for f in out), out
    assert a.sent['can115'][0] == 0x0D and a.tick(10) == []          # still the arrow; no clear
    a.update({'NaviStatus': 0}, 11)
    a.update({'NaviStatus': 1}, 11.2)
    out = a.update({'NaviManeuverType': 1, 'NaviRoadName': 'Sample Ave'}, 11.3)   # a different turn
    assert out == [], out                       # v5: no left arrow with the old distance; the old picture stays
    assert a.tick(11.3 + am.HOLD_MAX_S - 0.1) == []
    out = a.tick(11.3 + am.HOLD_MAX_S)
    assert can(out, am.ID115) == [am.IDLE_115.hex().upper()], out                   # its distance never came
    out = a.update({'NaviRemainDistance': 60}, 14)
    assert can(out, am.ID115)[0].startswith('0D000024'), out
    assert am.tp_cross('Sample Ave') in [f[1] for f in out if f[0] == 'tp'], out  # the road with its arrow
    a.update({'NaviStatus': 0}, 20)
    assert is_clear(a.tick(23)) and a.state == {} and a.maneuver is None
    assert a.update({'NaviStatus': 1, 'NaviManeuverType': 1}, 24) == []   # nothing left from the old route
    b = am.Adapter(tz_offset_s=PST)                                    # status 0 before anything drew: wiped
    b.update({'NaviStatus': 1, 'NaviRemainDistance': 90}, 0)
    b.update({'NaviStatus': 0}, 1)
    assert b.state == {} and b.clear_at is None
    print('PASS reroute keeps the route (v3): same turn keeps its arrow, a changed turn waits for its distance, '
          'the route is wiped when the delayed clear fires')


def test_tp_calls():
    """v3: AppNavi's empty DestInfo / CrossName on D-Bus is answered with our text."""
    a = am.Adapter(tz_offset_s=PST)
    assert a.tp_call(am.TP_DEST_EMPTY, 0) == []                        # nothing showing
    a.update({'NaviStatus': 1, 'NaviDestinationName': '101', 'NaviDistanceToDestination': 6598,
              'NaviTimeToDestination': 1200}, 0)
    a.update({'NaviManeuverType': 2, 'NaviRoadName': 'E Third Dr', 'NaviRemainDistance': 150}, 0)
    dest, cross = a.sent['dest'], a.sent['cross']
    assert a.tp_call(am.TP_DEST_EMPTY, 1) == [('tp', dest)]
    assert a.tp_call(am.TP_CROSS_CLEAR, 1) == [('tp', cross)]
    assert a.tp_call(dest, 1) == [] and a.tp_call(cross, 1) == []     # our own calls
    assert a.tp_call(bytes([0x04, 0x9B, 0x05, 0xF4, 0x00, 0x41, 0x00]), 1) == []   # someone's real text
    a.set_factory_active(True)
    assert a.tp_call(am.TP_DEST_EMPTY, 2) == []
    a.set_factory_active(False)
    a.update({'NaviRemainDistance': 140}, 3)
    a.bus_frame(am.ID115, bytes.fromhex('0D00000C015E3030'), 4)        # factory guidance: hold
    assert a.tp_call(am.TP_DEST_EMPTY, 5) == []
    c = am.Adapter(tz_offset_s=PST)                                    # no destination name from the phone
    c.update({'NaviStatus': 1, 'NaviManeuverType': 2, 'NaviRemainDistance': 150}, 0)
    assert c.tp_call(am.TP_DEST_EMPTY, 1) == []
    print('PASS D-Bus text (v3): AppNavi empty DestInfo / CrossName answered with ours; own calls, '
          'factory route, hold, no text -> nothing')


def test_idle_equal_to_earlier_frame():
    """v3: a factory idle frame equal to one we sent earlier is still answered (seen on a drive)."""
    a = am.Adapter(tz_offset_s=PST)
    a.update({'NaviStatus': 1, 'NaviManeuverType': 2, 'NaviRemainDistance': 150}, 0)
    a.update({'NaviManeuverType': 7}, 1)                               # unmapped: we send IDLE_115
    a.update({'NaviManeuverType': 2, 'NaviRemainDistance': 100}, 5)
    out = a.bus_frame(am.ID115, am.IDLE_115, 6)
    assert can(out, am.ID115) == [a.sent['can115'].hex().upper()] and out[0][2][0] == 0x0D, out
    a.update({'NaviManeuverType': 7}, 10)
    assert a.bus_frame(am.ID115, am.IDLE_115, 11) == []                 # ours is the idle frame: nothing to restore
    print('PASS factory idle frame equal to one we sent earlier: answered (v2 took it for our echo)')


def pictures(a, seq):
    """Feed (t, msg) pairs; return the 0x115 pictures drawn as (t, byte0, byte3, metres-ish frame)."""
    drawn = []
    for t, msg in seq:
        for f in a.tick(t) + a.update(msg, t):
            if f[0] == 'can' and f[1] == am.ID115:
                drawn.append((t, f[2]))
    return drawn


def test_v5_current_then_next():
    """v5, a test drive (LIVE log): keep right onto Sample Ave, then the left 42 ms later.
    v4 counted the 482 m to Sample Ave down under the left arrow; v5 shows the right until it is done."""
    a = am.Adapter(tz_offset_s=PST)
    seq = [(0.0, {'NaviStatus': 1, 'NaviDistanceToDestination': 1770, 'NaviTimeToDestination': 180}),
           (0.1, {'NaviRoadName': 'E Fifth Dr', 'NaviManeuverType': 3}), (0.2, {'NaviRemainDistance': 804})]
    seq += [(1 + i, {'NaviRemainDistance': d}) for i, d in enumerate([482, 160, 30, 15, 0])]
    seq += [(7.000, {'NaviRoadName': 'Sample Ave', 'NaviManeuverType': 2}),
            (7.042, {'NaviRoadName': 'Turn left', 'NaviManeuverType': 1}), (7.043, {'NaviRemainDistance': 482})]
    seq += [(8 + i, {'NaviRemainDistance': d}) for i, d in enumerate([321, 160, 45, 15, 0, 482, 160, 15, 0])]
    drawn = pictures(a, seq)
    kinds = [(f[0], f[3]) for t, f in drawn]
    right = [t for t, f in drawn if (f[0], f[3]) in ((0x43, 0x0C), (0x0D, 0x0C))]
    left = [t for t, f in drawn if (f[0], f[3]) in ((0x46, 0x24), (0x0D, 0x24))]
    assert right and left and max(right) < min(left), kinds   # right first, left only after it was done
    assert min(right) == 7.043 and min(left) == 13, (right, left)
    assert not any(t == 7.042 for t, f in drawn)             # the next maneuver alone draws nothing
    assert drawn[6][1].hex() == '0d00000c000020a3', drawn   # 0.3 mi to Sample Ave, not the straight's 0 ft
    print('PASS v5 current then next: keep right onto Sample Ave drawn until done, then the left (v4: left only)')


def test_v5_arrival_after_last_turn():
    """v5, drive log (LIVE log): right onto Fourth Cir, then 'Home' 2 ms later. v4 put the
    arrival flag over the right turn; v5 draws the right, then the flag when the distance resets."""
    a = am.Adapter(tz_offset_s=PST)
    seq = [(0.0, {'NaviStatus': 1, 'NaviDistanceToDestination': 321, 'NaviTimeToDestination': 60}),
           (0.1, {'NaviRoadName': 'Fourth Cir', 'NaviManeuverType': 1}), (0.2, {'NaviRemainDistance': 121}),
           (1.0, {'NaviRemainDistance': 15}), (2.0, {'NaviRemainDistance': 0}),
           (3.000, {'NaviRoadName': 'Fourth Cir', 'NaviManeuverType': 2}),
           (3.002, {'NaviRoadName': 'Home', 'NaviManeuverType': 24}),
           (3.1, {'NaviRemainDistance': 15}), (4.0, {'NaviRemainDistance': 0}), (5.0, {'NaviRemainDistance': 137})]
    drawn = pictures(a, seq)
    assert [(t, f[0]) for t, f in drawn][-3:] == [(3.1, 0x0D), (4.0, 0x0D), (5.0, 0x03)], drawn
    assert drawn[-3][1][3] == 0x0C and drawn[-1][1][3] == 0x0C
    print('PASS v5 arrival queued behind the last turn: right, then the chequered flag at the reset')


def test_v5_u_turn_and_restart():
    """v5, drive log (LIVE log): a second start-route burst makes its U-turn current; U-turn pictures."""
    a = am.Adapter(tz_offset_s=PST)
    seq = [(0.0, {'NaviStatus': 1, 'NaviDistanceToDestination': 121, 'NaviTimeToDestination': 60,
                  'NaviRemainDistance': 30}),
           (0.002, {'NaviRoadName': 'Turn right', 'NaviManeuverType': 2}),
           (0.003, {'NaviRoadName': 'Turn right', 'NaviManeuverType': 2}),
           (0.6, {'NaviRoadName': 'Head west', 'NaviManeuverType': 11}),
           (0.601, {'NaviRoadName': 'Make a U-turn', 'NaviManeuverType': 4}),
           (2.6, {'NaviRemainDistance': 45}), (4.0, {'NaviRemainDistance': 1000})]
    drawn = pictures(a, seq)
    assert [(t, f[0], f[3]) for t, f in drawn] == [(0.002, 0x0D, 0x0C), (2.6, 0x1F, 0x0C), (4.0, 0x48, 0x0C)], drawn
    assert am.encode_115(4, 95) == bytes.fromhex('1F00000C012C3020')     # the sweep's near U-turn frame
    print('PASS v5 U-turn: a start-route burst resets the queue; far 48 / near 1F (the sweep pictures)')


def test_v5_hold_then_idle():
    """v5: a different maneuver without its distance keeps the old picture HOLD_MAX_S, then no arrow;
    the same maneuver again keeps it until its distance comes."""
    a = am.Adapter(tz_offset_s=PST)
    pictures(a, [(0, {'NaviStatus': 1}), (0.1, {'NaviManeuverType': 2, 'NaviRoadName': 'A'}),
                 (0.2, {'NaviRemainDistance': 300})])
    before = a.sent['can115']
    assert pictures(a, [(1, {'NaviStatus': 2}), (1.1, {'NaviStatus': 0}), (1.2, {'NaviStatus': 2}),
                        (1.3, {'NaviStatus': 1}), (1.4, {'NaviManeuverType': 2, 'NaviRoadName': 'A'})]) == []
    assert a.tick(30) == [] and a.sent['can115'] == before     # same turn: same distance, nothing to change
    drawn = pictures(a, [(31, {'NaviStatus': 0}), (31.1, {'NaviStatus': 2}), (31.2, {'NaviStatus': 1}),
                         (31.3, {'NaviManeuverType': 1, 'NaviRoadName': 'B'}), (31.3 + am.HOLD_MAX_S - 0.05, {})])
    assert drawn == [], drawn                                   # old picture kept while it may still come
    drawn = pictures(a, [(31.3 + am.HOLD_MAX_S + 0.01, {})])
    assert [f for t, f in drawn] == [am.IDLE_115], drawn
    drawn = pictures(a, [(40, {'NaviRemainDistance': 200})])
    assert drawn[0][1][3] == 0x24, drawn
    print('PASS v5 hold: same turn keeps its picture; another turn keeps the old one %.1f s, then no arrow' % am.HOLD_MAX_S)


def test_v51_reroute_without_maneuver():
    """v5.1 (test drive, LIVE: nothing drew): Google re-confirms the route (status 0 -> 2 -> 1) right
    after the start and sends only distances; v5 waited for a maneuver message and drew nothing."""
    a = am.Adapter(tz_offset_s=PST)
    seq = [(0, {'NaviStatus': 0}), (0.01, {'NaviStatus': 2}),
           (0.1, {'NaviDistanceToDestination': 5793, 'NaviTimeToDestination': 720, 'NaviDestinationName': 'Home'}),
           (0.3, {'NaviStatus': 1}), (0.4, {'NaviManeuverType': 11, 'NaviRoadName': 'E Third Dr'}),
           (0.4, {'NaviManeuverType': 2, 'NaviRoadName': 'E Third Dr'}), (0.44, {'NaviStatus': 0}),
           (0.44, {'NaviStatus': 2}), (0.44, {'NaviStatus': 1, 'NaviRemainDistance': 320}), (1.0, {}), (1.5, {})]
    drawn = pictures(a, seq)
    assert [t for t, f in drawn] == [1.5] and drawn[0][1][:4] == bytes.fromhex('0D00000C'), drawn
    drawn = pictures(a, [(3, {'NaviRemainDistance': 150})])
    assert drawn and drawn[0][1][0] == 0x0D, drawn
    print('PASS v5.1 reroute burst without a new maneuver: the current turn draws after %.1f s' % am.AWAIT_S)


def frozen_feed(model, headings, until, wall_shift=0.0):
    """A route drawn at t=0, then nothing more from the phone; the factory heading changes at the
    given times. Returns (t, frame) for every 0x115 sent by ticks every 0.5 s up to `until`."""
    a = model.Adapter(tz_offset_s=PST)
    for t, msg in [(0.0, {'NaviStatus': 1, 'NaviDestinationName': 'Home', 'NaviDistanceToDestination': 5000,
                          'NaviTimeToDestination': 600}),
                   (0.1, {'NaviRoadName': 'Main St', 'NaviManeuverType': 2}), (0.2, {'NaviRemainDistance': 900})]:
        a.update(msg, t)
    sent, hs, t = [], sorted(headings), 0.5
    while t <= until:
        while hs and hs[0][0] <= t:
            ht, h = hs.pop(0)
            a.factory_heading(h, ht)
        for f in a.tick(t):
            if f[0] == 'can' and f[1] == am.ID115:
                sent.append((t, f[2]))
        t += 0.5
    return a, sent


def test_v52_frozen_feed_moving():
    """v5.2 (review: the phone stops guiding, the link stays up): while the car turns, the
    arrow goes after STALE_SILENT_S."""
    heads = [(10 + 20 * i, 0x10 + i) for i in range(8)]
    a, sent = frozen_feed(am, heads, 400)
    assert [f for t, f in sent] == [am.IDLE_115] and sent[0][0] == am.STALE_SILENT_S + 0.5, sent   # last guidance at 0.2 s
    out = a.update({'NaviTimeToDestination': 540}, 401)
    assert not [f for f in out if f[0] == 'can' and f[1] == am.ID115], out      # ETA alone does not revive it
    out = a.update({'NaviRemainDistance': 700}, 402)
    assert [f[2][0] for f in out if f[0] == 'can' and f[1] == am.ID115] == [0x43], out   # guidance draws again
    print('PASS v5.2 frozen feed while moving: arrow cleared after %d s, back with the next guidance'
          % am.STALE_SILENT_S)


def test_v52_frozen_feed_parked():
    """v5.2: parked (no heading change) the arrow stays until STALE_MAX_S: valid guidance was silent for
    up to 115 s at a light and 10 min parked with the route open (drive logs)."""
    a, sent = frozen_feed(am, [], am.STALE_MAX_S + 10)
    assert [t for t, f in sent] == [am.STALE_MAX_S + 0.5] and sent[0][1] == am.IDLE_115, sent
    a, sent = frozen_feed(am, [(30, 0x10), (60, 0x11), (90, 0x12)], 600)   # three changes: still parked-ish
    assert sent == [], sent
    print('PASS v5.2 frozen feed parked: kept for %d min, cleared after; 3 heading changes are not enough'
          % (am.STALE_MAX_S // 60))


def test_v52_clock_set_back():
    """v5.2 (review: a clock set back during the 3 s before a route-end clear delayed it by the change):
    timers use the steady clock, the arrival time the wall clock."""
    a = am.Adapter(tz_offset_s=0)
    a.update({'NaviStatus': 1, 'NaviDistanceToDestination': 5000, 'NaviTimeToDestination': 600}, 100.0, 1800000000.0)
    out = a.update({'NaviTimeToDestination': 600}, 101.0, 1800000000.0 - 3600)   # clock set back an hour
    eta = [f[2] for f in out if f[0] == 'can' and f[1] == am.ID506][0]
    assert (eta[1], eta[2]) == (time.gmtime(1800000000 - 3600 + 600).tm_hour, time.gmtime(1800000000 - 3600 + 600).tm_min), eta.hex()
    a.update({'NaviManeuverType': 2}, 101.5, 1800000000.0 - 3599)
    a.update({'NaviRemainDistance': 300}, 101.6, 1800000000.0 - 3599)
    a.update({'NaviStatus': 0}, 102.0, 1800000000.0 - 3598)
    assert a.tick(104.9) == [] and is_clear(a.tick(105.0))
    print('PASS v5.2 clock set back: arrival time follows the wall clock, the route-end clear stays 3 s')


if __name__ == '__main__':
    test_distance()
    test_115()
    test_state_machine()
    test_reroute_keeps_display()
    test_bus_frames()
    test_first_road_name()
    test_reroute_keeps_route()
    test_tp_calls()
    test_idle_equal_to_earlier_frame()
    test_v5_current_then_next()
    test_v5_arrival_after_last_turn()
    test_v5_u_turn_and_restart()
    test_v5_hold_then_idle()
    test_v51_reroute_without_maneuver()
    test_v52_frozen_feed_moving()
    test_v52_frozen_feed_parked()
    test_v52_clock_set_back()
    test_distance_metric()
    print('ALL PASS')

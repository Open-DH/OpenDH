#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Reference model of the CarPlay -> cluster/HUD adapter. OFFLINE; sends nothing.

Turns the CPC200 0x2A subtype 200 navigation JSON (partial updates, bench-proven)
into the factory frames the cluster and HUD already draw (decoded
LIVE). The frontend implementation must reproduce this model's output for the
shared test vectors in test_adapter_model.py.

Factory behaviour copied (cluster/PROTOCOL.md):
- 0x115 far mode (> NEAR_M): Gen4 code, miles with tenths, bar 10.
- 0x115 near mode: 0x0D turn arrow, byte 3 = angle in 7.5 deg steps, engine
  distance rounding (feet below 289 m), byte 7 high nibble = bar on a 0.3 mi scale.
- 0x123 (v2): byte 7 = the countdown bar the cluster draws, percent of the last 0.3 mi
  (0x64 at near-mode entry, about m x 100 / 483), 0xFF in far mode (drive; the
  drive's bar sat full because v1 only sent 0x123 as the clear, byte 7 0x64).
- 0x506: destination distance (same rounding), local ETA hh:mm, mode byte 0x05.
- CAN-TP 0x49B: F0 + UTF-16LE road name; F4 00 + UTF-16LE destination (32 chars).
- Clear: the factory cancel frames, CrossName clear, empty DestInfo.
Only maneuvers whose mapping is LIVE-proven are drawn; anything else shows no arrow.

v2 (after a drive, LIVE log): NaviStatus 0 during a reroute (2 -> 0 -> 2 -> 1 within a
second) no longer clears; the clear waits CLEAR_DELAY_S for the route to come back (tick()).
The factory nav, idle while the car moves, sends idle 0x115 (08 00 00 heading) and invalid
0x506 (FF FF FF heading) as the heading changes (test drive end); those overwrote ours.
bus_frame() answers each such idle frame by sending our current frame for that ID again,
and treats any factory guidance frame as the factory taking over (silent for FACTORY_HOLD_S).
The first NaviRoadName of a message is the road (Apple sends the instruction second).

v3 (after a test drive with v2, LIVE log): a reroute keeps the route (v2 wiped it, so a
turn arriving before the next NaviRemainDistance replaced our arrow with the idle frame for up
to 8 s); the wipe happens when the delayed clear fires. A turn that changed during the reroute
still waits for a fresh distance. AppNavi's empty DestInfo / CrossName (TP F4 00 / F0, about
1 Hz while idle, seen on D-Bus) is answered with ours (tp_call), as bus_frame() answers the
CAN idle frames: our destination text was blank on the trip page. An idle frame equal to one
we sent earlier is no longer taken for our echo (own frames never come back, LIVE).

v4 (after a parked code sweep, LIVE): straight, keep left/right, highway exits and
arrival get the factory pictures the sweep showed (cluster/PROTOCOL.md).
Near mode is no longer always the 0x0D arrow: keep right is the near fork (0x19), off-ramp right
the near highway exit (0x2C), arrival the chequered flag (0x03). Where the sweep only showed the
right-hand near drawing, the left uses the 0x0D arrow at 315 deg (slight left), also shown.

v5 (after two test drives with v4, LIVE logs): the phone sends the maneuver
to make next AND the one after it (Google: 2-52 ms apart, sometimes 1-3 s; Apple: same ms), and
says nothing when the first is done: only NaviRemainDistance resets (0, then the next turn's
distance). v4 drew the last message, so the keep-right onto Sample Ave counted down under the
following left turn. v5 keeps the first as the current maneuver and queues the rest; the queue
advances when the distance resets after the current turn was counted down. A message that comes
after the current turn reached 0, or mid-countdown on its own, replaces the current one. When
the current maneuver changes, the old distance is not reused: the last picture stays (at most
HOLD_MAX_S) until the new turn's distance arrives, instead of blanking the arrow. U-turns get the
sweep's U-turn pictures (far 48, near 1F).

v5.2 (stale guidance): the adapter never aged its picture,
and it put the picture back over every factory clear, so a phone that stopped sending guidance left
the last arrow up indefinitely. v5.2 clears it once the guidance has been silent for STALE_SILENT_S
while the factory heading changed STALE_MOVES times (the car is moving), or for STALE_MAX_S in any
case, and draws again with the next guidance message. In the drive logs, valid guidance was silent
for up to 115 s with no heading change (waiting at a light), and the only long silences with heading
changes were a parked car whose phone kept the route open. `now` is a steady clock; the arrival time
uses `wall` (a clock change cannot delay a clear any more).

Metric (Adapter(metric=True)): km and metres in 0x115 and 0x506, for clusters set to km. Unit codes
0 = metres, 1 = km, with the factory navigation's own rounding (format_distance). Read from the
factory navigation software and run on a laptop; never seen on a metric cluster. The near-mode
switch and the bar keep the same distances as in miles.
"""
import json
import math
import time

ID115, ID123, ID506 = 0x115, 0x123, 0x506
NEAR_M = 483            # 0.3 mi: the factory switches far -> near around a displayed 0.3 mi
BAR_SCALE_M = 483       # bar 10 at 0.3 mi, 0 at the turn (test drive)
UNIT_MI, UNIT_FT = 2, 3
UNIT_M, UNIT_KM = 0, 1   # metric: read from the factory navigation, not seen on a cluster
CLEAR_DELAY_S = 3       # NaviStatus 0 -> clear only if no route comes back within this
FACTORY_HOLD_S = 5      # after a factory guidance frame on the bus, draw nothing for this long
RECENT = 8
BURST_S = 3.0           # v5: a different maneuver this soon after the current one, before any distance, is the next one
DONE_M = 15             # v5: Google's last step before 0; a turn counted down to here is done
QUEUE_MAX = 4           # v5: queued next maneuvers kept (Google sends one, Apple one)
AWAIT_S = 1.0           # v5.1: a reroute burst with no new maneuver after this long keeps the current one
STALE_SILENT_S = 120.0  # v5.2: guidance silent this long ...
STALE_MOVES = 4         # ... while the factory heading changed this often: the picture is stale
STALE_MAX_S = 1200.0    # v5.2: silent this long: stale whatever the heading did
HOLD_MAX_S = 2.5        # v5: keep the last picture this long while a different maneuver's distance is unknown

# CarPlay NaviManeuverType -> (far Gen4 code, near byte 0, near byte 3 angle). Every code drew
# its picture on cluster and HUD in the sweep (LIVE); 1/2 also on test drive.
# CarPlay numbers: Apple's CPManeuverType order, matched to the road names and instructions in
# test drive logs (1 "Turn left", 3 "Merge onto", 14 "Keep right", 23 exit "6",
# 25 "On your right: <destination>"). Unlisted types (8 = ramp with no side, 11 = start) draw
# no arrow.
MANEUVERS = {
    1: (0x46, 0x0D, 0x24),    # left
    2: (0x43, 0x0D, 0x0C),    # right
    3: (0x41, 0x0D, 0x00),    # straight / continue / merge: straight arrow
    4: (0x48, 0x1F, 0x0C),    # v5: U-turn ("Make a U-turn", drive log): far U-turn left, near U-turn
    12: (0x70, 0x03, 0x0C),   # arrive: destination flag ahead / chequered flag
    13: (0x91, 0x0D, 0x2A),   # keep left: fork left / slight-left arrow
    14: (0x90, 0x19, 0x0C),   # keep right: fork right (far and near)
    22: (0x52, 0x0D, 0x2A),   # highway off-ramp left: exit left / slight-left arrow
    23: (0x51, 0x2C, 0x0C),   # highway off-ramp right: exit right (far and near)
    24: (0x72, 0x03, 0x0C),   # arrive, destination on the left
    25: (0x71, 0x03, 0x0C),   # arrive, destination on the right
}

IDLE_115 = bytes.fromhex('08000000000A00F0')
CLR_123 = bytes.fromhex('000000C0FFFF0F64')
CLEAR = [(ID123, CLR_123), (ID115, IDLE_115), (ID506, bytes.fromhex('FFFFFF02FFFF0F00'))]
NOBAR_123 = bytes.fromhex('000000C0FFFF0FFF')
KEY_OF = {ID115: 'can115', ID123: 'can123', ID506: 'can506'}
TP_CROSS_CLEAR = bytes([0x04, 0x9B, 0x03, 0xF0, 0x00, 0x00])
TP_DEST_EMPTY = bytes([0x04, 0x9B, 0x04, 0xF4, 0x00, 0x00, 0x00])


def format_distance(m, metric=False):
    """Factory rounding (cluster/PROTOCOL.md): -> (unit, whole, tenths)."""
    m = max(0, int(round(m)))
    if metric:
        if m == 0:
            return UNIT_M, 0, 0
        if m <= 7:
            return UNIT_M, 5, 0
        if m <= 9:
            return UNIT_M, 10, 0
        if m <= 299:
            return UNIT_M, m // 10 * 10, 0
        if m <= 949:
            return UNIT_M, (m + 50) // 100 * 100, 0
        if m <= 99949:
            t = (m + 50) // 100
            return UNIT_KM, t // 10, t % 10
        return UNIT_KM, (m + 500) // 1000, 0
    if m == 0:
        return UNIT_FT, 0, 0
    if m <= 3:
        return UNIT_FT, 10, 0
    if m <= 15:
        return UNIT_FT, int(m * 3.28084 / 10) * 10, 0
    if m <= 288:
        return UNIT_FT, int(m * 3.28084 / 50) * 50, 0
    if m <= 160949:
        tenths = int((m * 0.000621 + 0.05) * 10)
        return UNIT_MI, tenths // 10, tenths % 10
    return UNIT_MI, int(m * 0.000621 + 0.5), 0


def bar(m):
    return max(0, min(10, int(math.ceil(10.0 * m / BAR_SCALE_M))))


def encode_115(maneuver, m, metric=False):
    """0x115 for one maneuver at m metres, or None when the maneuver is not mapped."""
    if maneuver not in MANEUVERS:
        return None
    gen4, near, angle = MANEUVERS[maneuver]
    unit, whole, tenths = format_distance(m, metric)
    if m > NEAR_M:
        return bytes([gen4, 0, 0, angle, whole >> 8, whole & 0xFF, unit << 4, 0xA0 | tenths])
    return bytes([near, 0, 0, angle, whole >> 8, whole & 0xFF, unit << 4, (bar(m) << 4) | tenths])


def pct(m):
    """0x123 byte 7: percent of the last 0.3 mi (test drive fit: scale 457-508 m around 483)."""
    return max(0, min(100, int(round(100.0 * m / NEAR_M))))


def encode_123(maneuver, m):
    """0x123 beside a mapped 0x115: the bar in near mode, 0xFF (no bar) in far mode."""
    if maneuver not in MANEUVERS:
        return None
    if m > NEAR_M:
        return NOBAR_123
    return CLR_123[:7] + bytes([pct(m)])


def factory_idle(ident, data):
    """A frame the idle factory nav sends while the car moves (test drive end, route cancel)."""
    if ident == ID115:
        return data[0] in (0x08, 0x09, 0x0A)
    if ident == ID506:
        return data[:3] == b'\xff\xff\xff'
    if ident == ID123:
        return data == CLR_123
    return False


def parse(text):
    """One subtype-200 JSON object; a repeated key keeps its FIRST value (as cluster_nav.c)."""
    def first(pairs):
        d = {}
        for k, v in pairs:
            d.setdefault(k, v)
        return d
    return json.loads(text, object_pairs_hook=first)


def encode_506(dest_m, eta_epoch, tz_offset_s, bearing=0x02, metric=False):
    """0x506: destination distance + local ETA. bearing: no CarPlay source; 0x02 as last seen."""
    unit, whole, tenths = format_distance(dest_m, metric)
    if not metric and unit != UNIT_MI:  # the factory 0x506 was only seen in miles; keep tenths of a mile
        unit, whole, tenths = UNIT_MI, 0, int((dest_m * 0.000621 + 0.05) * 10) % 10
    lt = time.gmtime(eta_epoch + tz_offset_s)
    return bytes([(unit << 4) | tenths, lt.tm_hour, lt.tm_min, bearing, whole >> 8, whole & 0xFF, 0x05, 0x00])


def tp_cross(text):
    body = b'\xF0' + text.encode('utf-16-le')[:64]
    return bytes([0x04, 0x9B, len(body)]) + body


def tp_dest(text):
    body = b'\xF4\x00' + text.encode('utf-16-le')[:64]
    return bytes([0x04, 0x9B, len(body)]) + body


class Adapter(object):
    """Keeps the partial-update CarPlay state; emits ('can', id, bytes) / ('tp', bytes) on change.

    factory_active: AppNavi has its own route (SetETAInfo distance > 0); the adapter
    then clears once and stays silent until it ends.
    """

    def __init__(self, tz_offset_s=0, metric=False):
        self.tz = tz_offset_s
        self.metric = metric
        self.state = {}
        self.maneuver = None
        self.sent = {}          # key -> last bytes
        self.showing = False
        self.factory_active = False
        self.clear_at = None    # pending clear after NaviStatus 0
        self.hold_until = 0     # factory guidance seen on the bus
        self.recent = []        # last RECENT CAN frames we sent: an echo of ours is not the factory
        self.stale = False      # a reroute happened and no NaviRemainDistance came since
        self.heading = None     # v5.2: last factory heading byte (idle 0x115 byte 3)
        self.wall_off = 0
        self._route_reset()

    def _route_reset(self):
        """v5 maneuver tracking (current + queued next ones)."""
        self.cur = None         # (type, road) of the maneuver to make next
        self.queue = []         # the ones after it, in order
        self.awaiting = True    # route start / reroute: the next maneuver message is the current one
        self.awaiting_since = None  # v5.1: when a reroute / start-route set awaiting (None at route start)
        self.burst_t = -1e9     # when the current maneuver (or a repeat of it) arrived
        self.dist_since = True  # a NaviRemainDistance came since burst_t
        self.last_d = None
        self.counted = False    # the current maneuver had a distance of its own
        self.fresh_d = False    # a distance arrived while awaiting: it belongs to the coming maneuver
        self.unknown_since = None
        self.guidance_t = None  # v5.2: when the last distance or maneuver message arrived
        self.moves = 0          # v5.2: factory heading changes since then
        self.stale_cleared = False  # v5.2: cleared for stale guidance; the next guidance draws again

    def _out(self, out, frame):
        if frame[0] == 'can':
            self.recent = (self.recent + [(frame[1], frame[2])])[-RECENT:]
        out.append(frame)

    def _emit(self, out, key, kind, data, ident=None):
        if self.sent.get(key) == data:
            return
        self.sent[key] = data
        self._out(out, ('can', ident, data) if kind == 'can' else ('tp', data))

    def clear(self):
        self.clear_at = None
        out = []
        if self.showing:
            for f in [('can', i, d) for i, d in CLEAR] + [('tp', TP_CROSS_CLEAR), ('tp', TP_DEST_EMPTY)]:
                self._out(out, f)
        self.showing = False
        self.sent = {}
        return out

    def set_factory_active(self, active):
        self.factory_active = active
        return self.clear() if active else []

    def disconnect(self):
        self.state, self.maneuver = {}, None
        self._route_reset()
        return self.clear()

    def tick(self, now):
        """Called about once a second: the delayed clear after NaviStatus 0, v5.2 stale guidance."""
        if self.clear_at is not None and now >= self.clear_at:
            self.state, self.maneuver, self.stale = {}, None, False   # the route really ended
            self._route_reset()
            return self.clear()
        if self.showing and self.guidance_t is not None and not self.stale_cleared:
            silent = now - self.guidance_t
            if silent >= STALE_MAX_S or (silent >= STALE_SILENT_S and self.moves >= STALE_MOVES):
                self.stale_cleared = True           # the phone stopped guiding: no frozen arrow
                return self.clear()
        if self._resume(now):
            return self._draw(now)
        if (self.unknown_since is not None and now - self.unknown_since >= HOLD_MAX_S and self.showing
                and not self.factory_active and now >= self.hold_until
                and self.sent.get('can115') not in (None, IDLE_115)):
            out = []                                    # the new turn's distance never came: no stale arrow
            self._emit(out, 'can123', 'can', NOBAR_123, ID123)
            self._emit(out, 'can115', 'can', IDLE_115, ID115)
            return out
        return []

    def factory_heading(self, h, now):
        """v5.2: the factory's heading byte, from its idle frames on can0 or from the shim."""
        if h != self.heading:
            self.heading = h
            if self.guidance_t is not None:
                self.moves += 1

    def bus_frame(self, ident, data, now):
        """A 0x115/0x123/0x506 frame another sender (AppNavi) put on can0."""
        key = KEY_OF.get(ident)
        if key is None:
            return []
        if ident == ID115 and factory_idle(ident, data):
            self.factory_heading(data[3], now)   # 0x115's heading only: 0x506 encodes it differently
        if not factory_idle(ident, data):
            if (ident, data) in self.recent or self.sent.get(key) == data:
                return []                           # ours (v5: also AppNavi sending ours through the shim)
            self.hold_until = now + FACTORY_HOLD_S  # factory guidance: it owns the display now
            self.sent, self.showing = {}, False
            return []
        if (not self.showing or self.factory_active or now < self.hold_until or key not in self.sent
                or self.sent[key] == data):
            return []
        out = []
        self._out(out, ('can', ident, self.sent[key]))   # put ours back over the idle frame
        return out

    def tp_call(self, data, now):
        """An LgeDBus_CANTPSendMsg call seen on D-Bus (AppNavi's, or our own dbus-send)."""
        key = {TP_DEST_EMPTY: 'dest', TP_CROSS_CLEAR: 'cross'}.get(bytes(data))
        if (key is None or not self.showing or self.factory_active or now < self.hold_until
                or key not in self.sent):
            return []
        return [('tp', self.sent[key])]   # AppNavi blanked our text: put it back

    def _set_cur(self, m, now, keep_distance, at_turn=False):
        if not keep_distance:
            self.state.pop('NaviRemainDistance', None)   # the old turn's distance is not this one's
            if (self.cur is not None and m[0] != self.cur[0] and not at_turn  # at the turn: it is still being made
                    and self.unknown_since is None):
                self.unknown_since = now                 # another picture: the old one only for HOLD_MAX_S
        self.cur, self.maneuver = m, m[0]
        self.queue, self.awaiting, self.fresh_d = [], False, False
        self.burst_t, self.dist_since, self.counted = now, False, keep_distance

    def _maneuver(self, t, road, now):
        """v5: one maneuver message -> current, a repeat of it, a queued next one, or a replacement."""
        if t == 11:                                 # start route: the turn that follows is the current one
            self.burst_t, self.dist_since = now, False
            self.awaiting, self.queue, self.awaiting_since = True, [], now
            return
        m = (t, road)
        done = self.last_d == 0 and self.counted    # the current turn was counted down to 0
        if self.awaiting or self.cur is None:
            self._set_cur(m, now, self.fresh_d or (m == self.cur and self.last_d != 0))   # same turn: same distance
        elif done:
            self._set_cur(m, now, False)
        elif m == self.cur:
            self.burst_t, self.dist_since = now, False  # a repeat: the next ones may follow
        elif now - self.burst_t <= BURST_S and not self.dist_since:
            if m not in self.queue and len(self.queue) < QUEUE_MAX:
                self.queue.append(m)                # the maneuver after the current one
        else:                                       # Google moved on before the 0
            self._set_cur(m, now, False, self.last_d is not None and self.last_d <= DONE_M)

    def _distance(self, d, now):
        prev = self.last_d
        if self.queue and prev is not None and prev <= DONE_M and d > prev and self.counted:
            self.cur = self.queue.pop(0)            # the current turn is done: the queued one is next
            self.maneuver = self.cur[0]
        self.state['NaviRemainDistance'] = d
        self.last_d, self.dist_since, self.stale, self.unknown_since = d, True, False, None
        if self.awaiting:
            self.fresh_d = True
        else:
            self.counted = True

    def update(self, msg, now, wall=None):
        """msg: one subtype-200 JSON object (dict). now: steady clock; wall: epoch seconds for the
        arrival time (default now). Returns the frames to send now."""
        self.wall_off = 0 if wall is None else wall - now   # v5.2: wall clock minus steady clock
        if msg.get('NaviStatus') == 0:
            if not self.showing:
                self.state, self.maneuver, self.stale = {}, None, False
                self._route_reset()
                return []
            self.state['NaviStatus'], self.stale = 0, True   # keep the route: a reroute comes back
            self.awaiting, self.queue, self.fresh_d, self.awaiting_since = True, [], False, now
            if self.clear_at is None:
                self.clear_at = now + CLEAR_DELAY_S   # within a second; tick() clears otherwise
            return []
        if msg.get('NaviStatus') in (1, 2):
            self.clear_at = None
        self._resume(now)
        rest = {k: v for k, v in msg.items() if k != 'NaviRemainDistance'}
        self.state.update(rest)  # keep destination/time that arrive with NaviStatus 2 (Google, bench)
        if 'NaviManeuverType' in msg:   # before a distance in the same message: that distance is its own
            self._maneuver(msg['NaviManeuverType'], msg.get('NaviRoadName'), now)
        if 'NaviRemainDistance' in msg:
            self._distance(msg['NaviRemainDistance'], now)
        if 'NaviRemainDistance' in msg or 'NaviManeuverType' in msg:
            self.guidance_t, self.moves, self.stale_cleared = now, 0, False   # v5.2: fresh guidance
        if self.cur is not None and self.cur[1]:
            self.state['road'] = self.cur[1]        # the current maneuver's road (also after the queue advanced)
        return self._draw(now)

    def _resume(self, now):
        """v5.1 (test drive, LIVE: nothing drew): Google may re-confirm the route (NaviStatus 0 -> 2 -> 1)
        without resending the maneuver. After AWAIT_S the current maneuver stays current; v5 waited for
        the next maneuver message and drew no arrow until then."""
        if (self.awaiting and self.cur is not None and self.awaiting_since is not None
                and now - self.awaiting_since >= AWAIT_S):
            self.awaiting, self.awaiting_since = False, None
            if self.fresh_d:
                self.counted, self.fresh_d = True, False
            return True
        return False

    def _draw(self, now):
        if (self.state.get('NaviStatus') != 1 or self.factory_active or now < self.hold_until
                or self.stale_cleared):
            return []
        out = []
        m = self.state.get('NaviRemainDistance')
        f115 = encode_115(self.maneuver, m, self.metric) if m is not None and not self.awaiting else None
        if f115 is not None:
            self._emit(out, 'can123', 'can', encode_123(self.maneuver, m), ID123)
            self._emit(out, 'can115', 'can', f115, ID115)
        elif (self.maneuver is not None and self.maneuver not in MANEUVERS and self.showing
              and self.sent.get('can115') not in (None, IDLE_115)):
            self._emit(out, 'can123', 'can', NOBAR_123, ID123)
            self._emit(out, 'can115', 'can', IDLE_115, ID115)  # unmapped maneuver: no wrong arrow
        if 'NaviDistanceToDestination' in self.state and 'NaviTimeToDestination' in self.state:
            eta = now + self.wall_off + self.state['NaviTimeToDestination']
            self._emit(out, 'can506', 'can', encode_506(self.state['NaviDistanceToDestination'], eta, self.tz,
                                                               metric=self.metric), ID506)
        if self.state.get('road') and (f115 is not None or self.sent.get('can115') in (None, IDLE_115)):
            self._emit(out, 'cross', 'tp', tp_cross(self.state['road']))   # v5: the road changes with its arrow
        if self.state.get('NaviDestinationName'):
            self._emit(out, 'dest', 'tp', tp_dest(self.state['NaviDestinationName']))
        if out:
            self.showing = True
        return out

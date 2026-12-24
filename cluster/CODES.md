# What the cluster and HUD draw for each code

Byte 0 of CAN `115` picks the picture on the instrument cluster and the head-up display; in the near
picture, byte 3 picks the angle ([layout](PROTOCOL.md)). This page lists every value tried and what each
one drew. The adapter uses only the few in [`MANEUVERS`](model/adapter_model.py).

**Evidence:** measured in the car, on one US-market 2015 Genesis Premium (9.2-inch), parked, with the
factory navigation idle. Each code was held for 2 seconds and filmed, and the video was read afterwards. The
values are the ones the factory navigation can send. Other regions, other clusters and moving traffic were
not tested. One car does not speak for another region.

## How each code was sent

| Kind | CAN `123` | CAN `115` |
|---|---|---|
| Far: the small picture in the box beside the miles | `000000C0FFFF0FFF` | `gg 00 00 00 00 00 20 A5` (0.5 mi), `gg` = code |
| Near: the big arrow beside the feet bar | `000000C0FFFF0F13` | `ss 00 00 aa 01 2C 30 20` (300 ft), `ss` = code, `aa` = angle |

Near codes other than `0D` were all sent with angle `0C`.

## Results

The cluster and the HUD drew the same picture for every code that drew on both.

### Near arrow `0D`, by angle (byte 3, 7.5-degree steps)

| Angle | Drew |
|---|---|
| `00` | straight ahead |
| `06` / `0C` / `12` | slight right / right / sharp right |
| `1E` / `24` / `2A` | sharp left / left / slight left |
| `18` (180°) | no arrow, only the bar and the feet |

### Far codes

| Code | Drew |
|---|---|
| `40` | a power symbol on the cluster, no guidance; nothing on the HUD |
| `41` / `42` / `43` / `44` | straight / slight right / right / sharp right |
| `45` / `46` / `47` | sharp left / left / slight left |
| `48` / `49` | U-turn to the left / to the right |
| `4A` | a left turn made by going right and looping around |
| `51` / `54` | highway exit to the right (two drawings) |
| `52` / `55` | highway exit to the left (two drawings) |
| `56` `57` `58` `59` `5A` `5B` | highway, arrow straight in one lane; the lane changes with the code |
| `60` `62` `63` `64` `66` `68` `69` `6B` | roundabout, counter-clockwise, with the exit at a different position for each code: `60` straight ahead, `63` right, `66` back the way you came, `69` left |
| `C0` `C1` `C3` `C4` `C6` `C8` `C9` `CB` | the same roundabouts, clockwise |
| `70` / `71` / `72` | chequered destination flag: ahead / on the right / on the left |
| `73` to `7E` | blue waypoint flag, ahead, right and left variants |
| `90` / `91` | fork: keep right / keep left |
| `A0` `A1` `A2` | highway sign icons on the cluster; nothing on the HUD |
| `A3` / `A4` / `A5` | long arrow: straight / slight right / slight left |
| `AC` / `AD` / `AE` | highway lane: straight / splitting right / splitting left |
| `B0` / `B1` / `B2` | toll booth / tunnel / "TOLL" sign |
| `B7` | a highway icon on the cluster only |

### Other near codes

| Code | Drew |
|---|---|
| `02` | an arrow to a flag in a circle, with the trip distance |
| `03` | chequered flag (arrived), no arrow |
| `09` / `0A` | "Calculating…" / "Recalculating…" with a spinner |
| `10` | the looping left turn, large |
| `11` / `13` | a road branching off to the right (short / long) |
| `12` / `14` | a blue lane drawing with no orange path; unclear |
| `17` | right, then left (an S-bend) |
| `19` | fork, keep right |
| `1F` | U-turn |
| `20` / `21` | roundabout, exit to the right (counter-clockwise / clockwise) |
| `2B` / `2C` | highway lanes: straight / exit to the right |
| `2D` / `2E` | highway exit to the right under a sign gantry (two drawings) |
| `2F` | the power symbol, as far code `40` |
| `89` / `8A` / `B2` | destination flag / waypoint flag / "TOLL", in the far box, with 300 ft |

## Not known

- The near codes `10` to `2E` were tried only with a right angle (`0C`). What they draw with a left
  angle (`24`) is untested.
- The roundabout codes not listed (`61`, `65`, `67`, `6A` and their clockwise twins) were not sent.
- Nothing here says which CarPlay maneuver a picture should stand for, beyond the types in
  [`MANEUVERS`](model/adapter_model.py).

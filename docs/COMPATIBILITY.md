# Compatibility and limits

## What it was made for

| | Known to match | Everything else |
|---|---|---|
| Car | 2015 Genesis sedan, US, 9.2-inch premium head unit | Unknown |
| Head unit | Intel Atom, 32-bit; MeeGo with Linux 2.6.37, glibc 2.15, GStreamer 0.10, X11 | Will not run |
| Adapter | CarlinKit CPC200-CCPA, model A15W, USB 1314:1520 and 1314:1521 | Other CPC200 models: unknown |
| Phone | iPhone with wireless CarPlay, or an Android phone with wireless Android Auto (experimental, bench only) | Unknown |

The smaller 8-inch head unit is a different computer. Cars from other regions may use the
same screen with another amplifier, sound layout or software build. **We have no evidence
for any of them.** For microphone work, check these first, because each is taken from one
US car: capture device `hw:1,0,3` and its left channel, voice output `hw:0,0`, mixing
channel 1, main channel `0x41`, GPIO 230, and the D-Bus messages in the
[audio guide](AUDIO.md).

## This source and the car

Three versions matter:

| Version | Where it ran |
|---|---|
| The frontend installed in one US car | Daily use: picture, touch, keys, music, Siri and calls in both directions |
| That version plus two fixes | Emulator only. The fixes: return to the factory screen when the phone leaves but the adapter stays; tolerate a late first key frame |
| **This source** | OpenDH 0.6.1 as far as it can be [shared](EXCLUDED.md). Its CarPlay frontend descends from the second version, with later changes such as those in the [audio guide](AUDIO.md), Android Auto and newer [cluster and HUD guidance](../cluster/README.md) (off by default) |

So nothing here was compiled from this repository and then driven. The DevKit's compiler
(GCC 4.6) is also not the one that built the installed program.

## Test results for this preview

This source is an export of OpenDH 0.6.1 ([where it differs](EXCLUDED.md#where-this-source-differs-from-the-061-release)).
0.6.1 was tested in the emulator and has not been in a car yet. The guest ran software `DH.USA.SOP.10.031`
with a simulated adapter, phone, video decoder and software graphics. These journeys are not in this
repository.

| 0.6.1 in the emulator | Result |
|---|---|
| CarPlay and Android Auto: choose, open, hand over, remove, reinstall | 106 checks, 0 failed |
| Safe mode | 61 checks, and 41 with both phone apps installed, 0 failed |
| HOME wheel: four layouts, fallbacks, Repair, removal | Every phase passed, across several resumed runs |
| Repair at the next start | 33 checks passed |
| Later update through Manager (on an earlier build of 0.6.1) | 18 checks passed |
| Installer update, Repair, roll back and remove screens | 81 checks passed |

## Screensavers

Earlier builds of the four [screensavers](../screensavers/README.md) ran on one US car. Frames
per second there, parked, with `--demo`:

| Space | River | Aurora | Topo |
|---|---|---|---|
| 57 | 24 | 13 | 7.5 |

River, Aurora and Topo were changed after that to draw their costly parts smaller. **The changed
versions, which are the ones here, have not been measured on a car.** This source also differs
from those builds in four ways: CarPlay is not asked back when another window covered the
screensaver; Space asks it back after the knob or a steering-wheel button, as the others do;
it is asked back when the picture cannot start; and Topo draws its first map over 12 frames,
black until then, so that the reverse camera never waits for a whole map.

| Check of this source | Result |
|---|---|
| Host tests | None in this repository |
| Build with the DevKit compiler | Builds |
| Car | Not in a car yet |

## Cluster and HUD guidance

Optional, off by default, and it transmits on the car's CAN bus when on. The version before this one runs on
one US car. **This version has not run on a car.** Host tests cover it. An earlier version of the
library for the factory navigation [ran in the emulator](../cluster/README.md#the-proxy-library-in-the-emulator).
That library has one path the ABI check reports, which is
[meant to be there](../cluster/README.md#build-and-test). Other regions: unknown, and
nothing checks the region for you.

## Known limits

- **Frozen turn guidance** on a long straight road can stay on the cluster for
  [up to 20 minutes](../cluster/README.md#when-the-arrow-goes-away).
- **No way to install it.** The [installer](../installer/README.md) and its
  [on-device applet](../installer/applet/README.md) are source for review. The applet
  assumes an already-provisioned unit. First installation is not here, and only it would
  set up the start-up guard that mounts the [HOME entries](../homescreen/README.md).
- **Bluetooth and factory calls** at the same time as CarPlay voice: untested and
  unsupported ([details](AUDIO.md#bluetooth-factory-calls-and-who-owns-the-microphone)).
- **Loud speech clips** in the converter, before our code.
- **Echo** for the other side of a call: unknown.
- **Overlapping media and voice** on the main output are queued, not mixed.
- **Paths are fixed** in `/tmp`, `/home/meego/genesis_carplay` and `/home/meego/genesis_space`.
- **Nothing starts the screensavers** or gives them speed or music.
- **`--keys-release-file`** keeps 127 characters; a longer path is cut without a message.
- **Camera hand-over** follows a window name. It is not a safety function.

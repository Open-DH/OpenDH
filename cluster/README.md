# Cluster and HUD navigation

Shows the next CarPlay turn, its distance, the road name and the trip page on the factory instrument
cluster and head-up display, with the factory's own messages. This is the complete source,
the part that stops the destination blinking and the arrow flickering included.

**Optional, off by default, and it transmits on the car's CAN bus when on.** The frontend starts it only if
the file `/home/meego/genesis_carplay/cluster_nav_enable` exists or it is given `--cluster-nav 1`. Nothing
here installs or enables anything, and no binary is included. Distances are in miles unless
[km is chosen](PROTOCOL.md#units); km is untested on a car.

| Path | What it is |
|---|---|
| [cluster_nav.c](../carplay/src/cluster_nav.c), [.h](../carplay/src/cluster_nav.h) | The adapter, part of the CarPlay frontend: reads the phone's navigation messages, writes three CAN IDs and two text messages |
| [model/adapter_model.py](model/adapter_model.py) | Reference model of the same logic. The C code must match it line by line |
| [shim/cnshim.c](shim/cnshim.c) | Library for the factory navigation program, AppNavi. While CarPlay draws a route it replaces AppNavi's "nothing to show" output with ours |
| [shim/gate.c](shim/gate.c), [shim/navlib_proxy.sh](shim/navlib_proxy.sh) | Two narrower ways to load that library |
| [tests/](tests) | Host tests with invented places |
| [PROTOCOL.md](PROTOCOL.md) | The messages, the maneuver table, the safety rails |
| [CODES.md](CODES.md) | What the cluster and HUD drew for each turn-picture code |

## Build and test

```sh
python3 carplay/tests/run.py -k cluster              # no hardware
make cluster-shim OPENDH_DEVKIT=/path/to/DevKit      # the AppNavi library, not in the default build
```

The shim test also needs `dbus-daemon` and `libdbus-1.so.3`, and is skipped without them. Left out, because
they need private drive logs or factory files: the replays of real drives, and the loading tests of [the three ways to load the shim](#how-the-shim-is-loaded).

`make cluster-shim` writes `libcnshim.so`, `libamos_gate.so` and `libredEngine3D.so` to `build/cluster/`. The
DevKit's `sdk check` reports the last one because it needs `/home/meego/cnshim/navlib/libredEngine3D.so`.
That is intended: it is the path of the real engine library, which it stands in for.

## When the arrow goes away

| What happens | Reaction |
|---|---|
| The route ends on the phone | Cleared after 3 s |
| The phone leaves, the adapter is unplugged, a USB error, the frontend stops | Cleared at once |
| The phone stays connected but its guidance freezes | Cleared after 120 s without guidance if the car's heading changed four times, else after 20 minutes. The next distance or turn draws again |
| The frontend hangs or crashes | The shim stops trusting its state after 3 s without a heartbeat and sends the factory's own clear once |
| The frontend crashes and the shim is not loaded | Stays until AppNavi sends an idle frame or the frontend starts again |
| The factory navigation guides | Ours is cleared and stays silent |

**Known gap:** frozen guidance on a long straight road can keep the last arrow for up to 20 minutes. A
shorter limit would clear valid guidance: real routes were silent for up to 115 s at a light.

## How the shim is loaded

UISH, the factory UI manager, checks AppNavi's file against `AppNavi.sign` before every start, then runs it.
All three ways leave that check and both files alone.

| | Preload hook | Proxy library (candidate) | Gate in the preload hook (fallback) |
|---|---|---|---|
| How | uxlaunch preloads the shim into the whole UI session. It does nothing outside AppNavi | AppNavi searches `/navi/Lib` first. Two bind mounts put the shim there as `libredEngine3D.so`, and it loads the real one | uxlaunch preloads `gate.c`, which hands the shim to AppNavi only |
| Processes that load our code | About 25 | AppNavi | uxlaunch's direct children, UISH, AppNavi |
| Read-only system partition | One file added | Untouched | One file added |
| If a piece is missing | Factory start | AppNavi does not start if the shim is in place without the real library. `navlib_proxy.sh` mounts and removes them in the safe order | Factory start |
| Evidence | An earlier shim version, measured on one car | Emulator, with the real AppNavi (below). Never on a car | Offline only |

**Mixed versions.** A frontend older than this one writes no heartbeat. The shim then goes by its process
alone: a crash is still cleared, a hang is not. Use both from the same version to get all of the above.

`navlib_proxy.sh` is a prototype with three empty hash fields (`@APPSHA@` and so on). It refuses to do
anything until they hold the hashes of known files and its own opt-in file exists.

### The proxy library in the emulator

These runs were made with an earlier `cnshim.c`.

The DevKit's emulator with a copy of the owner's navigation card: the factory UI manager started the real
AppNavi itself, signature check included. A small script played the part of the frontend.

| Check | Result |
|---|---|
| Four boots with the loader and four without, in turn | AppNavi behaved the same in all eight |
| 40 boots with the loader and 40 without, mixed, on a second computer | No crash of the factory UI manager and no failed start in either group |
| Programs that had our library loaded | AppNavi only |
| AppNavi's empty destination, once a second | Replaced by ours, 12 of 12 |
| Frontend hung, frontend killed | The empty destination passes again, after 3 s at most |
| Mounts removed after the start | AppNavi keeps running, and its next start is factory |

Open points:

- The factory UI manager had crashed once in seven earlier boots with the loader, before AppNavi started.
  The 80 boots above did not repeat it. With 40 clean boots, a crash rate above about 7 % with the
  loader is unlikely (95 % confidence) in that setup, not impossible. The cause is not known. A crash at the
  same address was also seen without the loader, in an emulator with two virtual processors.
- Those 80 boots had one virtual processor, watched each boot for about 77 seconds, and waited for the
  serial ports before starting the factory UI. A car has two hardware threads and no such wait.
- With the loader the factory UI manager started about 3 seconds later, probably because the script checks the
  files on the navigation card first. How long that takes in a car is not known.
- In the emulator AppNavi usually stops once, about 40 seconds after it starts, with or without our code.
  If the mounts are already gone by then, the shim is not loaded again until the next boot.
- The emulator has no CAN bus, so the arrow and the clear sent for a dead frontend were not tested there.

## Evidence and limits

- **On a car:** the previous version (v5.1) runs on one US car. This version (v5.2) adds the stale guidance
  rules above. The adapter has only run in host tests; an
  earlier shim also ran in the emulator.
- **One car.** Only the US 9.2-inch premium head unit with its cluster and HUD was tested. Other regions,
  model years and head units are unknown, and there is no automatic check for them yet.
- **Map updates bring another AppNavi.** The shim finds functions by name, not by address. The version on
  the test car and the one in the USA update of November 2026 both pass the offline loading checks (linked, not
  run). Other versions are unknown. The hashes in `navlib_proxy.sh` fit one version only, so after a map
  update it does nothing until they are set again.
- **Units and language:** miles and feet only.

## Provenance

- Written for this project. No factory code, key, binary or table copied from a factory file.
- It contains facts needed to work with the factory software: message bytes, CAN IDs, D-Bus names, file
  paths and rounding rules. They were found by watching the car's own bus and by studying the
  software installed on it. This is not a clean-room implementation.
- `cnshim.c` declares the public libdbus interface itself. It includes no libdbus source.
- The GPL project of tslany was studied before the adapter was written. No code was taken from it. A text
  comparison found at most 1.3 % overlapping token runs, all common C idioms.

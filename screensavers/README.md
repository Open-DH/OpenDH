# Screensavers

Four full-screen pictures for the head unit, drawn with OpenGL ES 2.0. They run beside the
CarPlay frontend and the factory software, and get out of the way of both.

| Program | Picture | Reacts to |
|---|---|---|
| `ss_space` | A starfield over a slow nebula, with a clock | Speed, turning, time of day |
| `ss_river` | Particles in a stream | Speed, turning, music level |
| `ss_aurora` | Northern lights over a dark ridge | Speed, turning, music level |
| `ss_topo` | A contour map of an invented landscape, with the path driven so far | Speed, turning |

`ss_app` (`make screensaver-picker`) is the picker that OpenDH installs: a card each for Space,
River and Aurora, with their settings. Topo has no card. **Nothing here supplies speed or
music**, and there is no idle timer or vehicle-data provider. Without input files the pictures
behave as in a parked car. `--demo` plays a synthetic drive.
The picker has not run on a car from this source.

## Build and run

```sh
make screensavers OPENDH_DEVKIT=/path/to/DevKit      # build/ss_space, ss_river, ss_aurora, ss_topo
```

| Option | Meaning |
|---|---|
| `--demo` | A synthetic drive, and music, instead of the input files |
| `--calm` | Slower and dimmer |
| `--carplay` | Hide CarPlay at the start, and bring it back at the end if it was showing |
| `--seconds N` | Stop after N seconds |
| `--panel WxH` | Window size, default 1280x720 |
| `--input FILE` | Speed file (below) |
| `--signals FILE`, `--shot FILE.ppm` | Music file; save the last picture of a `--seconds` run. Not in `ss_space` |

`ss_space --layers`, `--neb*`, `--bg-direct` and the others' `--opt KEY=N` are for measuring.

## When it ends

This is the important part. The window covers the factory screens and never has keyboard
focus, so the program itself must notice that somebody wants the screen.

| Event | What it does | Exit code | Asks CarPlay back |
|---|---|---|---|
| Tap | Ends when the finger lifts, or after 0.7 s | 0 | Yes |
| Knob or steering-wheel button | Ends | 0 | Yes |
| HOME or a factory button | Ends; the factory has already acted on the button | 0, or 20 | No |
| Reverse camera: a window named `AppCamera`, or `camera=1` in the frontend's state file | Ends; checked every 0.1 s and 0.5 s | 0, or 20 | No |
| Another window over a quarter of the panel or more | Ends, but not in the first 2 s, while CarPlay unmaps | 0, or 20 | No |
| `SIGTERM`, `--seconds` | Ends | 0 | Yes |
| Reverse camera already up at the start | Does not open a window or hide CarPlay | 6 | No |
| No X display, no EGL, shader or picture failure | Does not run | 3, 4, 5 | Yes, if it had hidden it |

"Asks CarPlay back" applies only with `--carplay`, and only if CarPlay was showing.

**Exit 20** means that the factory has the screen, so whatever started the screensaver must
not come back over it. It is used only when `AO_DRIVE=1` or `SS_APP=1` says that something is
waiting for the result. With `SS_APP=1`, holding a finger for 0.7 s ends it with 30: show this
screensaver's settings.

**The camera check follows a window name. It is not a safety function.** It runs between
frames, so a slow frame delays it. A scene must not do extra work in its first frame; the host
tests compare the first frame's drawing calls with the later ones.

How buttons are seen: the program reads the "Hard Keys" and "Dial Encoders" input devices
without grabbing them. While the CarPlay frontend holds its key grab, those are silent, so
the program also follows `/home/meego/genesis_carplay/run.log`, where the frontend writes
each press. If the frontend's output goes elsewhere, a button press during its grab is not
seen, except through the window that the factory opens. If the log is replaced while a
screensaver runs, the new one is not followed. The volume knob reaches neither, so changing
the volume does not end a screensaver.

## Files it reads and writes

| Path | Use |
|---|---|
| `/tmp/ss_space_input` | Read: `speed_kmh yaw_deg_per_s`, one line, right turn positive |
| `/tmp/ss_signals` | Read: `music=0..1`. Ignored when older than 3 s |
| `/home/meego/genesis_space/space.conf` | Read: `clock`, `clock24`, `events` (0 or 1), `clock_style` (`glow`, `stars`, `corner`), `color` (`auto`, `night`, `twilight`, `day`), `reaction` (0 to 2), `utc_offset_min` |
| `/home/meego/genesis_space/river.conf`, `aurora.conf`, `topo.conf` | Read: `reaction` (0 to 2), `bright` (0.5 to 1.5), `music` (0 or 1). `SS_CONF_DIR` changes the directory |
| `/tmp/genesis_carplay_state` | Read: `camera`, `hidden` |
| `/tmp/genesis_carplay_hide`, `_show` | Created with `--carplay`: requests to the frontend |

Settings are read again every 2 s. There is no sound, D-Bus, CAN or vehicle controller access.

## Source

| File | Job |
|---|---|
| [ss_rules.h](src/ss_rules.h) | Buttons, camera, covered window, exit codes. Shared by all four |
| [sshost.c](src/sshost.c), [sshost.h](src/sshost.h) | Window, EGL, main loop, inputs, settings for three of them |
| [ss_river.c](src/ss_river.c), [ss_aurora.c](src/ss_aurora.c), [ss_topo.c](src/ss_topo.c) | One scene each: set up, step, draw |
| [ss_space.c](src/ss_space.c) | Older than the shared host, with its own main loop and shaders |
| `src/glsl/` | Shaders; [glsl.py](tools/glsl.py) turns them into a C header |
| [make_terrain.c](tools/make_terrain.c) | Generates the landscape on the build computer. No map data is used |

To add one, write a scene for `sshost.h`, add its name to `SAVERS` in the Makefile, and
add it to the tests.

## What was tested

| | |
|---|---|
| Host tests | `make host-test`, or `python3 carplay/tests/run.py -k screensavers`: each whole program goes through every row of the table above except "no X display", with fake X and OpenGL |
| Emulator | `make emulator-test-screensavers`; [results](../docs/COMPATIBILITY.md#screensavers) |
| Car | Not this source. [Earlier builds](../docs/COMPATIBILITY.md#screensavers) ran on one US car |

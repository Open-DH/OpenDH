# Testing

Four kinds of evidence, from cheap to expensive. A pass at one level says nothing about
the next.

| Level | Shows | Cannot show |
|---|---|---|
| Host tests | Our logic, with fake devices | Factory software, real timing, the target compiler |
| ABI check | The program can load on the head unit | That it works |
| Emulator | Behaviour beside the real factory userspace, with a simulated adapter | Graphics hardware, amplifier, microphone, iPhone |
| Car | Behaviour on that unit | Any other car or region |

## Host tests

```sh
make host-test                              # all
python3 carplay/tests/run.py --list
python3 carplay/tests/run.py -k mic         # names that contain "mic"
python3 carplay/tests/run.py --build out    # keep programs and output
```

The [installer](../installer/README.md) has its own unit tests, `make installer-test`, which
`make host-test` runs too.

The [installer applet](../installer/applet/README.md) has separate pure C core tests:
`make installer-applet-test` (a host C compiler only; no target headers).

The other tests need a C compiler and Python 3.8, no root and no hardware, and take one to two
minutes. Each test compiles the real source files. Small stand-in headers replace ALSA,
Xlib, libusb, EGL and OpenGL ES ([why](../carplay/tests/include/README.md)). The result line counts passed,
failed and skipped tests separately. A skipped test gives its reason and is not a pass.

| You are changing | Run | What it checks |
|---|---|---|
| Playback | `-k audio` | Known samples from an adapter packet to the ALSA write, conversion, prompts mixed over music, underrun, stuck device |
| Microphone | `-k mic` | Known samples from a timed fake capture device to the USB packet, wrong right channel, overruns, slow USB, gain, clock, gate, close hold, faults, factory calls and prompts on the same voice path |
| Siri and call rules | `-k events` | Order of requests for each start, stop, overlap, unplug; settings file |
| Foreground | `-k foreground` | Phone gone with the adapter attached, adapter removed, late key frame, dead decoder, HOME, camera, full-screen factory window, a window that closes during a check |
| Source ownership | `-k takeover` | User selection, factory takeover, races, no fighting |
| Input | `-k input` | Touch reader, key grab and return, release, loan to another app |
| Screensavers | `-k screensavers` | Every way each program ends, its exit code, what it asks of CarPlay, refusal under the camera, settings and input files |
| Cluster and HUD | `-k cluster` | C code against the reference model, stale guidance, output guard, the AppNavi library on a private D-Bus, off by default |
| Lifecycle | `-k lifecycle`, `-k whole` | One copy, session replaced under load, workers that fail to start, start and stop of the full program |

The microphone tests use generated samples. They show what our code does with samples, not
that a car delivers any. The camera in the foreground test is a window with the same name.

## Emulator

The DevKit's emulator runs the head unit's own kernel and userspace in QEMU, from firmware
files that **you** supply. This repository contains none and does not say where to get them.

```sh
$OPENDH_DEVKIT/genesisctl emulator --help
```

Prepare the emulator once, as the DevKit's guide describes. Then:

```sh
make emulator-test OPENDH_DEVKIT=/path/to/DevKit
```

This builds the frontend and runs [suite.py](../carplay/tests/emulator/suite.py) against it.
The DevKit supplies the guest, a **simulated** CPC200-CCPA with a scripted phone, and the
report. The 20 checks here are about the product: session start, Show and HOME, touch, a voice
stream beside media, the camera window, a phone that leaves, an adapter that is pulled, a dead
decoder, a late key frame and a clean stop.

Give the guest 2 GB of memory, and check that the factory HOME screen is in front before the
first run. On a busy computer the timing checks can fail; repeat them before you suspect the
frontend.

### Sound

```sh
$OPENDH_DEVKIT/genesisctl emulator start --headless --audio wav --wait 300
$OPENDH_DEVKIT/genesisctl emulator test --no-start --suite-file carplay/tests/emulator/audio_suite.py --build build
```

[audio_suite.py](../carplay/tests/emulator/audio_suite.py) has 14 checks: Siri opens the microphone
channel, a factory phone call takes it and gives it back, prompts play over the music, answers get
lost, the adapter vanishes. MICOM is **simulated** from what its firmware does, and the sound card is a
file on your computer.

### Screensavers

```sh
make emulator-test-screensavers OPENDH_DEVKIT=/path/to/DevKit
```

This runs the DevKit's app checks on each of the four, then [suite.py](../screensavers/tests/emulator/suite.py),
which runs them beside the frontend. It also builds the DevKit's software OpenGL ES in the DevKit
checkout. The emulator has no graphics chip, so a picture takes a good part of a second and the
run says nothing about frame rate.

### Which DevKit

It needs the [DevKit](https://github.com/Open-DH/DevKit) revision in
[devkit.json](../devkit.json) or a later one. The project's own results are in
[Compatibility](COMPATIBILITY.md#test-results-for-this-preview).

## On hardware

There is no procedure here for running this on a car. That is deliberate.

## CI

[ci/github-host-tests.yml](../ci/github-host-tests.yml) runs the host tests and the
document check on GitHub. It is **not active** yet; run `make host-test
docs-check` yourself. It has read-only permissions, uses no secret and downloads no
firmware or target compiler.

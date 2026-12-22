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

They need a C compiler and Python 3.8, no root and no hardware, and take about half a
minute. Each test compiles the real source files. Small stand-in headers replace ALSA,
Xlib and libusb ([why](../carplay/tests/include/README.md)). The result line counts passed,
failed and skipped tests separately. A skipped test gives its reason and is not a pass.

| You are changing | Run | What it checks |
|---|---|---|
| Playback | `-k audio` | Known samples from an adapter packet to the ALSA write, conversion, one queue for concurrent streams, underrun, stuck device |
| Microphone | `-k mic` | Known samples from a timed fake capture device to the USB packet, wrong right channel, overruns, slow USB, gain, clock, gate, close hold, faults |
| Siri and call rules | `-k events` | Order of requests for each start, stop, overlap, unplug; settings file |
| Foreground | `-k foreground` | Phone gone with the adapter attached, adapter removed, late key frame, dead decoder, HOME, camera, full-screen factory window |
| Source ownership | `-k takeover` | User selection, factory takeover, races, no fighting |
| Input | `-k input` | Touch reader, key grab and return, release, loan to another app |
| Lifecycle | `-k lifecycle`, `-k whole` | One copy, session replaced under load, workers that fail to start, start and stop of the full program |

The microphone tests use generated samples. They show what our code does with samples, not
that a car delivers any. The camera in the foreground test is a window with the same name.

## Emulator

The DevKit's emulator runs the head unit's own kernel and userspace in QEMU, from firmware
files that **you** supply. This repository contains none and does not say where to get them.

```sh
$OPENDH_DEVKIT/genesisctl emulator --help
```

To use CarPlay there, something must play the adapter. The simulated adapter and its
CarPlay test suite are **not part of the DevKit's first export**, so an outside developer
cannot run that suite yet. The project's own results are in
[Compatibility](COMPATIBILITY.md#test-results-for-this-preview).

## On hardware

There is no procedure here for running this on a car. That is deliberate.

## CI

[ci/github-host-tests.yml](../ci/github-host-tests.yml) runs the host tests and the
document check on GitHub. It is **not active** in this preview; run `make host-test
docs-check` yourself. It has read-only permissions, uses no secret and downloads no
firmware or target compiler.

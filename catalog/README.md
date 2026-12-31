# Catalog

`build.py` packs what `make` built into one signed `gdh` bundle with the eleven components of
OpenDH 0.6.1: the engine, Manager, Installer, Hello, screensavers, the apps dashboard, the
shared projection runtime, CarPlay, Android Auto and the two HOME components. The file layout
on the unit is the same as in 0.6.1. The programs are built from this source and are not the
same bytes as the release's.

```sh
installer/host/gdh-keygen mykey                              # once
make OPENDH_DEVKIT=/path/to/DevKit PYTHON=python3            # python3 with Pillow
make catalog PYTHON=python3 KEY=mykey.key PROFILE=unit.json UNIT_ROOT=/path/to/unit-root OUT=out
```

| Input | What it is |
|---|---|
| `KEY` | Your signing seed. The car must already trust its public half |
| `PROFILE` | Your unit's software version, kernel and file hashes; the form is in [`installer/examples/hello/`](../installer/examples/hello/README.md) |
| `UNIT_ROOT` | Your unit's root file system, used only to check that each library is on it |
| `keys.map` | The steering-wheel buttons. The one here was measured on one car; give your own with `build.py --keys` |

A profile that does not say `vehicle_proven` is refused by the unit, and this repository ships no
profile. Installing needs a unit that is already set up with `gdh`; nothing here does that.

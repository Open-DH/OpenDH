# Installer (`gdh`)

`gdh` puts signed packages on the head unit, updates them from a USB drive, and goes back
to the previous version or to the factory state. It is standard-library Python that runs
on the unit's own Python 2.6 and on Python 3.

> **Tested only on fake folders and in an emulator. It has never run on a car.** There is
> no supported way to put it on one: this folder holds no first-install method, no signing
> key, no package and no USB image. The applet in [`applet/`](applet/README.md) is source
> for an already-provisioned unit, not a first-install path.

This is **source-first**: build and test from source; no prebuilt consumer installation
media is distributed here.

- [Design](DESIGN.md): how installing, updating and rolling back work, what was tested,
  which checks on hardware remain, and what is still open.
- [Package format](BUNDLE_FORMAT.md): the exact rules for a `.gdhb` file.

This engine is version **0.2.1**. Compared with 0.2.0 it adds `recover --at-restart` and a `check`
that knows about mounted factory screens.

## What is here

| Path | Contents |
|---|---|
| `gdh/` | The installer. Start with `txn.py` (transaction), `update.py` (USB) and `cli.py` (commands) |
| `bin/gdh` | Entry point |
| `target/boot_glue.sh` | What happens at every start, in order |
| `target/boot_guard.sh`, `target/verify_pins.py` | The root part: check signatures, then mount changed screens |
| `applet/` | On-device applet: update from a drive, Repair, Roll back and Remove; see [its README](applet/README.md) |
| `host/` | Computer side: make a key, build a package, copy one with commands you supply |
| `examples/hello/` | The smallest package |
| `tests/` | Unit tests, on a temporary folder that stands for the unit |

## Run the tests

```sh
make installer-test                      # or: python3 installer/tests/run_all.py
```

They need Python and `sh`, no root, no hardware and no other package, and take under a minute.
They have passed on Python 3 and, from a copy of the unit's root image, on its Python 2.6.4.

The applet's pure C core has its own host test (a C compiler; no target headers):

```sh
make -C installer/applet test            # or: make installer-applet-test
```

Building the applet for the head unit and running it in the offline runtime are developer
steps; see [applet/README.md](applet/README.md).

## Try it on a folder

Every command takes `--root DIR` and then works on that folder instead of the unit:

```sh
installer/bin/gdh --root /path/to/folder status
installer/bin/gdh --help
```

| Command | Does |
|---|---|
| `verify`, `check`, `probe`, `status`, `scan-media` | Read only |
| `install`, `uninstall`, `rollback`, `recover` | One journaled transaction |
| `update` | Find, copy, check and install the newest package on a drive |
| `boot`, `health`, `confirm` | Run at start-up: recover, then accept or undo an update |
| `report` | Logs and state for support, with addresses and serial numbers removed |

Exit codes: 0 done, 1 internal error, 2 refused, 3 damaged or badly signed, 4 wrong unit,
5 recovered from an interruption.

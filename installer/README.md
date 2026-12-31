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

This engine is version **0.3.9**, the one in OpenDH 0.6.1. It can update itself, keep one copy
of earlier versions for going back, and guard the start of the unit. See [the catalog format](CATALOG.md)
and [component lifecycle](LIFECYCLE.md).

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

### What stays, and approval (0.3.7)

`check` and `preview` print one `final<TAB>ACTION<TAB>ID<TAB>VERSION<TAB>NAME<TAB>WHY`
line for every component involved (`install`, `update`, `downgrade`, `repair`,
`keep`, `remove`, `revert`), shared dependencies included, then
`installed-sha256 HEX` for the set they were worked out from. Passing that value as
`--expected-installed` to `update`, `install`, `uninstall`, `rollback` or `restore`
refuses the change ("selection-changed") if the installed set is no longer the one
shown; a staged change checks it again at the next start.

### Existing files (0.3.7)

A file that `gdh` did not install is never taken over silently, even when its bytes
equal the package's. `gdh compat` classes every destination and names what blocks a
takeover. A component is eligible only when each existing file is identical to the
shipped one or has a hash listed in the signed component's `legacy` field, is owned
by the installing account and group, and is not pinned by a startup script. It is
then taken over only with that component's `--adopt ID=DIGEST` (printed by `compat`,
refused by `update`). The previous bytes, owner and mode become the factory record, so
removal puts them back. Startup scripts outside the application layer are reported,
never edited.

Exit codes: `0` ok; `1` internal error; `2` refused (policy, schema, flags, state,
`expect_old`, usage, missing confirmation, interrupted transaction present); `3`
verification failure (bad signature, hash mismatch, malformed archive, post-install or
post-uninstall check, damaged installed files in `status`); `4` incompatible unit
(strict gate or overlay stock mismatch); `5` `recover`/`gdh recover` handled an
interrupted transaction.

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

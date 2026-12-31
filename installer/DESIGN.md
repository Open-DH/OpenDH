# Installer design

How `gdh` installs, updates and rolls back, and what is not proven yet. For the state of
testing go to [What was tested](#what-was-tested) and
[Checks that remain on hardware](#checks-that-remain-on-hardware).

## Aims

1. A failed, interrupted or bad update leaves the unit with the software it had before.
2. Factory files are never changed. Removing everything returns the original files.
3. A file for another car, or one that we did not sign, changes nothing.
4. The drive can be pulled as soon as the screen says so.

## Where things go

| Place | Holds | Written by |
|---|---|---|
| Folders in `/home/meego/`, and `/app/data/` | Installed programs | `gdh`, as the ordinary user `meego` |
| `/home/meego/.gdh/` | Installer state, backups, logs | `gdh`, as `meego` |
| `/rw_data/opendh/` | Trust anchor, verifier, start-up state | root only |
| Everything else, such as `/app/share` | Factory software | Nobody. The system partition stays read-only |

`gdh` refuses to run as root for anything that writes. A package may not write files
directly in `/home/meego/`, because the factory software uses that folder.

A package can change a factory screen without touching the file. It carries a recipe that
says which lines change. The unit applies the recipe to its **own** copy, and the result
must have an exact hash. At start-up the root part mounts the result over the original.
Without that mount the factory screen is simply there again. Only the Home screen's QML
folder can be changed this way.

## Trust

- A package is one uncompressed tar file with a list of SHA-256 hashes, signed with
  Ed25519. The signature is checked first, then every hash, and only then is the manifest
  read. Links, devices, `..` and unlisted files are refused.
- The package names the units it is for by the hashes of factory files and the kernel
  release. Exactly one of these profiles must match, and it must be marked as proven on a
  car. There is no override on a real unit.
- A changed screen carries a second signature. The root part checks it against its own key
  file, which `meego` cannot write.
- Packages that ask for a vehicle bus, the vehicle controller or a policy change in the
  car's other computer are refused by name.

**What this does not protect against:** software that already runs as `meego`. It can
change installed programs and the installer's own state. It cannot make the root part
mount a screen that we did not sign.

## Installing

Nothing is written until all of these pass: signature and hashes, the right unit, versions,
required components, the state of every file that would be replaced, writable folders, and
free space for the new files **and** the backups.

Then one transaction:

| Step | What happens |
|---|---|
| 1. Journal | `journal.json` says that a transaction is open |
| 2. Factory record | The original of each path is saved once, before its first change, and never overwritten |
| 3. Stage | New files are copied to internal storage and hashed again |
| 4. Backup slot | The files about to be replaced are saved |
| 5. Apply | Each file is written beside its target, flushed, and renamed into place |
| 6. Verify | Every installed file is hashed |
| 7. Start-up entries | Added last, so nothing half-installed is ever started |
| 8. Health check | The package's own `install` check runs, with a time limit |
| 9. Commit | `state.json` is replaced, then the journal is removed |

An error at any step undoes the transaction at once. A crash or power loss leaves the
journal, and the next start undoes it.

## At every start

`boot_glue.sh` runs as root and calls `gdh` as `meego`:

1. **Recover.** Finish or undo an interrupted transaction. Undo an update that never
   proved itself. Carry out a change that was waiting for this start.
2. **Mount screens.** `boot_guard.sh` checks signatures and mounts. On any doubt it mounts
   nothing and the factory screen shows.
3. **Start** the installed programs.
4. **Check health.** Wait for the factory screens, then run each package's `boot` check.
   Only success marks this start as good.

If a start with changed screens was not marked good, the guard leaves the factory screens
alone from the next one on, until somebody clears it on purpose.

## Updating from USB

The drive holds the package at its top level or in a folder named `OpenDH`. It is data
only: nothing on it is executed and nothing is written to it.

1. Copy each package to internal storage and check **the copy**.
2. Choose the newest that fits this unit. A damaged file beside a good one is skipped. Two
   different packages on one drive are refused.
3. Say "you can remove the drive". It is not read again.
4. Install. If a changed screen is mounted, the unit would see that instead of the factory
   file, so the update waits: "restart the unit to install". It gets one attempt, at the
   next start, before anything is mounted.

Progress, result and a plain sentence for each failure go to `update-status.json`, for a
screen that shows them. The [on-device applet](applet/README.md) is source for that
screen; it is not installed or tested on a car. An update cut off by a restart gets its
result at the next start: installed, or "The update was interrupted".

An older version is refused unless asked for, and never below the oldest one that the
installed version says it can go back to.

## Rolling back

| Situation | What happens |
|---|---|
| Error while installing | Undone at once |
| Power lost while installing | Undone at the next start |
| The `install` health check fails | Undone at once |
| The `boot` health check fails | Undone at once, or at the next start if a changed screen is mounted |
| The update is not confirmed during its first start | Undone at the second start |
| The program works but you do not like it | `gdh rollback`: the version before. Three are kept |
| Remove everything | `gdh uninstall --all`: the factory record is restored and every path is compared with it |
| The backup itself is damaged | Every path goes back to its factory record, and all our components are removed |

While an update waits for its confirmation, another one is refused.

After uninstalling, the installer's log and lock remain in `/home/meego/.gdh/`, and the
root part remains, because `gdh` did not put it there. The guard's private copy of the last
mounted screen also stays. That is an open item.

## What was tested

Everything below is **simulated**. No car was involved.

**Unit tests** (in `tests/`): for an earlier version of this code, 155 passed on Python 3 and on
the head unit's Python 2.6.4, run on a computer from a copy of its root image. They stop the installer at every named
step of an install and an upgrade and compare the whole tree afterwards.

**Emulator:** the unit's own kernel and factory software in QEMU. All 48 scenarios passed, each
at the first try, in one run on an earlier version of this code. The mount-aware `check` and
`recover --at-restart` came later; they are covered by the unit tests and by separate applet runs,
not by a repeat of the 48. Windows file locking also came later; only a unit test with a stand-in
for the Windows call covers it here:

| Group | Covered |
|---|---|
| Normal use | Install, restart, same version again, upgrade, rollback, downgrade rules, uninstall, reinstall |
| Bad input | Corrupt, cut short, badly signed or untrusted package; wrong region or firmware; missing component |
| Storage | Full disk before and during an install, read-only folder, many upgrades in a row |
| Interruptions | Process killed and power cut at every install step, during an upgrade, at random moments, during rollback, uninstall and recovery itself; power cut during the copy from the drive, right after the commit, and around an update that waits for a restart |
| Health | Check fails, hangs, is killed, or never runs |
| USB | Update from a stick mounted by the factory software, no update on it, stick pulled during the copy, stick with a partition table |
| Other files | Unrelated files unchanged after every operation |

Four of them use a real CarPlay program as the package, an older build than the source here, with
a simulated adapter and phone. The
suite found one fault on the way, now fixed: "restart the unit to install" was shown before the
request was safely stored, so switching off at once lost the update.

The emulator suite is not in this folder. It controls the virtual machine (power cuts,
sticks, clean copies of the disk), and that part belongs in the DevKit, next to its
emulator. The scenarios can then live here and run through the DevKit, as the CarPlay ones
do.

**Applet:** the C core passes its host checks. Before its import here, the same code ran in the
unpublished emulator harness with the real `gdh`: install, update, roll back, repair and remove through
its own buttons, across restarts. It has not run with OpenGL ES or on a car.

A simulated power cut loses what the kernel had not written yet. It says nothing about the
cache inside the car's storage, a half-written sector or a sagging supply.

## Checks that remain on hardware

In this order. None has been done.

| # | Question | Why it matters |
|---|---|---|
| 1 | Do the start-up sequence and the guard run, and mount, on a real start? | Health checks, rollback and changed screens depend on it |
| 2 | Does the unit recover from a power cut in the middle of an update on its real storage? | The largest risk |
| 3 | Who owns `/app/data`, with which permissions? | The emulator had to give it to `meego` |
| 4 | Does the front USB port mount a stick where we look (`/media/front_usb/`), and what happens when it is pulled? | The USB update |
| 5 | Do the factory `su` and Python 2.6 behave as in the emulator? | One `su` fault was found only there |
| 6 | How long do an install and a health check take on the Atom? | Time limits that are too short would undo good updates |
| 7 | Do the factory screens look right with a changed one, on the real graphics chip? | A running program is not yet a usable screen |
| 8 | Does the applet work with the unit's display, input and drive mount? | It has run in an emulator only |

## Not solved

- **First installation.** The root part and the start-up entry must be there first. How
  they get there is not part of this folder. There is no removal for them either.
- **No release key yet.** The project has a policy for one offline release key and local
  trust anchors, but no production key or release signature exists in this repository.
- **Health checks are only as good as each package's own.** CarPlay does not have one yet.
- **No profile is proven** on a car.

## Open questions

- A package that writes to the car's bus must say so, and is then refused. The installer cannot see it
  for itself. The CarPlay frontend can send turn guidance when a marker file exists (off by default), so
  a CarPlay package needs a rule: may it contain that code, and may a package create the marker file?
- Is one unconfirmed start the right limit before an update is undone?
- Should logs be written to the drive on request? Today the drive is never written, and
  `gdh report` makes a file with addresses and serial numbers removed.

# Installer lifecycle, USB updates and recovery

How `gdh` behaves from first install to uninstall. Everything here is
**OFFLINE / SIMULATED** (fake roots and the DevKit's emulator);
nothing has run on a car. It assumes a **provisioned** unit: the installer, a trusted
key and the root boot hook are already there. How they first get there is outside this
page.

## The lifecycle

| Stage | What happens | If it fails |
|---|---|---|
| Verify | Ed25519 signature over `SHA256SUMS`, every member hashed, schema and path policy | Exit 3, nothing written |
| Gate | Exactly one vehicle-proven profile matches the unit's files and kernel | Exit 4, nothing written |
| Plan | Versions, downgrades, dependencies, expected old files, writable destinations, free space and inodes | Exit 2, nothing written |
| Transaction | Journal, factory snapshot, stage, backup slot, apply, overlays, verify, hooks, **health (install probes)**, commit | Rolled back at once; a crash is rolled back by `gdh recover` / `gdh boot` |
| Pending | A package with boot probes stays *pending* after install | Rolled back if a probe fails, or if it is not confirmed within one start |
| Removal | `rollback` (previous version), `uninstall` (factory state) | Journaled; an interrupted one is finished by `gdh boot` |

A package may declare, per component: `requires` (other components and minimum
versions), `deps.present` (files that must exist), `health` probes (`install` or
`boot`) and `min_downgrade` ([format](BUNDLE_FORMAT.md)). Three rollback slots are kept.
While an update is pending, another install is refused.

Downgrades are refused unless asked for (`--allow-downgrade`), and never below the
installed version's `min_downgrade`.

## Every start (provisioned unit)

`target/boot_glue.sh`, run as root from the startup hook:

1. `gdh boot` (as `meego`): finish an interrupted transaction, roll back an
   unconfirmed update, then carry out a change staged for this start.
2. `boot_guard.sh mount`: verify signed activations and bind-mount overlays.
3. `gdh boot --start-hooks`: start installed components. It reads the owner's startup choice
   (`/home/meego/.gdh-manager/startup`, written by Manager's Startup & Recovery). `mode manual`
   holds back `autostart` hooks; `boot` hooks, which carry the Home shortcut and repair
   service, always start. Missing or damaged means standard. The mode honoured is recorded in
   `/home/meego/.gdh/startup-applied` with the boot id, which is how Manager knows the choice is enforced
   (gdh 0.3.8).
4. Wait for the factory UI, then `gdh health`; only success records the start healthy.

`health`, `confirm` and `boot --start-hooks` work while an overlay is mounted. Anything
that restores or replaces installed files does not.

## Updating from USB (and any other transport)

The drive holds `*.gdhb` files at its top level or in `OpenDH/` or `gdh/`. Data only:
nothing on the drive is executed and the drive is never written.

`gdh update --yes [--media GLOB | --bundle FILE]`:

1. Copy each candidate to internal storage and verify the **copy**.
2. Pick the newest version that fits this unit. Two different packages on one drive is
   refused; a damaged file beside a good one is skipped.
3. Report **"you can remove the drive"**. The media is not read again.
4. Install, or, if an overlay is mounted, stage it: **"restart the unit to install"**.
   The factory gate then runs at that start, before anything is mounted. One attempt.

SD, a laptop push and a later OTA use the same core: give it a directory (`--media`)
or a file (`--bundle`).

### Progress and messages

`.gdh/logs/update-status.json` is rewritten atomically for an on-screen UI (`phase`,
`percent`, `safe_to_remove`, `done`, `ok`, `title`, `message`, `action`).
`gdh boot` and `gdh recover` give an update cut off by a restart its result: installed, or
"The update was interrupted".
`gdh status --json` adds installed versions, pending and staged state, integrity and
history. The on-device installer applet (`opendh_apps/installer/`) is an offline-tested
MVP that reads `update-status.json`; it is not installed and has not run in QEMU or on a
car. The `gdh` command line remains the reference output.

User-facing texts for every refusal are in [`gdh/messages.py`](gdh/messages.py).

### Intended consumer steps

1. Copy the update file to a USB drive's `OpenDH` folder.
2. Park; engine off or accessory with stable power. Insert the drive in the front socket.
3. Start the update. Keep the drive in until the screen says it can be removed.
4. Restart if asked. If the update does not start healthy, the previous version returns
   by itself at the next start.

Steps 2 and 3 are **SIMULATED**: what launches `gdh update` from a car's screen is not
established here.

In the guest, the factory automounter mounts a front-port stick at
`/media/front_usb/<label or UUID>`, and `gdh update` searches there by default (also
`/media/rear_usb/` and `/media/`). Its udev rules match only the car's own USB ports:
a stick behind a hub or on a USB 1.1 link is not mounted. **STRONGLY SUPPORTED** from
the factory rules; not observed on a car.

## Engine self-update

The `engine` component is a second, updatable copy of gdh under `apps/engine`;
the base engine under `/home/meego/opendh/gdh` is never written by a package and
keeps the boot work. A fix in the base engine,
the boot guard, the trusted keys or anything else that runs at boot needs the first
installation again.

## Recovery

| Symptom | Action |
|---|---|
| "The update was interrupted" | Start the update again; the previous version is in place |
| "An installation was interrupted" | Restart. `gdh boot` finishes or undoes it |
| Installed files were changed or deleted | `gdh restore BUNDLE --components ID --yes` with the package that holds the installed version; the replaced files are kept in `.gdh/replaced/`. Without that package nothing changes |
| Update installed but the app misbehaves | `gdh rollback --yes` (add `--at-restart` if an overlay is mounted) |
| Factory screens look wrong | Root: `touch /rw_data/opendh/hold`, restart. The overlay stays off until root `boot_guard.sh resume` |
| Remove everything | `gdh uninstall --all --yes` (add `--at-restart` if an overlay is mounted) |
| Safe mode after two boots without HOME | On screen: "Turn back on", then turn the car off and on |
| Safe mode for any other reason | Fix the cause, then root `boot_guard.sh resume` |
| Uninstall reports damaged backups | `gdh recover --force`, then restore by developer access |
| Need help | `gdh report --out DIR` (redacted) |

Recovering an interrupted change (`recover`) and putting damaged files back
(`restore`) are separate actions: the first finishes or undoes one transaction, the
second needs the package holding the installed version.

What uninstall leaves: `/home/meego/.gdh/` (lock and logs) and, on a provisioned unit,
the root boot-guard state and startup hook, which `gdh` did not create.

## Testing

```bash
python3 installer/tests/run_all.py
```



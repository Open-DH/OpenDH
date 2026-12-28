# Installer applet

The on-device installer applet is the **signed, data-only USB update UI** for an
already-provisioned unit. It is an OpenDH App Kit app: an applet host, such as the OpenDH dashboard,
lists it from `/home/meego/opendh/apps/installer/app.manifest`.

**Status: source only, not for use in a car.** It builds with the head-unit toolchain and
its C core passes its host checks. Before this code was brought here, it ran in a private
emulator harness with the factory system, including install, update, roll back, repair and
remove across restarts with the real `gdh`; that harness is not part of this repository and
the runs were not repeated on this copy. It has **not** been run on a car. Like the rest of
this preview, it is not a supported owner installer.

## Scope

This applet works on a unit that is **already provisioned** with `gdh`. It installs updates
from a removable drive holding a signed `*.gdhb` package, and offers three recovery actions.

- It does **not** implement first installation, root access, the boot guard, firmware writes or
  boot-chain changes.
- It never executes anything from the drive. The only program it starts is the installed
  `gdh`, at a validated path outside the drive, with fixed arguments and no shell.
- It never passes `--allow-unproven`, `--allow-root`, `--keys`, `--root` or `--force`.
- It writes no files of its own. `gdh` writes its state under `/home/meego/.gdh/`; the applet
  reads `.gdh/logs/update-status.json`.
- It runs as the ordinary user and refuses to run as root.

The package format is in [BUNDLE_FORMAT.md](../BUNDLE_FORMAT.md). First installation is
separate and unresolved in this repository.

Repair needs `gdh` 0.2.1 or later (`recover --at-restart`). An older `gdh` refuses safely while a
changed factory screen is mounted. A package that ships this applet should set `min_installer` to
0.2.1.

## Updating

1. **Scan.** Run `gdh scan-media` and list up to five packages; the first is checked at once.
   With no drive or no installer it explains and stops.
2. **Check, read only.** Run `gdh check BUNDLE` and show the package, signing key, compatibility
   result and plan. A refusal offers no install button and no override.
3. **Continue**, offered only after a successful check.
4. **Confirm.** A second screen repeats **PARKED ONLY** and the package. Cancel has the focus,
   activation is ignored for 0.5 s so a double tap cannot install, and a long knob push cancels.
5. **Update.** Run `gdh update --bundle BUNDLE --yes` detached and follow
   `update-status.json`. `gdh` checks its own copy again before writing.
6. **Result:** installed; restart to finish; restart to install (a changed factory screen was
   mounted); already up to date; or failed, with `gdh`'s explanation.

## Repair, Roll back and Remove

Each is on the main screen and has its own confirmation screen with the same safeguards. They are
not interchangeable.

| Button | Runs | What it does |
|---|---|---|
| Repair | `gdh recover --at-restart` | Finishes or undoes an interrupted change. It does not change the installed version and does not restore files damaged in some other way |
| Roll back | `gdh rollback --yes --at-restart` | Goes back to the previously installed version |
| Remove | `gdh uninstall --all --yes --at-restart` | Removes everything `gdh` installed and checks each path against its record |

While a changed factory screen is mounted, which is the normal state after the first restart
following such an install, `--at-restart` makes `gdh` queue the work for the next start instead of
refusing. With nothing interrupted, Repair says so and queues nothing.

If installed files were damaged outside an interrupted change, no button repairs them in place:
`gdh` refuses further changes until **Remove**, after which the package can be installed again.

## Parked only: a warning, not an interlock

The applet has no reliable parking, gear or ignition signal. It shows **PARKED ONLY** on every
screen and asks twice with Cancel as the default, but it **cannot prevent a change from being
started while the car is moving**. The project accepts that for this preview. It makes no claim to
detect motion.

## Fixed commands

`gdh` is `/home/meego/opendh/gdh/bin/gdh` (a test override must be absolute and outside the
drive). Children start with `fork` and `execve` and a short list of environment variables. A
package path comes from `gdh scan-media`, must be absolute without control characters or `.`/`..`
parts, and is passed only after `check` or `--bundle`. Trust is whatever `gdh` trusts; the applet
supplies and edits no keys.

## Build and test

From the repository root, with the DevKit set up (see [Building](../../BUILDING.md)):

```sh
make installer-applet OPENDH_DEVKIT=/path/to/DevKit
make installer-applet-test      # checks of the C core; a host compiler is enough
```

The build needs the head unit's X11, Xft, fontconfig, FreeType, EGL and OpenGL ES 2.0 headers and
libraries. The App Kit files it uses are kept under `shared/`, licensed "Apache-2.0 OR MIT" like
the DevKit's App Kit. They are not the files of the DevKit revision this repository pins: seven of
the fourteen differ in code (among other things, they also read key presses from the CarPlay
frontend's log).

## Limits

- Unrun on a car: everything, including the real drive mount, the path to `gdh`, timing, and the
  OpenGL ES drawing path (the emulator runs used the plain X11 drawing path).
- No first install, no restart button, no support report button.
- Packages are listed in `scan-media` order, at most five.
- The check and the update are separate processes, and nothing on the command line ties the
  update to the package that was checked. `gdh` verifies what it installs again.
- Leaving the applet does not stop a running update; opening it again starts a new scan.

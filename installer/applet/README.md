# Installer applet

The on-device installer applet is the **signed, data-only USB update UI** for an
already-provisioned unit. It is an OpenDH App Kit app: an applet host such as AO Drive
lists it from `/home/meego/opendh/apps/installer/app.manifest`.

**Status: source-only, offline and simulated only.** It builds with the head-unit
toolchain, its pure C core passes 215 host checks, and its lifecycle/input conformance
passes in the offline runtime. It has **not** been run in QEMU or on a car and nothing
here is installed. Like the rest of this preview, it is not a supported owner installer.

## Scope

This applet handles updates **after enrolment**: a removable drive with a signed
`*.gdhb` bundle, mounted by the factory software under `/media/...`.

- It does **not** implement first installation, the U1 bootstrap, root, the boot guard,
  uninstall, rollback, recovery, firmware writes or boot-chain changes.
- It never executes anything from the drive. The only process it starts is the installed
  `gdh` from a validated non-media path, with fixed arguments and no shell.
- It never passes `--allow-unproven`, `--allow-root`, `--keys` or `--root`.
- It writes no files of its own. `gdh` writes its normal state under
  `/home/meego/.gdh/`; the applet reads `.gdh/logs/update-status.json`.
- It runs as the ordinary user and refuses to run as root.

The update comes from [`gdh`](../README.md); the bundle format is in
[BUNDLE_FORMAT.md](../BUNDLE_FORMAT.md). First installation is separate and unresolved
in this repository.

## Flow

1. **Scan.** Run `gdh scan-media` and list up to five candidates (the first is checked
   automatically). No media or no installer: explain and stop.
2. **Read-only check.** Run `gdh check BUNDLE`; show the bundle id/version, signing key
   id, compatibility gate, component verdicts and plan. A refusal offers no install
   action and no override.
3. **Continue.** Only a successful check exposes **Continue**.
4. **Confirm.** A second screen repeats **PARKED ONLY**, the bundle and the recovery
   note. Focus defaults to **Cancel**; activation is ignored for 0.5 s so a double-tap
   cannot install. A long knob push cancels.
5. **Update.** Run `gdh update --bundle BUNDLE --yes` in a detached child and read
   `.gdh/logs/update-status.json`. `update` copies and re-checks the bundle, stages it
   when a changed factory screen is mounted, and records the result.
6. **Result.** Installed; restart to finish (health check pending); restart to install
   (staged while a screen overlay was mounted); already up to date; or failed. **Scan
   again** and **Exit** follow.

### Parked only — warning-only behaviour

There is **no reliable parking, gear or ignition signal** available to the applet. It
shows a persistent **PARKED ONLY** banner, a large warning on the confirmation screen, a
safe default and two separate confirmations, but it **cannot prevent an update from
starting while the vehicle is moving**.

> **Accepted behaviour:** the project owner has accepted **warning-only** behaviour for
> this initial release. No automatic park interlock (a verified parking/ignition signal
> that disables update initiation while moving) is implemented, and the applet makes no
> claim that it can detect motion. The persistent warning, safe default and two explicit
> confirmations are the mitigation. A verified interlock remains optional future work.

## Fixed command contract

| Purpose | Arguments (`execve`, no shell) | Capture |
|---|---|---|
| List candidates | `gdh scan-media` | pipe |
| Read-only check | `gdh check BUNDLE` | pipe |
| Consumer update | `gdh update --bundle BUNDLE --yes` | `/dev/null`, detached session |

`BUNDLE` comes from `gdh scan-media` (`<absolute path>\t<size>`), must be an absolute
path without control characters or `.`/`..` segments, and is passed as data after
`check` or `--bundle`. It can never be read as an option.

Child processes use `fork` + `execve` with an explicit whitelisted environment. `gdh`
must be `/home/meego/opendh/gdh/bin/gdh` (a test-only override may point elsewhere, but
never under media roots). There is no shell and no system() or popen() call.

The applet relies on the installed `gdh` trust store; it never supplies keys and never
edits trusted keys.

## Build and test

From the repository root, with the DevKit set up (see [Building](../../BUILDING.md)):

```sh
make installer-applet OPENDH_DEVKIT=/path/to/DevKit
```

or directly with a compiler that targets the head unit:

```sh
make -C installer/applet OPENDH_CC=/path/to/i686-cc
```

The build needs the head-unit X11, Xft/fontconfig/freetype, EGL and OpenGL ES 2.0
headers and libraries, as the CarPlay and screensaver builds do. The App Kit files the
applet uses are copied under `shared/` so this directory builds without the DevKit
source tree.

Host tests of the pure C parsing, argument and status logic need only a host C
compiler:

```sh
make -C installer/applet test      # 215 checks
```

The simulator/lifecycle conformance and the UI screenshot walkthrough from development
are developer checks against the App Kit/DevKit; they are not part of this source-only
preview.

## Limits and open items

- **Automatic park interlock is not implemented**; warning-only behaviour is the
  accepted initial-release behaviour (see above).
- QEMU, the GLES/EGL path, real `gdh` under the applet, and car acceptance are unrun;
  offline runs used the Xlib/Xft fallback and a test-double `gdh`.
- No first install or self-install; no restart command; no `gdh report` action.
- Candidates are listed in `scan-media` order, not by newest `created`, and at most five
  are shown. The selected bundle is passed explicitly to `gdh update`.
- Check and update are separate processes. `gdh update` re-verifies the copy before
  writing, but the command line has no digest pin linking the two calls.
- Leaving the applet during an update does not stop the detached `gdh` child; a
  relaunch starts a fresh scan rather than attaching to it.
- The exact media mount roots on a unit are not measured by this applet; `gdh` defaults
  and `scan-media` apply.

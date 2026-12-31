# Building

One Makefile, three levels. Each needs more than the one before.

| Level | Command | Needs |
|---|---|---|
| Host tests | `make host-test` | Linux, `make`, a C compiler (GCC), Python 3.8+ |
| Head-unit programs | `make OPENDH_DEVKIT=/path/to/DevKit` | The above, plus the DevKit with its SDK set up, on x86-64 Linux, and [ImageMagick](https://imagemagick.org/) and [Pillow](https://python-pillow.org/) for the artwork |
| Catalog | [`make catalog`](catalog/README.md) | The above, plus your own key, unit profile and unit root file system |
| Emulator | [Testing](docs/TESTING.md#emulator) | The above, plus the DevKit emulator and your own firmware files |

On Windows use WSL 2, and on a Mac a Linux virtual machine. The DevKit's
[getting started guide](https://github.com/Open-DH/DevKit/blob/main/docs/getting-started.md) has the
set-up for each system, package names included.

`make doctor` says what is missing for each level, and `make help` lists the targets. No
root access is needed. Everything is written to `build/`, or to `BUILD=DIR`.

## With the DevKit

```sh
/path/to/DevKit/genesisctl sdk setup          # once; see the DevKit's own guide
make doctor    OPENDH_DEVKIT=/path/to/DevKit
make           OPENDH_DEVKIT=/path/to/DevKit
make check-abi OPENDH_DEVKIT=/path/to/DevKit
```

The two checkouts can be anywhere. The product reads the compiler path from
`genesisctl sdk env` and nothing else from the DevKit tree. [devkit.json](devkit.json)
records the DevKit revision this source was tested with; `make doctor` prints a note when
yours differs.

## With another toolchain

Set `OPENDH_CC` to one executable that already targets the head unit:

```sh
make OPENDH_CC=/path/to/my-i686-cc
```

It must produce 32-bit x86 programs for **glibc 2.15 or older** and find headers and link
libraries for ALSA, libX11, libXi, libusb-1.0, EGL and OpenGL ES 2.0. If your compiler needs options, wrap it
in a small script. `make` compiles a probe first and stops with the reason if something is
missing. `CFLAGS` and `LDLIBS` (CarPlay), `SS_CFLAGS` and `SS_LDLIBS` (screensavers) can be set
on the command line.

A compiler for a current distribution does not work, even with `-m32`: the program would
need a newer glibc than the head unit has.

## What comes out

`build/genesis_carplay`, a dynamically linked i686 program. It needs `libusb-1.0`,
`libX11`, `libXi`, `libasound` and glibc. `libXtst` and the factory's `gst-launch-0.10`,
`dbus-send` and `dbus-monitor` are used at run time.

`build/ss_space`, `ss_river`, `ss_aurora` and `ss_topo`, the [screensavers](screensavers/README.md).
They need `libX11`, `libEGL`, `libGLESv2` and glibc. `make carplay` and `make screensavers` build
one of the two.

`make apps` builds `build/manager`, `installer`, `projection`, `ao_drive` (the apps dashboard),
`hello`, `ss_app` (the screensaver picker) and `wheel/odh_homeicons.so`. The artwork converters
run ImageMagick's `convert` and `identify` and import Pillow; give the Python that has Pillow as
`PYTHON=`. These programs also need the Xft,
fontconfig and FreeType headers and libraries, which the DevKit's SDK has.

`make installer-applet OPENDH_DEVKIT=/path/to/DevKit` builds `build/installer`,
the [on-device update applet](installer/applet/README.md). It also needs the
X11/Xft/fontconfig/freetype, EGL and OpenGL ES 2.0 headers and libraries. Its pure
C host tests run with `make installer-applet-test` and need no target compiler.

`make cluster-shim` builds the optional [library for the factory navigation](cluster/README.md#how-the-shim-is-loaded)
in `build/cluster/`. `make` alone does not.

`make apps-test` runs the Manager's host tests.

No compiler, header, sysroot or factory file is included in this repository. Do not add one
to make a check pass.

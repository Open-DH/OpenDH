<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/opendh-lockup-on-dark.svg">
  <img alt="OpenDH" src="docs/images/opendh-lockup.svg" width="360">
</picture>

# OpenDH product source, developer preview

OpenDH adds modern software to the original 9.2-inch head unit of the 2015 Genesis sedan
(32-bit Atom, MeeGo Linux). This repository holds the product's application source. The
main component is a wireless CarPlay frontend that uses a CarlinKit CPC200-CCPA USB
adapter, with optional turn guidance on the factory cluster and HUD. There are also four screensavers.
Everything works beside the factory software, not instead of it.

**This is source to read, build and test.** The [installer core](installer/README.md) and
its [on-device applet](installer/applet/README.md) are here as source for design review.
Neither has run on a car; both have host checks and earlier emulator runs only. There is no
package, no release key and no supported way to put anything on a car from here. Read
[Compatibility and limits](docs/COMPATIBILITY.md) before drawing conclusions about your car.
This is a **source-first** release: the project is preparing source, tests and build
instructions, not prebuilt consumer installation media.

## Start here

| You want to | Read |
|---|---|
| Understand the microphone and sound | [Audio guide](docs/AUDIO.md) |
| Understand the whole frontend | [Architecture](docs/ARCHITECTURE.md) |
| Understand the screensavers | [Screensavers](screensavers/README.md) |
| Understand the cluster and HUD guidance | [Cluster and HUD](cluster/README.md) |
| Review how installing, updating and rolling back would work | [Installer design](installer/DESIGN.md) |
| Review the on-device USB update applet | [Installer applet](installer/applet/README.md) |
| Compile it | [Building](BUILDING.md) |
| Run the tests, with no hardware | [Testing](docs/TESTING.md) |
| Look up a symptom | [Troubleshooting](docs/TROUBLESHOOTING.md) |
| Connect a computer to the head unit | [Network link](docs/NETWORK.md) |
| Change something | [Contributing](CONTRIBUTING.md) |

```sh
make host-test      # a C compiler and Python 3.8+ are enough
```

## What is here

| Path | Contents |
|---|---|
| `carplay/adapter/` | USB client and session protocol for the CPC200-CCPA |
| `carplay/src/` | The frontend: video, playback, microphone, input, factory hand-over |
| `carplay/tests/` | Host tests of the same source files, with fake devices. The runner also runs the screensaver and cluster tests |
| `screensavers/` | Space, River, Aurora and Topo: source, shaders, tests |
| `cluster/` | Cluster and HUD guidance: reference model, the library for the factory navigation, tests. Off by default |
| `installer/` | Signed packages, updates from USB, rollback, and the on-device update applet: source, tests, design. For review |
| `tools/`, `Makefile`, `ci/` | Build entry point, dependency check, sample CI job |

The iPhone talks to the adapter, and the adapter does the CarPlay protocol. OpenDH does not
contain a CarPlay receiver, and does not do authentication with the phone.

## How it relates to the DevKit

The [**OpenDH DevKit**](https://github.com/Open-DH/DevKit) is a separate project with the target compiler, headers, ABI check
and head-unit emulator. This repository only calls its command line, through a path you
give (`OPENDH_DEVKIT`). Without it you can read everything and run the host tests, or build
with your own i686 / glibc 2.15 toolchain.

## State of this preview

| | |
|---|---|
| Host tests | Run here, no hardware |
| Compiles for the head unit | Yes, with the DevKit's compiler |
| Runs in the emulator | CarPlay: yes, with a simulated adapter and phone, all 20 checks pass. [Screensavers](docs/COMPATIBILITY.md#screensavers) |
| Installer | Core and applet: unit tests here, emulator runs from a private harness. [Details](installer/DESIGN.md#what-was-tested). Never on a car |
| Used on a real car | A close ancestor of the CarPlay source is in daily use on one US car. This exact source has not run on a car; [what differs](docs/COMPATIBILITY.md#this-source-and-the-car) |
| Other cars and regions | Unknown |

## License and names

Copyright 2026 OpenDH Contributors.

| Part | License |
|---|---|
| Code: every file, unless it says otherwise | [MPL-2.0](LICENSE) |
| App Kit files built into the installer applet (`installer/applet/shared/`) | [Apache-2.0](LICENSES/Apache-2.0.txt) or [MIT](LICENSES/MIT.txt), your choice |
| Documentation | [CC BY 4.0](LICENSES/CC-BY-4.0.txt); code samples inside it are MPL-2.0 |
| OpenDH name and logo | Not licensed: [names and logos](TRADEMARKS.md) |
| Material from others | [Third-party notices](THIRD_PARTY_NOTICES.md) |

You may use, change and sell the program, and combine it with your own closed files. If you
distribute it, the MPL files stay under the MPL, and you offer their source with your changes.

> This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of
> the MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.

OpenDH is an independent project. Hyundai, Genesis, Apple, CarPlay, iPhone, Siri and
CarlinKit are names of their owners, who do not endorse or support it.

Created and maintained by [Adnan Oudeh](https://github.com/add99o).

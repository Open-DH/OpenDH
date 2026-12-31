<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/opendh-lockup-on-dark.svg">
  <img alt="OpenDH" src="docs/images/opendh-lockup.svg" width="360">
</picture>

# OpenDH product source, developer preview

OpenDH adds modern software to the original 9.2-inch head unit of the 2015 Genesis sedan
(32-bit Atom, MeeGo Linux). This repository holds the source of OpenDH 0.6.1: wireless CarPlay
and Android Auto through a CarlinKit CPC200-CCPA USB adapter, the Manager, the Installer with
its recovery screens, OpenDH's entries on the factory HOME wheel, an apps dashboard,
screensavers, and optional turn guidance on the factory cluster and HUD. Android Auto is
experimental. Everything works beside the factory software, not instead of it.

**This is source to read, build and test.** You can build every program and sign your own
[catalog](catalog/README.md) of them. There is no release key, no prebuilt package and no
first installation, so there is no supported way to put anything on a car from here. The
Manager, Installer and HOME entries have not run on a car. Read
[Compatibility and limits](docs/COMPATIBILITY.md) before drawing conclusions about your car,
and [what is not here](docs/EXCLUDED.md).

## Start here

| You want to | Read |
|---|---|
| Understand the microphone and sound | [Audio guide](docs/AUDIO.md) |
| Understand the whole frontend | [Architecture](docs/ARCHITECTURE.md) |
| Understand the screensavers | [Screensavers](screensavers/README.md) |
| See the Manager, apps and HOME entries | [Apps](apps/README.md), [HOME](homescreen/README.md) |
| Pack your own catalog | [Catalog](catalog/README.md) |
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
| `carplay/tests/` | Host tests of the same source files, with fake devices. The runner also runs the cluster tests |
| `screensavers/` | Space, River, Aurora and Topo, and the picker for the first three: source, shaders, emulator tests |
| `apps/` | Manager, the CarPlay and Android Auto screen, the apps dashboard and Hello |
| `kit/` | The App Kit the apps are built on |
| `homescreen/` | OpenDH's entries on the factory HOME wheel, and the services behind the HOME buttons |
| `catalog/` | Packs what you built into one signed catalog, laid out like 0.6.1 |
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
| Runs in the emulator | Yes: 0.6.1 was tested there, with a simulated adapter and phone. [Results](docs/COMPATIBILITY.md#test-results-for-this-preview) |
| Installer, Manager, HOME entries | Host tests here. Tested in the emulator as part of 0.6.1, with a harness that is not part of this repository. Never on a car |
| Android Auto | Experimental: tried on a bench with one phone, not in a car |
| Used on a real car | A close ancestor of the CarPlay source is in daily use on one US car. This exact source has not run on a car; [what differs](docs/COMPATIBILITY.md#this-source-and-the-car) |
| Other cars and regions | Unknown |

## License and names

Copyright 2026 OpenDH Contributors.

| Part | License |
|---|---|
| Code: every file, unless it says otherwise | [MPL-2.0](LICENSE) |
| App Kit (`kit/`) | [Apache-2.0](LICENSES/Apache-2.0.txt) or [MIT](LICENSES/MIT.txt), your choice |
| OpenDH's own icons and pictures | [MPL-2.0](LICENSE), except the name and logo |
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

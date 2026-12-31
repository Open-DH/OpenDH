# Apps

| Folder | Program | What it is |
|---|---|---|
| `manager/` | `build/manager` | Lists the catalog, shows what a change will do, applies it, and offers safe mode and recovery |
| `projection/` | `build/projection` | The screen behind the CarPlay and Android Auto entries: open, microphone, navigation voice and connection settings |
| `dashboard/` | `build/ao_drive` | The apps dashboard: a card for each registered app |
| `hello/` | `build/hello` | The smallest App Kit app, a dial counter |
| `look/` | | Drawing shared by the Installer and the projection screen |

The Installer's screens are in [`installer/applet/`](../installer/applet/README.md), and the App
Kit in [`kit/`](../kit).

```sh
make apps OPENDH_DEVKIT=/path/to/DevKit PYTHON=python3   # needs Pillow and ImageMagick
make apps-test                                           # the Manager's logic, on this computer
```

CarPlay and Android Auto are two choices over one hidden runtime, the frontend in
[`carplay/`](../carplay) and the screen in `projection/`. One adapter serves one phone at a
time. **Android Auto is experimental**: it was tried on a bench with one phone, not in a car.

None of the Manager, Installer or dashboard builds from this source has run on a car. The
dashboard has card slots for apps this repository does not hold; they show the grid icon.

# HOME entries

OpenDH puts its apps on the factory HOME wheel of a US 10.031 head unit, and has two plain
buttons under the wheel for when it cannot. **Tested in the emulator as part of 0.6.1; neither has run
on a car.** OpenDH's start-up guard (`installer/target/`) mounts them, and only a first
installation writes that guard; this repository holds none.

| Folder | Component | Contents |
|---|---|---|
| `native/` | `home-native` | The wheel entries: a library preloaded into the factory HOME, its scripts and the icon art |
| `route/` | `home-route` | The two buttons (a signed overlay of the HOME screen) and the loopback services they ask |

## The wheel

The factory icon list holds at most ten entries and the car has eight places. OpenDH takes the
places of the **SiriusXM Data, Blue Link and SiriusXM icons**. The other five do not move. Only
the icons go: the Blue Link and SiriusXM software is not touched, and the icons are back
whenever the component is not mounted.

| Installed | Was SiriusXM Data | Was SiriusXM | Was Blue Link |
|---|---|---|---|
| CarPlay and Android Auto | Android Auto | CarPlay | Apps |
| CarPlay only | Repair | CarPlay | Apps |
| Android Auto only | Repair | Android Auto | Apps |
| Neither | Repair | Manager | Apps |

Apps opens the Installer if Apps is missing or does not start, and three taps on Apps within 30
seconds open it too. A missing or changed app opens Apps instead. The guard uses root-owned
copies only when the signature, every file, the factory HOME program and the HOME screen are
known, and takes them away if HOME keeps dying.

## The overlay

`route/make_overlay.py` holds only the lines OpenDH adds. It reads the factory HOME screen from
your own unit, checks it by hash and writes `home_overlay.json`, which names the screen by hash
and contains none of it. The overlay here has not been run in the emulator: the release's overlay
also holds hidden buttons for apps that are not part of this repository.

To change an icon, replace the three pictures for it in `native/art_src/` and pack the catalog
again. `native/art.py` sizes them like the factory's own.

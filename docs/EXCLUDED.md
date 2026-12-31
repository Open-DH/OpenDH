# What is not here

This repository is the source of OpenDH 0.6.1 as far as it can be shared.

| Left out | Why |
|---|---|
| First installation, from a USB drive or any other way | Not published. Without it nothing here can set up an untouched unit |
| Hyundai firmware, factory programs, screens, libraries, headers and fonts | Not ours to share. Builds use the DevKit's SDK and, for the catalog, your own unit's files |
| Signing keys and certificates, including development keys | Secrets. Make your own with `gdh-keygen` |
| Regional profiles and lists of unit file hashes | They describe particular units; write your own. The HOME entries still check the factory HOME program and screen by hash |
| Documents about the vehicle controller, and anything taken from them | Not ours to share |
| Windows USB Creator | Its release build is tied to keys, profiles and first-install media that are not published |
| Emulator, virtual machine and the end-to-end journeys | The emulator is in the DevKit. The journeys need factory files and a provisioned guest |
| Wired Android Auto | Not part of 0.6.1 and untested |
| Apps and games that are not part of 0.6.1, and their icons | Not part of this release. The dashboard and Manager show the grid icon in their places |
| Screensaver Topo's picker card and card picture | The release picker offers three scenes. The `ss_topo` program is here |
| Tests that need factory files, unpublished history or the release's own binaries | They cannot run from this source |
| Upgrade data for one owner's earlier installations | Of no use elsewhere |

## Where this source differs from the 0.6.1 release

* Names of unpublished apps, references to unpublished notes and dated bench notes were taken out of
  comments and identifiers. Programs built here are not byte for byte the release's.
* The HOME overlay holds the two visible buttons of the release. Its hidden buttons and recovery
  panel for unpublished work are left out. See [HOME](../homescreen/README.md#the-overlay).
* The dashboard route is `/launch/apps`, and the launcher has no route for unpublished apps.
* The screensaver picker does not start a speed recorder.
* The catalog is named `opendh-apps` and is signed with your key.
* `catalog/build.py` is a new, shorter package builder. The release's builder depends on private
  keys and unit details. Two of its checks are not in this one: the pin on the release's own
  CarPlay program, and the compatibility check against a reading of the unit.
* There are no host tests for the screensavers.

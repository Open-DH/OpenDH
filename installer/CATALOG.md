# `gdh catalog` and per-app actions (gdh 0.3.0)

The read-only contract an on-screen application manager uses. Implementation:
`gdh/catalog.py`. **OFFLINE/SIMULATED**, not installed on a car.

## `gdh catalog [--media GLOB]`

Writes nothing. UTF-8 lines, each a record type followed by tab-separated `key=value`
fields. A reader ignores records and keys it does not know. Values hold no control
characters; a field with no value is left out. The last line is `end`: output without
it is incomplete and must be discarded.

| Record | Keys |
|---|---|
| `catalog` | `v` (format, 1), `gdh` (installer version) |
| `unit` | `kernel`, `software`, `mounted` (a UI overlay is active: changes wait for a restart), `free_kib`, `drive` |
| `state` | `installed`, `pending`, `staged` (`install`, `uninstall`, `rollback`, `recover`), `staged_apps`, `interrupted`, `undo` (a rollback slot exists), `set` (digest of the installed set, 0.3.7) |
| `problem` | `text`: an installed file differs from the installer's record |
| `package` | `path`, `file`, `id`, `version`, `created`, `key`, `sha256` (archive digest since 0.3.4), `status` (`ok`, `damaged`, `incompatible`, `refused`, `unreadable`), `title`, `reason` |
| `app` | `id`, `status` (`installed`, `available`, `update`, `older`), `installed`, `available`, `package`, `compatible`, `why`, `size_kib`, `installed_kib`, `home` (changes the factory Home screen), `requires` (`id:min_version,…`), `conflicts`, `required_by`, `name`, `summary`, `description`, `icon`, `category`, `notes` |
| `history` | `time`, `event`, `bundle`, `version`, `apps`, `detail` (last 12) |

When several packages offer one component, the newest compatible version is listed.
`name`, `summary` and `icon` fall back to the installed app's `app.manifest`.

## Actions

| Purpose | Command |
|---|---|
| Review part of a package | `gdh check BUNDLE --components a,b` |
| Install or update part of a package | `gdh update --bundle BUNDLE --components a,b --yes` |
| What a change keeps and removes | `gdh preview uninstall ID`, `uninstall --all`, `rollback` or `recover` |
| Remove one app | `gdh uninstall ID --yes --at-restart --expected-installed HEX` |

- One change set comes from one package file. While an overlay is mounted only one
  change can wait for the restart.
- A missing requirement or a conflict refuses the whole set (exit 2); nothing is added
  or left out silently.
- `uninstall ID --at-restart` checks the remaining requirements before staging.
- Undo (`rollback`) is per change, not per app.

Manager 0.3.3 and Installer 0.1.4 require gdh 0.3.6. It uses the catalog archive SHA-256 as
`--expected-sha256 HEX` with check, update and restore. This binds the reviewed
file to the signed package, including the local copy used to queue an update.
Older command callers can omit this option. An update cannot replace a pending
restart action.

Manager 0.3.8 and Installer 0.1.7 require gdh 0.3.7. They show the `final` lines from
`check` or `preview` before approval, page them when they do not fit, and pass
`--expected-installed` with the change ([format](README.md#what-stays-and-approval-037)).
Without a complete list there is no approval. Repair of an interrupted change stays
available, since it only finishes a change already approved.

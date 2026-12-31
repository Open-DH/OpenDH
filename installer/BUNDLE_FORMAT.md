# gdh-bundle/1 (normative)

Implementation: `gdh/bundle.py` (reader, schema, builder), `gdh/policy.py` (path and flag
rules). Words MUST/MUST NOT are normative.

## Container

One uncompressed POSIX **ustar** file, conventionally `NAME-VERSION.gdhb`.

Reader rules (any violation = verification failure, exit 3, nothing is read further):

- Every member MUST be a regular file (typeflag `0` or NUL). Symlinks, hard links, devices,
  FIFOs, directories, pax/GNU extended headers are rejected.
- Plain `ustar\0` + `00` headers with a valid checksum; sizes in octal.
- Member names (prefix + name joined by `/`) MUST be relative, MUST NOT contain `..`, `.`,
  empty components, backslashes, NUL, whitespace or `%`. Names are unique.
- At most 4096 members, 512 MiB per member, 4 MiB for `bundle.json`/`SHA256SUMS`.
- After the two zero end blocks only NUL padding may follow.

Allowed members: `bundle.json`, `SHA256SUMS`, `SHA256SUMS.sig`, `keys/rotate.json`
(optional), and `payload/...`. Any other name is refused.

## Trust and verification order

1. `SHA256SUMS.sig` is JSON `{"alg":"ed25519","key_id":"<16 hex>","sig":"<128 hex>"}`.
   `key_id` = first 16 hex of SHA-256 of the raw 32-byte public key. The key MUST be a
   trusted key (`trusted_keys/*.pub`, 64 hex chars, plus keys added by earlier rotation,
   minus revoked ids). The signature (RFC 8032, canonical `S < L`) is over the exact bytes
   of `SHA256SUMS`.
2. `SHA256SUMS`: lines `<sha256 hex>␠␠<member path>\n`, sorted by path, LF only,
   unique. It MUST list every member except `SHA256SUMS` and `SHA256SUMS.sig`, and MUST NOT
   list a member that is absent. Every listed hash MUST match. An unlisted member is a
   failure.
3. `bundle.json` is parsed only after 1 and 2, then validated (below).

## `bundle.json`

```
format        "gdh-bundle/1"
id            [A-Za-z0-9][A-Za-z0-9._-]{0,63}
version       string
created       string (ISO 8601 UTC)
min_installer dotted version; refused when greater than the installer's own
profiles[]    {id, kernel_release, fingerprints{abs path: sha256}, vehicle_proven: bool,
               label?, region?, software?}
components[]  see below (non-empty, unique ids)
```

Component:

```
id, version
deps          {exact: [abs path ...] | {abs path: sha256}, behaviour: [abs path ...]}
files[]       {src, dst, mode, sha256, size, expect_old[]}
overlays[]    {target, stock_sha256, result_sha256, generator, generator_sha256?}
hooks[]       {kind: boot|autostart|launcher, src, dst, sha256, mode (default 0755),
               expect_old (default ["absent"])}
flags[]       MUST be empty. ibox_policy_change, transmits_vehicle_bus and micom_write
              are refused by name; any other flag is refused as unknown.
```

Catalogs for self-updating units keep `min_installer` at the oldest base engine
still served (0.3.6): the base installs staged changes. A component that needs a
newer updatable engine says so with `requires` on `engine`.

Optional lifecycle fields (a bundle using any of them sets `min_installer` 0.2.0):

```
deps.present    [abs path ...] that MUST exist before install
requires[]      {component, min_version}: installed or in this bundle
health[]        {id, when: install|boot, exec, args?, timeout_s 1..120}
min_downgrade   dotted version; the oldest version a later downgrade may go to
```

Optional, installer 0.3.7 (no `min_installer` change: an older installer refuses the
existing file anyway):

```
legacy        [{dst, sha256[]}]: reviewed earlier builds of a shipped file. `dst` must be
              one of this component's files. It allows an explicitly approved takeover
              (`--adopt`); it never establishes ownership by itself
```

Optional, installer 0.3.0:

```
conflicts     [component id]: must not be installed together with this one
display       {name, summary, description, notes, icon, category}: short strings for
              on-screen listings only (48, 80, 600, 600, 24 and 32 characters at most)
```

A conflict works in both directions: declaring it on either component blocks the pair,
whichever is installed first. A bundle that uses `conflicts` requires `min_installer`
0.3.0 (the builder sets it), because an older installer ignores unknown keys and would
not enforce it. `display` changes nothing that is written, so older installers may ignore
it. `icon` names one of the icons the screen already has; a package supplies no image.

`check` and `update` accept `--components a,b` to act on part of one package
([CATALOG.md](CATALOG.md)). The signature still covers the whole package.

`health[].exec` MUST be a file or hook the same component installs; its hash is checked
before it runs. A nonzero exit or timeout fails it. An `install` probe runs inside the
transaction; a `boot` probe leaves the update pending until `gdh health` passes.

Rules:

- `src` MUST be a `payload/...` member whose manifest `sha256` equals its `SHA256SUMS`
  hash (and `size` its length).
- `dst` (files and hooks) MUST be absolute, normalized (no `//`, `.`, `..`, trailing `/`,
  whitespace, control characters, backslash or `%`) and start with `/home/meego/` or
  `/app/data/` followed by at least one more character. A file directly in `/home/meego/`
  is refused (the factory software reads, and some of it runs, files there), and so is
  `/home/meego/.gdh` (installer state). A `dst` appears at most once per bundle.
- `mode` is four octal digits (`0755`).
- `expect_old` is a non-empty list of `"absent"` or sha256 values: the acceptable states of
  `dst` before the first install. For a path the same component already installed (and
  whose installed hash matches `state.json`) it is not consulted. Mismatch refuses before
  any write (exit 2).
- `deps.exact` as a list means "must equal the matched profile's fingerprint for that
  path" (a path not in the profile is UNKNOWN, so refused). As an object it pins the
  hash directly. `behaviour` paths must equal the matched profile's fingerprint.
- Overlay targets are factory paths and are never written. The installer writes the
  generator's result to `<root>/home/meego/.gdh/overlays/<target with / as %2F>` and
  records a pin in the signed activation; the boot guard bind-mounts it.

## Overlay generator (`payload/overlays/*.json`)

The generator MUST be a `gdh-overlay/1` spec. The installer applies it with
`gdh/overlay.py`; it never accepts factory file content beyond short locating
fragments.

The `target` MUST be under `/app/share/AppHomeMenu/qml/`; any other target is
refused by the bundle policy (a UI overlay must not replace `/etc`, `/app/bin` or
another factory path).

The spec names the stock `target`, `stock_sha256`, `result_sha256`, optional
`normalize_eol`, and `ops`. Supported ops are `insert_after`, `delete`,
`replace_substring` and `copy_lines`; each references stock lines by 1-based line
number and per-line SHA-256. A `replace_substring` old fragment is at most 40
bytes, and all such fragments together are at most 1 KiB. The spec MUST match the
bundle entry's `stock_sha256` and `result_sha256`, the unit's stock file MUST hash
to `stock_sha256` (or be the recorded factory copy while the overlay is mounted),
and the generated result MUST hash to `result_sha256`. Otherwise the install is
refused (exit 2 for a generator mismatch, 4 when the unit's stock file differs).

Do not use the retired `replace`/`append`/`prepend` generator format. It required
carrying factory text in the bundle and is not accepted.

## Signed activation (`payload/activations/<component>.json`)

A component with overlays MUST also carry `payload/activations/<component>.json`
and `.sig`; the manifest lists them under `activation` with the signing
`key_id`. The JSON is `gdh-activation/1`:

```
{"schema":"gdh-activation/1","bundle_id":"...","bundle_version":"...",
 "component":"...","pins":[
   {"target":"/app/share/AppHomeMenu/qml/...","stock_sha256":"...",
    "result_sha256":"...","overlay":"/home/meego/.gdh/overlays/%2F..."}]}
```

The builder signs the exact JSON bytes with the release key. The installer copies
the pair to `.gdh/activations/<bundle>-<component>-<version>.json` and
`.json.sig`. The boot guard verifies the signature with a **root-owned** verifier
and trust anchor before it reads any pin; `pins.env` is informational and is
ignored by the guard. A meego-level process can delete an activation (making the
overlay inactive) but cannot forge or modify one.

## Key rotation (`keys/rotate.json`)

`{"add": ["<pub hex>", ...], "revoke": ["<key_id>", ...]}`. It is covered by the
signed `SHA256SUMS`, so only a currently trusted key can rotate. A successful install
writes added keys to `.gdh/trusted_keys/<key_id>.pub` and revoked ids to
`.gdh/revoked_keys` as tracked, rollback-able entries.

## Reproducibility

`gdh-bundle build` sorts members, sets uid/gid 0, empty names, mode 0644 and mtime from
`SOURCE_DATE_EPOCH` (default 0), and uses the `created` value given with `--created`
(default: `SOURCE_DATE_EPOCH` or now). Ed25519 signatures are deterministic, so equal
inputs give byte-identical bundles.

## Spec directory for the builder

```
SPEC_DIR/bundle.in.json   like bundle.json but without computed fields (format, created,
                          min_installer, sha256, size, generator_sha256 are filled in;
                          mode defaults 0644/0755 for hooks, expect_old defaults ["absent"])
SPEC_DIR/payload/...      referenced files only are packed
SPEC_DIR/keys/rotate.json optional
```

`profiles[]` entries may carry `"from_file": "<path relative to SPEC_DIR>"`; the file is
loaded and the other keys in the entry override it. Only `id, label, region, software,
kernel_release, fingerprints, vehicle_proven` are embedded (`vehicle_proven` defaults to
`false`: a build never claims that a profile was proven on a car).

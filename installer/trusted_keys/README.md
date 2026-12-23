# Trusted keys

`gdh` accepts a bundle only if its signature verifies with a key in this folder.

- One file per key: `NAME.pub`, 64 hex characters, the raw 32-byte Ed25519 public key.
- **There is no key here**, so an installer built from this repository accepts nothing.
  There is no release key yet.
- `host/gdh-keygen` makes a pair. Keep the private `.key` file offline and never commit it.
- The tests use a key whose private half is public. The installer and the boot verifier
  know its id and refuse it on a real unit.
- A signed bundle can add or revoke keys ([format](../BUNDLE_FORMAT.md#key-rotation-keysrotatejson)).

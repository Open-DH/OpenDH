# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Files already on the unit that gdh did not install. Read only.

Equal bytes show what a file is, not who it belongs to. A recognised file (the
same bytes as this package, or a hash the signed package lists under `legacy`)
is taken over only when the owner approves its component by the digest of what
was observed. Uninstall then puts the earlier files back.
"""
import os
import stat

from .errors import Refused
from .sha import sha256_bytes

#: The hand-installed startup script of this project. It pins file hashes and
#: binds its own factory screen; gdh only reads it and never changes it.
STARTUP_SCRIPTS = ("/home/meego/ao_mods/recovery_boot.sh",)
#: Earlier hand installs that no component replaces but that run alongside.
KNOWN_UNMANAGED = (
    ("/home/meego/genesis_carplay/genesis_carplay", "CarPlay program installed by hand"),
    ("/home/meego/genesis_carplay/run.sh", "CarPlay start script installed by hand"),
    ("/home/meego/genesis_carplay/autostart_wait.sh", "starts CarPlay when the car starts"),
    ("/app/data/genesis_carplay_display_mm", "CarPlay display setting"),
    ("/home/meego/ao_mods/recovery_boot.sh", "startup script; mounts Home and pins file hashes"),
    ("/home/meego/ao_mods/ao-launchd.py", "launcher"),
    ("/home/meego/cnshim/libamos.so", "cluster navigation shim"),
)


def startup_texts(store):
    found = []
    for path in STARTUP_SCRIPTS:
        host = store.h(path)
        if os.path.isfile(host) and not os.path.islink(host):
            with open(host, "rb") as handle:
                found.append((path, handle.read(1 << 20).decode("utf-8", "replace")))
    return found


def startup_conflicts(store, comp, owned=()):
    """Reasons an existing startup script would fight with this component."""
    out = []
    scripts = startup_texts(store)
    if not scripts:
        return out
    wanted = [(f["dst"], f["sha256"]) for f in comp.get("files", []) + comp.get("hooks", [])]
    for script, text in scripts:
        for ov in comp.get("overlays", []):
            if ov["target"] in text:
                out.append("%s already places its own copy over %s" % (script, ov["target"]))
        for dst, sha in wanted:
            if dst in owned:
                continue
            try:
                cur = store.file_hash(dst)
            except Refused:
                continue
            if cur is not None and cur != sha and cur in text and sha not in text:
                out.append("%s pins the current %s; replacing it would make the startup script "
                           "keep the factory screens" % (script, dst))
    return out


def restorable(store, dst):
    """False when gdh could not give the file back with its owner and group."""
    if os.name != "posix":
        return True
    meta = os.lstat(store.h(dst))
    parent = os.stat(os.path.dirname(store.h(dst)))
    group = parent.st_gid if parent.st_mode & stat.S_ISGID else os.getegid()
    return meta.st_uid == os.geteuid() and meta.st_gid == group and meta.st_nlink == 1


def _owners(state):
    owners = {}
    for cid, rec in (state or {}).get("components", {}).items():
        for sect in ("files", "hooks"):
            for dst in rec.get(sect, {}):
                owners[dst] = cid
    return owners


def inspect(store, comp, state):
    """One component: (disposition, rows, approval digest or None, blockers).

    rows: (dst, class, detail). disposition: fresh, managed, adopt, blocked.
    """
    cid = comp["id"]
    owners = _owners(state)
    owned = [d for d, o in owners.items() if o == cid]
    legacy = dict((e["dst"], e["sha256"]) for e in comp.get("legacy", []))
    factory = store.factory_index()["paths"]
    rows, blockers, facts, adopt = [], [], [], False
    for item in comp.get("files", []) + comp.get("hooks", []):
        dst, mode = item["dst"], item.get("mode", "0755")
        try:
            sha = store.file_hash(dst)
        except Refused as error:
            rows.append((dst, "unsafe", str(error)))
            blockers.append(str(error))
            continue
        owner = owners.get(dst)
        if sha is None:
            found, kind, detail = "absent", "absent", ""
        else:
            found = "%s %04o" % (sha, stat.S_IMODE(os.stat(store.h(dst)).st_mode))
            detail = "mode %s" % found.split()[1]
            if owner == cid:
                kind = "managed"
            elif owner:
                kind = "other-component"
                detail = "installed by %s" % owner
            elif sha != item["sha256"] and sha not in legacy.get(dst, []):
                kind = "unknown"
                detail = "not a reviewed file (%s)" % sha[:12]
            elif not restorable(store, dst):
                kind = "other-account"
                detail = "owned by another account or linked; it could not be given back"
            elif dst in factory and factory[dst].get("hash") != sha:
                kind = "record-conflict"
                detail = "an earlier pre-install record for this path differs"
            else:
                kind = "identical" if sha == item["sha256"] else "reviewed"
                adopt = True
        if kind in ("other-component", "unknown", "other-account", "record-conflict"):
            blockers.append("%s: %s" % (dst, detail))
        rows.append((dst, kind, detail))
        facts.append("%s %s\n" % (dst, found))
    blockers += startup_conflicts(store, comp, owned)
    if blockers:
        return "blocked", rows, None, blockers
    if adopt:
        text = "%s %s\n%s" % (cid, comp["version"], "".join(sorted(facts)))
        return "adopt", rows, sha256_bytes(text.encode("utf-8")), blockers
    kinds = [r[1] for r in rows]
    return ("managed" if "managed" in kinds else "fresh"), rows, None, blockers


def approved(store, comps, state, approvals):
    """{dst: observed sha256} the owner approved taking over.

    `approvals`: ["component=digest"]. Each must match what is on the unit now.
    """
    wanted = {}
    for value in approvals or []:
        parts = value.split("=")
        if len(parts) != 2 or parts[0] in wanted:
            raise Refused("--adopt needs one COMPONENT=DIGEST from `gdh compat` per component")
        wanted[parts[0]] = parts[1]
    by_id = dict((c["id"], c) for c in comps)
    out = {}
    for cid, given in sorted(wanted.items()):
        if cid not in by_id:
            raise Refused("--adopt names %s, which this change does not include" % cid)
        disposition, rows, token, blockers = inspect(store, by_id[cid], state)
        if disposition != "adopt" or token != given:
            raise Refused("the existing files of %s are not the ones reviewed (%s); run "
                          "`gdh compat` again" % (cid, "; ".join(blockers[:3]) or disposition),
                          "selection-changed")
        for dst, kind, _detail in rows:
            if kind in ("identical", "reviewed"):
                out[dst] = store.file_hash(dst)
    return out

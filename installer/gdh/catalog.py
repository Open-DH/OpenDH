# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""`gdh catalog`: one read-only answer to "what is installed and what is on the drive".

For an on-screen application manager.  Nothing is written, not even a log.  The
output is line records, tab separated: a record type, then `key=value` fields.
Unknown records and fields are to be ignored, so fields can be added.  Values
never contain control characters.  Contract: installer/CATALOG.md.
"""
import os
import re

from . import VERSION, gate, lifecycle, probe as probe_mod, txn, update as update_mod
from .bundle import deps_exact
from .errors import GdhError, Refused, VerifyFailure
from .sha import sha256_file
from .messages import explain
from .util import host_path, version_tuple

FORMAT_VERSION = 1
APPS_DIR = "/home/meego/opendh/apps"
_CTRL = re.compile(u"[\x00-\x1f\x7f]+")
TEXT_MAX = 600


def clean(value, limit=TEXT_MAX):
    if value is None:
        return u""
    if isinstance(value, bool):
        return u"yes" if value else u"no"
    if isinstance(value, bytes):
        value = value.decode("utf-8", "replace")
    return _CTRL.sub(u" ", u"%s" % value).strip()[:limit]


def record(kind, fields):
    """`fields` is a list of (key, value); empty values are left out."""
    parts = [kind]
    for key, value in fields:
        text = clean(value)
        if text:
            parts.append(u"%s=%s" % (key, text))
    return u"\t".join(parts)


def drives(store, patterns):
    """Removable drives that are mounted now (not just empty mount folders)."""
    found = []
    try:
        with open(store.h("/proc/mounts")) as mounts:
            for line in mounts:
                fields = line.split()
                # The factory /media is a link to /rw_data/media: mounts show that.
                if len(fields) > 1 and fields[1].startswith(("/media/", "/rw_data/media/")):
                    found.append(fields[1])
    except IOError:
        pass
    return found


def app_manifest(store, cid):
    """Name and icon from an installed app's own manifest (bundles without display)."""
    out = {}
    if "/" in cid or cid.startswith("."):
        return out
    path = store.h("%s/%s/app.manifest" % (APPS_DIR, cid))
    if os.path.islink(path) or not os.path.isfile(path):
        return out
    try:
        with open(path, "rb") as handle:
            text = handle.read(8192).decode("utf-8", "replace")
    except IOError:
        return out
    for line in text.split("\n"):
        if line[:1] in ("#", ";") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        out[key.strip()] = value.strip()
    return {"name": out.get("name"), "summary": out.get("sub"), "icon": out.get("icon")}


def display_of(store, cid, *records):
    """Signed bundle metadata first, then the installed app manifest, then the id."""
    merged = {}
    for rec in records:
        for key, value in ((rec or {}).get("display") or {}).items():
            merged.setdefault(key, value)
    for key, value in app_manifest(store, cid).items():
        if value:
            merged.setdefault(key, value)
    merged.setdefault("name", cid)
    return merged


def installed_size(store, rec):
    total = 0
    for section in ("files", "hooks"):
        for dst in rec.get(section, {}):
            try:
                total += os.path.getsize(store.h(dst))
            except OSError:
                pass
    return total


def requirement_text(reqs):
    return ",".join("%s:%s" % (r["component"], r.get("min_version") or "") for r in reqs or [])


def free_kib(store, path):
    p = store.h(path)
    while p and not os.path.isdir(p):
        p = os.path.dirname(p)
    try:
        vfs = os.statvfs(p or "/")
    except (OSError, AttributeError):
        return None
    return vfs.f_bavail * vfs.f_frsize // 1024


def read_package(store, path, load, probe):
    """Verify one package and evaluate every component against this unit."""
    info = {"path": path, "file": os.path.basename(path), "status": "ok", "components": []}
    try:
        digest = sha256_file(path)
        b = load(path)
        if digest != sha256_file(path):
            raise Refused("package changed while reading")
        info["sha256"] = digest
    except GdhError as e:
        title = explain(e.reason)
        info["status"] = "damaged" if e.code == VerifyFailure.code else "refused"
        info["title"], info["reason"] = title["title"], str(e)
        return info
    except (IOError, OSError) as e:
        info["status"], info["title"] = "unreadable", "The drive could not be read"
        info["reason"] = str(e)
        return info
    m = b.manifest
    info.update(id=m["id"], version=m["version"], created=m["created"], key=b.key_id)
    extra = []
    for c in m["components"]:
        extra += list(deps_exact(c).keys()) + list(c.get("deps", {}).get("behaviour", []))
    reading = probe(probe_mod.profile_paths(m["profiles"], extra))
    for comp in m["components"]:
        res = gate.evaluate(m["profiles"], [comp], reading)
        missing = [p for p in comp.get("deps", {}).get("present", [])
                   if not os.path.exists(store.h(p))]
        why = ""
        if not res["ok"]:
            why = "; ".join(res["reasons"])
        elif missing:
            why = "needs %s, which is not on this unit" % missing[0]
        size = sum(f.get("size", 0) for f in comp.get("files", []))
        for hook in comp.get("hooks", []):
            if hook.get("src") in b.index:
                size += b.size_of(hook["src"])
        info["components"].append({
            "id": comp["id"], "version": comp["version"], "record": comp, "size": size,
            "compatible": not why, "why": why, "home": bool(comp.get("overlays"))})
    if not any(c["compatible"] for c in info["components"]):
        info["status"] = "incompatible"
        info["title"] = explain("incompatible")["title"]
        info["reason"] = info["components"][0]["why"]
    return info


def best_offers(packages):
    """{component id: (component, package)}: the newest version on the drive; a
    compatible one beats a newer one this unit cannot run."""
    best = {}
    for pkg in packages:
        for comp in pkg["components"]:
            rank = (comp["compatible"], version_tuple(comp["version"]), pkg.get("created", ""))
            held = best.get(comp["id"])
            if held is None or rank > held[0]:
                best[comp["id"]] = (rank, comp, pkg)
    return dict((cid, (v[1], v[2])) for cid, v in best.items())


def build(store, patterns, load, probe, mounted):
    """Return the catalog as a list of text records.

    `load(path)` verifies a package; `probe(paths)` reads this unit (mount aware).
    """
    from . import retain          # retain uses this module's record helpers
    lines = [record(u"catalog", [("v", FORMAT_VERSION), ("gdh", VERSION)])]
    state = store.read_state()
    components = (state or {}).get("components", {})
    journal = store.journal()
    staged = update_mod.read_staged(store)
    pending = (state or {}).get("pending")
    problems = [] if (journal is not None or state is None) \
        else txn.installed_integrity(store, state, modes=True)
    present = drives(store, patterns)
    candidates = update_mod.find_candidates(store.root, patterns)
    slots = store.slot_numbers()
    lines.append(record(u"unit", [
        ("kernel", probe_mod.kernel_release(store.root)),
        ("software", probe(["/etc/version.txt"]).get("variant")),
        ("mounted", bool(mounted)),
        ("free_kib", free_kib(store, "/home/meego")),
        ("drive", "yes" if (present or candidates) else "no")]))
    lines.append(record(u"state", [
        ("installed", bool(components)),
        ("pending", pending and "%s %s" % (pending["bundle_id"], pending["bundle_version"])),
        ("staged", staged and staged.get("action")),
        ("staged_apps", staged and ",".join(staged.get("components") or [])),
        ("interrupted", journal and journal.get("kind")),
        ("undo", bool(slots)),
        ("set", retain.digest(components))]))
    for text in problems[:8]:
        lines.append(record(u"problem", [("text", text)]))

    packages = [read_package(store, p, load, probe) for p in candidates[:8]]
    for pkg in packages:
        lines.append(record(u"package", [(k, pkg.get(k)) for k in
                            ("path", "file", "id", "version", "created", "key",
                             "status", "title", "reason", "sha256")]))
    offers = best_offers(packages)
    for cid in sorted(set(components) | set(offers)):
        have = components.get(cid)
        comp, pkg = offers.get(cid, (None, None))
        offered = comp and comp["record"]
        shown = display_of(store, cid, offered, have)
        required_by = sorted(
            other for other, rec in components.items()
            if any(r["component"] == cid for r in rec.get("requires", [])))
        status = "installed" if have else "available"
        if have and comp:
            new, old = version_tuple(comp["version"]), version_tuple(have["version"])
            if new > old:
                status = "update"
            elif new < old:
                status = "older"
        source = offered or have
        lines.append(record(u"app", [
            ("id", cid),
            ("status", status),
            ("installed", have and have["version"]),
            ("available", comp and comp["version"]),
            ("package", pkg and pkg["path"]),
            ("compatible", comp and comp["compatible"]),
            ("why", comp and comp["why"]),
            ("size_kib", comp and (comp["size"] + 1023) // 1024),
            ("installed_kib", have and (installed_size(store, have) + 1023) // 1024),
            ("home", comp and comp["home"] or bool(have and have.get("overlays"))),
            ("requires", requirement_text(source.get("requires"))),
            ("conflicts", ",".join(source.get("conflicts") or [])),
            ("required_by", ",".join(required_by)),
            ("protected", cid in txn.PROTECTED),
            ("name", shown.get("name")),
            ("summary", shown.get("summary")),
            ("description", shown.get("description")),
            ("icon", shown.get("icon")),
            ("category", shown.get("category")),
            ("notes", ((offered or {}).get("display") or {}).get("notes")),
        ]))
    for event in lifecycle.read_history(store)[-12:]:
        lines.append(record(u"history", [
            ("time", event.get("time")), ("event", event.get("event")),
            ("bundle", event.get("bundle")), ("version", event.get("version")),
            ("apps", ",".join(event.get("components") or [])),
            ("detail", event.get("detail") or event.get("why"))]))
    lines.append(u"end")
    return lines

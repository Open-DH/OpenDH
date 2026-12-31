# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""What a change leaves on the unit, component by component, and why.

Read only. The same lines back the Installer and Manager screens, and the digest
of the installed set ties an approval to the state it was shown against.

    final<TAB>ACTION<TAB>ID<TAB>VERSION<TAB>NAME<TAB>WHY

ACTION: install, update, downgrade, repair, keep, remove, revert.
"""
import os

from . import txn
from .catalog import clean, display_of
from .errors import Refused
from .sha import sha256_bytes
from .state import STATE_REL, pathkey
from .util import loads, version_tuple

# Bundles built before display.category.
CORE_IDS = ("installer", "manager", "dashboard", "home-route", "engine")


def installed(store):
    return (store.read_state() or {}).get("components", {})


def digest(components):
    """Identity of an installed set: ids, versions and the packages they came from."""
    text = u"".join(u"%s %s %s\n" % (cid, rec.get("version"), rec.get("bundle_sha256") or "")
                    for cid, rec in sorted(components.items()))
    return sha256_bytes(text.encode("utf-8"))


def require_installed(store, expected):
    """Refuse when the installed set is not the one the owner was shown."""
    if expected is not None and expected != digest(installed(store)):
        raise Refused("the installed software changed since it was reviewed; review again",
                      "selection-changed")


def category(cid, record):
    value = (record.get("display") or {}).get("category")
    if value:
        return value
    return "core" if cid in CORE_IDS else "app"


def name_of(store, cid, record):
    return display_of(store, cid, record).get("name") or cid


def why(store, cid, records, action):
    """Why `cid` is in the resulting set, in owner words."""
    record = records[cid]
    kind = category(cid, record)
    users = sorted(name_of(store, other, rec) for other, rec in records.items()
                   if other != cid
                   and [r for r in rec.get("requires", []) if r.get("component") == cid])
    parts = []
    if kind == "system":
        parts.append(u"shared dependency" if users else u"shared support, no app needs it now")
    elif kind == "core":
        parts.append(u"OpenDH core, manages and repairs this car"
                     if cid in txn.PROTECTED else u"OpenDH core")
    elif action == "install":
        parts.append(u"chosen now")
    elif action != "remove":
        parts.append(u"installed by you")
    if users:
        parts.append(u"required by %s" % u", ".join(users))
    return u"; ".join(parts)


def line(store, action, cid, records, version=None):
    record = records[cid]
    return u"\t".join((u"final", action, clean(cid), clean(version or record.get("version")),
                       clean(name_of(store, cid, record)),
                       clean(why(store, cid, records, action))))


def of_bundle(store, components, repairs=()):
    """The set after installing `components` (bundle records) over what is here."""
    before = installed(store)
    after = dict(before)
    actions = {}
    for comp in components:
        cid = comp["id"]
        old = before.get(cid)
        if old is None:
            actions[cid] = "install"
        elif version_tuple(comp["version"]) > version_tuple(old["version"]):
            actions[cid] = "update"
        elif version_tuple(comp["version"]) < version_tuple(old["version"]):
            actions[cid] = "downgrade"
        after[cid] = comp
    for cid in repairs:
        actions[cid] = "repair"
    return [line(store, actions.get(cid, "keep"), cid, after) for cid in sorted(after)]


def of_removal(store, ids=None):
    """`ids` None: remove everything."""
    before = installed(store)
    gone = sorted(before) if ids is None else sorted(set(ids))
    for cid in gone:
        if cid not in before:
            raise Refused("component %s is not installed" % cid)
    left = dict((c, r) for c, r in before.items() if c not in gone)
    out = []
    for cid in sorted(before):
        out.append(line(store, "remove" if cid in gone else "keep", cid,
                        before if cid in gone else left))
    return out


def previous_set(store):
    """Components recorded in the newest rollback slot (what `rollback` returns to)."""
    nums = store.slot_numbers()
    if not nums:
        raise Refused("no rollback slot available")
    path = STATE_REL + "/state.json"
    rec = store.read_slot(nums[-1])["paths"].get(path)
    if not rec or rec["hash"] is None:
        return {}
    with open(os.path.join(store.slot_dir(nums[-1]), pathkey(path)), "rb") as old:
        return loads(old.read())["components"]


def of_rollback(store):
    before, after = installed(store), previous_set(store)
    out = []
    for cid in sorted(set(before) | set(after)):
        if cid not in after:
            out.append(line(store, "remove", cid, before))
            continue
        same = cid in before and before[cid].get("bundle_sha256") == after[cid].get("bundle_sha256") \
            and before[cid].get("version") == after[cid].get("version")
        out.append(line(store, "keep" if same else "revert", cid, after))
    return out


def current(store):
    records = installed(store)
    return [line(store, "keep", cid, records) for cid in sorted(records)]

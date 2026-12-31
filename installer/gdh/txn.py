# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Install / uninstall / rollback / recover transactions.

Install order (contract): journal -> factory snapshot -> stage -> backup slot ->
dirs -> apply files -> overlays + pins -> verify -> hooks (last) -> commit state ->
close journal.  A crash leaves `journal.json`; `recover` rolls the install back to the
pre-install state (idempotent: restore_path compares hashes before touching anything).
Uninstall is journaled too and recovered by rolling FORWARD (it only restores recorded
pre-install states).

Fault injection: GDH_FAULT=<step> raises FaultInjected at that step ("<step>:N" selects
the Nth hit of a repeating step).  FaultInjected simulates a crash: no cleanup runs.
"""
import os
import re

from . import compat, VERSION, ed25519, lifecycle, overlay
from .bundle import deps_exact
from .errors import FaultInjected, GdhError, Incompatible, Refused, VerifyFailure
from .sha import sha256_bytes, sha256_stream
from .state import (STATE_REL, atomic_copy, atomic_write, durable_makedirs, fsync_dir,
                    mode_str, pathkey, remove_if_exists)
from .util import dumps, loads, utcnow

STEPS = ("journal-open", "factory-snapshot", "stage", "backup", "dirs", "apply-file",
         "remove-old", "overlay-write", "pins-write", "verify", "hook-enable", "health", "state-commit",
         "journal-close")
UNINSTALL_STEPS = ("uninstall-open", "uninstall-hooks", "uninstall-files",
                   "uninstall-overlays", "uninstall-state", "uninstall-final")
ROLLBACK_STEPS = ("rollback-open", "rollback-restore", "rollback-final")

_hits = {}


def reset_faults():
    _hits.clear()


def fault(name):
    want = os.environ.get("GDH_FAULT")
    if not want:
        return
    n = _hits.get(name, 0)
    _hits[name] = n + 1
    if (want == name and n == 0) or want == "%s:%d" % (name, n):
        raise FaultInjected("fault injected at %s (hit %d)" % (name, n))


# ------------------------------------------------------------------ overlays

def parse_generator(gen_bytes):
    """Parse a gdh-overlay/1 spec without touching the stock file."""
    try:
        spec = loads(gen_bytes)
    except (ValueError, TypeError, UnicodeDecodeError):
        raise Refused("overlay generator is not valid JSON")
    if not isinstance(spec, dict) or spec.get("format") != overlay.FORMAT:
        raise Refused("overlay generator must be a %s spec" % overlay.FORMAT)
    for key in ("target", "stock_sha256", "result_sha256", "ops"):
        if key not in spec:
            raise Refused("overlay generator is missing %s" % key)
    return spec


def apply_generator(spec, stock):
    """Apply a parsed spec; any mismatch is a refused bundle, never a partial write."""
    try:
        return overlay.apply_spec(spec, stock)
    except overlay.OverlayError as e:
        raise Refused("overlay generator: %s" % e)


def overlay_file(target):
    return STATE_REL + "/overlays/" + pathkey(target)


def pins_text(components):
    lines = ["# gdh pins v2: <target> <stock_sha256> <result_sha256> <overlay file>"]
    for cid in sorted(components):
        ovs = components[cid].get("overlays", {})
        for t in sorted(ovs):
            o = ovs[t]
            lines.append("%s %s %s %s" % (t, o["stock_sha256"], o["result_sha256"], o["file"]))
    return ("\n".join(lines) + "\n").encode("utf-8")


# ---------------------------------------------------------------------- plan

def _read(path):
    f = open(path, "rb")
    try:
        return f.read()
    finally:
        f.close()


def _ensure_parent(store, abspath):
    d = os.path.dirname(store.h(abspath))
    durable_makedirs(d)


def _entry(abs_, kind, sha, mode, **kw):
    e = {"abs": abs_, "kind": kind, "sha": sha, "mode": mode}
    e.update(kw)
    return e


# The ways to manage and repair an installed unit. They leave together, with
# `uninstall --all`, or not at all.
PROTECTED = ("installer", "dashboard", "home-route", "engine")


def check_keeps_recovery(store, remove=None, rolling_back=False):
    """Refuse an owner's removal or rollback that would take a recovery tool away."""
    state = store.read_state()
    have = set((state or {}).get("components", {}))
    if rolling_back:
        nums = store.slot_numbers()
        if not nums:
            return
        path = STATE_REL + "/state.json"
        rec = store.read_slot(nums[-1])["paths"].get(path)
        if not rec:
            return
        left = {}
        if rec["hash"] is not None:
            with open(os.path.join(store.slot_dir(nums[-1]), pathkey(path)), "rb") as old:
                left = loads(old.read())["components"]
        lost = have - set(left)
        # Undoing the first update that brought the engine: the whole earlier set,
        # with a Manager that worked without it, comes back. The base engine stays.
        needed = any(isinstance(r, dict) and r.get("component") == "engine"
                     for c in left.values() for r in c.get("requires", []))
        if not needed:
            lost.discard("engine")
    else:
        lost = set(remove or ()) & have
        if lost == have:
            return
    lost = sorted(lost & set(PROTECTED))
    if lost:
        raise Refused("this would remove %s, which manages and repairs this unit; only "
                      "removing OpenDH completely takes it away" % ", ".join(lost), "protected")


def installed_integrity(store, state, modes=False):
    """Problems (list of str) between state.json and the tree."""
    probs = []
    for cid in sorted(state["components"]):
        c = state["components"][cid]
        for sect in ("files", "hooks"):
            for dst, rec in sorted(c.get(sect, {}).items()):
                try:
                    cur = store.file_hash(dst)
                except Refused as e:
                    probs.append("%s: %s" % (cid, e))
                    continue
                if cur != rec["sha256"]:
                    probs.append("%s: %s is %s, state.json says %s" % (
                        cid, dst, "missing" if cur is None else "modified", rec["sha256"][:12]))
                elif modes and mode_str(store.h(dst)) != rec["mode"]:
                    probs.append("%s: %s has the wrong permissions" % (cid, dst))
        for t, o in sorted(c.get("overlays", {}).items()):
            cur = store.file_hash(o["file"])
            if cur != o["result_sha256"]:
                probs.append("%s: overlay file %s is %s" % (cid, o["file"],
                                                            "missing" if cur is None else "modified"))
        if "activation" in c and "activation_hashes" in c:
            for name, expected in sorted(c["activation_hashes"].items()):
                if store.file_hash(c["activation"][name]) != expected:
                    probs.append("%s: signed activation %s is missing or modified" % (cid, name))
    return probs


def make_plan(store, bundle, probe_res=None, allow_downgrade=False, adopt=None):
    """Read-only: validates state, expect_old, overlays; returns the plan dict.

    `adopt` is the owner-approved list from `gdh compat` (component=digest)."""
    m = bundle.manifest
    state = store.read_state()
    if store.journal() is not None:
        raise Refused("an interrupted transaction is present; run `gdh recover` first", "interrupted")
    first = state is None
    cur_state = state or store.empty_state()
    if state is not None:
        probs = installed_integrity(store, state)
        if probs:
            raise Refused("installed files do not match state.json (%s); "
                          "run `gdh uninstall --all` first" % "; ".join(probs[:4]))
    owners = {}
    overlay_owners = {}
    for cid, c in cur_state["components"].items():
        for sect in ("files", "hooks"):
            for dst in c.get(sect, {}):
                owners[dst] = cid
        for target in c.get("overlays", {}):
            overlay_owners[target] = cid
    mb = bundle.sums["bundle.json"]
    taken = compat.approved(store, m["components"], cur_state, adopt)
    for comp in m["components"]:
        found = compat.startup_conflicts(store, comp, [d for d, o in owners.items() if o == comp["id"]])
        if found:
            raise Refused("%s: %s" % (comp["id"], "; ".join(found[:3])), "startup-conflict")
    noop = True
    entries, hooks, removals, state_removals, factory, comps = [], [], [], [], {}, []
    downgrades = lifecycle.check_versions(cur_state, m["components"], allow_downgrade)
    merged = dict(cur_state["components"])
    activations = dict((a["component"], a) for a in m.get("activation", []))
    for comp in m["components"]:
        cid = comp["id"]
        old = cur_state["components"].get(cid)
        if not (old and old["version"] == comp["version"] and old.get("bundle_sha256") == mb):
            noop = False
        rec = {"version": comp["version"], "bundle_id": m["id"], "bundle_version": m["version"],
               "bundle_sha256": mb, "files": {}, "hooks": {}, "overlays": {}}
        for key in ("requires", "health", "min_downgrade", "conflicts", "display"):
            if comp.get(key):
                rec[key] = comp[key]

        def check_old(dst, expect):
            owner = owners.get(dst)
            if owner is not None and owner != cid:
                raise Refused("%s is owned by installed component %s" % (dst, owner))
            cur = store.file_hash(dst)
            if owner == cid:
                return
            have = "absent" if cur is None else cur
            if cur is not None and not compat.restorable(store, dst):
                raise Refused("%s belongs to another account or is linked; replacing it could "
                              "not be undone" % dst)
            if taken.get(dst) == have:
                return
            if have not in expect:
                raise Refused("expect_old mismatch for %s: found %s, accepted %s" % (
                    dst, "absent" if cur is None else cur[:12] + "...",
                    ", ".join(e if e == "absent" else e[:12] + "..." for e in expect)))
        for fl in comp["files"]:
            check_old(fl["dst"], fl["expect_old"])
            rec["files"][fl["dst"]] = {"sha256": fl["sha256"], "mode": fl["mode"]}
            entries.append(_entry(fl["dst"], "file", fl["sha256"], fl["mode"], member=fl["src"]))
            factory[fl["dst"]] = True
        for hk in comp["hooks"]:
            check_old(hk["dst"], hk.get("expect_old", ["absent"]))
            mode = hk.get("mode", "0755")
            rec["hooks"][hk["dst"]] = {"sha256": hk["sha256"], "mode": mode, "kind": hk["kind"]}
            hooks.append(_entry(hk["dst"], "hook", hk["sha256"], mode, member=hk["src"]))
            factory[hk["dst"]] = True
        for ov in comp["overlays"]:
            t = ov["target"]
            if t in overlay_owners and overlay_owners[t] != cid:
                raise Refused("%s is owned by installed overlay component %s" % (t, overlay_owners[t]))
            cur = store.file_hash(t)
            fidx = store.factory_index()["paths"].get(t)
            oldov = (old or {}).get("overlays", {}).get(t)
            if cur == ov["stock_sha256"]:
                stock = _read(store.h(t))
            elif (oldov and cur == oldov["result_sha256"] and fidx and fidx["hash"] == ov["stock_sha256"]
                  and fidx.get("copy")):
                stock = _read(os.path.join(store.p("factory"), pathkey(t)))  # overlay is mounted
            else:
                raise Incompatible("overlay target %s does not match the stock hash %s"
                                   % (t, ov["stock_sha256"][:12]))
            spec = parse_generator(bundle.read_verified(ov["generator"]))
            if spec["stock_sha256"] != ov["stock_sha256"]:
                raise Refused("overlay generator for %s names stock_sha256 %s, bundle says %s"
                              % (t, str(spec["stock_sha256"])[:12], ov["stock_sha256"][:12]))
            if spec["result_sha256"] != ov["result_sha256"]:
                raise Refused("overlay generator for %s produces result_sha256 %s, bundle says %s"
                              % (t, str(spec["result_sha256"])[:12], ov["result_sha256"][:12]))
            result = apply_generator(spec, stock)
            if sha256_bytes(result) != ov["result_sha256"]:
                raise Refused("overlay generator for %s did not produce result_sha256" % t)
            f = overlay_file(t)
            rec["overlays"][t] = {"stock_sha256": ov["stock_sha256"],
                                  "result_sha256": ov["result_sha256"], "file": f}
            entries.append(_entry(f, "overlay", ov["result_sha256"], "0644", data=result))
            factory[t] = True
        if rec["overlays"]:
            act = activations.get(cid)
            if not act:
                raise Refused("component %s has overlays but no signed activation entry" % cid)
            aj = bundle.read_verified(act["json"])
            asig = bundle.read_verified(act["sig"])
            try:
                adoc = loads(aj)
                sigdoc = loads(asig)
                sig = sigdoc.get("sig")
                if (sigdoc.get("alg") != "ed25519"
                        or not isinstance(sig, (str, type(u""))) or len(sig) != 128
                        or sigdoc.get("key_id") != bundle.key_id
                        or not ed25519.verify(bundle.key, aj, ed25519.unhexlify(sig))):
                    raise ValueError("activation signature")
            except (ValueError, KeyError, TypeError):
                raise Refused("signed activation for %s has a bad signature" % cid)
            expected = sorted(({"target": t, "stock_sha256": rec["overlays"][t]["stock_sha256"],
                                "result_sha256": rec["overlays"][t]["result_sha256"],
                                "overlay": rec["overlays"][t]["file"]}
                               for t in rec["overlays"]), key=lambda p: p["target"])
            if adoc.get("schema") != "gdh-activation/1" or adoc.get("component") != cid \
                    or adoc.get("pins") != expected:
                raise Refused("signed activation for %s does not match the bundle overlays" % cid)
            safe = re.sub(r"[^A-Za-z0-9._-]", "_", "%s-%s-%s" % (
                m["id"], cid, comp["version"]))
            jpath = STATE_REL + "/activations/" + safe + ".json"
            spath = jpath + ".sig"
            entries.append(_entry(jpath, "activation", sha256_bytes(aj), "0644", data=aj))
            entries.append(_entry(spath, "activation-sig", sha256_bytes(asig), "0644", data=asig))
            rec["activation"] = {"json": jpath, "sig": spath}
            rec["activation_hashes"] = {"json": sha256_bytes(aj), "sig": sha256_bytes(asig)}
        if old:
            keep = set(list(rec["files"]) + list(rec["hooks"]))
            for sect in ("files", "hooks"):
                for dst in old.get(sect, {}):
                    if dst not in keep:
                        removals.append(dst)
            old_act = old.get("activation")
            if old_act and old_act != rec.get("activation"):
                state_removals += [old_act["json"], old_act["sig"]]
            for target, ov in old.get("overlays", {}).items():
                if target not in rec["overlays"]:
                    state_removals.append(ov["file"])
        merged[cid] = rec
        comps.append({"id": cid, "record": rec})
    lifecycle.check_requires(store, merged, m["components"])
    pending = cur_state.get("pending")
    if pending and not (noop and not first):
        raise Refused("the previous update (%s %s) has not been confirmed healthy yet; restart the "
                      "unit, or run `gdh confirm` or `gdh rollback`"
                      % (pending["bundle_id"], pending["bundle_version"]), "update-pending")
    # pins, key rotation, last probe: tracked "meta" entries (rolled back with the slot)
    pins = pins_text(merged)
    entries.append(_entry(STATE_REL + "/pins.env", "pins", sha256_bytes(pins), "0644", data=pins))
    if bundle.rotate:
        for k in bundle.rotate.get("add", []):
            kid = ed25519.key_id(ed25519.unhexlify(k))
            data = (k + "\n").encode("ascii")
            entries.append(_entry(STATE_REL + "/trusted_keys/%s.pub" % kid, "meta",
                                  sha256_bytes(data), "0644", data=data))
        if bundle.rotate.get("revoke"):
            rp = store.h(STATE_REL + "/revoked_keys")
            prev = _read(rp).decode("ascii").split() if os.path.exists(rp) else []
            allr = sorted(set(prev) | set(bundle.rotate["revoke"]))
            data = ("\n".join(allr) + "\n").encode("ascii")
            entries.append(_entry(STATE_REL + "/revoked_keys", "meta", sha256_bytes(data), "0644", data=data))
    if probe_res is not None:
        data = dumps(probe_res)
        entries.append(_entry(STATE_REL + "/last_probe.json", "meta", sha256_bytes(data), "0644", data=data))
    return {"first": first, "state": cur_state, "noop": noop and not first, "entries": entries,
            "hooks": hooks, "removals": sorted(set(removals)), "factory": factory,
            "state_removals": sorted(set(state_removals)), "comps": comps,
            "bundle_sha256": mb, "downgrades": downgrades, "merged": merged}


def describe_plan(plan):
    out = []
    if plan["noop"]:
        return ["nothing to do: these component versions are already installed"]
    for c in plan["comps"]:
        old = plan["state"]["components"].get(c["id"])
        verb = "install" if not old else (
            "downgrade" if c["id"] in plan.get("downgrades", []) else "upgrade")
        out.append("%s component %s %s" % (verb, c["id"], c["record"]["version"]))
    for e in plan["entries"]:
        if e["kind"] in ("file", "overlay"):
            out.append("  write %-8s %s" % (e["kind"], e["abs"]))
    for e in plan["hooks"]:
        out.append("  enable hook (last) %s" % e["abs"])
    for r in plan["removals"]:
        out.append("  remove (no longer shipped) %s" % r)
    for r in plan.get("state_removals", []):
        out.append("  remove stale state file %s" % r)
    out.append("backups: factory snapshot%s + rollback slot %d" % (
        " (first install)" if plan["first"] else " (append-only)",
        plan["state"].get("slot_counter", 0) + 1))
    return out


# ------------------------------------------------------------------- restore

def make_restore_plan(store, bundle):
    """Read-only. Damaged or missing files of installed components, restorable
    only from a package holding exactly what was recorded at install."""
    if store.journal() is not None:
        raise Refused("an interrupted transaction is present; run `gdh recover` first", "interrupted")
    state = store.read_state() or store.empty_state()
    entries, hooks = [], []
    for comp in bundle.manifest["components"]:
        cid = comp["id"]
        rec = state["components"].get(cid)
        if not rec:
            raise Refused("component %s is not installed" % cid)
        offered = {}
        for fl in comp["files"]:
            offered[fl["dst"]] = (fl["sha256"], fl["mode"], fl["src"], "file")
        for hk in comp["hooks"]:
            offered[hk["dst"]] = (hk["sha256"], hk.get("mode", "0755"), hk["src"], "hook")
        recorded = {}
        for sect in ("files", "hooks"):
            for dst, r in rec.get(sect, {}).items():
                recorded[dst] = (r["sha256"], r["mode"])
        results = dict((o["target"], o["result_sha256"]) for o in comp["overlays"])
        if (rec["version"] != comp["version"]
                or recorded != dict((d, v[:2]) for d, v in offered.items())
                or results != dict((t, o["result_sha256"]) for t, o in rec.get("overlays", {}).items())):
            raise Refused("this package is not the source of the installed %s %s; "
                          "nothing was changed" % (cid, rec["version"]))
        # Generated overlay and activation files are not restored here.
        only = {"components": {cid: dict(rec, files={}, hooks={})}}
        other = installed_integrity(store, only)
        if other:
            raise Refused("%s; this needs uninstall and install, nothing was changed"
                          % "; ".join(other[:4]))
        for dst in sorted(offered):
            sha, mode, member, kind = offered[dst]
            store.validate_dst(dst)
            cur = store.file_hash(dst)            # refuses links and non-files
            wrong_mode = (cur is not None and os.name == "posix"
                          and os.stat(store.h(dst)).st_mode & 0o7777 != int(mode, 8))
            if cur == sha and not wrong_mode:
                continue
            problem = "missing" if cur is None else "modified" if cur != sha else "wrong permissions"
            entry = _entry(dst, kind, sha, mode, member=member, component=cid, problem=problem)
            (hooks if kind == "hook" else entries).append(entry)
    return {"state": state, "entries": entries, "hooks": hooks}


def restore(store, bundle, plan):
    """Put recorded files back. Each write is atomic toward the recorded state and
    state.json does not change, so an interrupted restore is finished by running
    it again. What is replaced is kept under .gdh/replaced/."""
    wanted = plan["entries"] + plan["hooks"]
    store.ensure_state_dir()
    store.log.open()
    _stage(store, bundle, plan, None)
    kept = None
    records = dict((e["abs"], store.record(e["abs"])) for e in wanted if e["problem"] != "missing")
    if records:
        kept = store.p("replaced/" + re.sub(r"[^0-9A-Za-z]", "", utcnow()))
        durable_makedirs(kept)
        for path in sorted(records):
            store.backup_into(kept, path, records[path])
        atomic_write(os.path.join(kept, "index.json"), dumps({"schema": 1, "paths": records}))
    fault("restore-kept")
    for e in wanted:                              # hooks last
        _ensure_parent(store, e["abs"])
        _write_entry(store, e)
        store.log.log("restored %s (%s)" % (e["abs"], e["problem"]))
        fault("restore-file")
    _verify_entries(store, wanted)
    remove_stage(store)
    records = dict((c["id"], plan["state"]["components"][c["id"]])
                   for c in bundle.manifest["components"])
    failures = lifecycle.run_health(store, records, "install")
    if failures:
        lifecycle.raise_health(failures)
    return kept


# ------------------------------------------------------------------- install

def _journal(store, J, step):
    J["step"] = step
    store.write_journal(J)


def _stage(store, bundle, plan, J):
    sd = store.p("staging")
    durable_makedirs(sd)
    for e in plan["entries"] + plan["hooks"]:
        if "member" not in e:
            continue
        dest = os.path.join(sd, pathkey(e["abs"]))
        if e["kind"] in ("file", "hook"):
            store.validate_dst(e["abs"])
        else:
            store.validate_state_path(e["abs"])
        import hashlib
        h = hashlib.sha256()
        tmp, fd = store.open_temp(dest, 0o600)
        f = os.fdopen(fd, "wb")
        try:
            for chunk in bundle.chunks(e["member"]):
                h.update(chunk)
                f.write(chunk)
            f.flush()
            os.fsync(f.fileno())
        finally:
            f.close()
        if h.hexdigest() != e["sha"]:
            os.remove(tmp)
            raise VerifyFailure("staged %s failed re-verification" % e["member"])
        os.rename(tmp, dest)
        e["staged"] = dest


def _write_entry(store, e):
    if e["kind"] in ("file", "hook"):
        store.validate_dst(e["abs"])
    else:
        store.validate_state_path(e["abs"])
    hp = store.h(e["abs"])
    mode = int(e["mode"], 8)
    if "data" in e:
        atomic_write(hp, e["data"], mode)
    else:
        atomic_copy(e["staged"], hp, mode)


def _verify_entries(store, entries):
    for e in entries:
        cur = store.file_hash(e["abs"])
        if cur != e["sha"]:
            raise VerifyFailure("post-install verification failed for %s" % e["abs"])


def _publish_slot(store, n, records, label):
    directory = store.slot_dir(n)
    durable_makedirs(directory)
    for path in sorted(records):
        store.backup_into(directory, path, records[path])
    atomic_write(os.path.join(directory, "index.json"),
                 dumps({"schema": 1, "slot": n, "created": utcnow(), "paths": records,
                        "dirs": [], "bundle": label}))


def plan_sizes(bundle, plan):
    """New size of every file the plan writes, for the space preflight."""
    sizes = {}
    for e in plan["entries"] + plan["hooks"]:
        sizes[e["abs"]] = len(e["data"]) if "data" in e else bundle.size_of(e["member"])
    return sizes


def _progress(progress, phase, percent):
    if progress:
        progress(phase, percent)


def install(store, bundle, plan, progress=None):
    """Run the install transaction for a plan from make_plan()."""
    reset_faults()
    log = store.log
    state = plan["state"]
    slot = state.get("slot_counter", 0) + 1
    J = {"kind": "install", "bundle": bundle.manifest["id"], "version": bundle.manifest["version"],
         "first": plan["first"], "slot": slot, "dirs": [], "started": utcnow(), "step": "open",
         "installer": VERSION}
    lifecycle.check_writable(store, plan)
    lifecycle.check_space(store, plan, plan_sizes(bundle, plan))
    store.ensure_state_dir()
    log.open()
    log.log("install %s %s slot %d" % (J["bundle"], J["version"], slot))
    store.write_journal(J)
    _progress(progress, "installing", 0)
    try:
        fault("journal-open")
        _journal(store, J, "factory-snapshot")
        store.factory_add(plan["factory"])
        J["factory_paths"] = sorted(store.factory_index()["paths"])
        fault("factory-snapshot")
        _journal(store, J, "stage")
        _stage(store, bundle, plan, J)
        fault("stage")
        _journal(store, J, "backup")
        sdir = store.slot_dir(slot)
        state_abs = STATE_REL + "/state.json"
        tracked = ([e["abs"] for e in plan["entries"] + plan["hooks"]]
                   + plan["removals"] + plan.get("state_removals", []) + [state_abs])
        recs = {}
        for ap in sorted(set(tracked)):
            recs[ap] = store.record(ap)
        J["paths"] = sorted(recs)
        store.write_journal(J)
        # A slot becomes usable only once all backup entries are present.
        _publish_slot(store, slot, recs, bundle.manifest["id"])
        fault("backup")
        _journal(store, J, "dirs")
        miss = []
        for ap in sorted(set(tracked)):
            for d in store.missing_dirs(ap):
                if d not in miss and not (d == STATE_REL or d.startswith(STATE_REL + "/")):
                    miss.append(d)
        J["dirs"] = miss
        store.write_journal(J)
        for d in miss:                       # parents sort before children
            durable_makedirs(store.h(d))
        fault("dirs")
        _journal(store, J, "apply")
        _progress(progress, "installing", 40)
        for e in plan["entries"]:
            if e["kind"] == "file":
                _write_entry(store, e)
                fault("apply-file")
        for r in plan["removals"]:
            store.restore_path(r, store.factory_index()["paths"][r], store.p("factory"))
        for r in plan.get("state_removals", []):
            remove_if_exists(store.h(r))
        fault("remove-old")
        for e in plan["entries"]:
            if e["kind"] == "overlay":
                _ensure_parent(store, e["abs"])
                _write_entry(store, e)
                fault("overlay-write")
        for e in plan["entries"]:
            if e["kind"] in ("pins", "meta", "activation", "activation-sig"):
                _ensure_parent(store, e["abs"])
                _write_entry(store, e)
                if e["kind"] == "pins":
                    fault("pins-write")
        _journal(store, J, "verify")
        _verify_entries(store, plan["entries"])
        fault("verify")
        _journal(store, J, "hooks")
        for e in plan["hooks"]:
            _write_entry(store, e)
            fault("hook-enable")
        _verify_entries(store, plan["hooks"])
        _progress(progress, "checking-health", 70)
        _journal(store, J, "health")
        new_comps = dict((c["id"], c["record"]) for c in plan["comps"])
        failures = lifecycle.run_health(store, new_comps, "install")
        if failures:
            lifecycle.raise_health(failures)
        fault("health")
        _journal(store, J, "commit")
        new_state = {"schema": 1, "slot_counter": slot, "dirs": sorted(set(state.get("dirs", []) + miss)),
                     "components": dict(state["components"]), "installer": VERSION,
                     "updated": utcnow()}
        for c in plan["comps"]:
            r = dict(c["record"])
            r["installed"] = utcnow()
            r["slot"] = slot
            new_state["components"][c["id"]] = r
        if lifecycle.has_boot_probe(new_comps):
            new_state["pending"] = {"slot": slot, "bundle_id": J["bundle"],
                                    "bundle_version": J["version"], "boots": 0,
                                    "max_boots": lifecycle.DEFAULT_MAX_BOOTS,
                                    "components": sorted(new_comps)}
        idx = store.read_slot(slot)
        idx["dirs"] = miss
        atomic_write(os.path.join(sdir, "index.json"), dumps(idx))
        fault("state-commit")
        atomic_write(store.h(state_abs), dumps(new_state))
        remove_stage(store)
        fault("journal-close")
        store.remove_journal()
        log.log("install complete")
    except FaultInjected:
        raise
    except Exception as e:
        log.log("install failed: %s; rolling back" % (e,))
        # Staging is not needed to roll back; on a full disk it is the space
        # the rollback needs.
        remove_stage(store)
        # Preserve the journal for operator recovery if the slot itself is unusable.
        rollback_install(store, J)
        if not isinstance(e, GdhError) and lifecycle.is_disk_full(e):
            e = Refused("the unit ran out of space; the previous software was restored",
                        "insufficient-storage")
        lifecycle.history(store, "install-failed", bundle=J["bundle"], version=J["version"],
                          reason=getattr(e, "reason", "internal"), detail=str(e)[:300])
        raise e
    lifecycle.history(store, "installed", bundle=J["bundle"], version=J["version"], slot=slot,
                      pending="pending" in new_state,
                      downgrade=bool(plan.get("downgrades")))
    prune_slots(store)
    _progress(progress, "installed", 100)
    return new_state


def prune_slots(store, keep=lifecycle.SLOTS_KEPT):
    """Bound storage: drop rollback slots older than the newest `keep`."""
    for n in store.slot_numbers()[:-keep]:
        store.remove_tree(store.slot_dir(n))


def remove_stage(store):
    store.remove_tree(store.p("staging"))


def _restore_slot_paths(store, n, expected=None):
    """Restore every tracked path from slot n.

    A corrupt backup raises; the caller performs a documented whole-unit factory
    reset rather than leaving the journal (and the boot guard's safe mode) stuck.
    """
    sdir = store.slot_dir(n)
    if not os.path.isfile(os.path.join(sdir, "index.json")):
        return [], False
    try:
        idx = store.read_slot(n)
        paths = sorted(idx["paths"])
        if idx.get("slot") != n or not paths or (expected is not None and paths != expected):
            raise ValueError("slot path inventory mismatch")
    except (KeyError, TypeError, ValueError) as error:
        raise VerifyFailure("invalid rollback slot %d: %s" % (n, error))
    outside = [p for p in paths if not (p == STATE_REL or p.startswith(STATE_REL + "/"))]
    inside = [p for p in paths if p not in outside and p != STATE_REL + "/state.json"]
    last = [STATE_REL + "/state.json"] if STATE_REL + "/state.json" in idx["paths"] else []
    for ap in outside + inside + last:
        store.restore_path(ap, idx["paths"][ap], sdir)
    return idx.get("dirs", []), True


def _finish_restore(store, n, dirs):
    store.remove_dirs(dirs)
    remove_stage(store)
    if store.read_state() is None:
        store.cleanup_state_dir(keep_journal=True)
    else:
        store.remove_tree(store.slot_dir(n))


def rollback_install(store, J):
    """Undo an interrupted/failed install from its journal (idempotent)."""
    n = J.get("slot")
    if J.get("step") == "install-restored":
        _finish_restore(store, n, J["dirs"])
        store.remove_journal()
        return
    dirs, ok = _restore_slot_paths(store, n, expected=J.get("paths")) if n else ([], False)
    if not ok:
        # These steps precede the first destination write.
        if J.get("step") not in ("open", "factory-snapshot", "stage", "backup"):
            raise VerifyFailure("published install rollback slot is missing")
        remove_stage(store)
        if n:
            store.remove_tree(store.slot_dir(n))
        if store.read_state() is None:
            store.cleanup_state_dir(keep_journal=True)
        store.remove_journal()
        store.log.log("install rolled back (no slot published; no files applied)")
        return
    J["dirs"] = list(J.get("dirs", [])) + list(dirs)
    _journal(store, J, "install-restored")
    _finish_restore(store, n, J["dirs"])
    store.remove_journal()
    store.log.log("install rolled back")


# ------------------------------------------------------------------ rollback

def rollback(store, why="requested", auto=False):
    """gdh rollback: restore the previous slot (newest slot = rollback target)."""
    reset_faults()
    if store.journal() is not None:
        raise Refused("an interrupted transaction is present; run `gdh recover` first", "interrupted")
    nums = store.slot_numbers()
    if not nums:
        raise Refused("no rollback slot available")
    if not auto:                      # a failed health check must still go back
        check_keeps_recovery(store, rolling_back=True)
    n = nums[-1]
    J = {"kind": "rollback", "slot": n, "started": utcnow(), "step": "open", "auto": auto}
    store.log.open()
    store.log.log("rollback slot %d" % n)
    store.write_journal(J)
    fault("rollback-open")
    _do_rollback(store, J)
    lifecycle.history(store, "rolled-back", slot=n, why=why)


def _do_rollback(store, J):
    n = J["slot"]
    if J.get("step") != "rollback-restored":
        dirs, ok = _restore_slot_paths(store, n)
        if not ok:
            raise VerifyFailure("rollback slot %d is missing" % n)
        fault("rollback-restore")
        J["dirs"] = dirs
        _journal(store, J, "rollback-restored")
    _finish_restore(store, n, J["dirs"])
    fault("rollback-final")
    store.remove_journal()
    store.log.log("rollback complete")


# ----------------------------------------------------------------- uninstall

def uninstall(store, comp_ids=None, all_=False):
    reset_faults()
    state = store.read_state()
    if state is None:
        raise Refused("nothing is installed (no state.json)")
    if store.journal() is not None:
        raise Refused("an interrupted transaction is present; run `gdh recover` first", "interrupted")
    have = sorted(state["components"])
    ids = have if all_ else sorted(comp_ids or [])
    if not ids:
        raise Refused("name a component or use --all (installed: %s)" % ", ".join(have))
    for i in ids:
        if i not in state["components"]:
            raise Refused("component %s is not installed (installed: %s)" % (i, ", ".join(have)))
    if not all_:
        check_keeps_recovery(store, remove=ids)
    remaining = [c for c in have if c not in ids]
    if remaining:
        if state.get("pending"):
            raise Refused("an update is waiting to be confirmed; confirm it, roll it back, or "
                          "uninstall everything", "update-pending")
        lifecycle.check_component_graph(
            dict((c, state["components"][c]) for c in remaining))
    hooks, files, ovfiles, actfiles, targets = [], [], [], [], []
    for cid in ids:
        c = state["components"][cid]
        hooks += sorted(c.get("hooks", {}))
        files += sorted(c.get("files", {}))
        ovfiles += [o["file"] for o in c.get("overlays", {}).values()]
        targets += list(c.get("overlays", {}))
        act = c.get("activation")
        if act:
            actfiles += [act["json"], act["sig"]]
    store.log.open()
    store.log.log("uninstall %s%s" % (",".join(ids), " (all)" if not remaining else ""))
    J = {"kind": "uninstall", "ids": ids, "full": not remaining, "hooks": hooks, "files": files,
         "overlay_files": ovfiles, "activation_files": actfiles, "overlay_targets": targets,
         "dirs": list(state.get("dirs", [])), "started": utcnow(), "step": "open"}
    if remaining:
        J["slot"] = state["slot_counter"] + 1
    store.write_journal(J)
    fault("uninstall-open")
    _do_uninstall(store, J)
    lifecycle.history(store, "uninstalled", components=ids, all=not remaining)


def _do_uninstall(store, J):
    """Idempotent roll-forward; safe to re-run from a journal."""
    if J.get("step") == "uninstall-verified":
        store.cleanup_state_dir(keep_journal=True)
        fault("uninstall-final")
        store.remove_journal()
        return
    if J.get("slot") and J["step"] == "open":
        # No files have changed yet. A retry can replace an unfinished backup.
        n = J["slot"]
        store.remove_tree(store.slot_dir(n))
        paths = J["hooks"] + J["files"] + J["overlay_files"] + J.get("activation_files", [])
        paths += [STATE_REL + "/state.json", STATE_REL + "/pins.env"]
        records = dict((path, store.record(path)) for path in set(paths))
        _publish_slot(store, n, records, "partial-uninstall")
        _journal(store, J, "uninstall-apply")
    fidx = store.factory_index()["paths"]
    fdir = store.p("factory")
    for sect, step in (("hooks", "uninstall-hooks"), ("files", "uninstall-files")):
        for ap in J[sect]:
            if ap not in fidx:
                raise VerifyFailure("factory record missing for %s" % ap)
            store.restore_path(ap, fidx[ap], fdir)
        fault(step)
    for f in J["overlay_files"] + J.get("activation_files", []):
        remove_if_exists(store.h(f))
    fault("uninstall-overlays")
    state = store.read_state()
    if J["full"]:
        store.remove_dirs(J["dirs"])
        final_check(store, J, fidx)
        fault("uninstall-state")
        _journal(store, J, "uninstall-verified")
        store.cleanup_state_dir(keep_journal=True)
        fault("uninstall-final")
        store.remove_journal()
    else:
        if state is not None:
            for cid in J["ids"]:
                state["components"].pop(cid, None)
            store.remove_dirs(J["dirs"])
            state["dirs"] = [d for d in state.get("dirs", []) if os.path.isdir(store.h(d))]
            state["updated"] = utcnow()
            atomic_write(store.p("pins.env"), pins_text(state["components"]), 0o644)
            if J.get("slot"):
                state["slot_counter"] = J["slot"]
            final_check(store, J, fidx)
            fault("uninstall-state")
            atomic_write(store.p("state.json"), dumps(state))
        fault("uninstall-final")
        store.remove_journal()
    store.log.log("uninstall complete")


def final_check(store, J, fidx):
    for ap in J["hooks"] + J["files"]:
        rec = fidx.get(ap)
        if rec is None:
            raise VerifyFailure("factory record missing for %s" % ap)
        if store.file_hash(ap) != rec["hash"] or (rec.get("mode") and
                                                 mode_str(store.h(ap)) != rec["mode"]):
            raise VerifyFailure("uninstall verification failed: %s does not match its pre-install record" % ap)
    for ap in J.get("overlay_targets", []):
        if ap not in fidx or store.file_hash(ap) != fidx[ap]["hash"]:
            raise VerifyFailure("factory UI preimage differs or is missing: %s" % ap)
    for f in J["overlay_files"] + J.get("activation_files", []):
        if os.path.lexists(store.h(f)):
            raise VerifyFailure("overlay/activation file still present: %s" % f)


# ------------------------------------------------------------------- recover

def recover(store, force=False):
    """Finish or roll back an interrupted transaction. Returns True if one was handled.

    `force` is a last-resort escape when the factory snapshot itself is corrupt:
    it clears the journal and installer state after logging the failure. It does
    not invent file content; the callsite must report that manual recovery may be
    needed.
    """
    reset_faults()
    J = store.journal()
    if J is None:
        return False
    lifecycle.history(store, "recovering", kind=J.get("kind"), step=J.get("step"))
    store.log.open()
    store.log.log("recover: found %s journal at step %s" % (J.get("kind"), J.get("step")))
    kind = J.get("kind")
    try:
        if kind == "install":
            if J.get("step") != "factory-restored":
                try:
                    rollback_install(store, J)
                    return True
                except VerifyFailure as error:
                    store.log.log("slot backup unusable (%s); resetting to factory" % error)
                    store.restore_factory(J.get("dirs", []), J.get("factory_paths"))
                    _journal(store, J, "factory-restored")
            store.cleanup_state_dir(keep_journal=True)
            store.remove_journal()
        elif kind == "rollback":
            try:
                _do_rollback(store, J)
            except VerifyFailure as error:
                if not J.get("auto"):
                    raise
                store.log.log("slot backup unusable (%s); resetting to factory" % error)
                store.restore_factory(J.get("dirs", []), None)
                store.cleanup_state_dir(keep_journal=True)
                store.remove_journal()
        elif kind == "uninstall":
            _do_uninstall(store, J)
        else:
            raise Refused("unknown journal kind %r" % (kind,))
    except VerifyFailure as error:
        if not force:
            raise
        store.log.log("recover --force: clearing journal/state after: %s" % error)
        store.cleanup_state_dir(keep_journal=True)
        store.remove_journal()
        return "abandoned"
    return True

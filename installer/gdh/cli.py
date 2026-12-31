# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""gdh command line (Python 2.6 compatible: optparse, no argparse)."""
import glob
import optparse
import os
import re
import subprocess
import sys

from . import VERSION, catalog, compat, core, gate, lifecycle, probe as probe_mod, retain, txn, update as update_mod
from .bundle import deps_exact, load_trusted, open_bundle, write_tar
from .errors import (EXIT_OK, EXIT_RECOVERED, EXIT_VERIFY, FaultInjected, GdhError, Incompatible,
                     Refused, VerifyFailure)
from .sha import sha256_bytes, sha256_file
from .policy import ALLOWED_OVERLAY_PREFIXES, FIXTURE_KEY_ID
from .state import STATE_REL, Store, atomic_write
from .messages import explain
from .util import PY3, dumps, err, host_path, loads, out, stamp, to_bytes, utcnow

PKG_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_MEDIA = update_mod.DEFAULT_MEDIA

# ---------------------------------------------------------------- redaction
_MAC = re.compile(r"(?<![0-9A-Fa-f:-])(?:[0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}(?![0-9A-Fa-f:-])")
_IPV4 = re.compile(r"(?<![\d.])(?:(?:25[0-5]|2[0-4]\d|1?\d?\d)\.){3}(?:25[0-5]|2[0-4]\d|1?\d?\d)(?![\d.])")
_IPV6 = re.compile(r"(?<![0-9A-Fa-f:])(?:(?:[0-9A-Fa-f]{1,4}:){7}[0-9A-Fa-f]{1,4}|"
                   r"(?:[0-9A-Fa-f]{1,4}:){1,6}(?::[0-9A-Fa-f]{1,4}){1,6}|(?:[0-9A-Fa-f]{1,4}:){1,7}:|"
                   r"::(?:[0-9A-Fa-f]{1,4}:){0,6}[0-9A-Fa-f]{1,4})(?![0-9A-Fa-f:])")
_SERIAL = re.compile(r"(?i)\b(serial(?:[ _-]?(?:no|number|num))?|vin|imei|ssid|psk|passphrase|token|"
                     r"password|pairing[ _-]?key)(\"?\s*[:=]\s*\"?)([^\s\",;]+)")
_VIN = re.compile(r"\b[A-HJ-NPR-Z0-9]{17}\b")


def redact(text):
    text = _SERIAL.sub(lambda m: m.group(1) + m.group(2) + "<REDACTED>", text)
    text = _MAC.sub("<MAC>", text)
    text = _IPV6.sub("<IP>", text)
    text = _IPV4.sub("<IP>", text)

    def vin(m):
        s = m.group(0)
        return s if re.match(r"^[0-9a-f]+$", s) or not (re.search(r"\d", s) and re.search(r"[A-Z]", s)) \
            else "<VIN>"
    return _VIN.sub(vin, text)


# --------------------------------------------------------------------- helpers

def trusted_keys(store, opts):
    if opts.keys:
        dirs = list(opts.keys)
    elif os.environ.get("GDH_TRUSTED_KEYS"):
        dirs = os.environ["GDH_TRUSTED_KEYS"].split(os.pathsep)
    else:
        dirs = [os.path.join(PKG_DIR, "trusted_keys")]
    dirs.append(store.p("trusted_keys"))
    keys = load_trusted(dirs)
    if store.root in ("", "/"):
        keys.pop(FIXTURE_KEY_ID, None)
    rp = store.p("revoked_keys")
    if os.path.exists(rp):
        f = open(rp)
        try:
            for kid in f.read().split():
                keys.pop(kid, None)
        finally:
            f.close()
    return keys


def load_verified(store, opts, path):
    if not os.path.isfile(path):
        raise Refused("bundle not found: %s" % path)
    keys = trusted_keys(store, opts)
    if not keys:
        raise Refused("no trusted keys configured (see installer/trusted_keys/README.md)")
    b = open_bundle(path)
    b.verify(keys)
    expected = getattr(opts, "expected_sha256", None)
    if expected is not None and sha256_file(path) != expected:
        raise Refused("the reviewed package changed. Check the drive and review again")
    select_components(b, opts)
    return b


def selected_ids(opts):
    text = getattr(opts, "components", None)
    if text is None:
        return None
    ids = sorted(set(i for i in text.split(",") if i))
    if not ids:
        raise Refused("--components needs at least one component id")
    return ids


def select_components(b, opts):
    """Act on a subset of a verified package.  The signature covers the whole
    package; every gate, dependency and space check then runs on the subset."""
    ids = selected_ids(opts)
    if ids is None:
        return
    have = dict((c["id"], c) for c in b.manifest["components"])
    for i in ids:
        if i not in have:
            raise Refused("this package has no component %s" % i, "no-update-found")
    b.manifest["components"] = [c for c in b.manifest["components"] if c["id"] in ids]


def run_gate(store, opts, b):
    m = b.manifest
    extra = []
    for c in m["components"]:
        extra += list(deps_exact(c).keys()) + list(c.get("deps", {}).get("behaviour", []))
    paths = probe_mod.profile_paths(m["profiles"], extra)
    pr = trusted_probe(store, paths)
    res = gate.evaluate(m["profiles"], m["components"], pr, opts.allow_unproven)
    return pr, res


def print_gate(res):
    out("gate: kernel %s; matched profiles: %s" % (res.get("kernel"), ", ".join(res["matched"]) or "none"))
    for cid, v in sorted(res["components"].items()):
        out("  %-8s %s" % (v["verdict"], cid))
    for r in res["reasons"]:
        out("  - " + r)


def summarize(b):
    m = b.manifest
    out("bundle %s %s (%s), signed by key %s" % (m["id"], m["version"], m["created"], b.key_id))
    for c in m["components"]:
        out("  component %s %s: %d file(s), %d overlay(s), %d hook(s)" % (
            c["id"], c["version"], len(c["files"]), len(c["overlays"]), len(c["hooks"])))


# -------------------------------------------------------------------- commands

def cmd_verify(store, opts, args):
    if len(args) != 1:
        raise Refused("usage: gdh verify BUNDLE")
    b = load_verified(store, opts, args[0])
    summarize(b)
    out("OK: signature, hashes, schema and path policy verified")
    return EXIT_OK


def cmd_probe(store, opts, args):
    profiles = []
    if opts.bundle:
        profiles = load_verified(store, opts, opts.bundle).manifest["profiles"]
    pr = probe_mod.probe(store.root, probe_mod.profile_paths(profiles))
    data = dumps(pr)
    if opts.out:
        f = open(opts.out, "wb")
        try:
            f.write(data)
        finally:
            f.close()
        out("probe written to %s" % opts.out)
    else:
        sys.stdout.write(data.decode("utf-8"))
    return EXIT_OK


def _plan(store, opts, args, verb):
    if len(args) != 1:
        raise Refused("usage: gdh %s BUNDLE" % verb)
    b = load_verified(store, opts, args[0])
    summarize(b)
    pr, res = run_gate(store, opts, b)
    print_gate(res)
    if not res["ok"]:
        raise Incompatible("unsupported or unproven unit: nothing was changed")
    if opts.allow_unproven:
        out("WARNING: --allow-unproven is a development override")
    if verb != "install" and opts.adopt:
        raise Refused("existing files are taken over only by `gdh install --adopt`")
    plan = txn.make_plan(store, b, pr, opts.allow_downgrade, opts.adopt)
    for line in txn.describe_plan(plan):
        out(line)
    if not plan["noop"]:
        lifecycle.check_writable(store, plan)
        for n in lifecycle.check_space(store, plan, txn.plan_sizes(b, plan)):
            out("space near %s: need %d KiB, %d KiB free"
                % (n["path"], n["need"] // 1024, n["free"] // 1024))
    return b, plan


def installed_selection(store, b):
    """--keep-selection: what is installed, plus the Manager; None on a bare unit."""
    have = (store.read_state() or {}).get("components", {})
    if not have:
        return None
    offered = dict((c["id"], c) for c in b.manifest["components"])
    ids = set(c for c in offered if c in have or c == "manager")
    added = list(ids)
    while added:          # what a newer version now needs comes with it
        for req in offered[added.pop()].get("requires", []):
            need = req["component"]
            if need in offered and need not in ids:
                ids.add(need)
                added.append(need)
    ids = sorted(ids)
    if not ids:
        raise Refused("nothing on this drive updates what is installed", "no-update-found")
    return ids


def damaged(store, cid):
    """True when an installed app's files no longer match what was recorded."""
    rec = (store.read_state() or {}).get("components", {}).get(cid)
    return bool(rec and txn.installed_integrity(store, {"components": {cid: rec}}, modes=True))


def refuse_other_version_repair(store, b, ids):
    """A damaged app is put back only from its installed version: say so."""
    have = (store.read_state() or {}).get("components", {})
    for c in b.manifest["components"]:
        rec = have.get(c["id"])
        if c["id"] in ids and rec and rec["version"] != c["version"] and damaged(store, c["id"]):
            raise Refused("%s %s is damaged and this drive has %s; use the drive that installed %s"
                          % (c["id"], rec["version"], c["version"], rec["version"]),
                          "repair-version")


def damaged_plans(store, opts, path, b):
    """[(bundle, plan)] for installed apps in `b` whose files this exact version can
    put back."""
    have = (store.read_state() or {}).get("components", {})
    found = []
    same = [c["id"] for c in b.manifest["components"]
            if have.get(c["id"], {}).get("version") == c["version"] and damaged(store, c["id"])]
    for cid in same:
        one = optparse.Values(dict(vars(opts), components=cid))
        part = load_verified(store, one, path)
        plan = txn.make_restore_plan(store, part)
        if plan["entries"] or plan["hooks"]:
            found.append((part, plan))
    return found


def selection_key(store, ids):
    # A bare install means all components. Do not let approval for a subset
    # silently widen if a concurrent removal changes installed_selection().
    # The installed set is part of it: the retained list shown was made from it.
    text = "bare" if ids is None else "installed:" + ",".join(ids)
    return sha256_bytes((text + "\n" + retain.digest(retain.installed(store))).encode("utf-8"))


def print_retained(store, components, repairs=()):
    """The set this change leaves behind, and what an approval must still match."""
    for text in retain.of_bundle(store, components, repairs):
        out(text)
    out("installed-sha256 " + retain.digest(retain.installed(store)))


def cmd_check(store, opts, args):
    retain.require_installed(store, opts.expected_installed)
    if opts.keep_selection and len(args) == 1:
        if not opts.expected_sha256 and os.path.isfile(args[0]):
            opts.expected_sha256 = sha256_file(args[0])
        b = load_verified(store, opts, args[0])
        ids = installed_selection(store, b)
        out_key = selection_key(store, ids)
        if ids:
            opts.components = ",".join(ids)
            b = load_verified(store, opts, args[0])
            refuse_other_version_repair(store, b, ids)
            repairs = damaged_plans(store, opts, args[0], b)
            if repairs:
                summarize(b)          # the Installer app requires this line
                res = run_gate(store, opts, b)[1]
                print_gate(res)
                if not res["ok"]:
                    raise Incompatible("; ".join(res["reasons"]))
                print_retained(store, b.manifest["components"],
                               [c["id"] for part, _plan_ in repairs
                                for c in part.manifest["components"]])
                out("selection-sha256 " + out_key)
                out("archive-sha256 " + opts.expected_sha256)
                out("check OK: damaged files will be put back first; no writes were made")
                return EXIT_OK
    checked = _plan(store, opts, args, "check")[0]
    print_retained(store, checked.manifest["components"])
    if opts.keep_selection:
        out("selection-sha256 " + out_key)
        out("archive-sha256 " + opts.expected_sha256)
    out("check OK: no writes were made")
    return EXIT_OK


def confirm(opts):
    if opts.yes:
        return
    if not sys.stdin.isatty():
        raise Refused("confirmation required: re-run with --yes (vehicle must be parked, engine off "
                      "or accessory with stable power)")
    out("The vehicle must be PARKED. Type 'install' to continue:")
    if sys.stdin.readline().strip() != "install":
        raise Refused("not confirmed")


def mounted_overlay_targets(store):
    """The factory UI mount points actually active right now, by /proc/mounts."""
    targets = []
    try:
        with open(store.h("/proc/mounts")) as mounts:
            for entry in mounts:
                fields = entry.split()
                if len(fields) > 1 and fields[1].startswith(ALLOWED_OVERLAY_PREFIXES):
                    targets.append(fields[1])
    except IOError:
        if store.root in ("", "/"):
            raise Refused("cannot verify factory UI mounts; no changes made")
    return targets


def require_unmounted(store):
    """A maintenance boot must expose the factory preimages before any write."""
    if mounted_overlay_targets(store):
        raise Refused("factory UI overlay is mounted; reboot into maintenance mode first",
                      "overlay-mounted")


def overlay_is_mounted(store):
    return bool(mounted_overlay_targets(store))


def trusted_probe(store, paths):
    """Like probe.probe(), but for a path currently hidden behind one of gdh's
    own factory UI overlays, substitute the one fact a live read cannot
    currently supply: the stock hash recorded when that overlay was applied,
    which only ever happens unmounted (see require_unmounted() in cmd_install
    and run_staged()'s install action, the only writers of state.json's
    `overlays` records).

    This is the single place `gdh check`'s and `gdh install`'s strict gate
    gets its file readings, so it is what makes a second, later `check`
    correct once anything is installed and the car has rebooted (the normal
    running state) -- gdh update's own deferred-to-boot gate benefits too,
    unchanged, since cmd_boot's run_staged always runs before any overlay is
    mounted.

    The substitution requires two independently-recorded facts to agree, not
    one: state.json's own overlay record for the path (written when the
    overlay was applied) AND the separate factory snapshot index every
    install writes before touching anything (factory_add(), used for
    uninstall/recover and unrelated to overlays). A path is left with no
    reading at all -- the same as a file that does not exist -- whenever
    either is missing, the two disagree, or the live mounted content no
    longer matches the recorded result hash (the overlay, one of the two
    records, or the mount itself was tampered with or is stale), or the mount
    is not one gdh recognises at all (an unexpected mount). The gate's own
    "missing reading" / "no profile matches" handling then refuses, exactly
    as it does for any other unreadable fingerprinted path; nothing here can
    turn an unverifiable path into an accepted one.
    """
    mounted = mounted_overlay_targets(store)
    pr = probe_mod.probe(store.root, paths)
    if not mounted:
        return pr
    known = {}
    for c in (store.read_state() or {}).get("components", {}).values():
        known.update(c.get("overlays", {}))
    factory_paths = store.factory_index()["paths"]
    for t in mounted:
        if t not in pr["hashes"]:
            continue
        ov = known.get(t)
        fidx = factory_paths.get(t)
        trusted = False
        if (ov is not None and fidx is not None and fidx.get("copy")
                and fidx.get("hash") == ov.get("stock_sha256")):
            try:
                trusted = store.file_hash(t) == ov.get("result_sha256")
            except Refused:
                trusted = False
        pr["hashes"][t] = ov["stock_sha256"] if trusted else None
    return pr


def cmd_install(store, opts, args):
    require_unmounted(store)
    b, plan = _plan(store, opts, args, "install")
    if plan["noop"]:
        return EXIT_OK
    confirm(opts)
    state = _install_locked(store, opts, args, b)
    if state is None:
        return EXIT_OK
    out("installed. rollback target: slot %d; `gdh status` shows integrity" %
        state["slot_counter"])
    if state.get("pending"):
        out("this update is PENDING: it is rolled back automatically unless its health check "
            "passes after the next start")
    if any(c.get("overlays") for c in state["components"].values()):
        out("overlays are staged under .gdh; they become active at the next boot when the "
            "boot guard applies the pins")
    return EXIT_OK


def _install_locked(store, opts, args, b, progress=None):
    """Re-plan under the lock and run the transaction; None when nothing to do."""
    confirmed_bundle = (b.key_id, b.signed_digest)
    # Re-plan under the lock: another gdh may have changed the tree after the
    # preflight.  A gate/plan refusal here still leaves no state behind.
    with store.lock():
        return _install_under_lock(store, opts, args, confirmed_bundle, progress)


def touches_factory_screens(store, b):
    """True when installing `b` changes, or could change, a factory screen."""
    have = (store.read_state() or {}).get("components", {})
    return any(c.get("overlays") or have.get(c["id"], {}).get("overlays")
               for c in b.manifest["components"])


def _install_under_lock(store, opts, args, confirmed_bundle, progress, live=False):
    if not live:
        require_unmounted(store)
    retain.require_installed(store, opts.expected_installed)
    b, plan = _plan(store, opts, args, "install")
    if (b.key_id, b.signed_digest) != confirmed_bundle:
        raise Refused("signed bundle changed after confirmation; run check again")
    if plan["noop"]:
        return None
    txn.install(store, b, plan, progress)
    update_mod.clear_staged(store)
    return store.read_state()


def cmd_restore(store, opts, args):
    """Put an installed component's damaged files back from its own package."""
    if len(args) != 1 or selected_ids(opts) is None:
        raise Refused("usage: gdh restore BUNDLE --components ID[,ID]")
    # Only a component's own files and hooks are written, never a factory UI
    # target, so this is safe in the normal running state with overlays mounted.

    retain.require_installed(store, opts.expected_installed)

    def planned():
        b = load_verified(store, opts, args[0])
        select_components(b, opts)
        res = run_gate(store, opts, b)[1]
        print_gate(res)
        if not res["ok"]:
            raise Incompatible("unsupported or unproven unit: nothing was changed")
        return b, txn.make_restore_plan(store, b)

    b, plan = planned()
    wanted = plan["entries"] + plan["hooks"]
    if not wanted:
        out("nothing to restore: the installed files match this package")
        return EXIT_OK
    for e in wanted:
        out("  restore %s (%s)" % (e["abs"], e["problem"]))
    confirm(opts)
    with store.lock():
        retain.require_installed(store, opts.expected_installed)
        b, plan = planned()
        kept = txn.restore(store, b, plan)
    out("restored %d file(s)" % len(plan["entries"] + plan["hooks"]))
    if kept:
        out("the replaced files were kept in %s" % kept)
    return EXIT_OK


def staged_expectation(opts):
    if opts.expected_installed is None:
        return {}
    return {"expected_installed": opts.expected_installed}


def cmd_preview(store, opts, args):
    """What a removal, roll back or recovery leaves behind. Writes nothing."""
    what, ids = (args[0] if args else ""), args[1:]
    if what == "uninstall" and (opts.all or ids) and not (opts.all and ids):
        lines = retain.of_removal(store, None if opts.all else ids)
        if not opts.all:
            txn.check_keeps_recovery(store, remove=ids)
            lifecycle.check_component_graph(dict(
                (k, v) for k, v in retain.installed(store).items() if k not in ids))
    elif what == "rollback" and not ids:
        lines = retain.of_rollback(store)
        txn.check_keeps_recovery(store, rolling_back=True)
    elif what == "recover" and not ids:
        lines = retain.current(store)
        journal = store.journal()
        out("interrupted " + (journal.get("kind") if journal else "none"))
    else:
        raise Refused("usage: gdh preview uninstall ID.. | uninstall --all | rollback | recover")
    for text in lines:
        out(text)
    out("installed-sha256 " + retain.digest(retain.installed(store)))
    return EXIT_OK


def cmd_compat(store, opts, args):
    """Report files already here that this package would use. Writes nothing."""
    if len(args) != 1:
        raise Refused("usage: gdh compat BUNDLE [--components a,b]")
    b = load_verified(store, opts, args[0])
    summarize(b)
    res = run_gate(store, opts, b)[1]
    print_gate(res)
    state = store.read_state()
    blocked = False
    if store.journal() is not None:
        out("problem\tan interrupted change is present; recover it first")
        blocked = True
    for target in mounted_overlay_targets(store):
        known = [o for c in (state or {}).get("components", {}).values()
                 for o in c.get("overlays", {}) if o == target]
        if not known:
            out("problem\ta factory screen is replaced by something gdh did not install: %s; "
                "installing needs a start without it" % target)
            blocked = True
    for comp in b.manifest["components"]:
        disposition, rows, token, blockers = compat.inspect(store, comp, state)
        out("component\t%s\t%s" % (comp["id"], disposition))
        for dst, kind, detail in rows:
            out("path\t%s\t%s\t%s\t%s" % (comp["id"], dst, kind, detail))
        for text in blockers:
            out("blocker\t%s\t%s" % (comp["id"], text))
        if token:
            out("approve\t%s\t--adopt %s=%s" % (comp["id"], comp["id"], token))
        blocked = blocked or disposition == "blocked"
    shipped = set(f["dst"] for c in b.manifest["components"] for f in c["files"] + c["hooks"])
    for path, label in compat.KNOWN_UNMANAGED:
        if path not in shipped and os.path.lexists(store.h(path)):
            out("untouched\t%s\t%s" % (path, label))
    out("compat OK: no writes were made" if res["ok"] and not blocked
        else "compat: review needed; no writes were made")
    return EXIT_OK if res["ok"] and not blocked else Refused.code


def cmd_uninstall(store, opts, args):
    if opts.all and args:
        raise Refused("use either COMPONENT or --all")
    if store.read_state() is None and store.journal() is None:
        if opts.all:
            out("nothing is installed; nothing to do")
            return EXIT_OK
        raise Refused("nothing is installed (no state.json)")
    confirm(opts)
    retain.require_installed(store, opts.expected_installed)
    if opts.at_restart and overlay_is_mounted(store):
        if not opts.all and not args:
            raise Refused("name a component or use --all")
        with store.lock():
            if not opts.all:
                # Refuse now what would only be refused after the restart.
                state = store.read_state() or store.empty_state()
                for i in args:
                    if i not in state["components"]:
                        raise Refused("component %s is not installed" % i)
                txn.check_keeps_recovery(store, remove=args)
                lifecycle.check_component_graph(dict(
                    (k, v) for k, v in state["components"].items() if k not in args))
            update_mod.stage(store, "uninstall", all=bool(opts.all), components=list(args),
                             **staged_expectation(opts))
        out("will be removed at the next start; restart the unit")
        return EXIT_OK
    require_unmounted(store)
    with store.lock():
        require_unmounted(store)
        retain.require_installed(store, opts.expected_installed)
        txn.uninstall(store, args, all_=opts.all)
        update_mod.clear_staged(store)
    out("uninstalled; tracked files were verified against their pre-install records")
    return EXIT_OK


def cmd_rollback(store, opts, args):
    if not store.slot_numbers():
        raise Refused("no rollback slot available")
    confirm(opts)
    retain.require_installed(store, opts.expected_installed)
    if opts.at_restart and overlay_is_mounted(store):
        with store.lock():
            txn.check_keeps_recovery(store, rolling_back=True)
            update_mod.stage(store, "rollback", **staged_expectation(opts))
        out("the previous version will be restored at the next start; restart the unit")
        return EXIT_OK
    require_unmounted(store)
    with store.lock():
        require_unmounted(store)
        retain.require_installed(store, opts.expected_installed)
        txn.rollback(store)
        update_mod.clear_staged(store)
    out("rolled back to the previous slot")
    return EXIT_OK


def status_path(store, opts):
    return opts.status_file or store.p("logs", update_mod.STATUS_NAME)


def cmd_recover(store, opts, args):
    """`--at-restart` (and only then) is handled entirely here, before main()'s
    generic mutating dispatch would otherwise refuse outright while mounted: see
    the special case in main() below. The non-staged path is unchanged and still
    runs inside that dispatch's own require_unmounted()/lock()."""
    if opts.at_restart and overlay_is_mounted(store):
        if store.journal() is None:
            out("nothing to recover")
            return EXIT_OK
        with store.lock():
            update_mod.stage(store, "recover", force=bool(opts.force))
        out("the interrupted transaction will be finished or undone at the next "
            "start; restart the unit")
        return EXIT_OK
    result = txn.recover(store, force=opts.force)
    update_mod.close_interrupted(store, status_path(store, opts), out)
    if result == "abandoned":
        err("recovery abandoned after verification failure; manual restoration required")
        return EXIT_VERIFY
    if result:
        out("recovered from an interrupted transaction (state is consistent)")
        return EXIT_RECOVERED
    out("nothing to recover")
    return EXIT_OK


def status_report(store):
    """Everything `status --json` says."""
    journal = store.journal()
    state = store.read_state()
    rep = {"schema": 1, "installer": VERSION, "installed": state is not None, "components": {},
           "pending": None, "interrupted": journal and {"kind": journal.get("kind"),
                                                        "step": journal.get("step")},
           "integrity": [], "overlays": {}, "slots": store.slot_numbers(),
           "history": lifecycle.read_history(store), "last_update": None,
           "staged": update_mod.read_staged(store)}
    p = store.p("logs", update_mod.STATUS_NAME)
    if os.path.isfile(p):
        try:
            rep["last_update"] = loads(_read_text(p))
        except ValueError:
            pass
    if state is None:
        return rep
    rep["pending"] = state.get("pending")
    for cid, c in state["components"].items():
        rep["components"][cid] = dict((k, c.get(k)) for k in
                                      ("version", "bundle_id", "bundle_version", "slot", "installed"))
    if journal is None:
        rep["integrity"] = txn.installed_integrity(store, state)
        for cid, c in state["components"].items():
            for target, ov in c.get("overlays", {}).items():
                cur = store.file_hash(target)
                rep["overlays"][target] = "active" if cur == ov["result_sha256"] else (
                    "pending-boot" if cur == ov["stock_sha256"] else "inactive")
    return rep


def cmd_status(store, opts, args):
    if opts.json:
        rep = status_report(store)
        sys.stdout.write(dumps(rep).decode("utf-8"))
        if rep["interrupted"]:
            return Refused.code
        return VerifyFailure.code if rep["integrity"] else EXIT_OK
    if store.journal() is not None:
        out("INTERRUPTED TRANSACTION present (%s); run `gdh recover`" % store.journal().get("kind"))
        return Refused.code
    state = store.read_state()
    if state is None:
        out("not installed")
        return EXIT_OK
    out("gdh %s state: slot_counter=%d, slots=%s" % (state.get("installer"), state["slot_counter"],
                                                    store.slot_numbers()))
    for cid in sorted(state["components"]):
        c = state["components"][cid]
        out("  %s %s (bundle %s %s, slot %s): %d file(s), %d hook(s), %d overlay(s)" % (
            cid, c["version"], c["bundle_id"], c["bundle_version"], c.get("slot"),
            len(c["files"]), len(c["hooks"]), len(c["overlays"])))
    staged = update_mod.read_staged(store)
    if staged:
        out("  STAGED: %s runs at the next start" % staged.get("action"))
    probs = txn.installed_integrity(store, state)
    for p in probs:
        out("  INTEGRITY: " + p)
    if state.get("pending"):
        out("  PENDING: %s %s awaits a health check (%d unconfirmed start(s))" % (
            state["pending"]["bundle_id"], state["pending"]["bundle_version"],
            state["pending"]["boots"]))
    for cid in sorted(state["components"]):
        for target, ov in sorted(state["components"][cid].get("overlays", {}).items()):
            cur = store.file_hash(target)
            if cur == ov["result_sha256"]:
                out("  overlay active: %s" % target)
            elif cur == ov["stock_sha256"]:
                out("  overlay pending boot: %s (target still stock)" % target)
            else:
                out("  overlay INACTIVE: %s (target hash changed; boot guard will skip it)" % target)
    out("integrity: %s" % ("OK" if not probs else "FAILED"))
    return EXIT_OK if not probs else VerifyFailure.code


def _read_text(p):
    f = open(p, "rb")
    try:
        return f.read().decode("utf-8", "replace")
    finally:
        f.close()


def cmd_report(store, opts, args):
    if not opts.out:
        raise Refused("usage: gdh report --out DIR")
    if not os.path.isdir(opts.out):
        os.makedirs(opts.out)
    items = []
    sd = store.p()
    cands = ["state.json", "journal.json", "pins.env", "last_probe.json"]
    cands += ["logs/" + n for n in sorted(os.listdir(os.path.join(sd, "logs")))] \
        if os.path.isdir(os.path.join(sd, "logs")) else []
    cands += ["factory/index.json"]
    for n in store.slot_numbers():
        cands.append("slots/%d/index.json" % n)
    for rel in cands:
        p = os.path.join(sd, rel)
        if os.path.isfile(p):
            items.append((rel, to_bytes(redact(_read_text(p)))))
    pr = probe_mod.probe(store.root, probe_mod.DEFAULT_PATHS)
    items.append(("probe-now.json", to_bytes(redact(dumps(pr).decode("utf-8")))))
    items.append(("REPORT.txt", to_bytes("gdh %s report %s\nredacted: MAC, IPv4/IPv6, serial/VIN/token-like "
                                         "values\n" % (VERSION, stamp()))))
    path = os.path.join(opts.out, "gdh-report-%s.tar" % stamp())
    write_tar(path, items, 0)
    out("report written to %s" % path)
    return EXIT_OK


def _save_state(store, state):
    atomic_write(store.p("state.json"), dumps(state))


def auto_rollback(store, why):
    """Undo an unconfirmed update.  A corrupt slot falls back to factory state."""
    update_mod.clear_inbox(store)
    try:
        txn.rollback(store, why=why, auto=True)
    except VerifyFailure as error:
        store.log.log("slot backup unusable (%s); resetting to factory" % error)
        store.restore_factory((), None)
        store.cleanup_state_dir(keep_journal=True)
        store.remove_journal()
        lifecycle.history(store, "factory-reset", why=why, detail=str(error)[:300])


STARTUP_PREF = "/home/meego/.gdh-manager/startup"
STARTUP_APPLIED = "/home/meego/.gdh/startup-applied"


def startup_mode(store):
    """The owner's choice in the Manager. Anything but exactly "mode manual"
    is standard, so a damaged file never holds back what used to start."""
    try:
        with open(store.h(STARTUP_PREF), "rb") as f:
            return "manual" if f.read(64) == b"mode manual\n" else "standard"
    except (IOError, OSError):
        return "standard"


def _record_startup(store, mode):
    """Tell the Manager which mode this start honoured. Best effort."""
    try:
        with open("/proc/sys/kernel/random/boot_id") as f:
            boot = f.read().strip()
        path = store.h(STARTUP_APPLIED)
        if not os.path.isdir(os.path.dirname(path)):
            os.makedirs(os.path.dirname(path))
        with open(path + ".tmp", "w") as f:
            f.write("mode %s\nboot %s\n" % (mode, boot))
        os.rename(path + ".tmp", path)
    except (IOError, OSError) as e:
        out("could not record the startup mode: %s" % e)


def start_hooks(store):
    """Start every installed boot/autostart hook whose bytes are still ours.
    Manual startup holds back "autostart" hooks only; "boot" hooks carry the
    Home shortcut and repair service and always start."""
    state = store.read_state() or {"components": {}}
    mode = startup_mode(store)
    if state["components"]:          # an untouched unit stays untouched
        _record_startup(store, mode)
    failed = 0
    for cid in sorted(state["components"]):
        for dst, rec in sorted(state["components"][cid].get("hooks", {}).items()):
            if rec.get("kind") not in ("boot", "autostart"):
                continue
            if mode == "manual" and rec.get("kind") == "autostart":
                out("manual startup: %s not started" % dst)
                continue
            if store.file_hash(dst) != rec["sha256"]:
                out("hook %s was modified; not started" % dst)
                failed += 1
                continue
            path = store.h(dst)
            log = open(store.p("logs", "hook-%s.log" % cid), "ab")
            try:
                subprocess.Popen([path], cwd=os.path.dirname(path), stdin=open(os.devnull, "rb"),
                                 stdout=log, stderr=subprocess.STDOUT, preexec_fn=os.setsid,
                                 close_fds=True)
                out("started hook %s" % dst)
            except (OSError, ValueError) as e:
                out("hook %s did not start: %s" % (dst, e))
                failed += 1
            finally:
                log.close()
    return failed


def cmd_boot(store, opts, args):
    """Run once per start, before any installed component or overlay."""
    if opts.start_hooks:
        if store.journal() is not None:
            raise Refused("an interrupted transaction is present", "interrupted")
        return Refused.code if start_hooks(store) else EXIT_OK
    # Read before recovering: a full rollback of a first-time install restores
    # .gdh to its pre-install (nothing-installed) state, which wipes staged.json
    # as a side effect of that restore -- reading it after txn.recover() would
    # always see it already gone.
    staged = update_mod.read_staged(store)
    was_staged_recover = staged is not None and staged.get("action") == "recover"
    changed = txn.recover(store) is True
    if was_staged_recover:
        # txn.recover() just above already runs unconditionally, staged or not
        # (gdh boot always finishes/undoes an interrupted transaction before
        # anything is mounted); run_staged() below is never reached for this
        # action, so consume the request here instead of leaving it behind.
        update_mod.clear_staged(store)
        if changed:
            out("the interrupted transaction staged for Repair was finished or "
                "undone by the normal boot-time recovery")
    update_mod.close_interrupted(store, status_path(store, opts), out)
    state = store.read_state()
    pending = state and state.get("pending")
    if pending:
        pending["boots"] += 1
        _save_state(store, state)
        why = pending.get("failed")
        if not why and pending["boots"] > pending.get("max_boots", lifecycle.DEFAULT_MAX_BOOTS):
            why = "not confirmed healthy within %d start(s)" % pending.get("max_boots", 1)
        if why:
            out("rolling back %s %s: %s" % (pending["bundle_id"], pending["bundle_version"], why))
            auto_rollback(store, why)
            changed = True
        else:
            out("update %s %s is pending its health check (start %d)"
                % (pending["bundle_id"], pending["bundle_version"], pending["boots"]))
    if changed:
        return EXIT_RECOVERED
    if update_mod.read_staged(store) is not None:
        run_staged(store, opts)
        return EXIT_OK
    out("nothing to recover")
    return EXIT_OK


def run_staged(store, opts):
    """Carry out the change requested while an overlay was mounted.  One attempt:
    the request is removed first, so a failure or power cut cannot loop."""
    doc = update_mod.read_staged(store)
    update_mod.clear_staged(store)
    status = update_mod.Status(store, status_path(store, opts),
                               echo=out)
    action = doc.get("action")
    try:
        retain.require_installed(store, doc.get("expected_installed"))
        if action == "uninstall":
            txn.uninstall(store, doc.get("components") or [], all_=bool(doc.get("all")))
            status.set("removed", 100, done=True, ok=True)
        elif action == "rollback":
            txn.rollback(store)
            status.set("rolled-back", 100, done=True, ok=True)
        elif action == "install":
            path = store.p("inbox", os.path.basename(str(doc.get("file"))))
            if doc.get("components"):
                opts.components = ",".join(doc["components"])
            # The already accepted legacy format lacks this field.
            if "expected_sha256" in doc:
                opts.expected_sha256 = doc["expected_sha256"]
            b = load_verified(store, opts, path)
            status.data.update(bundle=b.manifest["id"], version=b.manifest["version"],
                               selected_versions=update_mod.selection(b))
            pr, res = run_gate(store, opts, b)
            if not res["ok"]:
                raise Incompatible("; ".join(res["reasons"]))
            plan = txn.make_plan(store, b, pr, bool(doc.get("allow_downgrade")))
            if not plan["noop"]:
                txn.install(store, b, plan,
                            lambda phase, pct: status.set(phase, pct, safe_to_remove=True))
            state = store.read_state()
            status.set("installed", 100, done=True, ok=True, pending=bool(state.get("pending")))
        else:
            out("ignoring unknown staged action")
    except FaultInjected:
        raise
    except GdhError as e:
        info = status.fail(e.reason, str(e)[:300])
        lifecycle.history(store, "staged-failed", action=action, detail=str(e)[:300])
        out("%s. %s %s" % (info["title"], info["message"], info["action"]))
    finally:
        if store.journal() is None:
            update_mod.clear_inbox(store)


def cmd_health(store, opts, args):
    """Run the boot-time probes; confirm a pending update or roll it back."""
    if store.journal() is not None:
        raise Refused("an interrupted transaction is present; run `gdh recover` first", "interrupted")
    state = store.read_state()
    if state is None:
        out("not installed")
        return EXIT_OK
    failures = lifecycle.run_health(store, state["components"], "boot")
    pending = state.get("pending")
    if not failures:
        if pending:
            del state["pending"]
            _save_state(store, state)
            lifecycle.history(store, "confirmed", bundle=pending["bundle_id"],
                              version=pending["bundle_version"])
        out("health OK")
        return EXIT_OK
    detail = lifecycle.describe_failures(failures)
    err("health FAILED: %s" % detail)
    if not pending:
        lifecycle.history(store, "unhealthy", detail=detail[:300])
        return VerifyFailure.code
    if lifecycle.mounted_overlay(store, ALLOWED_OVERLAY_PREFIXES):
        pending["failed"] = "health check failed (%s)" % detail
        _save_state(store, state)
        out("the update will be rolled back at the next start")
    else:
        auto_rollback(store, "health check failed (%s)" % detail)
        out("rolled back to the previous software")
    return VerifyFailure.code


def cmd_confirm(store, opts, args):
    if store.journal() is not None:
        raise Refused("an interrupted transaction is present; run `gdh recover` first", "interrupted")
    state = store.read_state()
    pending = state and state.get("pending")
    if not pending:
        out("no update is waiting for confirmation")
        return EXIT_OK
    del state["pending"]
    _save_state(store, state)
    lifecycle.history(store, "confirmed", bundle=pending["bundle_id"],
                      version=pending["bundle_version"], manual=True)
    out("confirmed %s %s" % (pending["bundle_id"], pending["bundle_version"]))
    return EXIT_OK


def media_patterns(store, opts):
    pats = list(opts.media or [])
    if not pats:
        cfg = store.p("media_roots")
        if os.path.isfile(cfg):
            pats = [l.strip() for l in _read_text(cfg).split("\n") if l.strip() and not l.startswith("#")]
    return pats or list(DEFAULT_MEDIA)


def cmd_update(store, opts, args):
    """Consumer flow: find, copy, verify, (drive may go), install, report."""
    if args:
        raise Refused("usage: gdh update [--media GLOB] [--bundle FILE]")
    # Only the active writer publishes progress or drive removal advice.
    with store.lock():
        if update_mod.read_staged(store) is not None:
            raise Refused("a change is waiting for restart. Restart before updating again")
        status = update_mod.Status(store, status_path(store, opts),
                                   echo=out)
        status.data["writer_pid"] = os.getpid()
        try:
            return _update(store, opts, status)
        except FaultInjected:
            raise
        except GdhError as e:
            reason = "restored-not-updated" if getattr(opts, "restored", False) else e.reason
            info = status.fail(reason, str(e)[:300])
            err("gdh: %s" % e)
            out("%s. %s %s" % (info["title"], info["message"], info["action"]))
            return e.code


def _update(store, opts, status):
    retain.require_installed(store, opts.expected_installed)
    if opts.adopt:
        raise Refused("existing files are taken over only by `gdh install --adopt`")
    if selected_ids(opts) is not None and not opts.bundle:
        raise Refused("--components needs --bundle")
    mounted = overlay_is_mounted(store)
    status.set("finding", 0)
    if opts.bundle:
        cands = [opts.bundle]
    else:
        cands = update_mod.find_candidates(store.root, media_patterns(store, opts))
    if not cands:
        raise Refused("no *.gdhb update on the media", "no-update-found")
    confirm(opts)
    store.log.open()
    update_mod.clear_inbox(store)

    def gate_check(b):
        if mounted:
            # The mounted overlay hides factory bytes: the gate runs at the
            # next start, before anything is mounted.
            state = store.read_state() or store.empty_state()
            lifecycle.check_versions(state, b.manifest["components"], opts.allow_downgrade)
            merged = dict(state["components"])
            merged.update((c["id"], c) for c in b.manifest["components"])
            lifecycle.check_component_graph(merged)
            return
        pr, res = run_gate(store, opts, b)
        if not res["ok"]:
            raise Incompatible("; ".join(res["reasons"]))
    bundle, name = update_mod.select(
        store, cands, lambda p: load_verified(store, opts, p), gate_check, status)
    status.set("checking", 45, safe_to_remove=True, file=name,
               bundle=bundle.manifest["id"], version=bundle.manifest["version"],
               selected_versions=update_mod.selection(bundle))
    if opts.keep_selection:
        ids = installed_selection(store, bundle)
        if opts.expected_selection is not None and opts.expected_selection != selection_key(store, ids):
            raise Refused("the installed selection changed. Check the drive and review again",
                          "selection-changed")
        if ids:
            opts.components = ",".join(ids)
            select_components(bundle, opts)
            status.set("checking", selected_versions=update_mod.selection(bundle))
            refuse_other_version_repair(store, bundle, ids)
            repairs = damaged_plans(store, opts, bundle.path, bundle)
            for part, plan in repairs:
                res = run_gate(store, opts, part)[1]
                if not res["ok"]:
                    raise Incompatible("; ".join(res["reasons"]))
                txn.restore(store, part, txn.make_restore_plan(store, part))
                opts.restored = True      # a later failure must not say "unchanged"
            have = store.read_state()["components"]
            if repairs and all(have.get(c["id"], {}).get("version") == c["version"]
                               for c in bundle.manifest["components"]):
                update_mod.clear_inbox(store)
                status.set("installed", 100, done=True, ok=True, safe_to_remove=True)
                out("Damaged files were put back. Update installed.")
                return EXIT_OK
    # With the factory screen replaced, a change that leaves every screen alone
    # can still be made now (--apply-now). The rest waits for the next start,
    # where the base engine carries it out.
    live = bool(mounted and opts.apply_now and not touches_factory_screens(store, bundle))
    if live:
        res = run_gate(store, opts, bundle)[1]
        if not res["ok"]:
            raise Incompatible("; ".join(res["reasons"]))
    elif mounted:
        if not core.base_can_install(store, bundle.manifest):
            raise Refused("this update cannot be finished at restart by the OpenDH base on "
                          "this unit (%s)" % core.base_version(store), "base-too-old")
        extra = {"expected_sha256": opts.expected_sha256 or sha256_file(bundle.path)}
        if selected_ids(opts) is not None:
            extra["components"] = selected_ids(opts)
        extra.update(staged_expectation(opts))
        update_mod.stage(store, "install", file=os.path.basename(bundle.path),
                         allow_downgrade=bool(opts.allow_downgrade), **extra)
        status.set("restart-to-install", 50, done=True, ok=True, safe_to_remove=True)
        out("Update copied and checked. Restart the unit to install it.")
        return EXIT_OK
    try:
        state = _install_under_lock(store, opts, [bundle.path], (bundle.key_id, bundle.signed_digest),
                                lambda phase, pct: status.set(phase, 50 + pct // 2,
                                                              safe_to_remove=True), live=live)
    finally:
        update_mod.clear_inbox(store)
    if state is None:
        status.set("up-to-date", 100, done=True, ok=True)
        out("Already up to date.")
    else:
        pend = bool(state.get("pending"))
        status.set("restart-needed" if pend else "installed", 100, done=True, ok=True, pending=pend)
        out("Update installed." + (" Restart the unit to finish." if pend else ""))
    return EXIT_OK


def cmd_catalog(store, opts, args):
    """Read-only listing of installed apps and the apps on removable media."""
    if args:
        raise Refused("usage: gdh catalog [--media GLOB]")
    opts.components = None
    lines = catalog.build(store, media_patterns(store, opts),
                          lambda p: load_verified(store, opts, p),
                          lambda paths: trusted_probe(store, paths),
                          overlay_is_mounted(store))
    text = u"\n".join(lines) + u"\n"
    sys.stdout.flush()
    stream = getattr(sys.stdout, "buffer", None)
    if stream is None:          # Python 2 files take bytes; a text capture does not
        stream = sys.stdout
        if not PY3:
            text = text.encode("utf-8")
    else:
        text = text.encode("utf-8")
    stream.write(text)
    stream.flush()
    return EXIT_OK


def cmd_scan_media(store, opts, args):
    found = update_mod.find_candidates(store.root, media_patterns(store, opts))
    for p in found:
        out("%s\t%d" % (p, os.path.getsize(p)))
    if not found:
        out("no *.gdhb bundles found")
    return EXIT_OK


COMMANDS = {"verify": cmd_verify, "probe": cmd_probe, "check": cmd_check, "install": cmd_install,
            "uninstall": cmd_uninstall, "rollback": cmd_rollback, "recover": cmd_recover,
            "status": cmd_status, "report": cmd_report, "scan-media": cmd_scan_media,
            "boot": cmd_boot, "health": cmd_health, "confirm": cmd_confirm, "update": cmd_update,
            "catalog": cmd_catalog, "restore": cmd_restore, "preview": cmd_preview,
            "compat": cmd_compat}

USAGE = """usage: gdh [options] COMMAND [args]

commands:
  verify BUNDLE          signature, hashes, schema, path policy (no writes)
  probe [--out FILE]     read-only identity of this unit
  check BUNDLE           verify + probe + strict gate + state check + plan (no writes)
  install BUNDLE [--yes] signed, journaled install transaction
  uninstall [COMP|--all] restore pre-install state and verify
  rollback               restore the previous slot
  recover                finish/roll back an interrupted transaction
  status                 installed state and integrity
  report --out DIR       redacted support report
  compat BUNDLE          existing files this package would use, and who owns them
  preview ACTION         what uninstall, rollback or recover would leave, and why
  catalog                installed apps and apps on the media, for an app manager
  scan-media             list *.gdhb on removable media (USB and SD mount folders)
  update                 find, copy, verify and install the newest update on the media
  boot                   once per start: recover, and roll back an unconfirmed update
  health                 run health probes; confirm or roll back a pending update
  confirm                accept a pending update by hand

exit codes: 0 ok, 1 internal, 2 refused, 3 verification failure, 4 incompatible,
5 recovered from an interrupted transaction"""


def build_parser():
    p = optparse.OptionParser(usage=USAGE, version="gdh " + VERSION)
    p.add_option("--root", default="/", help="operate on this tree instead of / (tests)")
    p.add_option("--keys", action="append", help="trusted key directory (repeatable)")
    p.add_option("--allow-unproven", action="store_true", default=False,
                 help="DEVELOPMENT ONLY: accept a profile that is not vehicle-proven")
    p.add_option("--yes", action="store_true", default=False, help="skip the confirmation prompt")
    p.add_option("--all", action="store_true", default=False, help="uninstall everything")
    p.add_option("--out", help="output file (probe) or directory (report)")
    p.add_option("--bundle", help="probe: use this bundle's profile list")
    p.add_option("--expected-selection", help="require the reviewed --keep-selection set")
    p.add_option("--expected-installed", help="require the reviewed installed set")
    p.add_option("--adopt", action="append",
                 help="install: take over existing files approved in `gdh compat` (ID=DIGEST)")
    p.add_option("--expected-sha256", help="require these exact reviewed archive bytes")
    p.add_option("--components", help="check/install/update: only these component ids (a,b)")
    p.add_option("--apply-now", action="store_true", default=False,
                 help="update: install now when no factory screen changes")
    p.add_option("--keep-selection", action="store_true", default=False,
                 help="check/update: only installed apps and the Manager; put damaged files back")
    p.add_option("--media", action="append", help="scan-media/update: glob of media roots (repeatable)")
    p.add_option("--allow-downgrade", action="store_true", default=False,
                 help="install a version older than the installed one (if the installed one permits)")
    p.add_option("--json", action="store_true", default=False, help="status: machine-readable")
    p.add_option("--start-hooks", action="store_true", default=False,
                 help="boot: start installed boot/autostart hooks (no recovery)")
    p.add_option("--at-restart", action="store_true", default=False,
                 help="uninstall/rollback/recover: if an overlay is mounted, do it at the next start")
    p.add_option("--status-file", help="update: where to write progress (default .gdh/logs)")
    p.add_option("--allow-root", action="store_true", default=False,
                 help="DEVELOPMENT ONLY: allow a mutating command as root")
    p.add_option("--force", action="store_true", default=False,
                 help="recover: clear journal/state after a corrupt factory snapshot")
    return p


def main(argv=None):
    parser = build_parser()
    opts, args = parser.parse_args(argv if argv is not None else sys.argv[1:])
    if not args:
        parser.print_help()
        return Refused.code
    cmd = args[0]
    if cmd not in COMMANDS:
        err("gdh: unknown command %r" % cmd)
        return Refused.code
    real_root = os.path.realpath(opts.root or "/") == "/"
    if real_root:
        opts.root = "/"
        if opts.allow_unproven or opts.allow_root:
            err("gdh: development overrides require a fake root")
            return Refused.code
    if cmd in ("install", "uninstall", "rollback", "recover", "update", "boot", "health",
               "confirm", "restore") and getattr(os, "geteuid", lambda: -1)() == 0 \
            and not opts.allow_root:
        err("gdh: refusing to run a mutating command as root; run as the target owner "
            "(meego), or pass --allow-root for a fake-root test")
        return Refused.code
    store = Store(opts.root)
    mutating = cmd in ("recover", "boot", "health", "confirm")
    try:
        try:
            if mutating and cmd != "recover" and store.journal() is None \
                    and store.read_state() is None \
                    and not (cmd == "boot"
                             and update_mod.unfinished(store, status_path(store, opts))):
                out("nothing is installed; nothing to do")   # leave no trace
                return EXIT_OK
            if mutating:
                # recover --at-restart while mounted stages instead of refusing,
                # the same allowance rollback/uninstall already have; cmd_recover
                # handles that case (and its own locking) entirely by itself.
                if cmd == "recover" and opts.at_restart and overlay_is_mounted(store):
                    return cmd_recover(store, opts, args[1:])
                # These only read the installed files or update bookkeeping, and
                # run after the boot guard has mounted the overlays.
                live = cmd in ("health", "confirm") or (cmd == "boot" and opts.start_hooks)
                if not live:
                    require_unmounted(store)
                with store.lock():
                    if not live:
                        require_unmounted(store)
                    return COMMANDS[cmd](store, opts, args[1:])
            return COMMANDS[cmd](store, opts, args[1:])
        finally:
            store.log.close()
    except FaultInjected:
        raise
    except GdhError as e:
        err("gdh: %s" % e)
        return e.code
    except Exception as e:                      # internal error: never hide it
        err("gdh: internal error: %s: %s" % (e.__class__.__name__, e))
        if os.environ.get("GDH_DEBUG"):
            raise
        return 1

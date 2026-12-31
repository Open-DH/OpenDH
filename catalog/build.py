#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Pack what `make` built into one signed catalog, laid out like OpenDH 0.6.1.

    build.py --key SEEDFILE --profile PROFILE.json --unit-root DIR --out NEW_DIR

SEEDFILE   your signing key (installer/host/gdh-keygen). The car must already trust its
           public half; this repository holds no first installation.
PROFILE    a profile of your own unit (installer/examples/hello/profile.example.json shows
           the form). This repository ships none.
DIR        the root file system of your own unit, used to see that every library the
           programs need is on it. Nothing from it is packed.

Run `make OPENDH_DEVKIT=...` first. Needs Pillow for the wheel art. Writes the bundle, its
public key and media/ for a USB drive.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "installer"), str(ROOT / "homescreen/native")]
import art  # noqa: E402
from gdh import VERSION as GDH_VERSION, bundle, ed25519, lifecycle  # noqa: E402
from gdh.core import BOOTSTRAP_FLOOR, ENGINE_DIR  # noqa: E402

RELEASE = "0.6.1"
BUNDLE = "opendh-apps"
APPS = "/home/meego/opendh/apps"
CARDS = "/home/meego/ao_drive/applets"
ENGINE = "/home/meego/opendh/gdh/bin/gdh"
RUNTIME_ID = "projection-runtime"
RUNTIME = APPS + "/projection"
ENGINE_NEEDED = "0.3.9"             # the oldest engine the Manager works with
PROJECTION = {"carplay": ("CarPlay", "carplay", "carplay", 5),
              "android-auto": ("Android Auto", "androidauto", "androidauto", 6)}
VERSIONS = {"engine": GDH_VERSION, "hello": "0.1.3", "installer": "0.1.9", "manager": "0.3.10",
            "screensavers": "0.2.4", "dashboard": "0.2.2", RUNTIME_ID: "0.5.1",
            "carplay": "0.5.1", "android-auto": "0.5.1"}
ROUTE_VERSION = "0.1.3"
ROUTE = "/home/meego/ao_mods/home_route"
NATIVE_VERSION = "0.1.0"
NATIVE = APPS + "/home_native"
NATIVE_SCRIPTS = ("AppHomeMenu.wrapper", "slots.sh", "odh_open.py", "show_home.py")
# The one factory HOME program whose icon list the wheel library knows (US 10.031).
KNOWN_HOME = "d22246fffb2f087a8618e893952b44155805c569a9abeb2a1af3c1f806637421"
# Ticked on the media by default; the owner chooses on the car.
REQUESTED = ["hello", "screensavers"]
NOTES = {
    "engine": "Updates can change the installer itself, and the Manager applies them.",
    "hello": "Turn the dial to change the counter. Tap or push to go back.",
    "installer": "Use HOME then Repair even if the dashboard or Manager cannot open.",
    "manager": "Check the selection and approve changes on this screen.",
    "screensavers": "Choose Space, River or Aurora. Hold a scene for its settings.",
    "dashboard": "Tap an app to open it. Hold the knob for details.",
    RUNTIME_ID: "Stays on the car while OpenDH is installed, even with both apps removed.",
    "carplay": "Needs a CarlinKit CPC200-CCPA adapter in the car and an iPhone with wireless "
               "CarPlay. There is no wired or adapter-free mode.",
    "android-auto": "Experimental. Needs a CarlinKit CPC200-CCPA adapter and an Android phone "
                    "with wireless Android Auto. Bench tried with a Pixel 6a, not yet in a car.",
}
DESCRIPTIONS = {
    "hello": "Turn the dial to change the counter and test App Kit controls.",
    "installer": "Check signed media, update and recover an enrolled installation.",
    "manager": "Browse verified packages and review the selected app changes.",
    "screensavers": NOTES["screensavers"],
    "dashboard": "Open registered applets with touch or the dial.",
    RUNTIME_ID: "Video, audio and controls shared by CarPlay and Android Auto.",
    "carplay": "Use your iPhone on the car screen through the CarlinKit adapter. Open, "
               "microphone, navigation voice and connection settings are inside the app.",
    "android-auto": "Use your Android phone on the car screen through the CarlinKit adapter. "
                    "Open, microphone and navigation voice settings are inside the app.",
}
ENGINE_CHECK = b"""#!/bin/sh
set -eu
PY=/usr/bin/python2.6
[ -x "$PY" ] || PY=$(command -v python || command -v python3)
exec "$PY" -E -B ./selfcheck.py
"""


class Component(object):
    """Collects one component's files under SPEC/payload/ID/."""

    def __init__(self, spec, cid):
        self.spec, self.cid, self.files = spec, cid, []

    def payload(self, data, name=None):
        src = "payload/%s/%s" % (self.cid, name or len(self.files))
        (self.spec / src).parent.mkdir(parents=True, exist_ok=True)
        (self.spec / src).write_bytes(data)
        return src

    def add(self, dst, data, mode, name=None):
        self.files.append(dict(src=self.payload(data, name), dst=dst, mode=mode, expect_old=["absent"]))


def needed(path, unit_root):
    """The unit paths of the libraries an i386 program or library asks for."""
    data = path.read_bytes()
    if data[:6] != b"\x7fELF\x01\x01" or data[18:20] != b"\x03\x00":
        raise SystemExit("expected an i386 ELF file: %s" % path)
    dynamic = subprocess.check_output(["readelf", "-d", str(path)], universal_newlines=True)
    found = []
    for name in re.findall(r"\(NEEDED\).*?\[(.*?)\]", dynamic):
        for folder in ("/lib", "/usr/lib", "/app/lib"):
            if os.path.lexists(str(unit_root) + folder + "/" + name):
                found.append(folder + "/" + name)
                break
        else:
            raise SystemExit("%s needs %s, which is not on this unit" % (path.name, name))
    return found


def engine_component(spec):
    part = Component(spec, "engine")
    probe = ENGINE_DIR + "/opendh-check-engine"
    source = ROOT / "installer"
    part.add(ENGINE_DIR + "/bin/gdh", (source / "engine/launcher.py").read_bytes(), "0755")
    part.add(ENGINE_DIR + "/selfcheck.py", (source / "engine/selfcheck.py").read_bytes(), "0644")
    for path in sorted((source / "gdh").glob("*.py")):
        part.add("%s/gdh/%s" % (ENGINE_DIR, path.name), path.read_bytes(), "0644")
    part.add(probe, ENGINE_CHECK, "0755")
    return dict(id="engine", version=GDH_VERSION, flags=[], files=part.files,
                display=dict(name="OpenDH Core engine", icon="grid", category="core",
                             summary="Checks, installs and recovers updates", notes=NOTES["engine"],
                             description="The part of OpenDH that applies updates. The copy "
                                         "installed with OpenDH stays as the fallback."),
                deps=dict(exact=[], behaviour=["/etc/version.txt"], present=[ENGINE]),
                health=[dict(id="install", when="install", exec=probe),
                        dict(id="first-start", when="boot", exec=probe)])


def app_component(spec, cid, build, unit_root, keys):
    part = Component(spec, cid)
    base = "%s/%s" % (APPS, cid)
    present = set()

    def program(dst, name):
        present.add("/lib/ld-linux.so.2")
        present.update(needed(build / name, unit_root))
        part.add(dst, (build / name).read_bytes(), "0755")

    card = None
    if cid == RUNTIME_ID:
        executable = RUNTIME + "/projection"
        program(executable, "projection")
        program(RUNTIME + "/genesis_carplay", "genesis_carplay")
        part.add(RUNTIME + "/keys.map", keys.read_bytes(), "0644")
    elif cid in PROJECTION:
        name, icon, mode, order = PROJECTION[cid]
        executable = "%s/%s" % (base, cid)
        part.add(executable, ("#!/bin/sh\nexec %s/projection --mode %s\n" % (RUNTIME, mode)).encode(), "0755")
        card = ("manifest=2\nkit=0.2\nid=%s\nname=%s\nsub=Through the CarlinKit adapter\nicon=%s\n"
                "order=%d\nexec=%s\nargs=\ninput=managed\noptional=1\nhome=0\nvideo=0\nleaves=back\n"
                % (cid, name, icon, order, executable)).encode()
        present.add("/bin/sh")
    elif cid in ("hello", "installer", "manager"):
        folder = ROOT / ("installer/applet" if cid == "installer" else "apps/" + cid)
        executable = "%s/%s" % (base, cid)
        program(executable, cid)
        card = (folder / "app.manifest").read_bytes()
        if cid != "hello":
            present.add(ENGINE)
    elif cid == "screensavers":
        dest = "/home/meego/genesis_space"
        executable = dest + "/ss_app"
        for name in ("ss_app", "ss_space", "ss_river", "ss_aurora"):
            program(dest + "/" + name, name)
        part.add(dest + "/launch", (ROOT / "screensavers/launch").read_bytes(), "0755")
        card = (ROOT / "screensavers/35_space.applet").read_bytes() + b"\nmanifest=2\nhome=0\noptional=1\n"
    elif cid == "dashboard":
        executable = "/home/meego/ao_drive/ao_drive"
        program(executable + ".bin", "ao_drive")
        part.add(executable, (ROOT / "apps/dashboard/run.sh").read_bytes(), "0755")
        card = ("manifest=2\nid=dashboard\nname=Apps dashboard\nicon=grid\nexec=%s\nargs=\nhome=0\n"
                "optional=1\ninput=managed\nleaves=back\n" % executable).encode()
    else:
        raise ValueError(cid)

    if card is None:                    # infrastructure: no launcher entry of its own
        fields = dict(name="Projection support", icon="grid", sub="Shared by CarPlay and Android Auto")
    else:
        fields = dict(line.split("=", 1) for line in card.decode().splitlines()
                      if "=" in line and not line.startswith(("#", ";")))
        if fields["id"] != cid or fields["exec"] != executable:
            raise SystemExit("manifest identity or entry point mismatch: " + cid)
        part.add(base + "/app.manifest", card, "0644")
    if cid in ("hello", "installer", "manager", "screensavers") or cid in PROJECTION:
        filename = "35_space" if cid == "screensavers" else "opendh_" + cid
        part.add("%s/%s.applet" % (CARDS, filename), card, "0644")

    # gdh runs signed probes with the working directory set to the probe's own directory.
    folder, name = executable.rsplit("/", 1)
    probe = folder + "/opendh-check-" + cid
    check = "#!/bin/sh\nset -eu\ntest -s ./%s\ntest -x ./%s\n" % (name, name)
    if cid == "manager":
        check += "./%s --selfcheck\n" % name      # it must load on this unit
    for entry in part.files:
        directory, leaf = entry["dst"].rsplit("/", 1)
        if directory == folder and leaf != name:
            check += "test -s ./%s\n" % leaf
    if cid in PROJECTION:
        check += "test -x %s/projection\ntest -x %s/genesis_carplay\n" % (RUNTIME, RUNTIME)
    if cid == "screensavers":
        check += "test -x ./launch\n"
    part.add(probe, check.encode(), "0755")

    extra = {}
    if cid in PROJECTION:
        extra["requires"] = [dict(component=RUNTIME_ID, min_version=VERSIONS[RUNTIME_ID])]
    if cid == "manager":
        extra["requires"] = [dict(component="engine", min_version=ENGINE_NEEDED)]
    category = ("hidden" if cid == RUNTIME_ID else
                "app" if cid in REQUESTED or cid in PROJECTION else "core")
    return dict(id=cid, version=VERSIONS[cid], flags=[], files=part.files,
                display=dict(name=fields["name"], icon=fields["icon"], category=category,
                             summary=fields.get("sub", fields["name"]),
                             description=DESCRIPTIONS[cid], notes=NOTES[cid]),
                deps=dict(exact=[], behaviour=["/etc/version.txt"], present=sorted(present)),
                health=[dict(id="entrypoint", when="install", exec=probe)], **extra)


def route_spec():
    return json.loads((ROOT / "homescreen/route/home_overlay.json").read_text())


def route_component(spec):
    part = Component(spec, "home-route")
    source = ROOT / "homescreen/route"
    for name, dst in (("opendh-repair.py", ROUTE + "/opendh-repair.py"),
                      ("ao-launchd.py", "/home/meego/ao_mods/ao-launchd.py"),
                      ("ao-launchd.start.sh", "/home/meego/ao_mods/ao-launchd.start.sh")):
        part.add(dst, (source / name).read_bytes(), "0755", name)
    overlay = route_spec()
    return dict(
        id="home-route", version=ROUTE_VERSION, flags=[], files=part.files,
        deps=dict(exact=[overlay["target"]], behaviour=["/etc/version.txt"]),
        display=dict(name="Home & launcher", icon="grid", category="core",
                     summary="Apps and Repair on HOME",
                     description="Opens your apps and provides access to the Installer."),
        hooks=[dict(kind="boot", src=part.payload((source / "start.sh").read_bytes(), "start.sh"),
                    dst=ROUTE + "/start.sh", mode="0755")],
        overlays=[dict(target=overlay["target"], stock_sha256=overlay["stock_sha256"],
                       result_sha256=overlay["result_sha256"],
                       generator=part.payload((source / "home_overlay.json").read_bytes(), "home.json"))])


def native_component(spec, build, unit_root, sign):
    """The factory wheel icons. Its file list is signed with the same key as the bundle."""
    cid = "home-native"
    part = Component(spec, cid)
    hashes = {}

    def add(name, data, mode):
        part.add("%s/%s" % (NATIVE, name), data, mode, name)
        hashes[name] = hashlib.sha256(data).hexdigest()

    library = build / "wheel/odh_homeicons.so"
    add("odh_homeicons.so", library.read_bytes(), "0644")
    for name in NATIVE_SCRIPTS:
        add(name, (ROOT / "homescreen/native" / name).read_bytes(),
            "0755" if name.endswith((".sh", ".wrapper")) else "0644")
    with tempfile.TemporaryDirectory() as tmp:
        for path in art.draw(Path(tmp)):
            add("art/" + path.name, path.read_bytes(), "0644")
    overlay = route_spec()
    listing = json.dumps(dict(schema="opendh-home-native/1", files=hashes, home_sha256=KNOWN_HOME,
                              screens=[overlay["stock_sha256"], overlay["result_sha256"]]),
                         sort_keys=True, separators=(",", ":")).encode()
    kid, signature = sign(listing)
    signed = json.dumps(dict(alg="ed25519", key_id=kid, sig=ed25519.hexlify(signature)),
                        sort_keys=True, separators=(",", ":")).encode()
    check = "#!/bin/sh\nset -eu\n" + "".join(
        "test -s ./%s\n" % name for name in list(hashes) + ["home.manifest", "home.manifest.sig"])
    part.add(NATIVE + "/home.manifest", listing, "0644", "home.manifest")
    part.add(NATIVE + "/home.manifest.sig", signed, "0644", "home.manifest.sig")
    part.add(NATIVE + "/opendh-check-home-native", check.encode(), "0755", "opendh-check-home-native")
    present = ["/bin/sh", "/app/bin/AppHomeMenu"] + needed(library, unit_root)
    return dict(
        id=cid, version=NATIVE_VERSION, flags=[], files=part.files,
        requires=[dict(component="home-route", min_version=ROUTE_VERSION), dict(component="installer")],
        deps=dict(exact=[], behaviour=["/etc/version.txt"], present=sorted(present)),
        health=[dict(id="files", when="install", exec=NATIVE + "/opendh-check-home-native")],
        display=dict(name="Home screen icons", icon="grid", category="core",
                     summary="OpenDH's apps beside the factory icons",
                     description="Puts your phone apps, Apps and Repair on the Home screen wheel in "
                                 "place of the SiriusXM Data, Blue Link and SiriusXM icons. Apps "
                                 "tapped three times opens Repair.",
                     notes="Shows after the next restart. A car whose OpenDH start files are older "
                           "keeps the two buttons under Home until OpenDH is set up again."))


def make_signer(keyfile):
    seed = ed25519.unhexlify(keyfile.read_text().split()[0])
    if len(seed) != 32:
        raise SystemExit("the key file must hold a 32-byte hex seed")
    pub = ed25519.public_key(seed)
    return pub, lambda msg: (ed25519.key_id(pub), ed25519.sign(seed, msg, pub))


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("key", "profile", "unit-root", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--build", type=Path, default=ROOT / "build", help="what make built")
    parser.add_argument("--keys", type=Path, default=ROOT / "catalog/keys.map",
                        help="steering-wheel button map")
    args = parser.parse_args()
    build, unit_root = args.build.resolve(), args.unit_root.resolve()
    profile = json.loads(args.profile.read_text())
    pub, sign = make_signer(args.key)
    out = args.out.resolve()
    out.mkdir(mode=0o700, parents=True, exist_ok=False)
    (out / "signer.pub").write_text(ed25519.hexlify(pub) + "\n")
    with tempfile.TemporaryDirectory(dir=str(out)) as tmp:
        spec = Path(tmp)
        components = [engine_component(spec)]
        components += [app_component(spec, cid, build, unit_root, args.keys)
                       for cid in VERSIONS if cid != "engine"]
        components.append(route_component(spec))
        components.append(native_component(spec, build, unit_root, sign))
        (spec / "bundle.in.json").write_text(json.dumps(dict(
            id=BUNDLE, version=RELEASE, min_installer=BOOTSTRAP_FLOOR,
            profiles=[profile], components=components)))
        archive = out / ("%s-%s.gdhb" % (BUNDLE, RELEASE))
        bundle.build_bundle(str(spec), sign, str(archive))
    package = bundle.open_bundle(str(archive)).verify({ed25519.key_id(pub): pub})
    manifest = json.loads(package.read_verified("bundle.json"))
    records = dict((c["id"], c) for c in manifest["components"])
    if (set(records) != set(VERSIONS) | {"home-route", "home-native"}
            or len(manifest["components"]) != 11):
        raise SystemExit("unexpected component set")
    lifecycle.check_component_graph(records)
    for component in manifest["components"]:
        for item in component["files"]:
            data = package.read_verified(item["src"])
            if (item["dst"].startswith("/home/meego/opendh/")
                    and not item["dst"].startswith(APPS + "/")):
                raise SystemExit("first-time setup leaves this folder to root: " + item["dst"])
            if any(x in item["dst"].lower() for x in ("topo", "qemu", "trusted")):
                raise SystemExit("development or unqualified file: " + item["dst"])
            if "carplay" in item["dst"].lower() and component["id"] not in ("carplay", RUNTIME_ID):
                raise SystemExit("unexpected CarPlay file: " + item["dst"])
            if component["id"] == "screensavers" and (b"ss_topo" in data or b"Topo" in data):
                raise SystemExit("unqualified scene: " + item["dst"])
    media = out / "media"
    media.mkdir()
    shutil.copyfile(str(archive), str(media / "package.gdhb"))
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    (media / "selection.json").write_text(json.dumps(
        dict(format="opendh-selection/1", requested=REQUESTED, bundle_sha256=digest),
        sort_keys=True, separators=(",", ":")) + "\n")
    print("%s %d components %s" % (archive.name, len(manifest["components"]), digest))


if __name__ == "__main__":
    main()

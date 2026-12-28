# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Path and flag policy shared by the bundle builder and the installer."""
import re

from .errors import Refused

ALLOWED_PREFIXES = ("/home/meego/", "/app/data/")
# The first-install bootstrap owns the fixed installer core and its staging
# directory.  Bundle-installed apps live in /home/meego/opendh/apps, which stays
# writable.
RESERVED_PREFIXES = ("/home/meego/opendh/gdh", "/home/meego/opendh/stage")
# Overlays are factory-UI patches only. A future UI area needs an explicit policy change.
ALLOWED_OVERLAY_PREFIXES = ("/app/share/AppHomeMenu/qml/",)
STATE_DIR = "/home/meego/.gdh"          # the installer's own state; never a dst
HOME = "/home/meego/"
FIXTURE_KEY_ID = "f1ca0fdac000b0ad"     # public test key, accepted only on fake roots
REFUSED_FLAGS = ("ibox_policy_change", "transmits_vehicle_bus", "micom_write")
HOOK_KINDS = ("boot", "autostart", "launcher")
_BAD_CHARS = re.compile(r"[\x00-\x20\x7f%\\]")
_MODE = re.compile(r"^0[0-7]{3}$")
_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_ID = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")


def norm_abs(path):
    """Return an error string if `path` is not absolute and normalized."""
    if not isinstance(path, type(u"")) and not isinstance(path, str):
        return "path is not a string"
    if not path.startswith("/"):
        return "not absolute: %r" % (path,)
    if _BAD_CHARS.search(path):
        return "forbidden character in %r" % (path,)
    if path.endswith("/") or "//" in path:
        return "not normalized: %r" % (path,)
    for part in path.split("/")[1:]:
        if part in (".", ".."):
            return "not normalized: %r" % (path,)
    return None


def check_dst(path):
    """Error string if `path` may not be written by a bundle, else None."""
    err = norm_abs(path)
    if err:
        return err
    if path == STATE_DIR or path.startswith(STATE_DIR + "/"):
        return "dst inside installer state dir: %r" % (path,)
    if path == "/home/meego/opendh":
        return "dst reserved for the first-install bootstrap: %r" % (path,)
    for pre in RESERVED_PREFIXES:
        if path == pre or path.startswith(pre + "/"):
            return "dst reserved for the first-install bootstrap: %r" % (path,)
    if path.startswith(HOME) and "/" not in path[len(HOME):]:
        # The factory software reads, and some of it runs, files placed here.
        return "dst directly in %s, which is reserved for the factory; use a folder: %r" % (HOME, path)
    for pre in ALLOWED_PREFIXES:
        if path.startswith(pre) and len(path) > len(pre):
            return None
    return "dst outside allowed prefixes %s: %r" % (", ".join(ALLOWED_PREFIXES), path)


def check_target(path):
    """Overlay targets are limited to the supported factory-UI QML area."""
    err = norm_abs(path)
    if err:
        return err
    for pre in ALLOWED_OVERLAY_PREFIXES:
        if path.startswith(pre) and len(path) > len(pre):
            return None
    return "overlay target outside allowed UI prefixes %s: %r" % (
        ", ".join(ALLOWED_OVERLAY_PREFIXES), path)


def check_member_name(name):
    """Error string for an unsafe tar member name, else None."""
    if not name or name.startswith("/") or "\\" in name or "\x00" in name:
        return "unsafe member name %r" % (name,)
    parts = name.split("/")
    for p in parts:
        if p in ("", ".", ".."):
            return "unsafe member name %r" % (name,)
    if _BAD_CHARS.search(name.replace("/", "")):
        return "unsafe character in member name %r" % (name,)
    return None


def check_mode(mode):
    return None if _MODE.match(str(mode)) else "bad mode %r (want octal like 0755)" % (mode,)


def check_flags(flags):
    """Refuse the three public-installer flags and any unknown flag."""
    bad = []
    for f in flags:
        if f in REFUSED_FLAGS:
            bad.append("flag %s is refused by the public installer" % f)
        else:
            bad.append("unknown flag %r" % (f,))
    return bad


def check_id(ident):
    return None if _ID.match(str(ident)) else "bad id %r" % (ident,)


def is_hex64(s):
    return bool(_HEX64.match(str(s)))


def require(err):
    if err:
        raise Refused(err)

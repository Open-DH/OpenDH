# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Apply a `gdh-overlay/1` spec to the user's own stock file.

The format is described in `BUNDLE_FORMAT.md`.
A spec contains no factory text beyond short locating fragments (<= 40 bytes,
<= 1 KiB total); the stock file, every referenced line hash and the final result
hash are checked, so a wrong stock file fails closed.

Python 2.6 (the head unit) and Python 3, standard library only.
"""
import hashlib

from .util import to_bytes

FORMAT = "gdh-overlay/1"
MAX_OLD = 40
MAX_OLD_TOTAL = 1024


class OverlayError(Exception):
    pass


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def _to_bytes(value):
    try:
        return to_bytes(value)
    except (AttributeError, UnicodeError):
        raise OverlayError("expected a string")


def _split_lines(data, normalize):
    if normalize:
        data = data.replace(b"\r\n", b"\n")
    return data.split(b"\n")


def _integer(value, what):
    if isinstance(value, bool):
        raise OverlayError("%s must be an integer" % what)
    if not isinstance(value, int):
        try:
            if isinstance(value, long):  # noqa: F821 - Python 2 only
                return value
        except NameError:
            pass
        raise OverlayError("%s must be an integer" % what)
    return value


def _need_keys(op, what, *keys):
    for key in keys:
        if key not in op:
            raise OverlayError("%s: missing %s" % (what, key))


def _check_line(lines, number, expected, what):
    if number < 1 or number > len(lines):
        raise OverlayError("%s: line %d outside stock (1..%d)"
                           % (what, number, len(lines)))
    if _sha(lines[number - 1]) != expected:
        raise OverlayError("%s: stock line %d hash mismatch" % (what, number))


def apply_spec(spec, stock):
    """Return the result bytes or raise OverlayError. No partial output."""
    if not isinstance(spec, dict) or spec.get("format") != FORMAT:
        raise OverlayError("not a %s spec" % FORMAT)
    for key in ("target", "stock_sha256", "result_sha256", "ops"):
        if key not in spec:
            raise OverlayError("spec missing %s" % key)
    if not isinstance(spec["ops"], list):
        raise OverlayError("ops must be a list")
    if _sha(stock) != spec["stock_sha256"]:
        raise OverlayError("stock file hash %s does not match spec stock_sha256"
                           % _sha(stock))

    lines = _split_lines(stock, bool(spec.get("normalize_eol")))
    deleted = [False] * (len(lines) + 1)
    edits = {}
    inserts = {}
    old_total = 0

    for index, op in enumerate(spec["ops"]):
        what = "op %d" % index
        if not isinstance(op, dict):
            raise OverlayError("%s must be an object" % what)
        kind = op.get("op")
        if kind == "insert_after":
            _need_keys(op, what, "line", "text")
            number = _integer(op["line"], what)
            if number != 0:
                _check_line(lines, number, op.get("line_sha256"), what)
            inserts.setdefault(number, []).extend([_to_bytes(t) for t in op["text"]])
        elif kind == "delete":
            _need_keys(op, what, "from", "to", "line_sha256")
            start, end = _integer(op["from"], what), _integer(op["to"], what)
            hashes = op["line_sha256"]
            if start < 1 or end < start or len(hashes) != end - start + 1:
                raise OverlayError("%s: bad delete range" % what)
            for number in range(start, end + 1):
                _check_line(lines, number, hashes[number - start], what)
                if deleted[number]:
                    raise OverlayError("%s: line %d deleted twice" % (what, number))
                deleted[number] = True
        elif kind == "replace_substring":
            _need_keys(op, what, "old", "new", "at")
            old, new = _to_bytes(op["old"]), _to_bytes(op["new"])
            if not old or len(old) > MAX_OLD:
                raise OverlayError("%s: old fragment must be 1..%d bytes" % (what, MAX_OLD))
            old_total += len(old)
            if not op.get("at"):
                raise OverlayError("%s: no sites" % what)
            for site in op["at"]:
                if not isinstance(site, dict):
                    raise OverlayError("%s: at site must be an object" % what)
                _need_keys(site, what, "line", "col")
                number, column = _integer(site["line"], what), _integer(site["col"], what)
                _check_line(lines, number, site.get("line_sha256"), what)
                line = lines[number - 1]
                if column < 0 or line[column:column + len(old)] != old:
                    raise OverlayError("%s: old fragment not at line %d col %d"
                                       % (what, number, column))
                edits.setdefault(number, []).append((column, old, new))
        elif kind == "copy_lines":
            _need_keys(op, what, "after", "from", "to", "line_sha256")
            after = _integer(op["after"], what)
            if after != 0:
                _check_line(lines, after, op.get("after_sha256"), what)
            start, end = _integer(op["from"], what), _integer(op["to"], what)
            hashes = op["line_sha256"]
            if start < 1 or end < start or len(hashes) != end - start + 1:
                raise OverlayError("%s: bad copy range" % what)
            for number in range(start, end + 1):
                _check_line(lines, number, hashes[number - start], what)
            inserts.setdefault(after, []).extend(lines[start - 1:end])
        else:
            raise OverlayError("%s: unknown op %r" % (what, kind))

    if old_total > MAX_OLD_TOTAL:
        raise OverlayError("replace_substring old text totals %d > %d bytes"
                           % (old_total, MAX_OLD_TOTAL))

    output = list(inserts.get(0, []))
    for number in range(1, len(lines) + 1):
        line = lines[number - 1]
        if number in edits:
            if deleted[number]:
                raise OverlayError("line %d is both edited and deleted" % number)
            position, parts = 0, []
            for column, old, new in sorted(edits[number], key=lambda item: item[0]):
                if column < position:
                    raise OverlayError("overlapping edits on line %d" % number)
                parts.append(line[position:column])
                parts.append(new)
                position = column + len(old)
            parts.append(line[position:])
            line = b"".join(parts)
        if not deleted[number]:
            output.append(line)
        output.extend(inserts.get(number, []))

    result = b"\n".join(output)
    if _sha(result) != spec["result_sha256"]:
        raise OverlayError("result hash %s does not match result_sha256" % _sha(result))
    return result

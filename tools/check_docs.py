#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Check the documents against the tree: links and anchors resolve, functions named as
`name()` exist in the source, and every `-k WORD` selects at least one test."""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LINK = re.compile(r"(?<!`)\]\(([^)\s]+)\)")


def anchors(path):
    out = set()
    for h in re.findall(r"^#+ (.+)$", path.read_text(), re.M):
        out.add(re.sub(r"[^\w\- ]", "", h.lower()).replace(" ", "-"))
    return out


def main():
    docs = [p for p in sorted(ROOT.rglob("*.md")) if "build" not in p.relative_to(ROOT).parts]
    code = "\n".join(p.read_text() for d in ("carplay/src", "carplay/adapter", "carplay/tests", "screensavers/src", "cluster/shim") for p in (ROOT / d).glob("*.[chp]*"))
    names = subprocess.run([sys.executable, str(ROOT / "carplay/tests/run.py"), "--list"],
                           capture_output=True, text=True, check=True).stdout.lower().splitlines()
    bad, links = [], 0
    for doc in docs:
        text, rel = doc.read_text(), doc.relative_to(ROOT)
        for url in LINK.findall(text):
            if re.match(r"[a-z]+:", url):
                continue
            links += 1
            name, _, anchor = url.partition("#")
            to = (doc.parent / name).resolve() if name else doc
            if ROOT not in to.parents and to != ROOT or not to.exists():
                bad.append(f"{rel}: broken link {url}")
            elif anchor and anchor not in anchors(to):
                bad.append(f"{rel}: no such heading {url}")
        for fn in set(re.findall(r"`(\w+)\(\d?\)`", text)):
            if not re.search(rf"\b{fn}\(", code):
                bad.append(f"{rel}: no function {fn}()")
        for quoted, word in re.findall(r"-k (?:\"([^\"]+)\"|([\w-]+))", text):
            if not any((quoted or word).lower() in n for n in names):
                bad.append(f"{rel}: -k {quoted or word} selects no test")
    print("\n".join(bad) or f"{len(docs)} documents, {links} local links: ok")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""The emulator suite itself, without an emulator: with a dead frontend it must run to the end,
fail its behaviour checks and clean up; without a build it must skip, not pass."""
import os
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "emulator"))
sys.dont_write_bytecode = True
import suite  # noqa: E402


class Clock:
    now = 0.0

    def time(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


class Dead:
    """A guest where nothing ever answers: it accepts every call of the DevKit's interface."""
    home_windows = ("AppHomeMenu",)

    def __init__(self, build, results):
        self.build_dir, self.results, self.label = build, results, None
        self.checks, self.skips, self.calls = [], [], []
        self.adapter = self

    def check(self, name, ok, detail=None, expected=False):
        self.checks.append((name, bool(ok)))

    def skip(self, name, reason):
        self.skips.append(name)

    def wait(self, fn, timeout, step=0.3):
        return fn() or None, timeout

    def result_dir(self, name=""):
        return self.results

    def __getattr__(self, name):
        answers = {"out": "", "front": "AppHomeMenu", "on_home": True, "pids": [], "status": {}, "events": [],
                   "digest": "same", "push": {}, "install_media_shims": "/shims"}

        def call(*args, **kwargs):
            self.calls.append(name)
            return answers.get(name)
        return call


def main():
    suite.time = Clock()
    with tempfile.TemporaryDirectory() as d:
        g = Dead(d, d)
        suite.run(g)
        assert g.skips and not g.checks, "no build: must skip"
        open(os.path.join(d, suite.EXE), "w").close()
        g = Dead(d, d)
        suite.run(g)
        passed = [n for n, ok in g.checks if ok]
        assert len(g.checks) == 20, len(g.checks)
        assert passed == ["every shared library the frontend needs is in the factory image"], passed
        assert g.calls[-5:] == ["detach", "run", "out", "out", "ensure_home"], g.calls[-5:]
    print("emulator suite: %d checks, a dead frontend passes only the library check" % len(g.checks))


if __name__ == "__main__":
    main()

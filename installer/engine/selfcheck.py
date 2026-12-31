#!/usr/bin/env python
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Health probe of the updated engine: can this copy do its job on this unit?

Run by whichever engine installed it, when installing and again at the first
start. It reads only; a failure makes that engine put the previous version back.
"""
import os
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.realpath(__file__))
sys.path.insert(0, HERE)


def main():
    from gdh import core
    core.preload()
    if not HERE.endswith(core.ENGINE_DIR):
        raise ValueError("the engine is not where it was installed")
    core.selfcheck(HERE[:-len(core.ENGINE_DIR)])
    return 0


if __name__ == "__main__":
    sys.exit(main())

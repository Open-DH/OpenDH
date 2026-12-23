# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Exceptions carrying the documented exit codes."""

EXIT_OK = 0
EXIT_INTERNAL = 1
EXIT_REFUSED = 2
EXIT_VERIFY = 3
EXIT_INCOMPATIBLE = 4
EXIT_RECOVERED = 5


class GdhError(Exception):
    """`reason` is a stable slug that messages.py turns into user text."""
    code = EXIT_INTERNAL
    reason = "internal"

    def __init__(self, message, reason=None):
        Exception.__init__(self, message)
        if reason:
            self.reason = reason


class Refused(GdhError):
    """Policy, schema, state or usage refusal. Nothing was changed."""
    code = EXIT_REFUSED
    reason = "refused"


class VerifyFailure(GdhError):
    """Signature, hash or post-install verification failure."""
    code = EXIT_VERIFY
    reason = "bad-package"


class Incompatible(GdhError):
    """Strict gate refused this unit."""
    code = EXIT_INCOMPATIBLE
    reason = "incompatible"


class FaultInjected(Exception):
    """Raised by GDH_FAULT to simulate a crash at a named step."""

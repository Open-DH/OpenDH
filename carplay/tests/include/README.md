# Test-only header stand-ins

These headers let the host tests compile on a computer with only a C compiler and
Python. They declare just the types, constants and functions that `carplay/` and `screensavers/` use, and
they were written for this repository. They are not copies of the ALSA, Xlib or libusb
headers, and struct layouts differ from the real ones.

**Never use this directory for a target build.** The top-level `Makefile` uses the real headers
of the SDK. `stub_libs.c` holds the matching function bodies: every device is absent.

EGL and OpenGL ES are in `screensavers/tests/include/`, with the bodies in `screensavers/tests/fake_gl.c`.

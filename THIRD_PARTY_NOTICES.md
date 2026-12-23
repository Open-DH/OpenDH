# Third-party notices

## CPC200-CCPA protocol research

Message numbers, field layouts and behaviour in `carplay/adapter/cpc200_protocol.h` were
partly taken from the community documentation in `lvalen91/CPC200-CCPA_resources`, which is
published under this license:

    MIT License
    
    Copyright (c) 2025 lvalen91
    
    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:
    
    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.
    
    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.

That project's firmware files and tools are not included here.

## Cluster navigation research

The GPL project of tslany on the same subject was studied before `carplay/src/cluster_nav.c` was written.
No code from it is included.

## Ed25519 sample code

`installer/gdh/ed25519.py` is adapted from the Python sample code in
[RFC 8032](https://www.rfc-editor.org/rfc/rfc8032), section 6. Copyright (c) 2017 IETF Trust and the
persons identified as authors of the code, Revised BSD License (BSD-3-Clause). The full license text is
at the top of that file.

## Interface information

Device names, message numbers and D-Bus names of the head unit's own software appear where the
program must talk to it. They were learned by measurement in a car and by studying the
software installed on it, so this is not a clean-room design. No factory program, source file, header, library, font or picture is
included.

## Libraries used at run time, not included

The program links to libusb-1.0 (LGPL-2.1-or-later), ALSA `libasound` (LGPL-2.1-or-later),
libX11 and libXi (MIT/X11) and glibc (LGPL-2.1-or-later), as installed on the head unit,
and loads libXtst (MIT/X11). It starts GStreamer's `gst-launch-0.10` and the D-Bus tools as
separate programs. None of them is distributed here.

The screensavers link to libX11, glibc and the head unit's own EGL and OpenGL ES libraries, which
are proprietary and are not distributed here. Their shaders and the landscape generator are part
of this project; no picture, map or font of others is used.

`carplay/tests/include/` and `screensavers/tests/include/` contain stand-ins written for the tests of this project. They
repeat names and values of public interfaces, and are not copies of those libraries' headers.

## Images

`docs/images/` is the OpenDH logo ([terms](TRADEMARKS.md)). The letters of its tagline are outlines drawn from Noto
Sans (SIL Open Font License 1.1). No font file is included.

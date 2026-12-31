#!/usr/bin/python
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Tell a freshly started HOME to draw itself, the way the factory screen manager does.

Run as meego on the session bus. A HOME that replaces one already on screen stays
black until HOME is pressed: UISH believes it is already in front and says nothing.
This sends UISH's own "come to the front" message (entry 266, the main menu).
The keeper (boot_guard.sh) runs it only when UISH last put HOME in front.
"""
import dbus, dbus.lowlevel

PRE_FG, UISH, HOME, FRONT = 2, 1, 3, 1

data = dbus.ByteArray('\x03\0\0\0\x02\0\0\0\x18\0\0\0' + '\0' * 8 + '\x0a\x01\0\0')
m = dbus.lowlevel.MethodCallMessage('com.lge.car.afw.app%d' % HOME, '/event',
                                    'com.lge.car.afw.iface', 'ReceiveEvent')
m.append(signature='(iiiiay)i', *((PRE_FG, UISH, HOME, -1, data), FRONT))
m.set_no_reply(True)
bus = dbus.SessionBus()
bus.send_message(m)
bus.flush()

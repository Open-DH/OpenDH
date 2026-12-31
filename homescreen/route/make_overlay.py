#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Write home_overlay.json: two buttons under the factory HOME wheel, "Apps" and "Repair".

    make_overlay.py STOCK_HOME_QML

STOCK_HOME_QML is DHAVN_AppHomeScreen_Main.qml from your own unit, unchanged. It is checked by
hash, read and never copied: the overlay holds only the lines OpenDH adds after line 144.

Each button gives way only while the factory wheel itself holds the same entry: the icon
library in ../native sets OdhNativeApps and OdhNativeRepair.
"""
import hashlib
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "installer"))
from gdh import txn  # noqa: E402

STOCK = "7e58978ce32436c24e7e2cb0119b6f801510f92fbd7e05c03e9de41693c8fef8"
LINE = 144
LINE_HASH = "2a44168318e224e1f830fe9ab620aa00dd4f7b3fb19ef4399abf59593cf0756d"
BUTTONS = """\

        // OpenDH: two buttons that ask a service on the unit's own loopback address to open
        // one fixed program. Touch only; the factory's knob order is not changed.
        Item {
            id: openDhTiles
            x: 0; y: 0
            width: mainMenuItems.width; height: mainMenuItems.height
            property int tileY: 648
            property int tileH: 62

            function canAct() {
                return (mainMenuItems.opacity == 1) && !goSubMenuAni.running && !goMainMenuAni.running
            }
            function ask(url) {
                var request = new XMLHttpRequest()
                request.open("GET", url, true)
                request.send()
            }

            Rectangle {
                id: openDhAppsTile
                visible: typeof OdhNativeApps == "undefined" || OdhNativeApps == null
                x: 300; y: openDhTiles.tileY; width: 240; height: openDhTiles.tileH
                radius: 8; color: openDhAppsMouse.pressed ? "#16324A" : "#1D212A"
                border.width: 2; border.color: openDhAppsMouse.pressed ? "#3CB3FF" : "#59616F"
                Text { anchors.centerIn: parent; text: "Apps"; color: "white"
                       font.family: EngineListener.getFont(false); font.pointSize: 22 }
                MouseArea { id: openDhAppsMouse; anchors.fill: parent; beepEnabled: false
                            enabled: openDhTiles.canAct()
                            onClicked: openDhTiles.ask("http://127.0.0.1:8899/launch/apps") }
            }
            Rectangle {
                id: openDhRepairTile
                visible: typeof OdhNativeRepair == "undefined" || OdhNativeRepair == null
                x: 960; y: openDhTiles.tileY; width: 220; height: openDhTiles.tileH
                radius: 8; color: openDhRepairMouse.pressed ? "#16324A" : "#1D212A"
                border.width: 2; border.color: "#F5941D"
                Text { anchors.centerIn: parent; text: "Repair"; color: "white"
                       font.family: EngineListener.getFont(false); font.pointSize: 22 }
                MouseArea { id: openDhRepairMouse; anchors.fill: parent; beepEnabled: false
                            enabled: openDhTiles.canAct()
                            onClicked: openDhTiles.ask("http://127.0.0.1:8897/installer") }
            }
        }"""


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    stock = Path(sys.argv[1]).read_bytes()
    if hashlib.sha256(stock).hexdigest() != STOCK:
        raise SystemExit("not the stock Home file this overlay is pinned to")
    spec = dict(format="gdh-overlay/1", target="/app/share/AppHomeMenu/qml/DHAVN_AppHomeScreen_Main.qml",
                normalize_eol=False, stock_sha256=STOCK, result_sha256="0" * 64,
                ops=[dict(op="insert_after", line=LINE, line_sha256=LINE_HASH, text=BUTTONS.split("\n"))])
    # The engine reports the produced hash when the pinned one differs.
    try:
        txn.apply_generator(spec, stock)
    except Exception as error:
        found = re.search("result hash ([0-9a-f]{64})", str(error))
        if not found:
            raise
        spec["result_sha256"] = found.group(1)
    txn.apply_generator(spec, stock)
    (HERE / "home_overlay.json").write_text(json.dumps(spec, indent=1) + "\n")
    print(spec["result_sha256"])


if __name__ == "__main__":
    main()

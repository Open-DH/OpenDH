#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Write home_overlay.json: two buttons under the factory HOME wheel, the apps dashboard
and Repair.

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
            id: aoTiles
            x: 0; y: 0
            width: mainMenuItems.width; height: mainMenuItems.height
            property int launchPort: 8899
            property int tileY: 648
            property int tileH: 62
            property int tileW: 240
            property int aoDriveX: 300

            function launchUrl(kind) {
                return "http://127.0.0.1:" + launchPort + "/launch/" + kind
            }

            function aoLog(msg) {
                try { EngineListener.logForQML("AO_HOME: " + msg) } catch (e) { }
            }

            function canAct() {
                return (mainMenuItems.opacity == 1) && !goSubMenuAni.running && !goMainMenuAni.running
            }

            function launch(kind) {
                var url = launchUrl(kind)
                aoLog("tap " + kind + " -> " + url)
                try { EngineListener.playBeep() } catch (e) { }

                try {
                    var xhr = new XMLHttpRequest()
                    xhr.open("GET", url, true)
                    xhr.onreadystatechange = function() {
                        if (xhr.readyState === 4) {
                            aoLog(kind + " -> HTTP " + xhr.status + " " + xhr.responseText)
                        }
                    }
                    xhr.send()
                    return
                } catch (e) {
                    aoLog("XMLHttpRequest unusable (" + e + ") - using Image GET fallback")
                }

                aoTriggerImage.source = ""
                aoTriggerImage.source = url + "?t=" + (new Date()).getTime()
            }

            Image {
                id: aoTriggerImage
                width: 1; height: 1; opacity: 0
                source: ""

                onStatusChanged: {
                    if (status == Image.Error) {
                        aoLog("fallback GET finished (non-image reply): " + source)
                    }
                }
            }

            Component.onCompleted: {
                try {
                    aoLog("tiles loaded; XMLHttpRequest=" + (typeof XMLHttpRequest)
                          + " port=" + launchPort)
                } catch (e) {
                }
            }

            Item {
                id: aoDriveTile
                visible: typeof OdhNativeApps == "undefined" || OdhNativeApps == null
                x: aoTiles.aoDriveX
                y: aoTiles.tileY
                width: aoTiles.tileW
                height: aoTiles.tileH

                property bool pressed: false

                Rectangle {
                    id: aoDriveCard
                    anchors.fill: parent
                    radius: 8
                    opacity: 0.94
                    color: aoDriveTile.pressed ? "#16324A" : "#1D212A"
                    border.width: 2
                    border.color: aoDriveTile.pressed ? "#3CB3FF" : "#59616F"
                }

                // Wheel glyph - ring + hub + three spokes.
                Item {
                    id: aoDriveGlyph
                    x: 14
                    width: 36; height: 36
                    anchors.verticalCenter: parent.verticalCenter

                    Rectangle {
                        anchors.fill: parent
                        radius: 18
                        color: "transparent"
                        border.width: 3
                        border.color: aoDriveTile.pressed ? "#3CB3FF" : "#8FA0B8"

                        Rectangle {
                            width: 7; height: 7; radius: 3.5
                            anchors.centerIn: parent
                            color: aoDriveTile.pressed ? "#3CB3FF" : "#8FA0B8"
                        }

                        Rectangle {
                            width: 26; height: 3
                            anchors.centerIn: parent
                            color: aoDriveTile.pressed ? "#3CB3FF" : "#8FA0B8"

                            Rectangle {
                                width: 26; height: 3
                                anchors.centerIn: parent
                                color: aoDriveTile.pressed ? "#3CB3FF" : "#8FA0B8"
                                rotation: 60
                            }

                            Rectangle {
                                width: 26; height: 3
                                anchors.centerIn: parent
                                color: aoDriveTile.pressed ? "#3CB3FF" : "#8FA0B8"
                                rotation: 120
                            }
                        }
                    }
                }

                Text {
                    id: aoDriveLabel
                    x: 62
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Apps"
                    style: Text.Outline
                    color: aoDriveTile.pressed ? "#3CB3FF" : "#FAFAFA"
                    font.family: EngineListener.getFont(false)
                    font.pointSize: 22
                }

                MouseArea {
                    id: aoDriveMA
                    anchors.fill: parent
                    beepEnabled: false
                    enabled: aoTiles.canAct()

                    onPressed: aoDriveTile.pressed = true

                    onReleased: {
                        var was = aoDriveTile.pressed
                        aoDriveTile.pressed = false
                        if (was && aoTiles.canAct()) aoTiles.launch("apps")
                    }

                    onCanceled: aoDriveTile.pressed = false
                    onExited: aoDriveTile.pressed = false
                }
            }
            Rectangle {
                id: openDhRepairTile
                visible: typeof OdhNativeRepair == "undefined" || OdhNativeRepair == null
                x: 960; y: aoTiles.tileY; width: 220; height: aoTiles.tileH
                radius: 8; color: openDhRepairMouse.pressed ? "#16324A" : "#1D212A"
                border.width: 2; border.color: "#F5941D"
                Text { anchors.centerIn: parent; text: "Repair"; color: "white"
                       font.family: EngineListener.getFont(false); font.pointSize: 22 }
                MouseArea { id: openDhRepairMouse; anchors.fill: parent; beepEnabled: false
                            enabled: aoTiles.canAct()
                            onClicked: { var request = new XMLHttpRequest()
                                         request.open("GET", "http://127.0.0.1:8897/installer", true)
                                         request.send() } }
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

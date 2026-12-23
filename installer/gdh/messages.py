# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Plain-language text for every failure reason (the on-screen and printed copy).

Keep sentences short: this is read in a parked car.  `reason` slugs come from
errors.GdhError; every slug raised anywhere must have an entry (a unit test
enforces it).
"""

UNCHANGED = "Nothing on your car was changed."
RESTORED = "Your previous software was restored."

MESSAGES = {
    "no-update-found": (
        "No update found",
        "There is no OpenDH update on this drive. " + UNCHANGED,
        "Put the .gdhb file in a folder named OpenDH on the USB drive and try again."),
    "ambiguous-media": (
        "More than one kind of update",
        "This drive holds updates for different packages. " + UNCHANGED,
        "Leave only one update file on the drive and try again."),
    "media-removed": (
        "The drive was removed too early",
        "The update could not be copied from the drive. " + UNCHANGED,
        "Insert the drive again and wait for 'You can remove the drive'."),
    "bad-package": (
        "This update file is damaged or not genuine",
        "The file failed its signature or integrity check. " + UNCHANGED,
        "Download the update again from the official source and copy it to the drive."),
    "incompatible": (
        "This update does not match your head unit",
        "The software on this unit is not one this update supports. " + UNCHANGED,
        "Check the model, region and software version. Do not force the install."),
    "insufficient-storage": (
        "Not enough free space",
        "The unit does not have enough free space for this update. " + UNCHANGED,
        "Remove components you no longer use, then try again."),
    "not-writable": (
        "The unit would not allow the update",
        "A folder this update writes to is read-only. " + UNCHANGED,
        "Restart the unit and try again. If it repeats, create a diagnostic report."),
    "missing-dependency": (
        "Something this update needs is missing",
        "A part this update depends on is not installed. " + UNCHANGED,
        "Install the required component first, or use a full update package."),
    "downgrade": (
        "This update is older than what you have",
        "The installed version is newer than this file. " + UNCHANGED,
        "If you meant to go back to the older version, confirm a downgrade."),
    "downgrade-unsupported": (
        "Cannot go back to that version",
        "The installed version cannot be downgraded that far. " + UNCHANGED,
        "Uninstall first, then install the older version."),
    "update-pending": (
        "The last update is still being checked",
        "The previous update has not been confirmed yet. " + UNCHANGED,
        "Restart the unit and wait for the home screen, then try again."),
    "health-failed": (
        "The update did not work",
        "The new software did not pass its start-up check. " + RESTORED,
        "Keep using the car normally and report the problem with a diagnostic report."),
    "interrupted": (
        "An installation was interrupted",
        "A previous install did not finish.",
        "Restart the unit. The installer finishes the recovery by itself."),
    "update-interrupted": (
        "The update was interrupted",
        "The unit was switched off before the update finished. "
        "The software you had before is still in place.",
        "Start the update again."),
    "busy": (
        "An installation is already running",
        "Only one installation can run at a time.",
        "Wait for it to finish."),
    "overlay-mounted": (
        "Restart needed before changing software",
        "The home screen changes are active right now. " + UNCHANGED,
        "Restart into maintenance mode and try again."),
    "refused": (
        "The update was not accepted",
        "The installer refused this request. " + UNCHANGED,
        "Create a diagnostic report and share it with support."),
    "internal": (
        "Unexpected installer error",
        "The installer hit an unexpected problem.",
        "Restart the unit, then create a diagnostic report."),
}


def explain(reason):
    title, body, action = MESSAGES.get(reason, MESSAGES["internal"])
    return {"reason": reason, "title": title, "message": body, "action": action}

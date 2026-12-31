/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* setup_state.c - see setup_state.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "setup_state.h"

static const char *const STAGE[SV_STAGES] = {
    "preparing", "compatibility", "installing", "verifying", "success", "restart",
    "failed", "recovery", "welcome_back"
};

const char *sv_stage_name(sv_stage stage)
{
    return (unsigned)stage < SV_STAGES ? STAGE[stage] : "";
}

const char *sv_usb_text(sv_usb usb)
{
    switch (usb) {
    case SV_USB_KEEP:       return "Keep it in";
    case SV_USB_REMOVE:     return "You can remove it";
    case SV_USB_NOT_NEEDED: return "Not needed";
    default:                return "";
    }
}

const char *sv_restart_text(sv_restart restart)
{
    switch (restart) {
    case SV_RESTART_NO:    return "Not needed";
    case SV_RESTART_NOW:   return "Turn the car off, then on";
    case SV_RESTART_LATER: return "Needed when this finishes";
    case SV_RESTART_DONE:  return "Done";
    default:               return "Not known yet";
    }
}

const char *sv_find_text(sv_find find)
{
    switch (find) {
    case SV_FIND_HOME:          return "Press HOME, then touch Apps";
    case SV_FIND_AFTER_RESTART: return "After the restart: HOME, then Apps";
    case SV_FIND_AFTER_SETUP:   return "Check for a Home shortcut after setup";
    case SV_FIND_UNKNOWN:       return "Home shortcut could not be checked";
    default:                    return "";
    }
}

void sv_init(sv_state *s, sv_stage stage)
{
    memset(s, 0, sizeof(*s));
    s->stage = stage;
    s->percent = -1;
}

static void fill(char *dst, size_t n, const char *text)
{
    if (!dst[0]) snprintf(dst, n, "%s", text);
}

void sv_complete(sv_state *s)
{
    const char *title, *happening, *todo;
    if ((s->stage == SV_SUCCESS || s->stage == SV_WELCOME_BACK) && !s->verified) {
        int demo = s->demo;
        sv_init(s, SV_VERIFYING);
        s->usb = SV_USB_KEEP;
        s->demo = demo;
    }
    switch (s->stage) {
    case SV_PREPARING:
        title = "Preparing";
        happening = "OpenDH is getting the files ready.";
        todo = "Stay parked and keep the car on.";
        break;
    case SV_COMPATIBILITY:
        title = "Checking compatibility";
        happening = "Checking that these files are signed and made for this car's software.";
        todo = "Stay parked and keep the car on.";
        break;
    case SV_INSTALLING:
        title = "Installing";
        happening = "OpenDH is being written to the car.";
        todo = "Stay parked. Do not turn the car off.";
        break;
    case SV_VERIFYING:
        title = "Checking the result";
        happening = "Making sure the change works before calling it done.";
        todo = "Stay parked and keep the car on.";
        break;
    case SV_SUCCESS:
        title = "Installed and checked";
        happening = "The change passed its check.";
        todo = "Nothing else is needed.";
        break;
    case SV_RESTART:
        title = "Restart to finish";
        happening = "The change is saved and happens while the screen starts again.";
        todo = "Turn the car off, wait a moment, turn it on, then open Manager to check it.";
        break;
    case SV_FAILED:
        title = "The install did not finish";
        happening = s->change == SV_CHANGE_NONE ? "Nothing on your car was changed." :
                    s->change == SV_CHANGE_ROLLED_BACK ? "Your previous software was restored." :
                    s->change == SV_CHANGE_PARTIAL ? "Part of the change is done. The rest is not." :
                    "What changed could not be checked.";
        todo = s->change == SV_CHANGE_NONE ? "Check the drive before starting again." :
               s->change == SV_CHANGE_ROLLED_BACK ? "Check OpenDH in Recovery before trying again." :
               s->change == SV_CHANGE_PARTIAL ? "Check remaining files in Recovery. If Manager will not open, use HOME then Repair." :
               "Check OpenDH in Recovery. If Manager will not open, use HOME then Repair.";
        break;
    case SV_RECOVERY:
        title = "Recovery needed";
        happening = "A change was left unfinished.";
        todo = "Use Recovery to recover the interrupted change. If Manager will not open, use HOME then Repair.";
        break;
    default:
        title = "Welcome back";
        happening = "OpenDH was checked after the restart.";
        todo = "Your apps are ready.";
        break;
    }
    fill(s->title, sizeof(s->title), title);
    fill(s->happening, sizeof(s->happening), happening);
    fill(s->todo, sizeof(s->todo), todo);
}

static int word(const char *value, const char *const *words, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (words[i] && !strcmp(value, words[i])) return i;
    return -1;
}

int sv_parse(const char *text, sv_state *s, char *why, size_t n)
{
    static const char *const USB[] = { "unstated", "keep", "remove", "not_needed" };
    static const char *const RESTART[] = { "unknown", "no", "now", "later", "done" };
    static const char *const FIND[] = { "unstated", "home", "after_restart", "after_setup",
                                        "unknown" };
    static const char *const CHANGE[] = { "unknown", "none", "rolled_back", "partial" };
    static const char *const YESNO[] = { "no", "yes" };
    char line[320];
    const char *p = text;
    int have_stage = 0, v;

    sv_init(s, SV_PREPARING);
    if (n) why[0] = 0;
    while (p && *p) {
        size_t len = strcspn(p, "\n");
        char *value;
        if (len >= sizeof(line)) {
            snprintf(why, n, "line too long");
            return 0;
        }
        memcpy(line, p, len);
        line[len] = 0;
        p += len + (p[len] == '\n');
        if (!line[0] || line[0] == '#') continue;
        value = strchr(line, '=');
        if (!value) {
            snprintf(why, n, "no '=' in: %.60s", line);
            return 0;
        }
        *value++ = 0;
        v = 0;
        if (!strcmp(line, "stage")) {
            v = word(value, STAGE, SV_STAGES);
            if (v >= 0) s->stage = (sv_stage)v, have_stage = 1;
        } else if (!strcmp(line, "usb")) {
            v = word(value, USB, 4);
            if (v >= 0) s->usb = (sv_usb)v;
        } else if (!strcmp(line, "restart")) {
            v = word(value, RESTART, 5);
            if (v >= 0) s->restart = (sv_restart)v;
        } else if (!strcmp(line, "find")) {
            v = word(value, FIND, 5);
            if (v >= 0) s->find = (sv_find)v;
        } else if (!strcmp(line, "change")) {
            v = word(value, CHANGE, 4);
            if (v >= 0) s->change = (sv_change)v;
        } else if (!strcmp(line, "verified") || !strcmp(line, "demo")) {
            v = word(value, YESNO, 2);
            if (v >= 0) *(line[0] == 'v' ? &s->verified : &s->demo) = v;
        } else if (!strcmp(line, "percent")) {
            char *end;
            long pct = strtol(value, &end, 10);
            if (end == value || *end || pct < 0 || pct > 100) v = -1;
            else s->percent = (int)pct;
        } else if (!strcmp(line, "title")) {
            snprintf(s->title, sizeof(s->title), "%.95s", value);
        } else if (!strcmp(line, "happening")) {
            snprintf(s->happening, sizeof(s->happening), "%.239s", value);
        } else if (!strcmp(line, "todo")) {
            snprintf(s->todo, sizeof(s->todo), "%.239s", value);
        } else {
            snprintf(why, n, "unknown key: %.60s", line);
            return 0;
        }
        if (v < 0) {
            snprintf(why, n, "bad value for %.20s: %.60s", line, value);
            return 0;
        }
    }
    if (!have_stage) {
        snprintf(why, n, "no stage");
        return 0;
    }
    return 1;
}

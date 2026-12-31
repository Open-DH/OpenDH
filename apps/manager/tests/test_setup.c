/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Host tests for the install/recovery screen state and its text form. */
#include <stdio.h>
#include <string.h>
#include "setup_state.h"

static int checks, failed;
#define CHECK(x) do { checks++; if (!(x)) { failed++; \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

int main(void)
{
    sv_state s;
    char why[128];

    CHECK(sv_parse("stage=installing\nusb=keep\nrestart=later\npercent=40\ndemo=yes\n",
                   &s, why, sizeof(why)));
    CHECK(s.stage == SV_INSTALLING && s.usb == SV_USB_KEEP && s.percent == 40 && s.demo);

    /* No percentage unless one is given. */
    CHECK(sv_parse("# c\nstage=preparing\n", &s, why, sizeof(why)) && s.percent == -1);

    /* Success is never shown before verification. */
    CHECK(sv_parse("stage=success\n", &s, why, sizeof(why)));
    sv_complete(&s);
    CHECK(s.stage == SV_VERIFYING && !strstr(s.title, "Installed"));
    CHECK(sv_parse("stage=welcome_back\n", &s, why, sizeof(why)));
    sv_complete(&s);
    CHECK(s.stage == SV_VERIFYING);
    CHECK(sv_parse("stage=success\nverified=yes\n", &s, why, sizeof(why)));
    sv_complete(&s);
    CHECK(s.stage == SV_SUCCESS && s.title[0] && s.todo[0]);

    for (int w = 0; w < 2; ++w) for (int custom = 0; custom < 2; ++custom) {
        sv_init(&s, w ? SV_WELCOME_BACK : SV_SUCCESS);
        s.demo = 1; s.usb = SV_USB_REMOVE; s.restart = SV_RESTART_DONE;
        s.find = SV_FIND_HOME; s.percent = 100;
        if (custom) {
            strcpy(s.title, "Installed and checked");
            strcpy(s.happening, "Everything is ready");
            strcpy(s.todo, "Nothing else is needed.");
        }
        sv_complete(&s);
        CHECK(s.stage == SV_VERIFYING && s.demo && !s.verified);
        CHECK(s.percent == -1 && s.usb == SV_USB_KEEP && s.restart == SV_RESTART_UNKNOWN);
        CHECK(s.find != SV_FIND_HOME && !strstr(s.title,"Installed") &&
              !strstr(s.todo,"Nothing") && !strstr(s.happening,"ready"));
    }
    sv_init(&s, SV_FAILED);
    s.change = SV_CHANGE_PARTIAL;
    sv_complete(&s);
    CHECK(strstr(s.todo, "Repair") && !strstr(s.todo,"try again"));
    /* A failure says what changed, and admits when it does not know. */
    CHECK(sv_parse("stage=failed\nchange=rolled_back\n", &s, why, sizeof(why)));
    sv_complete(&s);
    CHECK(strstr(s.happening, "restored"));
    CHECK(sv_parse("stage=failed\n", &s, why, sizeof(why)));
    sv_complete(&s);
    CHECK(strstr(s.happening, "could not be checked"));

    CHECK(!sv_parse("usb=keep\n", &s, why, sizeof(why)) && why[0]);
    CHECK(!sv_parse("stage=done\n", &s, why, sizeof(why)));
    CHECK(!sv_parse("stage=failed\nchange=maybe\n", &s, why, sizeof(why)));
    CHECK(!sv_parse("stage=installing\npercent=101\n", &s, why, sizeof(why)));
    CHECK(!sv_parse("stage=installing\nrun=/bin/sh\n", &s, why, sizeof(why)));
    CHECK(!sv_parse("stage\n", &s, why, sizeof(why)));

    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}

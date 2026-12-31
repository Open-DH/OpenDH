/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
#include "cpc200_session.c"

#include <assert.h>

static unsigned writes;
static cp_header_t last_header;
static cp_touch_t last_touch;
static int work_mode_sent;
static uint32_t work_mode_value;

int cpc_usb_bulk_write(cpc_usb *usb, const void *data, int len, int timeout)
{
    (void)usb;
    (void)timeout;
    assert(len >= (int)CPC_HEADER_SIZE);
    memcpy(&last_header, data, sizeof(last_header));
    assert(cp_header_valid(&last_header));
    assert(last_header.length == (unsigned)len - CPC_HEADER_SIZE);
    if (last_header.type == CPC_TYPE_TOUCH)
        memcpy(&last_touch, (const char *)data + CPC_HEADER_SIZE, sizeof(last_touch));
    if (last_header.type == CPC_TYPE_SENDFILE) {
        const char *p = (const char *)data + CPC_HEADER_SIZE;
        uint32_t plen;
        memcpy(&plen, p, 4);
        if (plen == 22 && !memcmp(p + 4, "/etc/android_work_mode", 22)) {
            work_mode_sent++;
            memcpy(&work_mode_value, p + 4 + plen + 1 + 4, 4);
        }
    }
    writes++;
    return 0;
}

int cpc_usb_bulk_read(cpc_usb *usb, void *data, int len, int timeout, int *got)
{
    (void)usb; (void)data; (void)len; (void)timeout;
    *got = 0;
    return CPC_USB_ERROR_NO_DEVICE;
}

static void event(cpc_session *session, unsigned command, uint32_t type, uint32_t wifi, unsigned length)
{
    uint32_t payload[2] = {type, wifi};
    cp_header_t header;
    cp_header_init(&header, command, length);
    cpc_dispatch(session, &header, (const uint8_t *)payload);
}

static void assert_touch(cpc_session *session, cp_mtouch_point_t *point, int aa, unsigned action)
{
    assert(cpc_session_send_touch_multi(session, point, 1) == 0);
    assert(last_header.type == (aa ? CPC_TYPE_TOUCH : CPC_TYPE_MULTITOUCH));
    if (aa)
        assert(last_touch.action == action && last_touch.x == 2500 &&
               last_touch.y == 7500 && last_touch.flags == 0);
}

int main(void)
{
    cpc_session_config cfg = {0};
    cp_mtouch_point_t point = {.x = 0.25f, .y = 0.75f, .action = CPC_TOUCH_DOWN, .pointer_id = 0};
    cpc_session *session;
    unsigned before;
    int enabled;

    for (enabled = 0; enabled <= 1; enabled++) {
        cfg.android_auto = enabled;
        session = cpc_session_create(NULL, &cfg);
        assert(session);
        assert_touch(session, &point, 0, 0);     /* no PLUGGED on a midstream attach */
        event(session, CPC_TYPE_PLUGGED, CPC_PHONE_ANDROID_AUTO, 1, 4);
        assert_touch(session, &point, 0, 0);     /* truncated notice */
        event(session, CPC_TYPE_PLUGGED, CPC_PHONE_ANDROID_AUTO, 2, 8);
        assert_touch(session, &point, 0, 0);     /* unsupported transport flag */
        event(session, CPC_TYPE_PLUGGED, CPC_PHONE_ANDROID_AUTO, 1, 8);
        assert_touch(session, &point, enabled, CPC_TOUCH_SINGLE_DOWN);
        point.action = CPC_TOUCH_MOVE;
        assert_touch(session, &point, enabled, CPC_TOUCH_SINGLE_MOVE);
        point.action = CPC_TOUCH_UP;
        assert_touch(session, &point, enabled, CPC_TOUCH_SINGLE_UP);
        point.action = CPC_TOUCH_DOWN;
        event(session, CPC_TYPE_PHASE, CPC_PHASE_ENDED, 0, 4);
        assert_touch(session, &point, 0, 0);

        event(session, CPC_TYPE_PLUGGED, CPC_PHONE_ANDROID_AUTO, 0, 8);
        assert_touch(session, &point, enabled, CPC_TOUCH_SINGLE_DOWN);
        if (enabled) {
            before = writes;
            point.x = -0.1f;
            assert(cpc_session_send_touch_multi(session, &point, 1) < 0);
            point.x = 0.25f;
            point.action = 0xffffffffu;
            assert(cpc_session_send_touch_multi(session, &point, 1) < 0);
            point.action = CPC_TOUCH_DOWN;
            assert(cpc_session_send_touch_multi(session, &point, 2) < 0);
            assert(writes == before);
        }
        event(session, CPC_TYPE_UNPLUGGED, 0, 0, 0);
        assert_touch(session, &point, 0, 0);
        event(session, CPC_TYPE_PLUGGED, CPC_PHONE_ANDROID_AUTO, 1, 8);
        event(session, CPC_TYPE_PLUGGED, CPC_PHONE_CARPLAY_USB, 1, 8);
        assert_touch(session, &point, 0, 0);
        cpc_session_destroy(session);
    }
    puts("CPC touch: AA down/move/up, opt-in, detach, and CarPlay fallback PASS");

    /* The adapter starts Android Auto only after android_work_mode = 1 at session start
     * (without it a phone paired but never connected). */
    for (enabled = 0; enabled <= 1; enabled++) {
        cfg.android_auto = enabled;
        work_mode_sent = 0;
        work_mode_value = 0;
        session = cpc_session_create((cpc_usb *)&writes, &cfg);
        assert(session);
        assert(cpc_session_init(session) == 0);
        assert(work_mode_sent == enabled && work_mode_value == (uint32_t)enabled);
        cpc_session_destroy(session);
    }
    puts("CPC init: android_work_mode = 1 only with --android-auto PASS");
    return 0;
}

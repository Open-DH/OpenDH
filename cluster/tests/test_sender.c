/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Test helper: sends one LgeDBus_CANTPSendMsg(ay) to com.lge.car.micom /Dtc like AppNavi, through
 * dbus_connection_send ("send"), dbus_connection_send_with_reply ("reply") or
 * dbus_connection_send_with_reply_and_block ("block"). Built for host and i686. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;
typedef struct DBusPendingCall DBusPendingCall;
typedef struct { const char *name, *message; unsigned d1; void *pad; } DBusError;
extern void dbus_error_init(DBusError *);
extern DBusConnection *dbus_bus_get(int, DBusError *);
extern DBusMessage *dbus_message_new_method_call(const char *, const char *, const char *, const char *);
extern unsigned dbus_message_append_args(DBusMessage *, int, ...);
extern unsigned dbus_connection_send(DBusConnection *, DBusMessage *, uint32_t *);
extern unsigned dbus_connection_send_with_reply(DBusConnection *, DBusMessage *, DBusPendingCall **, int);
extern DBusMessage *dbus_connection_send_with_reply_and_block(DBusConnection *, DBusMessage *, int, DBusError *);
extern void dbus_pending_call_block(DBusPendingCall *);
extern DBusMessage *dbus_pending_call_steal_reply(DBusPendingCall *);
extern void dbus_connection_flush(DBusConnection *);
int main(int argc, char **argv)
{
    DBusError e;
    DBusConnection *c;
    DBusMessage *m, *r = NULL;
    uint8_t b[80];
    const uint8_t *p = b;
    int n = 0;
    if (argc != 3) return 2;
    while (argv[2][2 * n] && n < 80) { unsigned v; sscanf(argv[2] + 2 * n, "%2x", &v); b[n++] = (uint8_t)v; }
    dbus_error_init(&e);
    if (!(c = dbus_bus_get(0, &e))) return 3;
    m = dbus_message_new_method_call("com.lge.car.micom", "/Dtc", "com.lge.car.micom.dtc", "LgeDBus_CANTPSendMsg");
    dbus_message_append_args(m, (int)'a', (int)'y', &p, n, 0);
    if (!strcmp(argv[1], "send")) {
        dbus_connection_send(c, m, NULL);
        dbus_connection_flush(c);
    } else if (!strcmp(argv[1], "reply")) {
        DBusPendingCall *pc = NULL;
        dbus_connection_send_with_reply(c, m, &pc, 5000);
        dbus_connection_flush(c);
        if (pc) { dbus_pending_call_block(pc); r = dbus_pending_call_steal_reply(pc); }
    } else {
        r = dbus_connection_send_with_reply_and_block(c, m, 5000, &e);
    }
    return (strcmp(argv[1], "send") && !r) ? 4 : 0;
}

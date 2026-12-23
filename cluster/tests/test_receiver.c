/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Test helper: a stand-in for micommanager on a private session bus. Owns com.lge.car.micom,
 * prints the byte array of every LgeDBus_CANTPSendMsg call it receives (one hex line each, flushed),
 * and answers calls that expect a reply. Host build against libdbus-1.so.3; no headers needed. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;
typedef struct { const char *name, *message; unsigned d1; void *pad; } DBusError;
typedef struct { void *p[4]; int i[12]; void *pad[4]; } DBusMessageIter;
extern void dbus_error_init(DBusError *);
extern DBusConnection *dbus_bus_get(int, DBusError *);
extern int dbus_bus_request_name(DBusConnection *, const char *, unsigned, DBusError *);
extern unsigned dbus_connection_read_write(DBusConnection *, int);
extern DBusMessage *dbus_connection_pop_message(DBusConnection *);
extern unsigned dbus_message_is_method_call(DBusMessage *, const char *, const char *);
extern unsigned dbus_message_iter_init(DBusMessage *, DBusMessageIter *);
extern void dbus_message_iter_recurse(DBusMessageIter *, DBusMessageIter *);
extern void dbus_message_iter_get_fixed_array(DBusMessageIter *, void *, int *);
extern unsigned dbus_message_get_no_reply(DBusMessage *);
extern DBusMessage *dbus_message_new_method_return(DBusMessage *);
extern unsigned dbus_connection_send(DBusConnection *, DBusMessage *, uint32_t *);
extern void dbus_connection_flush(DBusConnection *);
extern void dbus_message_unref(DBusMessage *);

int main(void)
{
    DBusError e;
    DBusConnection *c;
    dbus_error_init(&e);
    if (!(c = dbus_bus_get(0, &e))) return 2;
    if (dbus_bus_request_name(c, "com.lge.car.micom", 4, &e) != 1) return 3;
    printf("READY\n");
    fflush(stdout);
    while (dbus_connection_read_write(c, -1)) {
        DBusMessage *m;
        while ((m = dbus_connection_pop_message(c))) {
            if (dbus_message_is_method_call(m, "com.lge.car.micom.dtc", "LgeDBus_CANTPSendMsg")) {
                DBusMessageIter it, sub;
                const uint8_t *a = NULL;
                int n = 0, i;
                if (dbus_message_iter_init(m, &it)) {
                    dbus_message_iter_recurse(&it, &sub);
                    dbus_message_iter_get_fixed_array(&sub, &a, &n);
                }
                for (i = 0; i < n; i++) printf("%02x", a[i]);
                printf("\n");
                fflush(stdout);
                if (!dbus_message_get_no_reply(m)) {
                    DBusMessage *r = dbus_message_new_method_return(m);
                    dbus_connection_send(c, r, NULL);
                    dbus_connection_flush(c);
                    dbus_message_unref(r);
                }
            }
            dbus_message_unref(m);
        }
    }
    return 0;
}

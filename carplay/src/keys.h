/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * keys.h — factory hard-key and rotary-dial input for CarPlay.
 *
 * The Genesis DIS exposes three evdev nodes:
 *   event0  "LGE IVI MICOM Touchscreen"   (EV_ABS)          - handled by touch.c
 *   event1  "LGE IVI MICOM Hard Keys"     (EV_KEY, full key bitmap)
 *   event2  "LGE IVI MICOM Dial Encoders" (EV_REL, REL_X/Y/Z)
 *
 * Steering-wheel buttons, the console buttons and the volume knob all arrive on
 * event1/event2, i.e. through the MICOM. The factory X server claims event1 as a
 * core keyboard (InputClass "LG IVI MICOM Hard Keys", MatchTag "micom_buttons"),
 * and the factory apps and DHAVN_MOSTManager read it too, so by default we open
 * the devices READ-ONLY and never EVIOCGRAB: whatever we do not act on keeps
 * working exactly as before, and CarPlay control is purely additive.
 *
 * Optional bounded takeover (off by default):
 *   with grab set, a uinput relay that reuses the MICOM vendor/product IDs is
 *   created first and must be confirmed live inside the X server; only then is
 *   the real device grabbed, and every event the frontend does not consume is
 *   re-injected so the factory keeps receiving its keys. The grab is released
 *   after grab_test_secs, on session end, on /tmp/genesis_carplay_keys_release,
 *   on any error and on process exit.
 */
#ifndef GENESIS_KEYS_H
#define GENESIS_KEYS_H

typedef struct cpc_session cpc_session;

typedef struct {
    const char *hardkey_dev;     /* e.g. /dev/input/event1, NULL to disable */
    const char *dial_dev;        /* e.g. /dev/input/event2, NULL to disable */
    cpc_session *session;
    int  forward_volume;         /* forward HU volume level to CarPlay (cmd 700) */
    int  apply_gain;             /* also scale our PCM from the volume level     */
    int (*call_active)(void);    /* non-NULL: 1 while a CarPlay call is up       */
    int (*streaming)(void);      /* non-NULL: 1 while CarPlay is live; CarPlay
                                  * commands are only sent when this returns 1
                                  * so factory buttons keep their normal job
                                  * whenever CarPlay is not on screen         */
    /* Input takeover. When grab is set, the hard-key device is EVIOCGRABbed
     * while CarPlay is live and every event that we do NOT turn into a CarPlay
     * command is handed back to the factory. grab_test_secs > 0 grabs for that
     * many seconds and then releases unconditionally - a bounded experiment that
     * can never strand the driver without the console buttons.
     *
     * Forward mechanism (grab_mech): XTEST injects into the running X server and
     * is the only path measured to work on this unit (the uinput relay is not
     * hot-added by the head unit's X server). The relay remains
     * available as a bounded diagnostic. The grab is refused unless the chosen
     * mechanism has verified itself first. */
    int  grab;
    int  grab_test_secs;
    int  grab_mech;              /* 0 = xtest (default), 1 = uinput relay      */
    int  xtest_key_offset;       /* <=0 = measured default (evdev code + 8)    */
    const char *keymap_path;     /* optional "rawcode action" override file   */

    /* Relay identity/interlock (defaults reproduce the MICOM device exactly). */
    const char *relay_name;      /* NULL = "LGE IVI MICOM Hard Keys"          */
    int  relay_vendor;           /* 0 = 0x016e  (required by /lib/udev/is_micom) */
    int  relay_product;          /* 0 = 0x0002  (micom_buttons tag)            */
    const char *relay_symlink;   /* NULL = /dev/input/micom/buttons            */
    int  relay_confirm_ms;       /* how long to wait for X to open the relay   */
    int  relay_assume;           /* grab even if the relay cannot be confirmed */
    const char *release_file;    /* NULL = /tmp/genesis_carplay_keys_release   */
    const char *suppress_codes;  /* extra raw codes to consume with no action  */

    /* Native-UI handoff: while the factory UI is in control, a press of
     * return_code asks to bring CarPlay back (0 disables the trigger). */
    int  return_code;
    int (*ui_hidden)(void);
    void (*show_ui)(void);
    /* Physical HOME button: hide CarPlay and give the screen back to the factory,
     * without touching the session. Must work even when video has stalled. */
    void (*yield_home)(void);
} keys_config;

int  keys_start(const keys_config *cfg);
void keys_stop(void);

/* The session is destroyed and recreated on every reconnect, so the cached
 * pointer MUST be cleared before destroy and refreshed after create - otherwise
 * the input thread writes to freed memory. */
void keys_set_session(cpc_session *s);

unsigned long keys_events(void);        /* decoded input events seen       */
unsigned long keys_actions(void);       /* CarPlay commands forwarded      */
int           keys_active(void);
/* Call often: answers an input loan while the key thread is not running. */
void          keys_idle_loan_tick(void);
int           keys_last_code(void);     /* most recent raw key code seen    */

/* Volume state maintained from the factory volume input (0..100). */
int           keys_volume(void);
void          keys_set_volume(int level);

/* 1 when the last input came from an actual volume control (knob or button) -
 * used to decide whether the amplifier already handles CarPlay loudness. */
int           keys_volume_inputs(void);

/* Takeover diagnostics. */
int           keys_grab_active(void);
unsigned long keys_consumed(void);      /* events we turned into CarPlay commands */
unsigned long keys_reinjected(void);    /* events handed back to the factory     */
int           keys_relay_confirm_how(void);  /* RELAY_CONFIRM_* or 0              */
const char   *keys_relay_node(void);    /* /dev/input/eventN of the relay or ""  */
int           keys_grab_mech(void);     /* 0 = xtest, 1 = relay                  */
const char   *keys_forward_name(void);  /* active forward mechanism or "none"    */
int           keys_keymap_load(const char *path);
const char   *keys_action_name(int code);

/* Forward path used after the grab. The production implementation is XTEST
 * (keys_xtest.c); the offline tests install their own table, which also keeps
 * all X11 code out of keys.c. */
typedef struct {
    int  (*verify)(const int *codes, int ncodes);  /* 0 = safe to grab */
    int  (*key)(int evdev_code, int value);        /* evdev value 0/1/2 */
    void (*flush)(void);
    void (*release_all)(void);
    const char *name;
} keys_forward_ops;

void keys_set_forward_ops(const keys_forward_ops *ops);
const keys_forward_ops *keys_forward_active(void);

/* Offline-free pre-flight: create the relay, report whether the X server opens
 * it, then remove it again. Never grabs and never touches CarPlay state. */
int           keys_relay_selftest(const char *dev, const char *name,
                                  int vendor, int product, int wait_ms);

#endif /* GENESIS_KEYS_H */

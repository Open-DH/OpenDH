/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * keys.c — factory hard-key and rotary-dial input mapped onto CarPlay.
 *
 * Wire format: evdev `struct input_event` (16 bytes on 32-bit):
 *   u32 sec, u32 usec, u16 type, u16 code, s32 value
 *
 * Default mode is passive: the devices are opened O_RDONLY | O_NONBLOCK and
 * never grabbed, so the factory UI continues to receive every event. We only
 * ADD CarPlay behaviour, and only while a CarPlay session is streaming.
 *
 * Optional bounded takeover (--keys-grab, see keys_xtest.h and uinput_relay.h):
 * the real device is EVIOCGRABbed only after the forward path (XTEST by default)
 * has verified itself against the X server, and every event we do not
 * deliberately consume is re-injected. The grab always
 * self-releases: after grab_test_secs, when CarPlay stops streaming, when the
 * release file appears, on any error, and on process exit.
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "keys.h"
#include "input_lease.h"
#include "odh_grab_watch.h"
#include "uinput_relay.h"
#include "audio.h"
#include "cpc200_session.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ---- evdev / Linux key codes (kept local: a build sysroot may
 *      differ from the head unit's own build, so nothing here depends on
 *      kernel headers) ---- */
#define EV_SYN 0x00
#define EV_KEY 0x01
#define EV_REL 0x02

/* The physical HOME button arrives on the MICOM hard-key device as code 37
 * (measured on the car: three presses gave exactly three code-37 press/release
 * pairs). It is NOT a Linux KEY_* constant - like the other MICOM codes it reuses
 * the code space arbitrarily. */
#define HU_KEY_HOME      37

#define KEY_VOLUMEDOWN   114
#define KEY_VOLUMEUP     115
#define KEY_MUTE         113
#define KEY_NEXTSONG     163
#define KEY_PREVIOUSSONG 165
#define KEY_PLAYPAUSE    164
#define KEY_STOPCD       166
#define KEY_PHONE        169
#define KEY_HOMEPAGE     172
#define KEY_REWIND       168
#define KEY_FASTFORWARD  208
#define KEY_VOICECOMMAND 582
#define KEY_MEDIA        226

#define REL_X 0x00
#define REL_Y 0x01
#define REL_Z 0x02
#define REL_WHEEL 0x08

struct hu_input_event {
    unsigned int sec;
    unsigned int usec;
    unsigned short type;
    unsigned short code;
    int value;
};

/* ---------------------------------------------------------------- key action */

typedef enum {
    ACT_NONE = 0,
    ACT_NEXT,
    ACT_PREV,
    ACT_PLAUSE,
    ACT_PAUSE,
    ACT_VOICE,
    ACT_MUTE,
    ACT_SHOW,
    ACT_FORWARD,   /* explicitly hand back to the factory */
    ACT_SWALLOW    /* consume silently (no CarPlay action, no factory event) */
} key_action;

typedef struct {
    int         code;
    key_action  action;
    char        name[24];
} keymap_entry;

#define KEYMAP_MAX 64
static keymap_entry g_keymap[KEYMAP_MAX];
static int          g_keymap_n = 0;

static int          g_suppress[KEYMAP_MAX];
static int          g_suppress_n = 0;

static key_action keymap_lookup(int code, const char **name_out)
{
    for (int i = 0; i < g_keymap_n; i++) {
        if (g_keymap[i].code == code) {
            if (name_out) *name_out = g_keymap[i].name;
            return g_keymap[i].action;
        }
    }
    return ACT_NONE;
}

static int suppress_lookup(int code)
{
    for (int i = 0; i < g_suppress_n; i++)
        if (g_suppress[i] == code) return 1;
    return 0;
}

static int action_from_name(const char *s, key_action *out, char *name, size_t n)
{
    struct { const char *n; key_action a; } tab[] = {
        { "next",     ACT_NEXT },
        { "prev",     ACT_PREV },
        { "playpause", ACT_PLAUSE },
        { "pause",    ACT_PAUSE },
        { "voice",    ACT_VOICE },
        { "mute",     ACT_MUTE },
        { "show",     ACT_SHOW },
        { "forward",  ACT_FORWARD },
        { "swallow",  ACT_SWALLOW },
        { "ignore",   ACT_SWALLOW },
        { "none",     ACT_FORWARD },
    };
    for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); i++) {
        if (!strcmp(s, tab[i].n)) {
            *out = tab[i].a;
            if (name) snprintf(name, n, "%s", s);
            return 0;
        }
    }
    return -1;
}

int keys_keymap_load(const char *path)
{
    FILE *f;
    char line[128];
    int added = 0;

    if (!path) return -1;
    f = fopen(path, "r");
    if (!f) {
        fprintf(stdout, "[keys] keymap \"%s\": %s\n", path, strerror(errno));
        return -1;
    }
    g_keymap_n = 0;
    while (fgets(line, sizeof(line), f)) {
        char codebuf[32], namebuf[32];
        char *p = line;
        int code;
        key_action act;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || *p == '\0') continue;
        if (sscanf(p, "%31s %31s", codebuf, namebuf) != 2) continue;
        code = (int)strtol(codebuf, NULL, 0);
        if (action_from_name(namebuf, &act, NULL, 0) != 0) {
            fprintf(stdout, "[keys] keymap: unknown action \"%s\" (line skipped)\n", namebuf);
            continue;
        }
        if (g_keymap_n >= KEYMAP_MAX) break;
        g_keymap[g_keymap_n].code = code;
        g_keymap[g_keymap_n].action = act;
        snprintf(g_keymap[g_keymap_n].name, sizeof(g_keymap[g_keymap_n].name), "%s", namebuf);
        g_keymap_n++;
        added++;
    }
    fclose(f);
    fprintf(stdout, "[keys] keymap \"%s\": %d entries\n", path, added);
    return added;
}

static int parse_code_list(const char *list)
{
    const char *p = list;
    g_suppress_n = 0;
    if (!list) return 0;
    while (*p && g_suppress_n < KEYMAP_MAX) {
        char buf[32];
        size_t n = 0;
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        while (*p && *p != ',' && n < sizeof(buf) - 1) buf[n++] = *p++;
        buf[n] = '\0';
        g_suppress[g_suppress_n++] = (int)strtol(buf, NULL, 0);
    }
    return g_suppress_n;
}

const char *keys_action_name(int code)
{
    const char *name = NULL;
    if (keymap_lookup(code, &name) != ACT_NONE && name) return name;
    switch (code) {
    case KEY_NEXTSONG:     return "next";
    case KEY_PREVIOUSSONG: return "prev";
    case KEY_PLAYPAUSE:    return "playpause";
    case KEY_STOPCD:       return "pause";
    case KEY_VOICECOMMAND: return "voice";
    case KEY_MUTE:         return "mute";
    case KEY_HOMEPAGE:     return "home";
    case KEY_FASTFORWARD:  return "next";
    case KEY_REWIND:       return "prev";
    case KEY_MEDIA:        return "playpause";
    default:               return NULL;
    }
}

/* ------------------------------------------------------------------- state */

static int            g_hk_fd = -1, g_dial_fd = -1;
static pthread_t      g_thread;
static int            g_thread_started = 0;
static volatile int   g_running = 0;
static cpc_session   *g_session = NULL;
static int            g_forward_volume = 0;
static int            g_apply_gain = 0;
static int          (*g_call_active)(void) = NULL;
static int          (*g_streaming)(void) = NULL;

/* grab/relay state */
static int            g_opt_grab = 0;
static int            g_grab_test_secs = 0;
static int            g_grab_mech = 0;          /* 0 = xtest, 1 = relay      */
static const keys_forward_ops *g_fwd = NULL;    /* production: XTEST         */
static int            g_relay_confirm_ms = 10000;
static int            g_relay_assume = 0;
static const char    *g_relay_name = RELAY_NAME_DEFAULT;
static int            g_relay_vendor = RELAY_VENDOR_DEFAULT;
static int            g_relay_product = RELAY_PRODUCT_DEFAULT;
static const char    *g_relay_symlink = RELAY_SYMLINK_DEFAULT;
static char           g_release_file[128] = "/tmp/genesis_carplay_keys_release";
static int            g_relay_fd = -1;
static int            g_grabbed = 0;
static odh_watch      g_watch;             /* lets the grab go if we are suspended or hang */
static int            g_grab_done = 0;          /* window/release-file/error */
static int            g_grab_attempts = 0;
#define GRAB_MAX_ATTEMPTS 6                      /* bounded re-engage tries   */
static long           g_grab_deadline = 0;
static int            g_relay_confirm_how = RELAY_CONFIRM_NONE;
static char           g_relay_node[128] = "";

void keys_set_forward_ops(const keys_forward_ops *ops) { g_fwd = ops; }
const keys_forward_ops *keys_forward_active(void) { return g_fwd; }
int keys_grab_mech(void) { return g_grab_mech; }
const char *keys_forward_name(void)
{
    if (g_grab_mech == 1) return g_relay_fd >= 0 ? "uinput-relay" : "relay(none)";
    return g_fwd && g_fwd->name ? g_fwd->name : "none";
}

/* Are we allowed to turn this input into a CarPlay command right now? */
static int keys_live(void) { return g_streaming ? g_streaming() : 0; }

static volatile int         g_volume = 50;      /* 0..100 */
static volatile int         g_muted = 0;
static volatile unsigned long g_events = 0, g_actions = 0, g_vol_inputs = 0;
static volatile unsigned long g_consumed = 0, g_reinjected = 0;
static volatile int         g_last_code = -1;
static volatile int         g_siri_down = 0;

/* Native-UI handoff state. */
static int                  g_return_code = 0;
static int                (*g_ui_hidden)(void) = NULL;
static void               (*g_show_ui)(void) = NULL;
static void               (*g_yield_home)(void) = NULL;

static void apply_gain_from_volume(void)
{
    /* Mute controls our PCM independently of the optional software-volume
     * curve. Factory volume still belongs to MICOM/the amplifier by default. */
    if (g_muted) { audio_set_gain(0.0f); return; }
    if (!g_apply_gain) { audio_set_gain(1.0f); return; }
    /* perceptual-ish curve: amplitude = (level/100)^1.6, floor at -30 dB */
    {
        float x = (float)g_volume / 100.0f;
        float g = x * x * (0.4f + 0.6f * x);   /* ~x^2.6-ish, 0..1 */
        if (g < 0.03f) g = 0.03f;
        audio_set_gain(g);
    }
}

static pthread_mutex_t g_session_lock = PTHREAD_MUTEX_INITIALIZER;
static int keys_session_available(void)
{
    int available;
    pthread_mutex_lock(&g_session_lock); available = g_session != NULL;
    pthread_mutex_unlock(&g_session_lock); return available;
}
static void keys_send_command(uint32_t command)
{
    pthread_mutex_lock(&g_session_lock);
    if (g_session) cpc_session_send_command(g_session, command);
    pthread_mutex_unlock(&g_session_lock);
}

static void forward_volume(void)
{
    if (!keys_session_available() || !g_forward_volume) return;
    /* Command 700 = CusCommand_UpdateAudioVolume: tell CarPlay the HU volume. */
    keys_send_command(CPC_CMD_UPDATE_AUDIO_VOLUME);
}

static void volume_step(int delta, const char *src)
{
    int v = g_volume + delta;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    g_volume = v;
    g_vol_inputs++;
    fprintf(stdout, "[keys] volume %d (%s)\n", g_volume, src);
    apply_gain_from_volume();
    forward_volume();
}

static void siri_action(key_action act, int press)
{
    if (!keys_session_available() || !keys_live()) return;
    if (press && !g_siri_down) {
        keys_send_command(CPC_CMD_SIRI_BUTTON_DOWN);
        g_siri_down = 1;
        fprintf(stdout, "[keys] SIRI button down\n");
    } else if (!press && g_siri_down) {
        keys_send_command(CPC_CMD_SIRI_BUTTON_UP);
        g_siri_down = 0;
        fprintf(stdout, "[keys] SIRI button up\n");
    }
    (void)act;
}

/*
 * Decode one hard-key event.
 * Returns 1 when the event produced CarPlay behaviour, and sets *suppress to 1
 * when the factory must NOT also receive it (only meaningful while grabbed).
 * While CarPlay is NOT streaming no event is consumed: the factory keeps every
 * button exactly as it was.
 */
static int dispatch_key(int code, int press, int *suppress)
{
    key_action act;
    const char *name = NULL;

    *suppress = 0;

    /* Physical HOME: the user's explicit "get me out". Handled BEFORE the
     * CarPlay-live gate and before the native-UI branch, because it must work even
     * when the stream has stalled or CarPlay is in a bad state - that is exactly
     * when the user reaches for it. The factory keeps its own HOME handling, so
     * HOME is ALWAYS re-injected when grabbed. */
    if (code == HU_KEY_HOME) {
        if (press && g_yield_home) {
            fprintf(stdout, "[keys] physical HOME pressed -> yielding to the factory UI\n");
            g_yield_home();
        }
        return 0;
    }

    /* Native-UI handoff: while the factory UI owns the screen, the designated
     * key asks to bring CarPlay back, and nothing else is forwarded to CarPlay
     * (the factory is in control, so its buttons must behave normally). */
    if (g_ui_hidden && g_ui_hidden()) {
        if (press && g_return_code && code == g_return_code && g_show_ui) {
            fprintf(stdout, "[keys] key %d -> SHOW CARPLAY\n", code);
            g_show_ui();
            *suppress = 1;
            return 1;
        }
        if (press) fprintf(stdout, "[keys] key %d (native UI in control - forwarded)\n", code);
        return 0;
    }

    /* Keymap overrides win over the built-in Linux KEY_* switch: the MICOM
     * reuses the code space arbitrarily, so the wheel mapping is data, not code
     * (--keys-keymap), and can be corrected during a bounded test in the car without
     * rebuilding the frontend. */
    act = keymap_lookup(code, &name);
    if (act != ACT_NONE) {
        if (act == ACT_FORWARD) return 0;
        if (!keys_live() && act != ACT_SHOW) return 0;
        if (act == ACT_SHOW) {
            if (press && g_show_ui) { g_show_ui(); fprintf(stdout, "[keys] key %d -> SHOW CARPLAY (keymap)\n", code); }
            g_actions++;
            *suppress = 1;
            return 1;
        }
        if (act == ACT_SWALLOW) {
            if (press) fprintf(stdout, "[keys] key %d swallowed (keymap %s)\n", code, name ? name : "?");
            *suppress = 1;
            return 1;
        }
        if (act == ACT_VOICE) { siri_action(act, press); g_actions++; *suppress = 1; return 1; }
        if (act == ACT_MUTE) {
            if (press) {
                g_muted = !g_muted;
                g_vol_inputs++;
                fprintf(stdout, "[keys] mute %s (keymap)\n", g_muted ? "ON" : "OFF");
                apply_gain_from_volume();
            }
            g_actions++;
            *suppress = 1;
            return 1;
        }
        if (press) {
            uint32_t cmd = 0;
            switch (act) {
            case ACT_NEXT:    cmd = CPC_CMD_MUSIC_NEXT;   break;
            case ACT_PREV:    cmd = CPC_CMD_MUSIC_PREV;   break;
            case ACT_PLAUSE:  cmd = CPC_CMD_MUSIC_TOGGLE; break;
            case ACT_PAUSE:   cmd = CPC_CMD_MUSIC_PAUSE;  break;
            default: break;
            }
            if (cmd) keys_send_command(cmd);
            g_actions++;
            fprintf(stdout, "[keys] key %d -> %s (keymap action %u)\n",
                    code, name ? name : "?", cmd);
        }
        *suppress = 1;
        return 1;
    }

    if (suppress_lookup(code)) {
        if (press) fprintf(stdout, "[keys] key %d swallowed (--keys-suppress)\n", code);
        *suppress = 1;
        return 1;
    }

    /* Volume is always observed (it tells us whether the amplifier already
     * follows the factory control). The factory keeps these: volume is handled
     * by the MICOM/amp and normally never reaches evdev at all. */
    switch (code) {
    case KEY_VOLUMEUP:   if (press) volume_step(+2, "hard key"); return 0;
    case KEY_VOLUMEDOWN: if (press) volume_step(-2, "hard key"); return 0;
    case KEY_MUTE:
        if (press) {
            g_muted = !g_muted;
            g_vol_inputs++;
            fprintf(stdout, "[keys] mute %s\n", g_muted ? "ON" : "OFF");
            apply_gain_from_volume();
        }
        return 0;

    case KEY_VOICECOMMAND:
        if (!keys_session_available() || !keys_live()) return 0;
        siri_action(ACT_VOICE, press);
        g_actions++;
        *suppress = 1;
        return 1;
    default: break;
    }

    if (press && keys_session_available() && keys_live()) {
        uint32_t cmd = 0;
        switch (code) {
        case KEY_NEXTSONG:     cmd = CPC_CMD_MUSIC_NEXT;   break;
        case KEY_PREVIOUSSONG: cmd = CPC_CMD_MUSIC_PREV;   break;
        case KEY_PLAYPAUSE:    cmd = CPC_CMD_MUSIC_TOGGLE; break;
        case KEY_STOPCD:       cmd = CPC_CMD_MUSIC_PAUSE;  break;
        case KEY_HOMEPAGE:     cmd = CPC_CMD_MUSIC_HOME;   break;
        case KEY_FASTFORWARD:  cmd = CPC_CMD_MUSIC_NEXT;   break;
        case KEY_REWIND:       cmd = CPC_CMD_MUSIC_PREV;   break;
        case KEY_MEDIA:        cmd = CPC_CMD_MUSIC_TOGGLE; break;
        case KEY_PHONE:
            cmd = (g_call_active && g_call_active()) ? CPC_CMD_PHONE_HANGUP
                                                     : CPC_CMD_PHONE_ANSWER;
            break;
        default: break;
        }
        if (cmd) {
            keys_send_command(cmd);
            g_actions++;
            *suppress = 1;
            fprintf(stdout, "[keys] key %d -> command %u\n", code, cmd);
            return 1;
        }
        /* Log unknown codes so a capture in the car reveals the MICOM wheel mapping. */
        fprintf(stdout, "[keys] unmapped key code %d (press)\n", code);
    }
    return 0;
}

/* --------------------------------------------------------------- takeover */

static int file_exists(const char *path)
{
    struct stat st;
    if (!path || !*path) return 0;
    return stat(path, &st) == 0;
}

static void grab_release(const char *why)
{
    odh_watch_stop(&g_watch);
    if (g_grabbed) {
        relay_grab(g_hk_fd, 0);
        g_grabbed = 0;
        /* Hand back anything X still believes is held down, then clear the Siri
         * button if a session is alive; neither may survive the release. */
        if (g_grab_mech != 1 && g_fwd && g_fwd->release_all) g_fwd->release_all();
        if (g_siri_down && keys_session_available()) {
            keys_send_command(CPC_CMD_SIRI_BUTTON_UP);
            g_siri_down = 0;
        }
        fprintf(stdout, "[keys] GRAB released (%s)\n", why ? why : "unknown");
    }
    if (g_relay_fd >= 0) {
        relay_close(g_relay_fd);
        g_relay_fd = -1;
        fprintf(stdout, "[keys] relay device removed\n");
    }
}

/* Grab the hard-key node after the chosen forward mechanism verified itself.
 * XTEST: inject into the running X server (measured to work on this unit).
 * Relay: create+confirm the uinput device (diagnostic; NOT hot-added live). */
static int grab_engage(void)
{
    relay_config rc;
    int baseline, ok, how = RELAY_CONFIRM_NONE;

    if (!g_opt_grab) return 0;
    if (g_hk_fd < 0) {
        fprintf(stdout, "[keys] grab requested but no hard-key device is open - staying passive\n");
        return -1;
    }
    /* Fail closed: an existing release file means "do not take the keys", and we
     * honour it before anything is created or injected. */
    if (file_exists(g_release_file)) {
        fprintf(stdout, "[keys] release file %s present - refusing to grab\n", g_release_file);
        return -1;
    }

    if (g_grab_mech != 1) {
        /* ---- XTEST path: no uinput, no udev, no hot-plug ------------------- */
        if (!g_fwd) {
            fprintf(stdout, "[keys] grab requested but no forward path is installed "
                            "- refusing (the factory would lose its keys)\n");
            return -1;
        }
        if (g_fwd->verify(NULL, 0) != 0) {
            fprintf(stdout, "[keys] forward path \"%s\" NOT verified - refusing to grab "
                            "(factory keys stay untouched)\n",
                    g_fwd->name ? g_fwd->name : "?");
            return -1;
        }
        if (relay_grab(g_hk_fd, 1) != 0) {
            fprintf(stdout, "[keys] EVIOCGRAB on hard keys failed: %s\n", strerror(errno));
            return -1;
        }
        g_grabbed = 1;
        g_grab_deadline = relay_now_ms() + (long)g_grab_test_secs * 1000L;
        fprintf(stdout, "[keys] GRAB active for %d s, forward=%s (release file %s)\n",
                g_grab_test_secs, g_fwd->name ? g_fwd->name : "?", g_release_file);
        return 0;
    }

    /* ---- uinput relay path (bounded diagnostic) ------------------------- */
    memset(&rc, 0, sizeof(rc));
    rc.name = g_relay_name;
    rc.vendor = (unsigned short)g_relay_vendor;
    rc.product = (unsigned short)g_relay_product;
    rc.udev_symlink = g_relay_symlink;
    rc.devnode_dir = "/dev/input";

    baseline = relay_x_count(rc.name);
    fprintf(stdout, "[keys] relay pre-flight: X devices named \"%s\" = %d\n",
            rc.name, baseline);

    g_relay_fd = relay_open(&rc, g_hk_fd, g_relay_node, sizeof(g_relay_node));
    if (g_relay_fd < 0) {
        fprintf(stdout, "[keys] relay creation FAILED (%s) - staying passive\n", strerror(errno));
        return -1;
    }
    fprintf(stdout, "[keys] relay created: %s name=\"%s\" id=%04x:%04x\n",
            g_relay_node, rc.name, rc.vendor, rc.product);

    ok = relay_confirm(&rc, g_relay_node, (unsigned)(g_relay_confirm_ms > 0 ? g_relay_confirm_ms : 10000),
                       baseline, &how);
    g_relay_confirm_how = how;
    if (ok) {
        fprintf(stdout, "[keys] relay confirmed by %s\n", relay_confirm_name(how));
    } else if (!g_relay_assume) {
        fprintf(stdout, "[keys] relay NOT confirmed within %d ms and --keys-relay-assume "
                        "was not given - refusing to grab (factory keys stay untouched)\n",
                g_relay_confirm_ms);
        relay_close(g_relay_fd);
        g_relay_fd = -1;
        g_relay_node[0] = '\0';
        return -1;
    } else {
        fprintf(stdout, "[keys] WARNING relay not confirmed; --keys-relay-assume given - "
                        "the factory may lose hard keys until the bounded release\n");
    }

    if (relay_grab(g_hk_fd, 1) != 0) {
        fprintf(stdout, "[keys] EVIOCGRAB on %s failed: %s\n", "hard keys", strerror(errno));
        relay_close(g_relay_fd);
        g_relay_fd = -1;
        g_relay_node[0] = '\0';
        return -1;
    }
    g_grabbed = 1;
    g_grab_deadline = relay_now_ms() + (long)g_grab_test_secs * 1000L;
    fprintf(stdout, "[keys] GRAB active for %d s (release file %s; every non-consumed "
                    "event is re-injected through %s)\n",
            g_grab_test_secs, g_release_file, g_relay_node);
    return 0;
}

static int g_arcade_lent;
static long g_arcade_deadline;

static void grab_tick(void)
{
    if (ai_valid()) {
        if (g_grabbed) {
            g_arcade_lent = 1;
            g_arcade_deadline = g_grab_deadline;
            grab_release("cooperative arcade input loan");
        }
        if (file_exists(g_release_file)) { g_grab_done = 1; g_arcade_lent = 0; }
        ai_acknowledge(); /* acknowledgement follows the real EVIOCGRAB release */
        return;
    }
    if (g_arcade_lent && g_grab_test_secs > 0 && relay_now_ms() >= g_arcade_deadline) {
        g_arcade_lent = 0; g_grab_done = 1; /* preserve original finite deadline */
    }
    if (!g_grabbed) {
        /* Engage only once CarPlay is actually live: grabbing before that would
         * self-release on the first tick, and grabbing while the factory owns the
         * screen would take keys away for no benefit. Re-engages after a session
         * gap, with a hard attempt cap. */
        if (!g_opt_grab || g_grab_done || !keys_live()) return;
        if (!g_arcade_lent && g_grab_attempts >= GRAB_MAX_ATTEMPTS) {
            fprintf(stdout, "[keys] grab attempt cap reached (%d) - staying passive\n",
                    GRAB_MAX_ATTEMPTS);
            g_grab_done = 1;
            return;
        }
        /* Resuming the same successful loan does not spend another retry.
         * A failed resumption does, so the six-attempt failure cap still holds. */
        if (!g_arcade_lent) g_grab_attempts++;
        if (grab_engage() == 0) {
            if (odh_watch_start(&g_watch, &g_hk_fd, 1))
                fprintf(stdout, "[keys] no grab watchdog: a hang would hold the keys until a restart\n");
            if (g_arcade_lent && g_grab_test_secs > 0) g_grab_deadline = g_arcade_deadline;
            g_arcade_lent = 0;
        } else {
            if (g_arcade_lent) {
                if (g_grab_attempts < GRAB_MAX_ATTEMPTS) g_grab_attempts++;
                g_arcade_lent = 0;
            }
            if (g_grab_attempts >= GRAB_MAX_ATTEMPTS) g_grab_done = 1;
        }
        return;
    }
    if (odh_watch_beat(&g_watch)) {
        /* We stalled and the watcher let go. Take it again like a returned loan. */
        g_arcade_lent = 1;
        g_arcade_deadline = g_grab_deadline;
        grab_release("watchdog: this process stalled");
    } else if (g_grab_test_secs > 0 && relay_now_ms() >= g_grab_deadline) {
        grab_release("bounded test window elapsed");
        g_grab_done = 1;
    } else if (file_exists(g_release_file)) {
        grab_release("release file present");
        g_grab_done = 1;
    } else if (!keys_live()) {
        grab_release("CarPlay no longer streaming");
    }
}

/* The key thread starts with the first adapter session. Until then nothing is
 * grabbed, so an applet's input loan is answered from the UI thread instead. */
void keys_idle_loan_tick(void)
{
    if (!g_running && !g_thread_started && !g_grabbed && ai_valid()) ai_acknowledge();
}

/* ------------------------------------------------------------------- thread */

static void *keys_thread(void *arg)
{
    struct hu_input_event ev;
    (void)arg;
    while (g_running) {
        struct pollfd pfd[2];
        int n = 0, idx_hk = -1, idx_dial = -1, rc;

        grab_tick();

        if (g_hk_fd >= 0)   { pfd[n].fd = g_hk_fd;   pfd[n].events = POLLIN; idx_hk = n++; }
        if (g_dial_fd >= 0) { pfd[n].fd = g_dial_fd; pfd[n].events = POLLIN; idx_dial = n++; }
        if (n == 0) break;

        rc = poll(pfd, n, 300);
        if (rc <= 0) continue;

        for (int i = 0; i < n; i++) {
            if (!(pfd[i].revents & POLLIN)) continue;
            for (;;) {
                ssize_t got = read(pfd[i].fd, &ev, sizeof(ev));
                if (got != (ssize_t)sizeof(ev)) break;
                g_events++;

                if (i == idx_hk && ev.type == EV_KEY) {
                    int suppress = 0;
                    g_last_code = ev.code;
                    if (ev.value == 1) dispatch_key(ev.code, 1, &suppress);
                    else if (ev.value == 0) dispatch_key(ev.code, 0, &suppress);

                    if (g_grabbed) {
                        if (suppress) {
                            g_consumed++;
                        } else if (g_grab_mech != 1) {
                            /* XTEST: inject into the running X server. No SYN is
                             * needed (XTEST synthesises its own X events). */
                            if (g_fwd && g_fwd->key &&
                                g_fwd->key(ev.code, ev.value) == 0) {
                                g_reinjected++;
                                if (g_fwd->flush) g_fwd->flush();
                            } else {
                                fprintf(stdout, "[keys] xtest forward failed for code %d\n",
                                        ev.code);
                            }
                        } else {
                            /* Relay diagnostic: hand the raw event back. */
                            if (relay_inject(g_relay_fd, &ev, sizeof(ev)) == 0) g_reinjected++;
                            else fprintf(stdout, "[keys] relay inject failed: %s\n", strerror(errno));
                        }
                    }
                } else if (i == idx_hk && g_grabbed && g_grab_mech == 1) {
                    /* Relay stream needs SYN/MSC to stay coherent; XTEST does not. */
                    relay_inject(g_relay_fd, &ev, sizeof(ev));
                } else if (i == idx_dial && ev.type == EV_REL) {
                    g_last_code = ev.code;
                    /* One detent per step; sign follows the axis direction. */
                    if (ev.code == REL_Z || ev.code == REL_WHEEL || ev.code == REL_Y) {
                        if (ev.value > 0) volume_step(+1, "knob");
                        else if (ev.value < 0) volume_step(-1, "knob");
                    } else if (ev.code == REL_X) {
                        fprintf(stdout, "[keys] dial REL_X %d\n", ev.value);
                    }
                } else if (ev.type == EV_REL && g_dial_fd >= 0) {
                    g_last_code = ev.code;
                }
            }
        }
    }
    return NULL;
}

int keys_start(const keys_config *cfg)
{
    if (!cfg) return -1;
    keys_set_session(cfg->session);
    g_return_code = cfg->return_code;
    g_ui_hidden = cfg->ui_hidden;
    g_show_ui = cfg->show_ui;
    g_yield_home = cfg->yield_home;
    g_forward_volume = cfg->forward_volume;
    g_apply_gain = cfg->apply_gain;
    g_call_active = cfg->call_active;
    g_streaming = cfg->streaming;

    g_opt_grab = cfg->grab;
    g_grab_test_secs = cfg->grab_test_secs;
    g_grab_mech = cfg->grab_mech;
    g_relay_confirm_ms = cfg->relay_confirm_ms > 0 ? cfg->relay_confirm_ms : 10000;
    g_relay_assume = cfg->relay_assume;
    if (cfg->relay_name) g_relay_name = cfg->relay_name;
    if (cfg->relay_vendor) g_relay_vendor = cfg->relay_vendor;
    if (cfg->relay_product) g_relay_product = cfg->relay_product;
    if (cfg->relay_symlink) g_relay_symlink = cfg->relay_symlink;
    if (cfg->release_file) snprintf(g_release_file, sizeof(g_release_file), "%s", cfg->release_file);
    if (cfg->keymap_path) keys_keymap_load(cfg->keymap_path);
    parse_code_list(cfg->suppress_codes);

    if (cfg->hardkey_dev) {
        g_hk_fd = open(cfg->hardkey_dev, O_RDONLY | O_NONBLOCK);
        if (g_hk_fd < 0)
            fprintf(stdout, "[keys] open %s: %s\n", cfg->hardkey_dev, strerror(errno));
    }
    if (cfg->dial_dev) {
        g_dial_fd = open(cfg->dial_dev, O_RDONLY | O_NONBLOCK);
        if (g_dial_fd < 0)
            fprintf(stdout, "[keys] open %s: %s\n", cfg->dial_dev, strerror(errno));
    }
    if (g_hk_fd < 0 && g_dial_fd < 0) {
        fprintf(stdout, "[keys] no input device opened\n");
        return -1;
    }

    g_grab_done = 0;
    g_grab_attempts = 0;
    g_arcade_lent = 0;

    g_running = 1;
    if (pthread_create(&g_thread, NULL, keys_thread, NULL) != 0) {
        g_running = 0;
        grab_release("thread creation failed");
        if (g_hk_fd >= 0) { close(g_hk_fd); g_hk_fd = -1; }
        if (g_dial_fd >= 0) { close(g_dial_fd); g_dial_fd = -1; }
        return -1;
    }
    g_thread_started = 1;
    fprintf(stdout, "[keys] hard keys=%s dial=%s grab=%s mech=%s%s\n",
            g_hk_fd >= 0 ? cfg->hardkey_dev : "-",
            g_dial_fd >= 0 ? cfg->dial_dev : "-",
            g_opt_grab ? "on" : "off",
            keys_forward_name(),
            g_grabbed ? " (active)" : "");
    return 0;
}

void keys_set_session(cpc_session *s)
{
    pthread_mutex_lock(&g_session_lock);
    g_session = s;
    pthread_mutex_unlock(&g_session_lock);
    if (!s) g_siri_down = 0;   /* never leave a stuck Siri button */
}

void keys_stop(void)
{
    if (!g_running && !g_thread_started) {
        grab_release("stop");
        return;
    }
    g_running = 0;
    if (g_thread_started) { pthread_join(g_thread, NULL); g_thread_started = 0; }
    grab_release("frontend shutdown");
    if (g_hk_fd >= 0) { close(g_hk_fd); g_hk_fd = -1; }
    if (g_dial_fd >= 0) { close(g_dial_fd); g_dial_fd = -1; }
}

unsigned long keys_events(void)      { return g_events; }
unsigned long keys_actions(void)     { return g_actions; }
int           keys_active(void)      { return g_thread_started; }
int           keys_last_code(void)   { return g_last_code; }
int           keys_volume(void)      { return g_volume; }
int           keys_volume_inputs(void) { return (int)g_vol_inputs; }
int           keys_grab_active(void) { return g_grabbed; }
unsigned long keys_consumed(void)    { return g_consumed; }
unsigned long keys_reinjected(void)  { return g_reinjected; }
int           keys_relay_confirm_how(void) { return g_relay_confirm_how; }
const char   *keys_relay_node(void)  { return g_relay_node; }
void          keys_set_volume(int level)
{
    if (level < 0) level = 0;
    if (level > 100) level = 100;
    g_volume = level;
    apply_gain_from_volume();
}

/* ------------------------------------------------------- pre-flight selftest */

int keys_relay_selftest(const char *dev, const char *name,
                        int vendor, int product, int wait_ms)
{
    relay_config rc;
    char node[128] = "";
    int src_fd = -1, fd, baseline, ok, how = RELAY_CONFIRM_NONE;

    memset(&rc, 0, sizeof(rc));
    rc.name = name ? name : RELAY_NAME_DEFAULT;
    rc.vendor = (unsigned short)(vendor ? vendor : RELAY_VENDOR_DEFAULT);
    rc.product = (unsigned short)(product ? product : RELAY_PRODUCT_DEFAULT);
    rc.udev_symlink = RELAY_SYMLINK_DEFAULT;
    rc.devnode_dir = "/dev/input";

    if (dev) {
        src_fd = open(dev, O_RDONLY | O_NONBLOCK);
        if (src_fd < 0)
            fprintf(stdout, "[keys-selftest] source %s: %s (capabilities not mirrored)\n",
                    dev, strerror(errno));
    }

    baseline = relay_x_count(rc.name);
    fprintf(stdout, "[keys-selftest] xinput-baseline name=\"%s\" count=%d\n", rc.name, baseline);

    fd = relay_open(&rc, src_fd, node, sizeof(node));
    if (fd < 0) {
        fprintf(stdout, "[keys-selftest] relay-create FAIL %s\n", strerror(errno));
        if (src_fd >= 0) close(src_fd);
        return 1;
    }
    fprintf(stdout, "[keys-selftest] relay-create OK node=%s\n", node);

    ok = relay_confirm(&rc, node, (unsigned)(wait_ms > 0 ? wait_ms : 10000), baseline, &how);
    fprintf(stdout, "[keys-selftest] confirm %s (%s) xinput-count=%d\n",
            ok ? "PASS" : "FAIL", relay_confirm_name(how), relay_x_count(rc.name));

    relay_close(fd);
    if (src_fd >= 0) close(src_fd);
    fprintf(stdout, "[keys-selftest] relay removed; grab never attempted\n");
    return ok ? 0 : 1;
}

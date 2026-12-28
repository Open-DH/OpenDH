/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/* Display, key and path values of the supported head unit. */
#ifndef ODH_PLATFORM_H
#define ODH_PLATFORM_H

#define ODH_PLATFORM_VERSION_MAJOR 1
#define ODH_PLATFORM_VERSION_MINOR 0

#define ODH_DISPLAY_ROOT_W 1280
#define ODH_DISPLAY_ROOT_H 1440
#define ODH_DISPLAY_PANEL_W 1280
#define ODH_DISPLAY_PANEL_H 720
#define ODH_DISPLAY_OSD_H 93
#define ODH_DISPLAY_FRONT_X 0
#define ODH_DISPLAY_FRONT_Y 93
#define ODH_DISPLAY_FRONT_R 1280
#define ODH_DISPLAY_FRONT_B 720
#define ODH_DISPLAY_CAMERA_WINDOW "AppCamera"

#define ODH_KEYS_NUDGE_UP 72
#define ODH_KEYS_NUDGE_DOWN 80
#define ODH_KEYS_NUDGE_LEFT 75
#define ODH_KEYS_NUDGE_RIGHT 77
#define ODH_KEYS_PUSH 82
#define ODH_KEYS_LONG_PUSH 69
#define ODH_KEYS_HOME 37
#define ODH_KEYS_KNOB_CODES { 72, 80, 75, 77, 82, 69 }
#define ODH_KEYS_KNOB_CODES_COUNT 6
#define ODH_KEYS_WHEEL_CODES { 59, 63, 64, 65, 74, 76, 113, 114, 115 }
#define ODH_KEYS_WHEEL_CODES_COUNT 9
#define ODH_KEYS_DIAL_AXIS "REL_Y"
#define ODH_KEYS_KEYS_DEVICE_NAME "Hard Keys"
#define ODH_KEYS_DIAL_DEVICE_NAME "Dial Encoders"

#define ODH_PATHS_CARPLAY_STATE "/tmp/genesis_carplay_state"
#define ODH_PATHS_CARPLAY_HIDE "/tmp/genesis_carplay_hide"
#define ODH_PATHS_CARPLAY_SHOW "/tmp/genesis_carplay_show"
#define ODH_PATHS_CARPLAY_KEYS_RELEASE "/tmp/genesis_carplay_keys_release"
#define ODH_PATHS_CARPLAY_RUNLOG "/home/meego/genesis_carplay/run.log"
#define ODH_PATHS_INPUT_LEASE "/tmp/genesis_arcade_input_lease"
#define ODH_PATHS_DASHBOARD_STATE "/tmp/ao_drive_state"
#define ODH_PATHS_LAUNCHER_URL "http://127.0.0.1:8899"
#define ODH_PATHS_KEY_SOCKET "/tmp/opendh/keys"
#define ODH_PATHS_FOREGROUND "/tmp/opendh/foreground"

#define ODH_PERF_X11_PRESENT_MS 12
#define ODH_PERF_GL_SWAP_MS 14
#define ODH_PERF_GL_FULLSCREEN_ALPHA_LAYER_MS 9.4
#define ODH_PERF_GL_720P_UPLOAD_MS 40
#define ODH_PERF_IDLE_CPU_PCT_MAX 5

#endif

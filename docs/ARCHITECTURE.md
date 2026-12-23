# Architecture of the CarPlay frontend

One process, `genesis_carplay`, sits between a USB adapter and the factory's own video,
sound and window services. The factory user interface keeps running all the time.

```mermaid
flowchart LR
  P[iPhone] <-->|Wi-Fi| A[CPC200-CCPA adapter]
  A <-->|USB bulk| S["adapter/ session"]
  S -->|H.264| V[video.c] --> G["gst-launch-0.10<br/>factory decoder and sink"] --> D[display overlay]
  S -->|PCM| AU[audio.c] --> AL[ALSA main output]
  S -->|voice PCM| VO[voice_out.c] --> AV[ALSA voice output]
  M[ALSA capture] --> MI[mic.c] -->|PCM| S
  T[touch, keys, knob] --> I["touch.c, keys.c"] --> S
  R["audio_route.c, mic_mix.c"] <-->|D-Bus| MC["factory MICOM service"]
```

"MICOM" is the car-side microcontroller that owns the amplifier, the hard keys and the
microphone path. The frontend never talks to it directly, only through the factory's D-Bus
service. Sound has [its own guide](AUDIO.md).

## Files

| File | Job |
|---|---|
| [cpc200_usb.c](../carplay/adapter/cpc200_usb.c) | Find, claim, read and write the adapter |
| [cpc200_session.c](../carplay/adapter/cpc200_session.c) | Message framing, start-up sequence, heartbeat, events |
| [main.c](../carplay/src/main.c) | Session loop, foreground rules, voice rules, options |
| [video.c](../carplay/src/video.c) | Decoder process and its stream |
| [audio.c](../carplay/src/audio.c), [voice_out.c](../carplay/src/voice_out.c) | Playback |
| [mic.c](../carplay/src/mic.c), [mic_mix.c](../carplay/src/mic_mix.c), [mic_clock.c](../carplay/src/mic_clock.c) | Microphone |
| [audio_route.c](../carplay/src/audio_route.c), [source_policy.c](../carplay/src/source_policy.c) | Amplifier input, and when to give it up |
| [touch.c](../carplay/src/touch.c), [keys.c](../carplay/src/keys.c) | Touch panel, hard keys, knob |
| [keys_xtest.c](../carplay/src/keys_xtest.c), [xtest_forward.c](../carplay/src/xtest_forward.c) | Give unused keys back to the factory interface |
| [uinput_relay.c](../carplay/src/uinput_relay.c) | Older way to do the same; diagnostic only |
| [input_lease.h](../carplay/src/input_lease.h) | Lend the grabbed keys to another OpenDH app |
| [cluster_nav.c](../carplay/src/cluster_nav.c) | Turn guidance on the factory cluster and HUD. Optional, off by default ([guide](../cluster/README.md)) |
| [instance_lock.c](../carplay/src/instance_lock.c), [owned_log.h](../carplay/src/owned_log.h) | One copy at a time; bounded log |

## 1. A session, from adapter to picture

1. `cpc_usb_open_with_retry()` looks for the adapter by USB ID and claims interface 0. The
   bulk endpoints are discovered, not assumed. No kernel driver or role switch is involved.
2. `cpc_session_init()` starts a heartbeat (every 2 s), waits 3 s for the adapter to
   settle, then sends the display size (1280x720 at 60 fps), the panel's physical size and
   the start commands.
3. `cpc_session_run()` reads messages and calls `on_event()` in `main.c` for each.
4. Video data goes to `video_push()`, which copies it to a 4 MB queue and returns. One
   writer thread feeds a `gst-launch-0.10` child process that uses the factory's H.264
   decoder and sink. Nothing is fed until a stream header (SPS) arrives.
5. `ui_tick()` maps the window only after new frames arrived. An empty full-screen window
   would cover the factory interface with black.

The adapter reports the phone as *plugged* or *streaming* only when that changes. A program
that attaches to a running session never sees those messages, so arriving video or sound
counts as proof of a session too.

| What happens | Reaction |
|---|---|
| Adapter unplugged or a USB error | Session freed, workers detached first. Reconnect after 2 s, then 4 s, up to 10 s |
| Attached in the middle of a stream, no usable header | Stay off the bus for 12 s, so that the adapter restarts the stream |
| Phone leaves, adapter stays | After 5 s without a frame the factory screen returns. CarPlay comes back by itself with new video |
| First key frame is late after a Show | Waited for, up to 3 s |
| Decoder process died | Factory screen at once |
| No video after a Show request | Give up after 10 s; 30 s if the phone was never seen |
| A static CarPlay screen sends no video | Nothing. Silence alone is not a disconnect |

The third and fourth rows are [newer than the version used in the car](COMPATIBILITY.md#this-source-and-the-car).

## 2. Who owns the screen

The display hardware shows decoded video on an overlay plane above normal windows. Hiding
the window does **not** remove that plane, only ending the decoder does. So `ui_hide()`
stops the decoder first (`video_pause()`), then parks and unmaps the window. The sink reads
the window position when it starts, so `ui_tick()` restarts the decoder once after mapping.

The UI loop runs about every 150 ms, in this order. Earlier rows win.

| Priority | Event | Effect |
|---|---|---|
| 1 | The reverse camera window ("AppCamera") is visible: `ui_camera_watch()` | Hide and stop the decoder. Restore afterwards only if CarPlay was visible before |
| 2 | HOME, or the car icon in CarPlay: `ui_yield_home()` | Hide. The camera does not undo it |
| 3 | A factory source is selected (MEDIA, RADIO): `source_observe()` | Hide and give up the amplifier; no attempt to take it back |
| 4 | A full-screen factory window covers CarPlay: `ui_probe()` | Hide. Small overlays such as volume are ignored |
| 5 | Show request, by the user | Resume the decoder, map after live frames |
| 6 | A lost session is back | Return, if it was a loss and not a choice |

Hiding never ends the phone session or the USB connection.

**What is known about the camera.** The rule above watches a window name and works on that
window. It was observed to work in the car in ordinary parking. Rapid changes between
reverse and drive were not tested. It is window behaviour in one process, not a safety
function, and the emulator only shows a window with the same name.

## 3. Touch, keys and knob

- `touch.c` reads the panel (`/dev/input/event0`), scales to CarPlay's canvas and sends
  touches only while CarPlay is visible. It is restarted for each session.
- `keys.c` reads hard keys (`event1`) and the knob (`event2`). By default it only listens,
  so the factory interface sees every key too.
- With `--keys-grab` it takes the hard-key device while CarPlay streams. Keys that CarPlay
  does not use are sent back through the X server. The grab is refused unless that way back
  was tested first by `keys_xtest_init()`, stops after six failed attempts, and ends when a
  release file appears.
- HOME always goes to the factory interface.
- Another OpenDH app can borrow the keys with a lock file ([input_lease.h](../carplay/src/input_lease.h)).
  The frontend releases the grab, waits, and takes it back when the lock is free.

## 4. Threads

| Thread | Blocks on | Must not |
|---|---|---|
| Session reader (main) | USB | Wait for sound, video or D-Bus |
| Video writer, playback, voice output | Their queue and device | Hold a queue lock while writing |
| Microphone capture, microphone sender | ALSA; USB | Wait for each other |
| Mixing worker, route monitor | D-Bus tools, with time limits | Run in a caller's thread |
| UI, status, watchdog | Timers | Use the session without its lock |

Every queue is bounded. When one is full, data is dropped and the reader goes on.
`keys_set_session()` and `mic_set_session()` detach a session before it is freed.

## 5. Control files

All in `/tmp`, prefixed `genesis_carplay_`. Create one to ask; the frontend removes it.

| File | Request |
|---|---|
| `show`, `hide` | Show or hide CarPlay |
| `source_select`, `source_factory` | Take or give up the sound source (with `--native-source`) |
| `recarplay`, `usbreset`, `video_restart` | Restart the stream, the USB session, or only the decoder |
| `stop` | End the program (not removed by the frontend) |

`/tmp/genesis_carplay_state` holds the current state as `key=value` text for other apps.

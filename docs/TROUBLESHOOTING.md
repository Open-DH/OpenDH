# Troubleshooting, offline

From a symptom to the code, the test and the log line. The program writes its log to
standard output. Every 5 seconds a status line shows the counters.

**Before you share a log**, remove phone names, Bluetooth and Wi-Fi addresses, serial
numbers and the adapter's firmware line. The program does not log sound or picture content.

## Microphone

| Symptom | Look for in the log | Meaning | Test |
|---|---|---|---|
| Siri opens but hears nothing | No `[focus] microphone ON` | Voice event not seen, `--mic` missing, or the adapter asked for a format other than 16 kHz | `-k events` |
| Same | `[mix] no MICOM ack` | The gate did not confirm. The channel state is unknown | `-k "mixing channel"` |
| Same | `raw_left_ac_rms` close to `raw_right_rms` in `[mic] stats` | Capture runs, but the gate is closed or the device or side is wrong | `-k capture` |
| Speech is not understood, sounds slow or fast | `MIC` frames in the status line grow by about 220,000 in 5 s, not 80,000 | Wrong clock. See the `[clock]` line | `-k clock` |
| Same | `[clock] GPIO230 read failed` or `still 0` | No `/dev/gpio_ctl`, or another pin on this unit | `-k clock` |
| Distorted on loud speech | `raw_left_peak=32768` | Clipped in the converter. Lower gain cannot repair it | `-k gain` |
| Voice stops for about a second when a call restarts | Mixing `[1,0]`, then `[1,1]` | The channel was closed between the two halves | `-k "close hold"` |
| Works once, then not until the next Siri | `[mic] no frames` or `xrun recovery budget` | Capture gives up for the rest of that voice session, on purpose | `-k capture` |

## Playback

| Symptom | Look for | Meaning | Test |
|---|---|---|---|
| Music fine, Siri or caller silent | `[vout] open` … `failed`, or `refused 16 kHz mono` | The voice output is busy, so voice went to the main output, which is silent while a mixing channel is open | `-k "voice output"` |
| Siri or a call waits, microphone silent | `[mix] CarPlay voice waits: factory ch …` | A factory call or voice recognition has the voice path. CarPlay gets it back afterwards | `-k "same path"` |
| Everything silent, audio counters grow | No `amp channel acknowledged: 0x41` | The amplifier listens to another source | `-k takeover`, `-k "route monitor"` |
| Silent after pressing MEDIA or RADIO | `[ui] CarPlay hidden (factory source selected)` | Expected: the factory source wins | `-k takeover` |
| Voice too fast or slow | `decode=` in the `AUDIO_CMD` lines | Wrong format mapping | `-k playback` |
| Dropouts | `xruns=`, and the audio counters in the status line | Processor load or a slow device | `-k playback` |

## Picture and session

| Symptom | Look for | Meaning | Test |
|---|---|---|---|
| Last picture stays after the phone left | `[session] PHONE UNPLUGGED` without `session gone and no video` | The 5 s rule did not act | `-k foreground` |
| Show jumps back to the factory screen | `decoder died while shown` | The decoder ended, or its first key frame took over 3 s | `-k foreground` |
| CarPlay ends without a line in its log | `X Error of failed request` on stderr | A version without the X error handler met a window that closed during a check. This version logs `[x11] window closed while being inspected` and continues | `-k foreground` |
| Black or frozen picture | `[ui] pipeline restarted` missing after mapping | The overlay was placed for the parked window | Hardware only |
| Never connects | `[main] CPC200 FOUND` missing | Adapter not seen, or no permission for the USB device | `-k USB` |
| Reconnects again and again | `session ended (rc=`, then `reconnecting in` | USB errors; compare the result code with `cpc200_usb.h` | `-k handshake` |
| `refusing startup` | | Another copy holds the lock | `-k single` |

## Buttons

| Symptom | Look for | Meaning | Test |
|---|---|---|---|
| Factory buttons dead after CarPlay | No `[keys] GRAB released` | The grab was not given back | `-k grab` |
| Wheel buttons do nothing in CarPlay | `unmapped key code` | Another key code; use `--keys-keymap` | `-k hard-key` |
| The grab is refused | `XTEST forward path NOT verified` | Keys could not be given back, so they are not taken | `-k hard-key` |

## Reporting

Say which unit and region, which of the [four test levels](TESTING.md) you used, whether the
phone was also connected to factory Bluetooth, and which factory source was active before.

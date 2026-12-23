# Audio guide: microphone and playback

How CarPlay sound gets to the speakers and the car's microphone gets to the phone, which
part of that is ours, and what is still unknown.

Evidence labels used here:

- **Car**: measured or heard in one US 2015 Genesis with the 9.2-inch head unit.
- **Simulated**: shown with a fake device or in the emulator.
- **Firmware**: read from the program of the car's microcontroller (MICOM), in the image for the
  North American 2015 Genesis unless another one is named. It says what the code does, not what a car
  was seen doing.
- **Inferred**: read from factory programs or settings, consistent with what was measured.
- **Unknown**.

## The short version

The microphone needs **three** things at once. Each one alone gives static, silence or
speech at the wrong speed.

1. **Clock.** The microphone converter must run at 12.288 MHz. After a cold start it does
   not, and capture then delivers about 44,000 frames per second while the format says
   16,000. `mic_clock_ensure()`
2. **Gate.** The car's microcontroller (MICOM) must have a *mixing channel* open. Until
   then the capture device delivers static. Factory calls and voice recognition use the same
   mechanism, and only one voice channel is active at a time. `mic_mix_want()`
3. **The right place to play the answer.** While a mixing channel is open, voice on the
   normal output is silent. It must go to the voice output. `voice_out_want()`

## Who does what

| Part | Role |
|---|---|
| Adapter | Decodes CarPlay sound to PCM and says when Siri or a call starts. Takes microphone PCM and sends it to the phone |
| ALSA | Device access. The frontend opens PCM devices and nothing else: no mixer or codec control |
| MICOM | Owns the amplifier input and the microphone gate. Asked through the factory D-Bus service, which answers with a signal |
| Factory sound services | Do the same for the car's own voice, phone and navigation. They are not told about CarPlay |

| Device | Used for | Evidence |
|---|---|---|
| `main_cp`, on `hw:0,1` | Media, prompts, and voice when no mixing channel is open | Car |
| `plughw:0,0` | CarPlay voice while a mixing channel is open | Car |
| `hw:1,0,3` | Microphone. Two channels, the **left** one is the microphone | Car |

## Playback

```mermaid
flowchart LR
  E["on_event(): audio packet"] --> Q{"16 kHz voice and<br/>voice output open?"}
  Q -- yes --> VO["voice_out_push()<br/>8 packets"] --> H0["plughw:0,0<br/>16 kHz mono"]
  Q -- no --> C["audio_push_format()<br/>convert to 48 kHz stereo"] --> R["512 KiB queue"] --> P["player_thread()<br/>adds the prompt"] --> H1["main_cp"]
  E -- "prompt (type 2)" --> N["audio_push_nav()<br/>own queue"] --> P
```

| Adapter format | Rate, channels | Typical use | Conversion on the main output |
|---|---|---|---|
| 4 | 48 kHz, 2 | Media | None |
| 2 | 44.1 kHz, 2 | Media | Linear interpolation |
| 5 | 16 kHz, 1 | Siri, calls | Each sample repeated, both sides |
| 3 | 8 kHz, 1 | Narrow-band calls | Each sample repeated, both sides |

All samples are 16-bit little-endian.

- **Buffering.** The queue takes whole packets and drops a packet that does not fit, so a
  stuck device cannot stop the USB reader. The device is opened with 100 ms of latency.
  Underruns are recovered in `player_thread()`.
- **Prompts are mixed over the music.** The adapter can send navigation prompts and notification
  sounds as audio type 2 while the music goes on as type 1. They have their own queue, and
  `player_thread()` adds them to the music with limiting. 120 ms are collected first, so a late
  packet does not cut a word. (Simulated)
- **The music is lowered only when the adapter asks.** An audio message with no samples carries a
  volume for the music, 0.1 for low and 1.0 for normal. `audio_duck()` moves there in a ramp, and
  back at the end of the prompt or after 10 seconds without one. We add no lowering of our own,
  because the phone may already have done it. (Simulated)
- **Unknown:** whether every phone and adapter sends prompts apart from the music. No log from the
  car shows a spoken prompt as type 2 yet. If they arrive already mixed, nothing changes.
- **Other streams** of one type share a queue in arrival order.
- **Fallback.** If the device cannot be opened, `main()` tries a fixed list of others.

### Amplifier input

Opening `main_cp` does not make it audible. The amplifier must listen to it.
`audio_route_acquire()` asks MICOM for main channel `0x41` (the factory's front iPod
input) with message `0x0110`, and waits for the signal `LgeDBus_AudioMainCHCtrl`.

With `--native-source`, `source_policy.c` decides when to ask: once for each choice by the
user. When any other main channel is announced, the user chose a factory source. The
frontend then pauses the phone, forgets the channel and does not fight.

## Microphone

```mermaid
sequenceDiagram
  participant Ph as Phone and adapter
  participant F as main.c
  participant M as MICOM
  participant A as ALSA
  Ph->>F: SIRI_START or PHONECALL_START
  F->>F: mic_clock_ensure()
  F->>M: mic_mix_want(1): open mixing channel 1
  F->>F: voice_out_want(1)
  F->>Ph: START_RECORD_MIC
  F->>A: mic_set_active(1): open hw:1,0,3
  M-->>F: acknowledged (LgeDBus_AudioMixCHCtrl)
  loop every 20 ms
    A->>F: left channel, 320 samples
    F->>Ph: microphone packet
  end
  Ph->>F: SIRI_STOP or PHONECALL_STOP
  F->>Ph: STOP_RECORD_MIC
  F->>A: close capture
  Note over F: channel stays open while voice still plays, then 1 s
  F->>M: close mixing channel 1
  F->>M: 1 s later: select 0x41 again
```

The decision is in `on_audio_cmd()`: the microphone is wanted while a call **or** Siri is
active. A call can start before Siri's stop message arrives, so the two are tracked apart.

### Capture and conversion

`mic.c` has two threads, so a slow USB write never stops capture.

| Step | Value |
|---|---|
| Device | `hw:1,0,3`, S16LE, 16 kHz, 2 channels, period 32 frames, buffer 1024 or more, non-blocking |
| Channel | Left only. The right one is not a microphone signal |
| Filter | DC removal, then gain (0.5 by default in car mode), then a block limiter at 30,000 |
| Packet | 320 samples, 20 ms, mono |
| Queue | 6 packets. A packet older than 120 ms is dropped, not sent late |
| Uplink | `cpc_session_send_audio_uplink()`: format 5, type 3, message `0x07` |

If the adapter asks for a format other than 16 kHz mono, the microphone stays off. Nothing
is captured outside a voice session.

### Clock

`mic_clock_ensure()` reads GPIO 230 through the factory driver `/dev/gpio_ctl`. Only if it
reads 0 does it send the factory's own request for 12.288 MHz (`0x741b`), at most three
times. It never sets another pin or rate, and never sets it back; the factory leaves it on
too. In the car: about 44,000 frames per second before, 16,006 after, and the phone
understood speech only after (Car, also after a cold start).

### Mixing channel

`mic_mix.c` sends message `0x0112` with a channel and 1 or 0 through the factory's
`ProcessAudioControlMessage`, and waits for the acknowledgement. Three attempts, then the
state is logged as UNKNOWN and nothing more is sent until the next change.

| Channel | Factory name | Opens the microphone | Voice on the main output while open |
|---|---|---|---|
| 1 | Voice recognition | Car: yes | Car: silent |
| 2 | Bluetooth phone | Car: yes | Car: silent |
| 8 | Bluetooth Siri | Car: yes | Car: silent |

Channel 1 is used because the factory also plays its own prompts on `hw:0,0` with it open.
The channel mixes that analog voice output over the main sound (inferred from the
factory sound settings, and confirmed by voice being audible there).

#### What MICOM does with each channel

All of this is **Firmware**. Channels are in hexadecimal.

| Channel | Microphone gate | Other voice channels |
|---|---|---|
| `01`, `50` | Opens it, closing closes it | Dropped, but these two leave each other alone |
| `02`, `08`, `20`, `2a` | Opens it, closing closes it | Dropped |
| `03`, `06` | Not opened | Dropped |
| `04`, `05`, `07` | Closed | Dropped |
| `30` to `35`, `71` | **Opening** closes it | Left marked as open, but nothing opens the gate again |
| `00`, `15`, `70` (navigation) | Not touched | Not touched. Closing one mutes the mix input, which CarPlay voice also uses |
| Any other | No effect and **no answer** | Not touched |

- **One voice channel at a time.** A request for a voice channel, on *or off*, clears the others.
  MICOM does not tell the one who lost it. So a late "close channel 1" also ends the microphone of
  a phone call on channel 2.
- **Some closes only get an answer** and change nothing: `02`, `08`, `20` while `04`, `05` or `06`
  is active, `04` and `05` while `02`, `03`, `08` or `20` is, and `03` and `06` against each other.
  Closing `01` always closes the gate.
- **Answers take time.** MICOM works through a queue of 50 requests. Channel 1 is answered after
  about 150 ms (Firmware), 158 to 182 ms in the car.
- **Message `0x0110`** selects the main source. Switching mutes the main sound for a moment, which is why
  the frontend selects `0x41` again only after a channel that needs it, and never after a
  navigation channel.

#### The other microphone command: `0x0165`

MICOM also has a direct "phone microphone" command, `01 65`. **Whether it works depends on the
firmware, so the frontend does not use it.**

| MICOM firmware | `01 65` |
|---|---|
| North America, 2015 Genesis | Accepted, but the handler is **empty**: nothing happens (Firmware) |
| North America, model year 2017 | Works (Firmware) |
| Korea | Works (Firmware) |
| Middle East, 2015 Genesis | Works (Firmware) |
| Europe | Reported to work. We have not checked an image |

On a car where it works it moves the same gate. It does not make the voice audible, and it does not
settle who owns the microphone. The mixing channel does the job in every image above that we read.

### Settings

Car microphone mode is **off** unless `--mic` is given. The file
`/home/meego/genesis_carplay/mic_source_car`, read at start by `mic_car_optin_apply()`,
selects the car microphone when the launcher passes `--mic-source phone`:

```
ch=1 gain=0.5 voice=tts
```

`ch` is -1 (no mixing) to 9, `gain` is above 0 and at most 1, `voice` is `tts` or `main`. A
wrong value rejects the whole file. `--mic-mix-ch` and `--mic-gain` win over the file. The
file `mic_clock_off` in the same directory turns the clock step off.

## Release and recovery

| Event | Microphone | Mixing channel | Sound source |
|---|---|---|---|
| Siri or call ends | Closed | Closed after the voice output ends, plus 1 s | `0x41` selected again once, if still ours |
| Siri becomes a call, call restarts | Stays open or reopens | Stays open; the 1 s bridges the gap | Unchanged |
| Phone leaves | Closed | Closed after 1 s | Kept with `--native-source`, else released |
| Adapter unplugged | Closed, session detached first | Closed after 1 s | As above |
| Program stopped normally | Closed | Closed at once, within a time limit | Released |
| Program killed | Closed by the kernel | **Stays open** until the next start, which finds a marker file and closes it | Stays |
| Capture has no data for 0.5 s, or over 3 overruns in 1 s | Closed for this voice session | Unchanged | Unchanged |
| Voice output busy or refused when we open it | Unchanged | Unchanged | Voice goes to the main output, where it may be silent |
| Factory selects another source | Unchanged | Unchanged | Given up |
| Factory closes our mixing channel during CarPlay voice | Static until it is back | Opened again after 1.5 s, at most 3 times per voice session (Simulated) | Unchanged |
| Factory voice channel opens during CarPlay voice | The factory has it | Nothing is sent until the factory closes its channel, then ours is opened again (Simulated) | Unchanged |
| CarPlay voice ends while a factory channel is active | The factory keeps it | Nothing is sent: our close would end the factory's microphone (Simulated) | Unchanged |
| Factory navigation prompt ends during CarPlay voice | Stays open | `1, on` sent once more after 0.3 s, so the caller is audible again (Simulated) | Unchanged |

## Bluetooth, factory calls and who owns the microphone

MICOM does not arbitrate: the last request wins, and nobody is told. So `mic_mix.c` follows every
acknowledgement on the bus, from the factory's requests as well as ours, and works out who has the
voice path. The rule is simple: **while a factory voice channel is active, the frontend sends
nothing and closes the voice output.** CarPlay voice waits, and gets the path back when the
factory lets go.

These rules are tested against a simulated MICOM that follows the table above. **They have not run in
a car yet.** The factory is still not told that CarPlay uses the microphone.

| Situation | State |
|---|---|
| Siri and calls through CarPlay, no factory voice function active | Car: works in both directions (before the ownership rules were added) |
| Factory voice recognition before or after CarPlay voice | Car: both worked, one after the other |
| A factory call or voice recognition starts during CarPlay voice | Simulated: the factory gets the microphone and keeps it; CarPlay gets it back afterwards. **Car: unknown** |
| A factory call is already active when CarPlay voice starts | Simulated: CarPlay waits. **Car: unknown** |
| The same phone also connected to factory Bluetooth for calls | **Unknown.** Bluetooth state was not recorded in our tests, so they say nothing about it |
| Frontend killed during voice, restarted during a factory call | The restart closes the channel left open, and the factory call loses its microphone. MICOM offers no way to ask first |

If the bus monitor is gone, or a factory channel has shown no sign of life for 30 minutes, CarPlay
voice no longer waits for it.

### The voice output is a second thing to share

`plughw:0,0` is opened directly, not through a mixing device, and the sound chip accepts one program
at a time (inferred: one playback stream). Factory voice recognition, the Bluetooth phone, the
camera's parking prompts and Settings open the same `plughw:0,0` (inferred: the name is in those
programs). Whoever comes second can get "device busy".

| Case | What happens |
|---|---|
| CarPlay voice idle | No conflict. The output is open only during CarPlay voice |
| Factory voice function or call that opens a voice channel | The frontend closes the output when MICOM reports the channel (Simulated). A factory program that opened it a moment earlier may still have been refused, and not every one may try again: **unknown** |
| Factory navigation prompt (`00`, `15`, `70`) during CarPlay voice | **Not solved.** We keep the output open, or the call would go silent. If the prompt needs the same device, it may be missing. Which device the factory navigation uses in this software is unknown; a newer version sends it to `hw:0,0` |
| Parking prompts during CarPlay voice | **Unknown**, same risk |

The way out is a shared ALSA device (`dmix`) on `hw:0,0`, as newer factory software has. It helps
only if the factory programs use it too, and the ones above name the hardware directly. Changing
our side alone does not remove the conflict.

To learn more, log the factory's `LgeDBus_AudioMixCHCtrl` and `LgeDBus_AudioMainCHCtrl`
signals, and who holds `/dev/snd/pcmC0D0p`, during each case before changing code.

## Limits and open questions

- **Clipping.** The converter already reaches full scale (32,768) on loud speech in the
  car. Our gain of 0.5 stops the limiter from pumping, but cannot restore clipped samples.
- **Echo** at the other end of a call: unknown. The frontend does no echo cancelling.
- **Other regions, amplifiers and head units:** not tested. The Korean and Middle East 2015 images
  have the same channel, gate and queue rules (Firmware). Device numbers and GPIO 230 come from one US
  car. Check each before trusting it.
- **Channels `30` to `35` and `71`:** their use in this car is unknown. We never saw them on the bus.
- **Prompts during a CarPlay call, or while the radio plays:** CarPlay's own prompts are mixed into
  the main sound, which is muted or not selected then.

## Where to start reading

1. `on_audio_cmd()`, `mic_want()` and `voice_path_sync()` in [main.c](../carplay/src/main.c)
2. [mic_mix.h](../carplay/src/mic_mix.h), then [mic_clock.h](../carplay/src/mic_clock.h) and [voice_out.h](../carplay/src/voice_out.h)
3. `open_capture()` and `capture_thread()` in [mic.c](../carplay/src/mic.c)
4. Tests that show the expected order: [voice_events_test.c](../carplay/tests/voice_events_test.c),
   [mic_mix_test.c](../carplay/tests/mic_mix_test.c), [mic_owner_test.c](../carplay/tests/mic_owner_test.c),
   [prompt_mix_test.c](../carplay/tests/prompt_mix_test.c), [mic_capture_test.c](../carplay/tests/mic_capture_test.c)

```sh
python3 carplay/tests/run.py -k mic
```

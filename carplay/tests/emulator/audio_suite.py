# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""CarPlay sound in the DevKit's head-unit emulator: microphone channel, prompts, interruptions.

    genesisctl emulator start --headless --audio wav --wait 300
    genesisctl emulator test --no-start --suite-file carplay/tests/emulator/audio_suite.py --build DIR

DIR holds the `genesis_carplay` you built. The DevKit must have the stateful MICOM simulation.

SIMULATED: the adapter, the phone, MICOM and the sound card. Every sound is synthetic (440 Hz media,
880 Hz prompt, 300 Hz voice, a tone as the microphone). The frontend, the kernel, libusb, ALSA and the
factory's controller service are real. The simulated sound card has one output, so the voice output
is always busy here and voice plays on the main one. A pass says nothing about the amplifier, the
car's microphone, its clock or a real call.
"""
import math
import os
import struct
import time

from devkit.micom import Micom
from devkit.paths import QEMU_DIR

NAME = "carplay-audio"
INTERFACE = 1
D = "/home/meego/genesis_carplay"
ARGS = "--audio-route --keys --mic --mic-source phone --mic-dev hw:5,1,0 --native-source --panel 1280 720"


def level(samples, rate, hz):
    """Amplitude of one frequency (Goertzel)."""
    c = 2 * math.cos(2 * math.pi * hz / rate)
    a = b = 0.0
    for x in samples:
        a, b = x + c * a - b, a
    return 2 * math.sqrt(max(0.0, a * a + b * b - c * a * b)) / max(1, len(samples))


class Wav(object):
    """What the guest's sound card played, from the host file QEMU writes."""
    def __init__(self, path):
        self.path, self.rate = path, 0

    def header(self):
        """QEMU writes the header with the first sound, so it is read late."""
        with open(self.path, "rb") as f:
            head = f.read(44)
        if len(head) == 44:
            self.rate = struct.unpack("<I", head[24:28])[0]
        return self.rate

    def last(self, seconds):
        n = int(self.rate * seconds) * 4
        with open(self.path, "rb") as f:
            f.seek(0, 2)
            end = 44 + (f.tell() - 44) // 4 * 4
            f.seek(max(44, end - n))
            raw = f.read(end - max(44, end - n))
        return struct.unpack("<%dh" % (len(raw) // 2), raw)[0::2]

    def tones(self, seconds=0.5):
        if not self.header():
            return dict((hz, 0) for hz in (300, 440, 880))
        s = self.last(seconds)
        return dict((hz, int(level(s, self.rate, hz))) for hz in (300, 440, 880))


def run(ctx):
    ctx.label = "real frontend and factory userspace; SIMULATED adapter, phone, MICOM and sound card"
    exe = os.path.join(ctx.build_dir or "", "genesis_carplay")
    wav = os.path.join(ctx._r.sdir, "audio-out.wav")
    if not os.path.exists(exe) or not os.path.exists(wav):
        ctx.skip("CarPlay audio", "needs --build DIR with genesis_carplay and a guest started with --audio wav")
        return
    sound, m, a = Wav(wav), Micom(ctx), ctx.adapter
    m.control("reset")
    shims = ctx.install_media_shims()
    helper = os.path.join(QEMU_DIR, "guest", "opendh-qemu-audio.py")
    sha = ctx.push([(exe, D + "/genesis_carplay", 0o755), (helper, "/tmp/audio.py", 0o755)])[D + "/genesis_carplay"]
    # car microphone, mixing channel 1, voice output; the emulator has no converter clock
    ctx.run("echo 'ch=1 gain=0.5 voice=tts' > %s/mic_source_car; touch %s/mic_clock_off; chown -R meego:meego %s" % (D, D, D))
    ctx.out("python /tmp/audio.py tone /tmp/mic.raw 1000 1; python /tmp/audio.py mic /tmp/mic.raw 16000", 60)
    ctx.run("rm -f /tmp/genesis_carplay_*; su meego -c 'cd %s; export DISPLAY=:0 HOME=/home/meego PATH=%s:$PATH; "
            "nohup ./genesis_carplay %s </dev/null >run.log 2>alsa.log &'" % (D, shims, ARGS))

    log = lambda n=15: ctx.out("grep -aE '^.(mix|mic|vout|audio|nav|route)' %s/run.log | tail -%d" % (D, n)).splitlines()
    opened = lambda: m.state()["channels_open"]
    until = lambda fn, t=8: ctx.wait(fn, t)[0]
    ours = lambda at, cmd="0112": [f[2] for f in m.frames(at, "from-guest", cmd)]

    try:
        a.attach()
        until(lambda: "carplay=active" in ctx.out("cat /tmp/genesis_carplay_state"), 30)
        ctx.run("su meego -c 'touch /tmp/genesis_carplay_show'")
        ok = until(lambda: m.state()["source"] == "41", 20)
        time.sleep(2)
        base = sound.tones()
        ctx.check("CarPlay selects its source and the media tone is heard", bool(ok) and base[440] > 500,
                  {"tones": base, "state": m.state(), "log": log()})

        # microphone
        at, t0 = m.mark(), time.time()
        up0 = a.status()["counts"].get("audio", 0)
        a.mic(True)
        a.voice("voice", True)
        ok = until(lambda: m.frames(at, "to-guest", "8112"))
        ctx.check("the assistant opens mixing channel 01 and the microphone gate", bool(ok) and m.state()["mic_open"]
                  and ours(at) == ["0101"], {"sent": ours(at), "state": m.state(), "log": log()})
        if ok:
            ctx.measure("voice_request_to_answer_ms", int(1000 * (ok[0][0] - t0)))
        time.sleep(2)
        up = a.status()["counts"].get("audio", 0) - up0
        ctx.check("microphone sound reaches the phone while it listens", up >= 20, {"packets": up, "log": log()})
        heard = sound.tones()
        ctx.check("the assistant's voice is heard", heard[300] > 500, heard)

        # factory call during the assistant
        at = m.mark()
        m.audio(274, 2, 1)
        until(lambda: opened() == ["02"])
        a.voice("voice", False)
        a.mic(False)
        time.sleep(3)
        ctx.check("a factory call during the assistant keeps the voice path and its microphone",
                  opened() == ["02"] and m.state()["mic_open"] and "0100" not in ours(at),
                  {"requests": ours(at), "state": m.state(), "log": log()})
        m.audio(274, 2, 0)
        until(lambda: not opened())
        m.audio(272, 0x41, 0)
        time.sleep(2)

        # interruption and return within one voice session
        a.mic(True)
        until(lambda: opened() == ["01"])
        m.audio(274, 2, 1)
        until(lambda: opened() == ["02"])
        m.audio(274, 2, 0)
        ok = until(lambda: opened() == ["01"] and m.state()["mic_open"], 8)
        ctx.check("a call that ends while the assistant still listens gives the microphone back", bool(ok),
                  {"state": m.state(), "log": log()})
        a.mic(False)
        ok = until(lambda: not opened() and not m.state()["main_muted"], 8)
        ctx.check("the end of the assistant closes the channel and unmutes the music", bool(ok),
                  {"state": m.state(), "log": log()})

        # factory guidance over music
        time.sleep(1.5)
        at = m.mark()
        m.audio(274, 0x70, 1)
        time.sleep(1)
        m.audio(274, 0x70, 0)
        time.sleep(2)
        ctx.check("a factory guidance prompt over music causes no source change of ours", not ours(at, "0110"),
                  {"requests": ours(at, "0110"), "log": log()})

        # CarPlay prompt over music
        base = sound.tones()
        a.voice("nav", True)
        a.duck(True)
        time.sleep(2)
        both = sound.tones()
        ctx.check("a CarPlay prompt plays together with the music, and the music is lowered",
                  both[880] > 500 and 20 < both[440] < 0.35 * base[440], {"before": base, "during": both, "log": log()})
        a.voice("nav", False)
        a.duck(False)
        time.sleep(2)
        after = sound.tones()
        ctx.check("after the prompt the music is back at its level", after[880] < 50 and after[440] > 0.9 * base[440],
                  {"before": base, "after": after})

        # lost and late answers
        m.control("fault 8112 drop 1")
        at = m.mark()
        a.mic(True)
        ok = until(lambda: m.frames(at, "to-guest", "8112"), 10)
        ctx.check("one lost answer is asked for again", bool(ok) and ours(at)[:2] == ["0101", "0101"],
                  {"requests": ours(at), "log": log()})
        a.mic(False)
        until(lambda: not opened())
        time.sleep(1.5)

        # quick repeats, then the phone vanishes while it listens
        for _ in range(5):
            a.mic(True)
            time.sleep(0.7)
            a.mic(False)
            time.sleep(0.7)
        ok = until(lambda: not opened(), 6)
        ctx.check("five quick assistant sessions leave nothing open", bool(ok), {"state": m.state(), "log": log()})
        a.mic(True)
        until(lambda: opened() == ["01"])
        a.detach()
        ok = until(lambda: not opened() and not m.state()["mic_open"], 12)
        ctx.check("the adapter vanishing while the phone listens closes the microphone channel", bool(ok),
                  {"state": m.state(), "log": log()})
        ctx.check("the frontend is still running", bool(ctx.pids("genesis_carplay")), {"sha256": sha})
    finally:
        with open(os.path.join(ctx.result_dir(), "run.log"), "w") as f:
            f.write(ctx.out("cat %s/run.log" % D, 30))
        ctx.run("su meego -c 'touch /tmp/genesis_carplay_stop'; sleep 2; killall -9 genesis_carplay; "
                "pkill -f /tmp/mic.raw; true", 15)
        if ctx.adapter.status().get("attached"):
            a.detach()

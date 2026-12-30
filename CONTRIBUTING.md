# Contributing

Before you send a change: `make host-test` passes, and `python3 tools/check_docs.py` is
clean. Say which level you tested at: host, emulator, real adapter, or car.

**Where changes go.** This GitHub repository is the source of truth. Fork it, work on a
branch, and open a pull request against `main`. Pull requests are reviewed and merged here,
and your commits keep your name.

**Evidence.** Keep these apart, in code comments and in documents:

- *measured in the car*: say which unit and region;
- *simulated*: a fake device or the emulator said so;
- *inferred*: read from code or names, not observed.

A build or a simulation never proves that something works in a car. One car does not speak
for another region.

**Code.** C99, no new run-time dependency without a good reason, no blocking call in the
USB reader or the UI loop. A bug fix comes with a test that fails without it. Vendor
interfaces stay in their own small files: `mic_mix.c`, `mic_clock.c`, `audio_route.c`,
`voice_out.c`, `video.c`.

The installer is standard-library Python that must run on 2.6 (the head unit) and 3.

**The factory software wins.** The reverse camera, a factory source selection and HOME
always take precedence over CarPlay and the screensavers. Do not add code that fights them or retries forever.

**Never commit** firmware, extracted factory files, vendor headers, binaries, captures from
a car or phone, serial numbers, VINs, phone names, addresses, keys or logs with any of
these. If a test needs data, generate it. The one exception is the installer's test key, which
is public on purpose and refused on a real unit.

**Working on a car** is outside this repository. Nothing here is an instruction to change a
vehicle. The one exception is the [network link](docs/NETWORK.md) note, which uses the factory's
own engineering settings.

## License of your contribution

You keep the copyright in your work. By contributing you license it under the license of the file
you change, or the one the [README](README.md#license-and-names) gives for new files of that kind.
New source files start with the two `SPDX` lines that the other files have.
There is no contributor license agreement.

**Sign off every commit** with `git commit -s`. It adds a line with your name and address:

    Signed-off-by: Your Name <you@example.com>

With it you agree to the [Developer Certificate of Origin 1.1](DCO.txt): you wrote the change, or
have the right to submit it under that license. A pseudonym and a GitHub no-reply address are fine.
The line stays in the history. Forgot it? `git commit --amend -s`, or `git rebase --signoff main` for
several commits.

**Say in the pull request where it came from:**

- *Copied or adapted code or text:* the source, its author and its license. GPL and AGPL code, and
  code without a license, cannot be accepted. Add permissive material to
  [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- *AI tools:* that you used one, and for which parts. You sign off on the result like your own work.
- *Interface information* (message numbers, device names, layouts): how you learned it, for example
  "measured in a car", "seen in the emulator" or "read in the factory program". Describe it in your
  own words, and leave out decompiled code.
- *Confidential material:* do not send anything you hold under a confidentiality agreement, such as
  Apple's MFi Program.

If something that should not be here got in, write to security@opendh.dev instead of opening an issue.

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

**The factory software wins.** The reverse camera, a factory source selection and HOME
always take precedence over CarPlay and the screensavers. Do not add code that fights them or retries forever.

**Never commit** firmware, extracted factory files, vendor headers, binaries, captures from
a car or phone, serial numbers, VINs, phone names, addresses, keys or logs with any of
these. If a test needs data, generate it.

**Working on a car** is outside this repository. Nothing here is an instruction to change a
vehicle.

There is no license yet (see the [README](README.md#license-and-names)), so ask first
before you put work into a large contribution.

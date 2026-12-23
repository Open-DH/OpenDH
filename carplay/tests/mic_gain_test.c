/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Capture gain: the real mic.c worker and CPC encoder on the
 * timed ALSA double of mic_capture_test.c (included; its own main is renamed).
 * In the car the raw left lane reached 32768 and the output sat on the 30000 limiter,
 * so the car-mic default gain is 0.5 (-6 dB): a full-scale
 * input must then stay below the limiter, and a quiet input must scale by exactly half. */
#define main capture_test_main
#include "mic_capture_test.c"
#undef main

/* max_peak: every packet; last_peak: the last packet only (after the DC-block's start
 * transient, which on a full-scale square wave is twice full scale for one sample). */
static unsigned run_peak(int mode, float gain, unsigned packets, int last_only)
{
    init_case();
    signal_mode = mode;
    mic_set_gain(gain);
    start();
    assert(await(&packet_count, packets, 1000));
    mic_stop();
    return last_only ? value(&last_peak) : value(&max_peak);
}

int main(void)
{
    unsigned quiet1, quiet_half, loud1, loud_half;
    quiet1 = run_peak(0, 1.0f, 8, 0);
    quiet_half = run_peak(0, 0.5f, 8, 0);
    printf("quiet 1 kHz sine: peak %u at gain 1.0, %u at gain 0.5\n", quiet1, quiet_half);
    if (quiet1 < 40 || quiet1 > 80 || quiet_half * 2 + 2 < quiet1 || quiet_half * 2 > quiet1 + 2) {
        puts("FAIL gain 0.5 does not halve a quiet signal");
        return 1;
    }
    puts("PASS gain 0.5 halves the output (-6 dB) below the limiter");
    loud1 = run_peak(2, 1.0f, 6, 1);
    loud_half = run_peak(2, 0.5f, 6, 1);
    printf("full-scale input (steady state): peak %u at gain 1.0, %u at gain 0.5\n", loud1, loud_half);
    if (loud1 < 29000 || loud1 > 30000) { puts("FAIL unity full-scale input not on the 30000 limiter"); return 1; }
    if (loud_half < 15000 || loud_half > 18000) { puts("FAIL gain 0.5 full-scale input not ~16.6k (off the limiter)"); return 1; }
    puts("PASS full-scale input at gain 0.5 stays below the 30000 limiter (no limiter pumping)");
    return 0;
}

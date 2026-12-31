/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Prompts over music in audio.c, against a 100 ms device that plays in real time and keeps
 * everything it was given. Music is the constant 1000 and a prompt the constant 4000, so every
 * output frame says what was in it. SIMULATED: no adapter, no amplifier. */
#define _POSIX_C_SOURCE 200809L
#define DUCK_TIMEOUT_MS 700
#include "audio.c"
#include <time.h>

#define FAKE_MAX (48000 * 30)
static int16_t fake_out[FAKE_MAX * 2];
static volatile long fake_frames;
static double fake_end;
static double fake_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
int snd_pcm_open(snd_pcm_t **p, const char *n, snd_pcm_stream_t s, int m)
{ (void)n; (void)s; (void)m; *p = (snd_pcm_t *)1; fake_end = 0; return 0; }
int snd_pcm_set_params(snd_pcm_t *p, snd_pcm_format_t f, snd_pcm_access_t a, unsigned c, unsigned r, int s, unsigned l)
{ (void)p; (void)f; (void)a; (void)c; (void)r; (void)s; (void)l; return 0; }
snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *p, const void *b, snd_pcm_uframes_t n)
{
    double now = fake_now(), room;
    (void)p;
    if (fake_end < now) fake_end = now;
    fake_end += n / 48000.0;
    if (fake_frames + (long)n <= FAKE_MAX) memcpy(fake_out + fake_frames * 2, b, n * 4);
    fake_frames += (long)n;
    room = fake_end - now - 0.1;
    if (room > 0) { struct timespec t = { (time_t)room, (long)((room - (time_t)room) * 1e9) }; nanosleep(&t, NULL); }
    return (snd_pcm_sframes_t)n;
}
int snd_pcm_recover(snd_pcm_t *p, int e, int s) { (void)p; (void)s; return e; }
int snd_pcm_drain(snd_pcm_t *p) { (void)p; return 0; }
int snd_pcm_close(snd_pcm_t *p) { (void)p; return 0; }

static int fails = 0;
#define CHECK(c, what) do { int ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", what); if (!ok_) fails++; } while (0)
static void ms(long v) { struct timespec t = { v / 1000, (v % 1000) * 1000000L }; nanosleep(&t, NULL); }

#define PKT 2880                    /* 60 ms, as the adapter sends */
static int16_t music[PKT * 2], prompt[PKT * 2];
static void fill(int16_t *p, unsigned n, int v) { while (n--) *p++ = (int16_t)v; }
static long count(int v, int tol) { long i, n = 0; for (i = 0; i < fake_frames; i++) n += abs(fake_out[i * 2] - v) <= tol; return n; }
/* longest run and number of runs of frames that contain the prompt */
static long runs(int lo, long *longest)
{
    long i, r = 0, len = 0; *longest = 0;
    for (i = 0; i <= fake_frames; i++) {
        if (i < fake_frames && fake_out[i * 2] >= lo) { if (!len++) r++; if (len > *longest) *longest = len; }
        else len = 0;
    }
    return r;
}
static void begin(void) { fake_frames = 0; audio_nav_enable(1); audio_start("fake", 48000, 2); }

/* `total` packets of music at the real rate, a prompt between packets a and b */
static void play(int total, int a, int b, int with_music, int duck)
{
    int i;
    double t0 = fake_now();
    for (i = 0; i < total; i++) {
        double left = t0 + i * 0.06 - fake_now();
        if (left > 0) ms((long)(left * 1000));
        if (duck && i == a) audio_duck(0.1f, 0.1f);
        if (with_music) audio_push_format((unsigned char *)music, sizeof(music), 4, 1.0f);
        if (i >= a && i < b) { ms(15); audio_push_nav((unsigned char *)prompt, sizeof(prompt), 4); }
        if (duck && i == b) audio_duck(1.0f, 0.1f);
    }
    ms(400);
}

int main(void)
{
    long longest, n, i;
    int16_t mono[960];
    fill(music, PKT * 2, 1000); fill(prompt, PKT * 2, 4000); fill(mono, 960, 4000);

    begin(); play(15, 99, 99, 1, 0);
    CHECK(fake_frames == 15 * PKT && count(1000, 0) == fake_frames, "music alone passes through unchanged, sample for sample");
    audio_stop();

    begin(); play(30, 8, 18, 1, 0);
    n = runs(4000, &longest);
    CHECK(count(5000, 0) + count(4000, 0) == 10 * PKT, "a 600 ms prompt over music: all of it is played");
    printf("mixed %ld, prompt alone %ld, longest %ld in %ld runs, total %ld, music %ld\n", count(5000, 0), count(4000, 0), longest, n, fake_frames, count(1000, 0) + count(5000, 0));
    CHECK(count(5000, 0) == 10 * PKT, "on top of the music, not in turns with it");
    CHECK(n == 1 && longest == 10 * PKT, "in one piece, without gaps");
    CHECK(count(1000, 0) + count(5000, 0) == 30 * PKT, "no music is lost");
    CHECK(fake_frames - 30 * PKT < 2 * PKT, "and the music is not pushed back by the length of the prompt");
    audio_stop();

    begin(); play(35, 8, 18, 1, 1);
    CHECK(count(4100, 1) > 6 * PKT, "adapter lowers the music to 0.1: prompt over quiet music");
    CHECK(count(1000, 0) > 18 * PKT && fake_out[(fake_frames - 1) * 2] == 1000, "and back to full afterwards");
    for (i = 1, n = 0; i < fake_frames; i++) n += abs((fake_out[i * 2] % 4000) - (fake_out[i * 2 - 2] % 4000)) > 3;
    CHECK(n == 0, "both volume changes are ramps, no jumps");
    audio_stop();

    begin();
    audio_duck(0.1f, 0.05f); play(30, 99, 99, 1, 0);
    CHECK(count(100, 1) > 5 * PKT && fake_out[(fake_frames - 1) * 2] == 1000, "lowered and nothing follows: music returns by itself");
    audio_stop();

    begin(); play(10, 0, 5, 0, 0);
    n = runs(4000, &longest);
    CHECK(fake_frames == 5 * PKT && n == 1, "prompt without music is played, once and whole");
    audio_stop();

    begin(); play(1, 0, 1, 0, 0);
    CHECK(fake_frames == PKT, "a 60 ms notification sound is not held back");
    audio_stop();

    begin(); audio_push_nav((unsigned char *)mono, sizeof(mono), 5); audio_push_nav((unsigned char *)mono, sizeof(mono), 5); ms(500);
    CHECK(fake_frames == 960 * 3 * 2 && count(4000, 0) == fake_frames, "a 16 kHz mono prompt is converted to the right length");
    audio_stop();

    fill(music, PKT * 2, 30000); fill(prompt, PKT * 2, 30000);
    begin(); play(12, 2, 8, 1, 0);
    printf("limited %ld, other %ld\n", count(32767, 0), count(-5536, 100));
    CHECK(count(32767, 0) > 5 * PKT && count(-5536, 100) == 0, "loud on loud limits instead of wrapping");
    audio_stop();

    audio_set_gain(0.0f); begin(); play(12, 2, 8, 1, 0);
    CHECK(count(0, 0) == fake_frames && fake_frames > 0, "wheel mute silences prompts too");
    audio_stop(); audio_set_gain(1.0f);

    begin();
    for (i = 0; i < 20; i++) audio_push_nav((unsigned char *)prompt, sizeof(prompt), 4);
    ms(200);
    { double t = fake_now(); audio_stop(); CHECK(fake_now() - t < 0.5, "unplug in the middle of a prompt stops at once"); }
    begin(); play(5, 99, 99, 1, 0);
    CHECK(count(30000, 0) == 5 * PKT, "the next session starts clean, without the rest of the old prompt");
    audio_stop();
    printf("%d failure(s)\n", fails);
    return fails ? 1 : 0;
}

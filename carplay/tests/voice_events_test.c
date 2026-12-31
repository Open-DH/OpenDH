/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Drive the real voice and session events of main.c and check the microphone, mixing and
 * voice-output requests they make. main.c is included, the device and session edges are
 * stubbed, and --gc-sections drops the UI and device code. */
#define main unused_frontend_main
#include "main.c"
#undef main
#include <assert.h>
#include <math.h>

static char trace[512];
static int activated;
static int clock_calls;
int mic_clock_ensure(void) { clock_calls++; return 1; }
static void note(const char *s) { strncat(trace, s, sizeof(trace) - strlen(trace) - 1); }

void mic_set_active(int on) { activated = on; }
/* the real worker coalesces repeated requests ("repeat want(1) sends nothing") */
static int mix_last, vo_want, vo_open, vo_pushed, main_pushed;
void mic_mix_want(int on) { if (on != mix_last) note(on ? "M1 " : "M0 "); mix_last = on; }
void voice_out_want(int on) { vo_want = on; }
int voice_out_push(const void *p, unsigned n) { (void)p; (void)n; if (vo_want && vo_open) { vo_pushed++; return 0; } return -1; }
int voice_out_start(const char *d) { (void)d; return 0; }
void voice_out_stop(void) {}
void mic_mix_configure(int ch) { (void)ch; }
int mic_mix_start(int (*a)(void)) { (void)a; return 0; }
void mic_mix_stop(void) { note("MS "); }
static int owner = -1;                 /* factory channel that has the voice path */
void mic_mix_on_ack(int ch, int on) { if (ch != 1) owner = on ? ch : -1; }
int mic_mix_factory_owner(void) { return owner; }
int mic_mix_close_mutes_main(int ch) { return ch != 0x70; }
unsigned long audio_chunks(void) { return 0; }
void video_push(const unsigned char *h, unsigned int n) { (void)h; (void)n; assert(0); }
void audio_push_format(const unsigned char *p, unsigned int n, unsigned d, float v)
{ (void)p; (void)n; (void)d; (void)v; main_pushed++; }
static int nav_pushed; static float duck = 1.0f, duck_time;
void audio_push_nav(const unsigned char *p, unsigned int n, unsigned d) { (void)p; (void)n; (void)d; nav_pushed++; }
void audio_duck(float v, float t) { duck = v; duck_time = t; }
int cpc_session_send_command(cpc_session *s, uint32_t cmd)
{
    assert(s == (cpc_session *)1);
    if (cmd == CPC_CMD_START_RECORD_MIC) note("REC ");
    else if (cmd == CPC_CMD_STOP_RECORD_MIC) note("STOP ");
    else assert(0);
    return 0;
}

static void reset(void) { trace[0] = 0; }
static void expect(const char *want, const char *what)
{
    if (strcmp(trace, want)) { printf("FAIL %s: got '%s' want '%s'\n", what, trace, want); exit(1); }
    printf("PASS %s\n", what);
}

/* Opt-in file -> channel and gain, through the production mic_car_optin_apply(). */
static const char *g_optin_path;
static int optin(const char *text, int *ch, float *gain)
{
    int on;
    if (text) { FILE *f = fopen(g_optin_path, "w"); assert(f); fputs(text, f); fclose(f); }
    else unlink(g_optin_path);
    opt_mic_source = 1; opt_mic_dev = NULL;           /* launched with --mic-source phone */
    opt_mic_mix_ch = MIC_MIX_CH_DEFAULT; opt_mic_gain = 1.0f;
    on = mic_car_optin_apply(g_optin_path);
    *ch = opt_mic_mix_ch; *gain = opt_mic_gain;
    if (on) assert(opt_mic_source == 0 && opt_mic_dev && !strcmp(opt_mic_dev, "hw:1,0,3"));
    else assert(opt_mic_source == 1 && !opt_mic_dev && opt_mic_mix_ch == MIC_MIX_CH_DEFAULT && opt_mic_gain == 1.0f);
    return on;
}
static void want_on(const char *text, int ch, float gain, const char *what)
{
    int got_ch; float got_gain;
    if (optin(text, &got_ch, &got_gain) != 1 || got_ch != ch || got_gain != gain) {
        printf("FAIL opt-in %s: ch %d gain %.3f\n", what, got_ch, (double)got_gain); exit(1);
    }
    printf("PASS opt-in %s -> ch %d gain %.3f\n", what, ch, (double)gain);
}
static void want_off(const char *text, const char *what)
{
    int c; float g;
    if (optin(text, &c, &g) != 0) { printf("FAIL opt-in %s accepted\n", what); exit(1); }
    printf("PASS opt-in %s -> rejected, launch arguments decide\n", what);
}
static void optin_tests(const char *dir)
{
    static char path[512];
    int c; float g;
    snprintf(path, sizeof(path), "%s/mic_source_car", dir ? dir : "/tmp");
    g_optin_path = path;
    assert(MIC_MIX_CH_DEFAULT == 1 && MIC_CAR_GAIN_DEFAULT == 0.5f);
    if (optin(NULL, &c, &g) != 0 || c != 1 || g != 1.0f) { puts("FAIL absent file changed state"); exit(1); }
    puts("PASS opt-in absent -> phone mic, unity gain untouched");
    want_on("", 1, 0.5f, "empty file");
    want_on("car microphone, mixing channel 1\n", 1, 0.5f, "free text without settings");
    want_on("ch=8\n", 8, 0.5f, "ch=8");
    want_on("ch=2\n", 2, 0.5f, "ch=2");
    want_on("ch=1", 1, 0.5f, "ch=1");
    want_on("ch=-1\n", -1, 0.5f, "ch=-1 (no mixing)");
    want_on("# a comment, was ch=1\r\nch=2, gain=0.25\r\n", 2, 0.25f, "comment, CRLF, comma, gain=0.25");
    want_on("gain=1\n", 1, 1.0f, "gain=1 (unity)");
    want_off("ch=10\n", "ch=10 (channels are 0..9)");
    want_off("ch=-2", "ch=-2");
    want_off("ch=8x", "ch=8x");
    want_off("ch=", "ch= empty");
    want_off("ch=2 ch=8", "two ch=");
    want_off("ch=99999999999999999999", "ch= overflow");
    want_off("voice=x", "voice=x");
    want_off("voice=main voice=tts", "two voice=");
    want_off("voice=", "voice= empty");
    {
        int c2; float g2;
        opt_voice_tts = 1;
        if (optin("ch=1 voice=main\n", &c2, &g2) != 1 || c2 != 1 || opt_voice_tts) { puts("FAIL voice=main"); exit(1); }
        if (optin("ch=1\n", &c2, &g2) != 1 || !opt_voice_tts) { puts("FAIL default voice=tts"); exit(1); }
        if (optin("voice=tts", &c2, &g2) != 1 || !opt_voice_tts) { puts("FAIL voice=tts"); exit(1); }
        puts("PASS opt-in voice=main / voice=tts / default tts");
    }
    want_off("gain=0", "gain=0");
    want_off("gain=2", "gain=2 (boost)");
    want_off("gain=nan", "gain=nan");
    want_off("gain=0.5dB", "gain=0.5dB");
    {
        char big[700]; memset(big, ' ', sizeof(big) - 1); big[sizeof(big) - 1] = 0;
        want_off(big, "file over 511 bytes");
    }
    /* explicit command-line arguments win over the file */
    {
        FILE *f = fopen(path, "w"); assert(f); fputs("ch=2 gain=0.25\n", f); fclose(f);
        opt_mic_source = 1; opt_mic_dev = NULL; opt_mic_mix_ch = 1; opt_mic_gain = 0.75f;
        opt_mic_mix_ch_arg = opt_mic_gain_arg = 1;
        assert(mic_car_optin_apply(path) == 1 && opt_mic_mix_ch == 1 && opt_mic_gain == 0.75f);
        opt_mic_mix_ch_arg = opt_mic_gain_arg = 0;
        puts("PASS explicit --mic-mix-ch/--mic-gain win over the file");
    }
    {   /* parse_args records explicit arguments */
        char *args[] = { "x", "--mic-mix-ch", "2", "--mic-gain", "0.3", NULL };
        opt_mic_mix_ch_arg = opt_mic_gain_arg = 0;
        parse_args(5, args);
        assert(opt_mic_mix_ch == 2 && opt_mic_mix_ch_arg && opt_mic_gain_arg && fabsf(opt_mic_gain - 0.3f) < 1e-6f);
        opt_mic_mix_ch_arg = opt_mic_gain_arg = 0;
        puts("PASS parse_args marks --mic-mix-ch/--mic-gain as explicit");
    }
    unlink(path);
}

int main(int argc, char **argv)
{
    cpc_event_t ev;
    opt_mic = 1; opt_mic_source = 0;
    g_source_session = (cpc_session *)1;

    reset(); on_audio_cmd(5, 3, 3); expect("", "INPUT_CONFIG alone opens nothing");
    reset(); on_audio_cmd(5, 3, 8); expect("M1 REC ", "SIRI_START: mixing on before capture");
    assert(activated);
    reset(); on_audio_cmd(5, 3, 8); expect("", "repeated SIRI_START: no second request");
    reset(); on_audio_cmd(5, 3, 4); on_audio_cmd(5, 3, 9); expect("", "Siri->call overlap keeps mixing on");
    reset(); on_audio_cmd(5, 3, 2); expect("", "OUTPUT_STOP does not close mixing");
    reset(); on_audio_cmd(5, 3, 5); expect("STOP M0 ", "CALL end: capture stops, then mixing closes");
    assert(!activated);

    reset(); on_audio_cmd(5, 3, 4); expect("M1 REC ", "CALL start opens mixing");
    memset(&ev, 0, sizeof(ev)); ev.type = CPC_EV_PHASE; ev.a = CPC_PHASE_ENDED;
    reset(); on_event(NULL, &ev); expect("STOP M0 ", "phone session ENDED mid-call closes mixing");
    assert(!activated && !g_call_on);

    reset(); on_audio_cmd(5, 3, 8); expect("M1 REC ", "Siri again");
    memset(&ev, 0, sizeof(ev)); ev.type = CPC_EV_UNPLUGGED;
    reset(); on_event(NULL, &ev); expect("STOP M0 ", "phone UNPLUGGED mid-Siri closes mixing");

    reset(); on_audio_cmd(3, 3, 3); on_audio_cmd(3, 3, 8); expect("", "unsupported 8 kHz input: no mixing");
    reset(); on_audio_cmd(5, 3, 3); expect("M1 REC ", "supported config resumes live Siri");
    reset(); on_audio_cmd(5, 3, 9); expect("STOP M0 ", "SIRI end closes");

    /* Voice output on the factory voice path, mixing held until OUTPUT_STOP. */
    {
        static uint8_t pcm[960];
        cpc_event_t av;
        int before;
        memset(&av, 0, sizeof(av));
        av.type = CPC_EV_AUDIO; av.b = CPC_AUDIO_TYPE_MAIN; av.data = pcm; av.data_len = sizeof(pcm);
        opt_audio = 1; opt_voice_tts = 1; opt_mic_mix_ch = 8;
        reset(); on_audio_cmd(5, 1, 8); expect("M1 REC ", "SIRI_START: mixing + capture");
        if (!vo_want) { puts("FAIL voice output not wanted at SIRI_START"); exit(1); }
        on_audio_cmd(5, 1, 1);
        vo_open = 1;
        av.a = CPC_AUDIO_16K; before = main_pushed;
        on_event(NULL, &av);
        if (vo_pushed != 1 || main_pushed != before) { puts("FAIL open voice output did not take the voice packet"); exit(1); }
        av.a = 4; on_event(NULL, &av);
        if (main_pushed != before + 1) { puts("FAIL media left the main output"); exit(1); }
        puts("PASS voice packets -> voice output, media -> main output");
        reset(); on_audio_cmd(5, 1, 9); expect("STOP ", "SIRI_STOP: capture stops, mixing held for the reply");
        if (!vo_want) { puts("FAIL voice output closed before OUTPUT_STOP"); exit(1); }
        reset(); on_audio_cmd(5, 1, 2); expect("M0 ", "OUTPUT_STOP: mixing closes");
        if (vo_want) { puts("FAIL voice output still wanted after OUTPUT_STOP"); exit(1); }
        av.a = CPC_AUDIO_16K; before = main_pushed; on_event(NULL, &av);
        if (main_pushed != before + 1) { puts("FAIL voice after close did not fall back to main"); exit(1); }
        puts("PASS closed voice output -> voice falls back to the main output");

        reset(); on_audio_cmd(5, 1, 4); on_audio_cmd(5, 1, 1); on_audio_cmd(5, 1, 5);
        expect("M1 REC STOP ", "call: mixing held after PHONECALL_STOP");
        memset(&ev, 0, sizeof(ev)); ev.type = CPC_EV_UNPLUGGED;
        reset(); on_event(NULL, &ev); expect("M0 ", "unplug while held closes mixing");
        if (vo_want || g_voice_out_on) { puts("FAIL unplug left the voice output wanted"); exit(1); }

        reset(); on_audio_cmd(5, 1, 1); expect("M1 ", "voice output alone opens mixing (car mode)");
        memset(&ev, 0, sizeof(ev)); ev.type = CPC_EV_PHASE; ev.a = CPC_PHASE_ENDED;
        reset(); on_event(NULL, &ev); expect("M0 ", "session end while held closes mixing");

        /* the factory phone takes the voice path during Siri, and gives it back */
        on_audio_cmd(5, 1, 8); assert(vo_want);
        on_mix_ack(2, 1);
        if (vo_want) { puts("FAIL voice output kept while a factory call has the voice path"); exit(1); }
        on_audio_cmd(5, 1, 1);
        if (vo_want) { puts("FAIL new CarPlay voice took the output from the factory call"); exit(1); }
        on_mix_ack(2, 0);
        if (!vo_want) { puts("FAIL voice output not asked for again after the factory call"); exit(1); }
        on_audio_cmd(5, 1, 9); on_audio_cmd(5, 1, 2); assert(!vo_want);
        puts("PASS a factory call gets the voice output, and CarPlay voice gets it back");

        /* navigation prompts, even 16 kHz ones, are not CarPlay voice */
        opt_nav_audio = 1;      /* the opt-in: nav_audio_enable */
        reset(); on_audio_cmd(5, 2, 1); expect("", "a 16 kHz prompt opens neither mixing nor the voice output");
        if (vo_want || g_voice_out_on) { puts("FAIL prompt counted as voice"); exit(1); }
        before = main_pushed; av.a = CPC_AUDIO_16K; av.b = CPC_AUDIO_TYPE_NAV; on_event(NULL, &av);
        if (nav_pushed != 1 || main_pushed != before) { puts("FAIL prompt did not go to the prompt queue"); exit(1); }
        {
            static uint8_t raw[16]; float low = 0.1f, secs = 0.5f;
            cpc_event_t vol = av;
            memcpy(raw + 4, &low, 4); memcpy(raw + 12, &secs, 4);
            vol.payload = raw; vol.len = 16; vol.data = raw + 12; vol.data_len = 4; vol.b = CPC_AUDIO_TYPE_MAIN;
            on_event(NULL, &vol);
            if (duck != low || duck_time != secs || main_pushed != before) { puts("FAIL adapter volume message"); exit(1); }
        }
        on_audio_cmd(5, 2, 2);
        if (duck != 1.0f) { puts("FAIL music stays low after the prompt"); exit(1); }
        av.b = CPC_AUDIO_TYPE_MAIN;
        puts("PASS prompts: own queue, music lowered on request and back after the prompt");
        opt_nav_audio = 0;      /* the default: a prompt plays through the main output */
        before = main_pushed; av.a = 4; av.b = CPC_AUDIO_TYPE_NAV; on_event(NULL, &av);
        if (nav_pushed != 1 || main_pushed != before + 1) { puts("FAIL default prompt was not played"); exit(1); }
        av.a = CPC_AUDIO_16K; av.b = CPC_AUDIO_TYPE_MAIN;
        puts("PASS prompts off: they play through the main output");

        opt_voice_tts = 0;
        reset(); on_audio_cmd(5, 1, 8); on_audio_cmd(5, 1, 1);
        if (vo_want) { puts("FAIL voice=main still wants the voice output"); exit(1); }
        on_audio_cmd(5, 1, 9); expect("M1 REC STOP M0 ", "voice=main: closes at SIRI_STOP");
        on_audio_cmd(5, 1, 2);
        av.a = CPC_AUDIO_16K; before = main_pushed; on_event(NULL, &av);
        if (main_pushed != before + 1) { puts("FAIL voice=main voice not on main"); exit(1); }
        puts("PASS voice=main keeps voice on the main output");
        opt_voice_tts = 1; vo_open = 0;
    }

    opt_mic_source = 1;   /* phone-mic mode: never touches mixing */
    reset(); on_audio_cmd(5, 3, 8); on_audio_cmd(5, 3, 1); on_audio_cmd(5, 3, 9); on_audio_cmd(5, 3, 4);
    on_audio_cmd(5, 3, 5); on_audio_cmd(5, 3, 2);
    expect("", "phone-mic mode: no mixing, no HU capture");
    if (vo_want) { puts("FAIL phone-mic mode wanted the voice output"); exit(1); }
    opt_mic_source = 0; opt_mic = 0;
    reset(); on_audio_cmd(5, 3, 8); on_audio_cmd(5, 3, 9); expect("", "--mic off: nothing");

    /* Main-channel re-select after a mixing close. */
    if (mix_reassert_due(100.0)) { puts("FAIL re-select due with no close"); exit(1); }
    mix_note_ack(1, 100.0);
    if (mix_reassert_due(105.0)) { puts("FAIL re-select due after an open"); exit(1); }
    mix_note_ack(0, 200.0);
    if (mix_reassert_due(200.5)) { puts("FAIL re-select before the takeover delay"); exit(1); }
    if (!mix_reassert_due(201.0)) { puts("FAIL no re-select 1 s after [ch,0]"); exit(1); }
    if (mix_reassert_due(202.0)) { puts("FAIL re-select repeated"); exit(1); }
    mix_note_ack(0, 300.0); mix_note_ack(1, 300.2);
    if (mix_reassert_due(302.0)) { puts("FAIL re-open did not cancel the pending re-select"); exit(1); }
    on_mix_ack(0x70, 1); on_mix_ack(0x70, 0);
    if (mix_reassert_due(monotonic_seconds() + 5.0)) { puts("FAIL a factory navigation prompt causes a re-select"); exit(1); }
    on_mix_ack(2, 1); on_mix_ack(2, 0);
    if (!mix_reassert_due(monotonic_seconds() + 5.0)) { puts("FAIL no re-select after a factory call"); exit(1); }
    puts("PASS mixing close -> one delayed main-channel re-select; re-open cancels it");
    optin_tests(argc > 1 ? argv[1] : NULL);
    if (!clock_calls) { puts("FAIL no voice start checked the microphone clock"); return 1; }
    puts("PASS: voice events drive mixing on/off in factory order");
    return 0;
}

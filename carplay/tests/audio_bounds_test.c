/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Production conversion bounds; oversized scaled media must not overwrite output. */
#include "audio.c"
#include <assert.h>
int main(void)
{
    int16_t input[100];
    struct { int16_t samples[8]; unsigned guard; } out;
    unsigned i, n;
    for(i=0;i<100;i++) input[i]=1000;
    out.guard=0x12345678; g_channels=2; g_rate=48000; g_gain=.5f;
    n=convert_to_sink((const unsigned char *)input,sizeof(input),4,1,out.samples,4);
    assert(n==16 && out.guard==0x12345678);
    for(i=0;i<8;i++) assert(out.samples[i]==500);
    g_gain=1;
    n=convert_to_sink((const unsigned char *)input,sizeof(input),4,1,out.samples,4);
    assert(n==16 && out.guard==0x12345678);
    n=convert_to_sink((const unsigned char *)input,sizeof(input),5,1,out.samples,4);
    assert(n==16 && out.guard==0x12345678);
    n=convert_to_sink((const unsigned char *)input,sizeof(input),2,1,out.samples,4);
    assert(n==16 && out.guard==0x12345678);
    assert(convert_to_sink((const unsigned char *)input,sizeof(input),4,.5f,out.samples,0)==0);
    assert(out.guard==0x12345678);
    /* A wheel mute must silence both native media and resampled Siri/call
     * playback; restoring gain must restore the original sample values. */
    audio_set_gain(0);
    for(i=2;i<=5;i++) {
        unsigned j;
        n=convert_to_sink((const unsigned char *)input,sizeof(input),i,1,out.samples,4);
        assert(n==16 && out.guard==0x12345678);
        for(j=0;j<8;j++) assert(out.samples[j]==0);
    }
    audio_set_gain(1);
    n=convert_to_sink((const unsigned char *)input,sizeof(input),4,1,out.samples,4);
    assert(n==16);
    for(i=0;i<8;i++) assert(out.samples[i]==1000);
    puts("production scaled-media/voice/resampling bounds: PASS"); return 0;
}

/* IC-705-style FT8/FT4 waveform generator for the IC-7300 TX audio path.
 *
 * The signal is generated at 8 kHz mono int16 because the 7300's native
 * CPU->DSP voice path accepts 8 kHz PCM and the SSIF0 TX pump zero-stuffs it
 * to 48 kHz (and then 96 kHz I2S frames) exactly like recorded voice audio.
 * Pulse shaping, phase accumulation, sine lookup and edge ramps follow
 * IC-705 j140_tx.c; only the sample-rate constants were rescaled from
 * 48 kHz to 8 kHz (x6 phase step, /6 samples per interpolation step).
 */
#include "ftx_tx.h"

#include "ft8/constants.h"
#include "ft8/encode.h"

#define FTX_TX_RATE 8000u
#define FTX_PHASE_PER_HZ 536871u    /* round(2^32 / 8000) */

#if defined(__arm__)
#define FTX_DMB() __asm__ volatile("dmb" ::: "memory")
#else
#define FTX_DMB() __sync_synchronize()
#endif

static const uint16_t ftx_gauss[2][64] = {
    {
        14846,11854,9101,6703,4728,3188,2053,1260,737,411,217,110,52,24,
        10,4,2,1,
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
    },
    {
        15614,14084,12585,11138,9759,8464,7265,6168,5180,4303,3533,2868,
        2302,1825,1430,1107,847,640,478,352,256,184,131,92,63,43,29,19,13,
        8,5,3,2,1,1,
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
    }
};

/* Exact 64-point quarter-wave table used by the IC-705 FT transmitter. */
static const int16_t sine64[65] = {
    0,804,1608,2410,3212,4011,4808,5602,6393,7179,7962,8739,9512,10278,
    11039,11793,12539,13279,14010,14732,15446,16151,16846,17530,18204,
    18868,19519,20159,20787,21403,22005,22594,23170,23731,24279,24811,
    25329,25832,26319,26790,27245,27683,28105,28510,28898,29268,29621,
    29956,30273,30571,30852,31113,31356,31580,31785,31971,32137,32285,
    32412,32521,32609,32678,32728,32757,32767
};

static uint8_t g_tones[FT4_NN];
static volatile int g_active;
static volatile int g_done;
static volatile unsigned g_ft4;
static volatile unsigned g_audio_hz;
static volatile unsigned g_span;
static volatile unsigned g_count;
static volatile unsigned g_symbol;
static volatile unsigned g_sample;
static volatile uint32_t g_phase;

static int16_t tone_sample(void)
{
    const unsigned span = g_span;
    const unsigned count = g_count;
    const unsigned i = g_sample / (g_ft4 ? 6u : 20u);
    const uint16_t *weight = ftx_gauss[g_ft4 ? 1 : 0];
    const int current = g_tones[g_symbol];
    const int left = g_tones[g_symbol ? g_symbol - 1u : g_symbol];
    const int right = g_tones[g_symbol + 1u < count ? g_symbol + 1u : g_symbol];
    int32_t q = current * 32768 + (left - current) * weight[i] +
                (right - current) * weight[63u - i];
    uint64_t inc = ((uint64_t)(uint32_t)q *
                    (uint64_t)(g_ft4 ? 349524u : 104856u)) >> 10;

    g_phase += (uint32_t)g_audio_hz * FTX_PHASE_PER_HZ + (uint32_t)inc;
    unsigned pos = g_phase >> 24;
    unsigned k = pos & 63u;
    int32_t out = sine64[(pos & 64u) ? 64u - k : k];
    if (pos & 128u)
        out = -out;

    unsigned ramp = g_ft4 ? span : span / 8u;
    unsigned edge = g_symbol == 0 ? g_sample :
                    g_symbol == count - 1u ? span - 1u - g_sample : ramp;
    if (edge < ramp) {
        int32_t v = sine64[edge * 64u / ramp];
        uint32_t mag = (uint32_t)(out < 0 ? -out : out);
        int32_t t = (int32_t)(mag * (uint32_t)v);
        int32_t level = ((t / 13000) * v + (t % 13000) * v / 13000) / 13000;
        out = out < 0 ? -level : level;
    }

    if (++g_sample == span) {
        g_sample = 0;
        if (++g_symbol >= count) {
            g_done = 1;
            g_active = 0;
        }
    }
    return (int16_t)out;
}

void ftx_tx_prepare(const uint8_t payload[10], int ft4, unsigned audio_hz)
{
    g_active = 0;
    g_done = 0;
    g_ft4 = ft4 != 0;
    if (audio_hz < 200u)
        audio_hz = 200u;
    if (audio_hz > 2800u)
        audio_hz = 2800u;
    g_audio_hz = audio_hz;
    g_span = g_ft4 ? 384u : 1280u;
    g_count = g_ft4 ? FT4_NN : FT8_NN;
    g_symbol = 0;
    g_sample = 0;
    g_phase = 0;
    if (g_ft4)
        ft4_encode(payload, g_tones);
    else
        ft8_encode(payload, g_tones);
    FTX_DMB();
}

void ftx_tx_start(void)
{
    if (g_active)
        return;
    g_symbol = 0;
    g_sample = 0;
    g_phase = 0;
    g_done = 0;
    FTX_DMB();
    g_active = 1;
}

void ftx_tx_stop(void)
{
    g_active = 0;
    FTX_DMB();
}

int ftx_tx_active(void)
{
    return g_active;
}

int ftx_tx_done(void)
{
    return g_done;
}

uint32_t ftx_tx_total_samples(void)
{
    return g_span * g_count;
}

uint32_t ftx_tx_sent_samples(void)
{
    return g_symbol * g_span + g_sample;
}

unsigned long ftx_tx_duration_ms(void)
{
    return (unsigned long)ftx_tx_total_samples() * 1000ul / FTX_TX_RATE;
}

void ftx_tx_fill(int16_t *out, unsigned count)
{
    if (!g_active) {
        for (unsigned i = 0; i < count; i++)
            out[i] = 0;
        return;
    }
    for (unsigned i = 0; i < count; i++) {
        if (!g_active) {
            out[i] = 0;
        } else {
            out[i] = tone_sample();
        }
    }
}

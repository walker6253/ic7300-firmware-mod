/* BPM coded (high-speed) time-code receiver.
 *
 * BPM's 5 MHz service sends a complete UTC date/time in every second:
 * a 52-element OOK frame on a 1 kHz tone, one element per 10 ms
 * (5 ms tone in the first half of an element = 1, silence = 0).
 */
#ifndef BPM_CODED_H
#define BPM_CODED_H

#include <stdint.h>

#include "bpm_decode.h"

typedef struct {
    /* 1 kHz complex mixer + 5 ms coherent boxcar, sampled every 1 ms. */
    float box_i[60];
    float box_q[60];
    float sum_i, sum_q;
    uint32_t box_pos;
    uint32_t nco;
    uint32_t decim;

    float env2[2048];
    float profile[1000];
    uint32_t n1k;
    uint32_t profile_secs;

    int locked;
    uint32_t phase;             /* sync-burst peak phase, 0..999 ms */
    uint32_t last_frame_n;      /* n1k index of the last decoded frame peak */
    int have_prev;
    bpm_time_t prev_time;
    uint32_t prev_peak;

    int frame_ready;
    bpm_time_t frame;
    int confirm_valid;
    bpm_time_t confirm_time;
    uint32_t confirm_boundary;

    int apply_ready;
    bpm_time_t apply_time;

    uint32_t frames_good;
    uint32_t frames_bad;
    uint32_t frames_rejected;
    unsigned bad_run;
    uint32_t last_good_n;
} bpm_coded_t;

void bpm_coded_init(bpm_coded_t *d);
void bpm_coded_reset(bpm_coded_t *d);
void bpm_coded_feed(bpm_coded_t *d, const int16_t *samples, unsigned count);

int bpm_coded_take_frame(bpm_coded_t *d, bpm_time_t *out);
int bpm_coded_take_apply(bpm_coded_t *d, bpm_time_t *out);
int bpm_coded_locked(const bpm_coded_t *d);
unsigned bpm_coded_stage(const bpm_coded_t *d);
unsigned bpm_coded_phase_ms(const bpm_coded_t *d);
uint32_t bpm_coded_frames_good(const bpm_coded_t *d);

#endif

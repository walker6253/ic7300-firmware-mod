/* BPM (China) and WWV (USA) 100/125 Hz time-code decoder.
 *
 * The decoder consumes 12 kHz mono int16 receiver audio.  It measures the
 * envelope of the time-code subcarrier inside the AM-demodulated audio and
 * decodes the 60-second BCD frame.  No floating-point libm calls are used.
 */
#ifndef BPM_DECODE_H
#define BPM_DECODE_H

#include <stdint.h>

#define BPM_SAMPLE_RATE 12000u

typedef struct {
    int is_bpm;                 /* 1 = China BPM, 0 = USA WWV/WWVH */
    unsigned year;              /* 2000..2099 */
    unsigned month;
    unsigned day;
    unsigned hour;
    unsigned minute;
    unsigned second;
} bpm_time_t;

typedef struct {
    float wr, wi;
    float zr, zi;
    float fi1, fq1;
    float fi2, fq2;
    float peak2;
    float min2;
} bpm_subcarrier_t;

typedef struct {
    int is_bpm;
    uint32_t total_samples;
    uint32_t renorm_samples;

    float dc;
    bpm_subcarrier_t sc[2];
    unsigned nsc;
    unsigned selected;

    uint32_t stable_samples;
    uint32_t change_samples;
    int high;
    uint32_t high_start;
    uint32_t last_rise;
    int have_rise;
    uint32_t samples_since_rise;

    uint8_t bits[60];
    uint8_t seen[60];
    unsigned seg;
    int locked;

    uint16_t rhythm;
    float contrast;
    float quality;

    uint32_t frames_good;
    uint32_t frames_bad;

    int ready;
    bpm_time_t result;
} bpm_decoder_t;

typedef struct {
    float wr, wi;
    float zr, zi;
    float fi1, fq1;
    float fi2, fq2;
    float dc;
    float peak2;
    uint32_t total_samples;
    uint32_t change_samples;
    uint32_t stable_samples;
    uint32_t rise_sample;
    uint32_t last_rise_sample;
    uint32_t last_event_sample;
    int high;
    int have_rise;
    int last_interval_ok;
    unsigned short_run;
    int candidate;
    unsigned candidate_seconds;
    int short_pending;
    uint32_t short_events;
    int minute_pending;
    int sync_pending;
    unsigned sync_seconds;
} bpm_tick_t;

void bpm_decoder_init(bpm_decoder_t *d, int is_bpm);
void bpm_decoder_reset_stream(bpm_decoder_t *d, int is_bpm);
void bpm_decoder_feed(bpm_decoder_t *d, const int16_t *samples, unsigned count);

int bpm_decoder_take(bpm_decoder_t *d, bpm_time_t *out);
int bpm_decoder_locked(const bpm_decoder_t *d);
unsigned bpm_decoder_segment(const bpm_decoder_t *d);
unsigned bpm_decoder_quality(const bpm_decoder_t *d);
unsigned bpm_decoder_selected_hz(const bpm_decoder_t *d);
uint32_t bpm_decoder_frames_good(const bpm_decoder_t *d);

void bpm_tick_init(bpm_tick_t *t);
void bpm_tick_reset(bpm_tick_t *t);
void bpm_tick_feed(bpm_tick_t *t, const int16_t *samples, unsigned count);
int bpm_tick_take_minute(bpm_tick_t *t);
int bpm_tick_take_short(bpm_tick_t *t);
int bpm_tick_take_sync(bpm_tick_t *t, unsigned *seconds_after_minute);
int bpm_tick_locked(const bpm_tick_t *t);
unsigned bpm_tick_stage(const bpm_tick_t *t);

#endif

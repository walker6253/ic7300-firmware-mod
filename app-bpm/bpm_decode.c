#include "bpm_decode.h"

#include <stddef.h>

/* Exact recurrence constants for 12 kHz / 100 Hz and 12 kHz / 125 Hz. */
#define COS100  0.9986295348f
#define SIN100  0.0523359562f
#define COS125  0.9978589232f
#define SIN125  0.0654031292f

#define TWO_PI          6.2831853072f
#define LP_ALPHA        (TWO_PI * 8.0f / (float)BPM_SAMPLE_RATE)
#define HP_ALPHA        (TWO_PI * 10.0f / (float)BPM_SAMPLE_RATE)
#define PEAK_DECAY      (1.0f - 1.0f / (8.0f * (float)BPM_SAMPLE_RATE))
#define PEAK_FLOOR2     40.0f
#define HIGH_OFF2       0.2025f
#define HIGH_ON2        0.3025f

#define TICK_LP_ALPHA   (TWO_PI * 250.0f / (float)BPM_SAMPLE_RATE)
#define TICK_PEAK_DECAY (1.0f - 1.0f / (1.5f * (float)BPM_SAMPLE_RATE))
#define TICK_PEAK_FLOOR2 25.0f
#define TICK_HIGH_OFF2  0.20f
#define TICK_HIGH_ON2   0.30f
#define TICK_STABLE_MS  2u

#define STABLE_MS       50u
#define CYCLE_MIN_MS    850u
#define CYCLE_MAX_MS    1150u
#define GAP_MIN_MS      1900u
#define GAP_MAX_MS      2150u

static void zero_bytes(void *p, unsigned n)
{
    uint8_t *q = (uint8_t *)p;
    for (unsigned i = 0; i < n; ++i)
        q[i] = 0;
}

static void reset_frame(bpm_decoder_t *d, int locked, unsigned seg)
{
    for (unsigned i = 0; i < 60; ++i) {
        d->bits[i] = 0;
        d->seen[i] = 0;
    }
    d->locked = locked;
    d->seg = seg;
    d->rhythm = 0;
}

static void reset_edges(bpm_decoder_t *d)
{
    d->change_samples = 0;
    d->high = 0;
    d->have_rise = 0;
    d->samples_since_rise = 0;
}

void bpm_decoder_reset_stream(bpm_decoder_t *d, int is_bpm)
{
    d->is_bpm = is_bpm ? 1 : 0;
    d->total_samples = 0;
    d->renorm_samples = 0;
    d->dc = 0.0f;
    d->nsc = d->is_bpm ? 2u : 1u;
    d->selected = 0;

    for (unsigned i = 0; i < 2; ++i) {
        bpm_subcarrier_t *s = &d->sc[i];
        float wr = COS100, wi = -SIN100;
        if (d->is_bpm && i == 0) {
            wr = COS125;
            wi = -SIN125;
        }
        s->wr = wr;
        s->wi = wi;
        s->zr = 1.0f;
        s->zi = 0.0f;
        s->fi1 = s->fq1 = 0.0f;
        s->fi2 = s->fq2 = 0.0f;
        s->peak2 = 0.0f;
        s->min2 = 0.0f;
    }

    d->stable_samples = STABLE_MS * BPM_SAMPLE_RATE / 1000u;
    reset_edges(d);
    reset_frame(d, 0, 0);
    d->contrast = 0.0f;
    d->quality = 0.0f;
    d->frames_good = 0;
    d->frames_bad = 0;
    d->ready = 0;
    d->result.year = 0;
    d->result.month = 0;
    d->result.day = 0;
    d->result.hour = 0;
    d->result.minute = 0;
    d->result.second = 0;
    d->result.is_bpm = d->is_bpm;
}

void bpm_decoder_init(bpm_decoder_t *d, int is_bpm)
{
    zero_bytes(d, (unsigned)sizeof(*d));
    bpm_decoder_reset_stream(d, is_bpm);
}

static unsigned popcount16(uint16_t v)
{
    unsigned n = 0;
    while (v) {
        n += v & 1u;
        v >>= 1;
    }
    return n;
}

static unsigned decode_weighted(const uint8_t *bits, const uint8_t *seg,
                                const uint16_t *weight, unsigned n, int *ok)
{
    unsigned value = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (bits[seg[i]] > 1u) {
            *ok = 0;
            return 0;
        }
        value += weight[i] * bits[seg[i]];
    }
    return value;
}

static int frame_structure_ok(const bpm_decoder_t *d, const uint8_t *zeros,
                              unsigned zero_count)
{
    static const uint8_t markers[6] = { 9, 19, 29, 39, 49, 59 };
    for (unsigned k = 0; k < 6; ++k) {
        if (d->bits[markers[k]] != 2u)
            return 0;
    }
    for (unsigned s = 1; s < 60; ++s) {
        int is_marker = 0;
        for (unsigned k = 0; k < 6; ++k)
            if (markers[k] == s)
                is_marker = 1;
        if (!d->seen[s])
            return 0;
        if (!is_marker && d->bits[s] > 1u)
            return 0;
    }
    for (unsigned k = 0; k < zero_count; ++k)
        if (d->bits[zeros[k]] != 0u)
            return 0;
    return 1;
}

static int leap_year(unsigned year)
{
    return (year % 4u) == 0u;
}

static unsigned days_in_month(unsigned month, unsigned year)
{
    static const uint8_t days[12] = { 31, 28, 31, 30, 31, 30,
                                      31, 31, 30, 31, 30, 31 };
    if (month < 1u || month > 12u)
        return 0;
    if (month == 2u && leap_year(year))
        return 29u;
    return days[month - 1u];
}

static int day_of_year_to_date(unsigned year, unsigned doy,
                               unsigned *month, unsigned *day)
{
    unsigned max_doy = leap_year(year) ? 366u : 365u;
    if (doy < 1u || doy > max_doy)
        return 0;
    for (unsigned m = 1u; m <= 12u; ++m) {
        unsigned dm = days_in_month(m, year);
        if (doy <= dm) {
            *month = m;
            *day = doy;
            return 1;
        }
        doy -= dm;
    }
    return 0;
}

static void advance_one_minute_second1(const bpm_time_t *frame,
                                       bpm_time_t *out)
{
    out->is_bpm = frame->is_bpm;
    out->year = frame->year;
    out->month = frame->month;
    out->day = frame->day;
    out->hour = frame->hour;
    out->minute = frame->minute + 1u;
    out->second = 1u;
    if (out->minute >= 60u) {
        out->minute = 0;
        out->hour++;
        if (out->hour >= 24u) {
            out->hour = 0;
            out->day++;
            if (out->day > days_in_month(out->month, out->year)) {
                out->day = 1;
                out->month++;
                if (out->month > 12u) {
                    out->month = 1;
                    out->year++;
                }
            }
        }
    }
}

static int decode_bpm(const bpm_decoder_t *d, bpm_time_t *frame)
{
    static const uint8_t zeros[15] = {
        5, 14, 17, 18, 24, 27, 28, 34, 36, 37, 38, 44, 55, 56, 58
    };
    static const uint8_t min_s[7]  = { 1, 2, 3, 4, 6, 7, 8 };
    static const uint16_t min_w[7] = { 1, 2, 4, 8, 10, 20, 40 };
    static const uint8_t hour_s[6] = { 10, 11, 12, 13, 15, 16 };
    static const uint16_t hour_w[6]= { 1, 2, 4, 8, 10, 20 };
    static const uint8_t day_s[6]  = { 20, 21, 22, 23, 25, 26 };
    static const uint16_t day_w[6] = { 1, 2, 4, 8, 10, 20 };
    static const uint8_t mon_s[5]  = { 30, 31, 32, 33, 35 };
    static const uint16_t mon_w[5] = { 1, 2, 4, 8, 10 };
    static const uint8_t year_s[8] = { 40, 41, 42, 43, 45, 46, 47, 48 };
    static const uint16_t year_w[8]= { 1, 2, 4, 8, 10, 20, 40, 80 };

    if (!frame_structure_ok(d, zeros, 15))
        return 0;

    int ok = 1;
    unsigned minute = decode_weighted(d->bits, min_s, min_w, 7, &ok);
    unsigned hour = decode_weighted(d->bits, hour_s, hour_w, 6, &ok);
    unsigned day = decode_weighted(d->bits, day_s, day_w, 6, &ok);
    unsigned month = decode_weighted(d->bits, mon_s, mon_w, 5, &ok);
    unsigned yy = decode_weighted(d->bits, year_s, year_w, 8, &ok);
    if (!ok || minute > 59u || hour > 23u || month < 1u || month > 12u ||
        yy > 99u || day < 1u || day > days_in_month(month, yy))
        return 0;

    /* Minutes 25-29 and 55-59 carry UT1 timing on BPM.  Keep waiting for a
     * clean UTC minute rather than introducing a DUT1 offset. */
    if ((minute >= 25u && minute <= 29u) || (minute >= 55u && minute <= 59u))
        return 0;

    frame->is_bpm = 1;
    frame->year = 2000u + yy;
    frame->month = month;
    frame->day = day;
    frame->hour = hour;
    frame->minute = minute;
    frame->second = 0;
    return 1;
}

static int decode_wwv(const bpm_decoder_t *d, bpm_time_t *frame)
{
    static const uint8_t zeros[15] = {
        1, 8, 14, 18, 24, 27, 28, 34, 42, 43, 44, 45, 46, 47, 48
    };
    static const uint8_t min_s[7]  = { 10, 11, 12, 13, 15, 16, 17 };
    static const uint16_t min_w[7] = { 1, 2, 4, 8, 10, 20, 40 };
    static const uint8_t hour_s[6] = { 20, 21, 22, 23, 25, 26 };
    static const uint16_t hour_w[6]= { 1, 2, 4, 8, 10, 20 };
    static const uint8_t doy_s[10] = { 30, 31, 32, 33, 35, 36, 37, 38, 40, 41 };
    static const uint16_t doy_w[10]= { 1, 2, 4, 8, 10, 20, 40, 80, 100, 200 };
    static const uint8_t year_s[8] = { 4, 5, 6, 7, 51, 52, 53, 54 };
    static const uint16_t year_w[8]= { 1, 2, 4, 8, 10, 20, 40, 80 };

    if (!frame_structure_ok(d, zeros, 15))
        return 0;

    int ok = 1;
    unsigned minute = decode_weighted(d->bits, min_s, min_w, 7, &ok);
    unsigned hour = decode_weighted(d->bits, hour_s, hour_w, 6, &ok);
    unsigned doy = decode_weighted(d->bits, doy_s, doy_w, 10, &ok);
    unsigned yy = decode_weighted(d->bits, year_s, year_w, 8, &ok);
    if (!ok || minute > 59u || hour > 23u || yy > 99u)
        return 0;

    unsigned month = 0, day = 0;
    if (!day_of_year_to_date(yy, doy, &month, &day))
        return 0;

    frame->is_bpm = 0;
    frame->year = 2000u + yy;
    frame->month = month;
    frame->day = day;
    frame->hour = hour;
    frame->minute = minute;
    frame->second = 0;
    return 1;
}

static int classify_duration(const bpm_decoder_t *d, unsigned ms)
{
    unsigned d0 = d->is_bpm ? 200u : 170u;
    unsigned d1 = d->is_bpm ? 500u : 470u;
    unsigned dm = d->is_bpm ? 800u : 770u;
    unsigned lo = (d0 * 45u + 50u) / 100u;
    unsigned hi = (dm * 125u + 50u) / 100u;
    unsigned b01 = (d0 + d1) / 2u;
    unsigned b1m = (d1 + dm) / 2u;
    if (ms < lo || ms > hi)
        return -1;
    if (ms < b01)
        return 0;
    if (ms < b1m)
        return 1;
    return 2;
}

static void close_minute(bpm_decoder_t *d)
{
    uint16_t rhythm = d->rhythm;
    if (d->locked && d->seg == 59u) {
        bpm_time_t frame;
        int ok = d->is_bpm ? decode_bpm(d, &frame) : decode_wwv(d, &frame);
        if (ok) {
            d->frames_good++;
            advance_one_minute_second1(&frame, &d->result);
            d->ready = 1;
        } else {
            d->frames_bad++;
        }
    }
    reset_frame(d, 1, 1);
    d->rhythm = rhythm;
}

static void on_rise(bpm_decoder_t *d, uint32_t edge)
{
    if (d->have_rise) {
        uint32_t samples = edge - d->last_rise;
        unsigned ms = (unsigned)((samples * 1000u + BPM_SAMPLE_RATE / 2u) /
                                 BPM_SAMPLE_RATE);
        int one_second = ms >= CYCLE_MIN_MS && ms <= CYCLE_MAX_MS;
        int gap = ms >= GAP_MIN_MS && ms <= GAP_MAX_MS;
        uint16_t good = (one_second || gap) ? (uint16_t)1u : (uint16_t)0u;
        d->rhythm = (uint16_t)((d->rhythm << 1) | good);

        if (gap) {
            close_minute(d);
        } else if (one_second) {
            if (d->locked) {
                if (d->seg < 59u)
                    d->seg++;
                else {
                    d->locked = 0;
                    d->seg = 0;
                    d->rhythm = 0;
                }
            }
        } else {
            d->locked = 0;
            d->seg = 0;
            d->rhythm = 0;
            for (unsigned i = 0; i < 60; ++i) {
                d->bits[i] = 0;
                d->seen[i] = 0;
            }
        }
    }
    d->last_rise = edge;
    d->have_rise = 1;
    d->high_start = edge;
    d->samples_since_rise = d->stable_samples;

    bpm_subcarrier_t *s = &d->sc[d->selected];
    float c = s->peak2 > 1.0f ? (s->peak2 - s->min2) / s->peak2 : 0.0f;
    if (c < 0.0f) c = 0.0f;
    if (c > 1.0f) c = 1.0f;
    d->contrast = c;
    unsigned good_count = popcount16(d->rhythm);
    d->quality = c * ((float)good_count / 16.0f);
    s->min2 = 0.0f;
}

static void on_fall(bpm_decoder_t *d, uint32_t edge)
{
    if (d->locked && d->seg >= 1u && d->seg < 60u) {
        uint32_t samples = edge - d->high_start;
        unsigned ms = (unsigned)((samples * 1000u + BPM_SAMPLE_RATE / 2u) /
                                 BPM_SAMPLE_RATE);
        int symbol = classify_duration(d, ms);
        if (symbol >= 0) {
            d->bits[d->seg] = (uint8_t)symbol;
            d->seen[d->seg] = 1;
        }
    }
    bpm_subcarrier_t *s = &d->sc[d->selected];
    s->min2 = 0.0f;
}

void bpm_decoder_feed(bpm_decoder_t *d, const int16_t *samples, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        float sample = (float)samples[i];
        d->dc += HP_ALPHA * (sample - d->dc);
        float x = sample - d->dc;

        int renorm = (++d->renorm_samples >= 4096u);
        if (renorm)
            d->renorm_samples = 0;

        for (unsigned j = 0; j < d->nsc; ++j) {
            bpm_subcarrier_t *s = &d->sc[j];
            float nr = s->zr * s->wr - s->zi * s->wi;
            float ni = s->zr * s->wi + s->zi * s->wr;
            s->zr = nr;
            s->zi = ni;
            if (renorm) {
                float g = 1.5f - 0.5f * (nr * nr + ni * ni);
                s->zr *= g;
                s->zi *= g;
            }
            s->fi1 += LP_ALPHA * (x * s->zr - s->fi1);
            s->fq1 += LP_ALPHA * (x * s->zi - s->fq1);
            s->fi2 += LP_ALPHA * (s->fi1 - s->fi2);
            s->fq2 += LP_ALPHA * (s->fq1 - s->fq2);
            float m2 = s->fi2 * s->fi2 + s->fq2 * s->fq2;
            s->peak2 *= PEAK_DECAY;
            if (m2 > s->peak2)
                s->peak2 = m2;
        }

        if (d->nsc > 1u && !d->locked) {
            float cur = d->sc[d->selected].peak2;
            unsigned best = d->selected;
            for (unsigned j = 0; j < d->nsc; ++j) {
                if (d->sc[j].peak2 > d->sc[best].peak2)
                    best = j;
            }
            if (best != d->selected && d->sc[best].peak2 > cur * 1.44f &&
                d->sc[best].peak2 > PEAK_FLOOR2) {
                d->selected = best;
                reset_edges(d);
            }
        }

        bpm_subcarrier_t *sel = &d->sc[d->selected];
        float m2 = sel->fi2 * sel->fi2 + sel->fq2 * sel->fq2;
        if (sel->peak2 < PEAK_FLOOR2) {
            d->high = 0;
            d->change_samples = 0;
            d->quality = 0.0f;
            d->total_samples++;
            continue;
        }

        if (!d->high && m2 < sel->min2)
            sel->min2 = m2;

        int want = d->high ? (m2 >= sel->peak2 * HIGH_OFF2)
                           : (m2 > sel->peak2 * HIGH_ON2);
        if (want == d->high) {
            d->change_samples = 0;
        } else {
            d->change_samples++;
            if (d->change_samples >= d->stable_samples) {
                uint32_t edge = d->total_samples - d->stable_samples;
                if (!d->high) {
                    on_rise(d, edge);
                    d->high = 1;
                } else {
                    on_fall(d, edge);
                    d->high = 0;
                }
                d->change_samples = 0;
            }
        }
        d->samples_since_rise++;
        d->total_samples++;
    }
}

int bpm_decoder_take(bpm_decoder_t *d, bpm_time_t *out)
{
    if (!d->ready)
        return 0;
    d->ready = 0;
    if (out)
        *out = d->result;
    return 1;
}

int bpm_decoder_locked(const bpm_decoder_t *d)
{
    return d->locked;
}

unsigned bpm_decoder_segment(const bpm_decoder_t *d)
{
    return d->seg;
}

unsigned bpm_decoder_quality(const bpm_decoder_t *d)
{
    float q = d->quality;
    if (q < 0.0f) q = 0.0f;
    if (q > 1.0f) q = 1.0f;
    return (unsigned)(q * 100.0f + 0.5f);
}

unsigned bpm_decoder_selected_hz(const bpm_decoder_t *d)
{
    if (d->is_bpm && d->selected == 0)
        return 125u;
    return 100u;
}

uint32_t bpm_decoder_frames_good(const bpm_decoder_t *d)
{
    return d->frames_good;
}

/* BPM's normal UTC time signal uses short 1 kHz bursts: roughly 10 ms at
 * each second and 300 ms at each minute.  The high-speed 100/125 Hz code
 * above is only inserted at certain times, so a second detector handles
 * the regular signal.  During UT1 minutes the second bursts are about
 * 100 ms; those are deliberately excluded from calibration. */
void bpm_tick_reset(bpm_tick_t *t)
{
    t->wr = 0.8660254038f;
    t->wi = -0.5f;
    t->zr = 1.0f;
    t->zi = 0.0f;
    t->fi1 = t->fq1 = 0.0f;
    t->fi2 = t->fq2 = 0.0f;
    t->dc = 0.0f;
    t->peak2 = 0.0f;
    t->total_samples = 0;
    t->change_samples = 0;
    t->stable_samples = TICK_STABLE_MS * BPM_SAMPLE_RATE / 1000u;
    t->rise_sample = 0;
    t->last_rise_sample = 0;
    t->last_event_sample = 0;
    t->high = 0;
    t->have_rise = 0;
    t->last_interval_ok = 0;
    t->short_run = 0;
    t->candidate = 0;
    t->candidate_seconds = 0;
    t->short_pending = 0;
    t->short_events = 0;
    t->minute_pending = 0;
    t->sync_pending = 0;
    t->sync_seconds = 0;
}

void bpm_tick_init(bpm_tick_t *t)
{
    zero_bytes(t, (unsigned)sizeof(*t));
    bpm_tick_reset(t);
}

static void tick_abort_candidate(bpm_tick_t *t)
{
    t->short_run = 0;
    t->candidate = 0;
    t->candidate_seconds = 0;
}

static void tick_on_rise(bpm_tick_t *t, uint32_t edge)
{
    if (t->have_rise) {
        uint32_t samples = edge - t->last_rise_sample;
        unsigned ms = (unsigned)((samples * 1000u + BPM_SAMPLE_RATE / 2u) /
                                 BPM_SAMPLE_RATE);
        if (ms < 850u || ms > 1150u)
            tick_abort_candidate(t);
    }
    /* Start the new run with this pulse.  The final sync still requires
     * three consecutive short pulses with 1-second intervals. */
    t->last_interval_ok = 1;
    t->last_rise_sample = edge;
    t->rise_sample = edge;
    t->have_rise = 1;
    t->last_event_sample = t->total_samples;
}

static void tick_on_fall(bpm_tick_t *t, uint32_t edge)
{
    unsigned ms = (unsigned)(((edge - t->rise_sample) * 1000u +
                              BPM_SAMPLE_RATE / 2u) / BPM_SAMPLE_RATE);
    /* The AM receiver's AGC/filter can stretch BPM's nominal 10 ms tick.
     * Keep a wide short-pulse window, but stay below the 100 ms UT1 tick. */
    if (ms >= 5u && ms <= 70u) {
        if (!t->last_interval_ok)
            return;
        t->short_pending = 1;
        t->short_events++;
        if (t->candidate) {
            if (t->candidate_seconds < 9u)
                t->candidate_seconds++;
            if (t->candidate_seconds >= 3u) {
                t->sync_pending = 1;
                t->sync_seconds = t->candidate_seconds;
                t->candidate = 0;
                t->candidate_seconds = 0;
            }
        }
        if (t->short_run < 100u)
            t->short_run++;
    } else if (ms >= 75u && ms <= 180u) {
        /* UT1 second pulse: keep waiting for a clean UTC minute. */
        tick_abort_candidate(t);
    } else if (ms >= 190u && ms <= 450u) {
        if (t->short_run >= 3u && t->last_interval_ok) {
            t->minute_pending = 1;
            t->candidate = 1;
            t->candidate_seconds = 0;
            t->short_run = 0;
        } else {
            tick_abort_candidate(t);
        }
    } else {
        tick_abort_candidate(t);
    }
}

void bpm_tick_feed(bpm_tick_t *t, const int16_t *samples, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        float sample = (float)samples[i];
        t->dc += HP_ALPHA * (sample - t->dc);
        float x = sample - t->dc;

        float nr = t->zr * t->wr - t->zi * t->wi;
        float ni = t->zr * t->wi + t->zi * t->wr;
        t->zr = nr;
        t->zi = ni;
        if ((t->total_samples & 4095u) == 4095u) {
            float g = 1.5f - 0.5f * (nr * nr + ni * ni);
            t->zr *= g;
            t->zi *= g;
        }
        t->fi1 += TICK_LP_ALPHA * (x * t->zr - t->fi1);
        t->fq1 += TICK_LP_ALPHA * (x * t->zi - t->fq1);
        t->fi2 += TICK_LP_ALPHA * (t->fi1 - t->fi2);
        t->fq2 += TICK_LP_ALPHA * (t->fq1 - t->fq2);
        float m2 = t->fi2 * t->fi2 + t->fq2 * t->fq2;
        t->peak2 *= TICK_PEAK_DECAY;
        if (m2 > t->peak2)
            t->peak2 = m2;

        if (t->last_event_sample &&
            t->total_samples - t->last_event_sample >
                3u * BPM_SAMPLE_RATE) {
            tick_abort_candidate(t);
            t->have_rise = 0;
        }

        if (t->peak2 < TICK_PEAK_FLOOR2) {
            t->high = 0;
            t->change_samples = 0;
            t->total_samples++;
            continue;
        }

        int want = t->high ? (m2 >= t->peak2 * TICK_HIGH_OFF2)
                           : (m2 > t->peak2 * TICK_HIGH_ON2);
        if (want == t->high) {
            t->change_samples = 0;
        } else {
            t->change_samples++;
            if (t->change_samples >= t->stable_samples) {
                uint32_t edge = t->total_samples - t->stable_samples;
                if (!t->high) {
                    tick_on_rise(t, edge);
                    t->high = 1;
                } else {
                    tick_on_fall(t, edge);
                    t->high = 0;
                }
                t->change_samples = 0;
            }
        }
        t->total_samples++;
    }
}

int bpm_tick_take_minute(bpm_tick_t *t)
{
    if (!t->minute_pending)
        return 0;
    t->minute_pending = 0;
    return 1;
}

int bpm_tick_take_short(bpm_tick_t *t)
{
    if (!t->short_pending)
        return 0;
    t->short_pending = 0;
    return 1;
}

int bpm_tick_take_sync(bpm_tick_t *t, unsigned *seconds_after_minute)
{
    if (!t->sync_pending)
        return 0;
    t->sync_pending = 0;
    if (seconds_after_minute)
        *seconds_after_minute = t->sync_seconds;
    return 1;
}

int bpm_tick_locked(const bpm_tick_t *t)
{
    return t->short_run >= 3u || t->candidate;
}

unsigned bpm_tick_stage(const bpm_tick_t *t)
{
    unsigned n = t->candidate ? t->candidate_seconds : t->short_run;
    return n > 3u ? 3u : n;
}

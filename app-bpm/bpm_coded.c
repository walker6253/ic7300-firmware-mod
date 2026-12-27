#include "bpm_coded.h"

enum {
    BOX_LEN = 60,          /* 5 ms at 12 kHz = five 1 kHz cycles */
    ENV_RING = 2048,
    PROFILE = 1000,
    FRAME_DONE_MS = 520
};

static const float cos12[12] = {
    1.0f, 0.8660254f, 0.5f, 0.0f, -0.5f, -0.8660254f,
    -1.0f, -0.8660254f, -0.5f, 0.0f, 0.5f, 0.8660254f
};
static const float sin12[12] = {
    0.0f, 0.5f, 0.8660254f, 1.0f, 0.8660254f, 0.5f,
    0.0f, -0.5f, -0.8660254f, -1.0f, -0.8660254f, -0.5f
};

static void zero_bytes(void *p, unsigned n)
{
    uint8_t *q = (uint8_t *)p;
    for (unsigned i = 0; i < n; ++i)
        q[i] = 0;
}

static float env_at(const bpm_coded_t *d, int32_t i)
{
    return d->env2[(uint32_t)i & (ENV_RING - 1u)];
}

static float prof_at(const bpm_coded_t *d, int32_t i)
{
    int32_t p = i % (int32_t)PROFILE;
    if (p < 0)
        p += (int32_t)PROFILE;
    return d->profile[p];
}

static int days_in_month(unsigned year, unsigned month)
{
    static const uint8_t days[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    if (month < 1u || month > 12u)
        return 0;
    if (month == 2u && ((year % 4u == 0u && year % 100u != 0u) ||
                        year % 400u == 0u))
        return 29;
    return days[month - 1u];
}

static void add_one_second(bpm_time_t *t)
{
    if (++t->second < 60u)
        return;
    t->second = 0;
    if (++t->minute < 60u)
        return;
    t->minute = 0;
    if (++t->hour < 24u)
        return;
    t->hour = 0;
    if (++t->day <= (unsigned)days_in_month(t->year, t->month))
        return;
    t->day = 1;
    if (++t->month <= 12u)
        return;
    t->month = 1;
    ++t->year;
}

static int next_second_is(const bpm_time_t *a, const bpm_time_t *b)
{
    bpm_time_t t = *a;
    add_one_second(&t);
    return t.year == b->year && t.month == b->month &&
           t.day == b->day && t.hour == b->hour &&
           t.minute == b->minute && t.second == b->second;
}

static unsigned bits_lsb(const uint8_t *e, unsigned from, unsigned n)
{
    unsigned v = 0;
    for (unsigned i = 0; i < n; ++i)
        v |= (unsigned)(e[from + i] & 1u) << i;
    return v;
}

static unsigned odd_parity(const uint8_t *e, unsigned from, unsigned n)
{
    unsigned p = 0;
    for (unsigned i = 0; i < n; ++i)
        p ^= e[from + i] & 1u;
    return p ^ 1u;
}

static int find_sync_phase(const bpm_coded_t *d, uint32_t *phase_out)
{
    float best_score = -1.0e30f;
    float best_peak = 0.0f;
    uint32_t best = 0;
    for (uint32_t b = 0; b < PROFILE; ++b) {
        float peak = prof_at(d, (int32_t)b);
        float p;
        p = prof_at(d, (int32_t)b - 1); if (p > peak) peak = p;
        p = prof_at(d, (int32_t)b + 1); if (p > peak) peak = p;
        float quiet = 0.0f;
        for (int32_t k = -100; k <= -9; k += 2) {
            p = prof_at(d, (int32_t)b + k);
            if (p > quiet) quiet = p;
        }
        for (int32_t k = 8; k <= 12; ++k) {
            p = prof_at(d, (int32_t)b + k);
            if (p > quiet) quiet = p;
        }
        float score = peak - quiet;
        if (score > best_score) {
            best_score = score;
            best_peak = peak;
            best = b;
        }
    }
    if (best_peak < 256.0f)
        return 0;
    if (best_score < best_peak * 0.45f)
        return 0;
    *phase_out = best;
    return 1;
}

static int decode_second_frame(const uint8_t *e, bpm_time_t *out)
{
    if (!e[0] || e[1])
        return 0;
    if (odd_parity(e, 2, 6) != e[8] ||
        odd_parity(e, 9, 6) != e[15] ||
        odd_parity(e, 16, 5) != e[21] ||
        odd_parity(e, 22, 5) != e[27] ||
        odd_parity(e, 28, 4) != e[32] ||
        odd_parity(e, 33, 6) != e[39] ||
        odd_parity(e, 40, 11) != e[51])
        return 0;
    unsigned sec = bits_lsb(e, 2, 6);
    unsigned minute = bits_lsb(e, 9, 6);
    unsigned hour = bits_lsb(e, 16, 5);
    unsigned day = bits_lsb(e, 22, 5);
    unsigned month = bits_lsb(e, 28, 4);
    unsigned yy = bits_lsb(e, 33, 6);
    unsigned year = 2000u + yy;
    if (sec > 59u || minute > 59u || hour > 23u ||
        month < 1u || month > 12u || yy > 99u ||
        day < 1u || day > (unsigned)days_in_month(year, month))
        return 0;
    out->is_bpm = 1;
    out->year = year;
    out->month = month;
    out->day = day;
    out->hour = hour;
    out->minute = minute;
    out->second = sec;
    return 1;
}

static int minute_frame_ok(const uint8_t *e)
{
    if (odd_parity(e, 32, 4) != e[36] ||
        odd_parity(e, 37, 6) != e[43] ||
        odd_parity(e, 44, 1) != e[45])
        return 0;
    return bits_lsb(e, 32, 4) <= 9u;
}

static void decode_frame(bpm_coded_t *d, int32_t peak)
{
    float top2 = env_at(d, peak);
    for (int32_t k = -2; k <= 2; ++k) {
        float v = env_at(d, peak + k);
        if (v > top2)
            top2 = v;
    }
    if (top2 < 256.0f) {
        d->frames_rejected++;
        if (++d->bad_run >= 6u) {
            d->locked = 0;
            d->profile_secs = 0;
            d->have_prev = 0;
            d->confirm_valid = 0;
            d->bad_run = 0;
        }
        return;
    }

    uint8_t e[52];
    float threshold = top2 * 0.16f;
    for (unsigned k = 0; k < 52u; ++k) {
        int32_t at = peak + (int32_t)(10u * k);
        float v = env_at(d, at - 1);
        float x = env_at(d, at);
        if (x > v) v = x;
        x = env_at(d, at + 1);
        if (x > v) v = x;
        e[k] = v > threshold ? 1u : 0u;
    }

    /* Second 0 of a minute carries a 300 ms tone plus the minute frame. */
    unsigned ones30 = 0;
    for (unsigned k = 0; k < 30u; ++k)
        ones30 += e[k];
    if (ones30 >= 28u) {
        if (minute_frame_ok(e) && d->have_prev &&
            (uint32_t)(peak - (int32_t)d->prev_peak) == 1000u &&
            d->prev_time.second == 59u) {
            add_one_second(&d->prev_time);
            d->prev_peak = (uint32_t)peak;
        } else {
            d->have_prev = 0;
            d->confirm_valid = 0;
        }
        return;
    }

    bpm_time_t t;
    if (!decode_second_frame(e, &t)) {
        d->frames_bad++;
        d->have_prev = 0;
        d->confirm_valid = 0;
        if (++d->bad_run >= 6u) {
            d->locked = 0;
            d->profile_secs = 0;
            d->bad_run = 0;
        }
        return;
    }

    d->frames_good++;
    d->bad_run = 0;
    d->last_good_n = d->n1k;
    d->frame_ready = 1;
    d->frame = t;

    if (d->have_prev &&
        (uint32_t)(peak - (int32_t)d->prev_peak) == 1000u &&
        next_second_is(&d->prev_time, &t)) {
        d->confirm_valid = 1;
        d->confirm_time = t;
        d->confirm_boundary = (uint32_t)peak + 1000u;
    } else {
        d->confirm_valid = 0;
    }
    d->have_prev = 1;
    d->prev_time = t;
    d->prev_peak = (uint32_t)peak;
}

void bpm_coded_reset(bpm_coded_t *d)
{
    zero_bytes(d, (unsigned)sizeof(*d));
}

void bpm_coded_init(bpm_coded_t *d)
{
    bpm_coded_reset(d);
}

void bpm_coded_feed(bpm_coded_t *d, const int16_t *samples, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        float x = (float)samples[i];
        float c = cos12[d->nco];
        float s = sin12[d->nco];
        if (++d->nco >= 12u)
            d->nco = 0;
        float ri = x * c;
        float rq = -x * s;
        uint32_t bp = d->box_pos;
        d->sum_i += ri - d->box_i[bp];
        d->sum_q += rq - d->box_q[bp];
        d->box_i[bp] = ri;
        d->box_q[bp] = rq;
        if (++bp >= BOX_LEN)
            bp = 0;
        d->box_pos = bp;
        if (++d->decim < 12u)
            continue;
        d->decim = 0;

        const float norm = 1.0f / (float)(BOX_LEN * BOX_LEN);
        float e2 = (d->sum_i * d->sum_i + d->sum_q * d->sum_q) * norm;
        uint32_t n = d->n1k;
        d->env2[n & (ENV_RING - 1u)] = e2;
        uint32_t p = n % PROFILE;
        d->profile[p] += 0.15f * (e2 - d->profile[p]);
        d->n1k = n + 1u;

        if (d->n1k % 1000u == 0u) {
            /* Keep the recursive boxcar sums from drifting. */
            float si = 0.0f, sq = 0.0f;
            for (unsigned k = 0; k < BOX_LEN; ++k) {
                si += d->box_i[k];
                sq += d->box_q[k];
            }
            d->sum_i = si;
            d->sum_q = sq;
            d->profile_secs++;
            if (!d->locked && d->profile_secs >= 2u) {
                uint32_t phase;
                if (find_sync_phase(d, &phase)) {
                    d->locked = 1;
                    d->phase = phase;
                    d->bad_run = 0;
                    d->have_prev = 0;
                    d->confirm_valid = 0;
                    uint32_t age = (n + PROFILE - phase) % PROFILE;
                    int32_t peak;
                    if (age >= FRAME_DONE_MS)
                        peak = (int32_t)n - (int32_t)age;
                    else
                        peak = (int32_t)n - (int32_t)age - 1000;
                    if (peak >= 0)
                        decode_frame(d, peak);
                    continue;
                }
            }
        }

        if (d->locked) {
            uint32_t k = (n + PROFILE - d->phase) % PROFILE;
            if (k == FRAME_DONE_MS) {
                decode_frame(d, (int32_t)n - (int32_t)FRAME_DONE_MS);
            } else if (k == 0u && d->confirm_valid &&
                       n == d->confirm_boundary) {
                d->apply_time = d->confirm_time;
                add_one_second(&d->apply_time);
                d->apply_ready = 1;
                d->confirm_valid = 0;
            }
        }
    }
}

int bpm_coded_take_frame(bpm_coded_t *d, bpm_time_t *out)
{
    if (!d->frame_ready)
        return 0;
    d->frame_ready = 0;
    if (out)
        *out = d->frame;
    return 1;
}

int bpm_coded_take_apply(bpm_coded_t *d, bpm_time_t *out)
{
    if (!d->apply_ready)
        return 0;
    d->apply_ready = 0;
    if (out)
        *out = d->apply_time;
    return 1;
}

int bpm_coded_locked(const bpm_coded_t *d)
{
    return d->locked;
}

unsigned bpm_coded_stage(const bpm_coded_t *d)
{
    if (!d->locked)
        return 0;
    if (d->confirm_valid)
        return 3;
    if (d->have_prev)
        return 2;
    return 1;
}

unsigned bpm_coded_phase_ms(const bpm_coded_t *d)
{
    return d->locked ? d->phase : 0u;
}

uint32_t bpm_coded_frames_good(const bpm_coded_t *d)
{
    return d->frames_good;
}

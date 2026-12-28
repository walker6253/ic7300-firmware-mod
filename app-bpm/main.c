/* BPM / WWV time calibration for IC-7300 v1.43.
 *
 * Independent SD-card app (BPM.BIN).  It occupies the lower panel, listens to
 * the station's 100/125 Hz time-code subcarrier in the AM-demodulated receiver
 * audio, converts the decoded UTC time to the configured local timezone, and
 * writes that local time through the stock 1.43 RTC path.  Frequency/mode
 * changes are sent through the stock CI-V dispatcher only.
 */
#include <stdbool.h>
#include <stdint.h>

#include "hb/app.h"
#include "hb/audio.h"
#include "hb/firmware.h"
#include "hb/gfx.h"
#include "hb/input.h"

#include "bpm_decode.h"
#include "bpm_coded.h"
#include "bpm_cn_assets.h"
#include "../app/font705.h"

#define TITLE_TOP     149
#define RAIL_X        374
#define RAIL_W        102
#define CONTENT_RIGHT 368
#define KEY_H         32
#define TZ_ROW_Y      236
#define TZ_KEY_Y      238
#define TZ_KEY_W      36
#define TZ_KEY_H      24
#define TZ_MINUS_X    222
#define TZ_VALUE_CX   284
#define TZ_PLUS_X     310

/* IC-7300 1.43 selected-VFO state. */
#define FW_VFO_STATE_BASE  0x203deaacu
#define FW_VFO_SELECT_ADDR 0x203902d6u

static const hb_color col_bg      = HB_RGB(5, 7, 9);
static const hb_color col_title   = HB_RGB(41, 40, 41);
static const hb_color col_border  = HB_RGB(74, 73, 74);
static const hb_color col_panel   = HB_RGB(17, 21, 25);
static const hb_color col_white   = HB_RGB(245, 248, 250);
static const hb_color col_dim     = HB_RGB(150, 160, 170);
static const hb_color col_green   = HB_RGB(76, 220, 128);
static const hb_color col_amber   = HB_RGB(255, 188, 63);
static const hb_color col_red     = HB_RGB(240, 72, 72);

typedef struct {
    const char *label_en;
    const char *label_zh;
    uint32_t hz;
    uint8_t is_bpm;
} station_t;

static const station_t stations[] = {
    { "CHINA BPM 5M",  "中国 BPM 5M",  5000000u, 1 },
    { "CHINA BPM 10M", "中国 BPM 10M", 10000000u, 1 },
    { "CHINA BPM 15M", "中国 BPM 15M", 15000000u, 1 },
    { "CHINA BPM 2.5M", "中国 BPM 2.5M", 2500000u, 1 },
    { "USA WWV 5M",    "美国 WWV 5M",  5000000u, 0 },
    { "USA WWV 10M",   "美国 WWV 10M", 10000000u, 0 },
    { "USA WWV 15M",   "美国 WWV 15M", 15000000u, 0 },
    { "USA WWV 20M",   "美国 WWV 20M", 20000000u, 0 },
};

enum {
    REGION_CN = 0,
    REGION_US = 1,
    REGION_COUNT = 2
};

static const unsigned bands_per_region[REGION_COUNT] = { 4u, 4u };

static bpm_decoder_t g_decoder;
static bpm_tick_t g_tick;
static bpm_coded_t g_bpmc;
enum { PAGE_MAIN, PAGE_SETTINGS };
static int g_page = PAGE_MAIN;
static int g_lang_zh = 1;
enum { TZ_MIN = -12 * 60, TZ_MAX = 14 * 60, TZ_STEP = 30 };
static int g_tz_minutes = 8 * 60;
static int g_region = REGION_CN;
static unsigned g_band_index[REGION_COUNT];
static int g_calibrating;
static int g_cal_result;
static int g_tune_fail;
static uint32_t g_cal_ok_until;
static uint32_t g_cal_fail_until;
static uint32_t g_cal_started_ms;
static uint32_t g_tune_retry_at;
static bpm_time_t g_last_time;
static bpm_time_t g_mark_base;
static int g_mark_base_valid;
static int g_have_rx_time;
static int g_rx_source;
static uint32_t g_rx_anchor_ms;
static uint8_t g_rtc_last_sec;
static int g_rtc_sec_seen;
static uint32_t g_rtc_sec_change_ms;

static int g_have_original;
static uint32_t g_original_freq;
static uint8_t g_original_mode;
static uint8_t g_original_data;
static int g_restored;
static uint32_t g_apply_count;

static const station_t *current_station(void)
{
    unsigned base = g_region == REGION_US ? 4u : 0u;
    unsigned idx = base + g_band_index[g_region];
    if (idx >= (unsigned)(sizeof(stations) / sizeof(stations[0])))
        idx = 0u;
    return &stations[idx];
}

static const Font705Glyph *font_of(int size)
{
    switch (size) {
    case 10: return font705_10;
    case 11: return font705_11;
    case 12: return font705_12;
    case 14: return font705_14;
    case 15: return font705_15;
    default: return font705_17;
    }
}

static int glyph_advance(const Font705Glyph *g, char ch)
{
    if ((unsigned char)ch < FONT705_FIRST || (unsigned char)ch > FONT705_LAST)
        ch = '?';
    return g[(unsigned char)ch - FONT705_FIRST].adv;
}

static inline uint16_t blend565(uint16_t dst, uint16_t src, unsigned a)
{
    unsigned sr = (src >> 11) & 31, sg = (src >> 5) & 63, sb = src & 31;
    unsigned dr = (dst >> 11) & 31, dg = (dst >> 5) & 63, db = dst & 31;
    unsigned r = (sr * a + dr * (255 - a)) / 255;
    unsigned g = (sg * a + dg * (255 - a)) / 255;
    unsigned b = (sb * a + db * (255 - a)) / 255;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static unsigned utf8_next(const char **ps)
{
    const unsigned char *s = (const unsigned char *)*ps;
    unsigned cp;
    if (s[0] < 0x80) {
        cp = s[0];
        *ps += 1;
    } else if ((s[0] & 0xe0u) == 0xc0u && s[1]) {
        cp = ((unsigned)(s[0] & 0x1fu) << 6) | (unsigned)(s[1] & 0x3fu);
        *ps += 2;
    } else if ((s[0] & 0xf0u) == 0xe0u && s[1] && s[2]) {
        cp = ((unsigned)(s[0] & 0x0fu) << 12) |
             ((unsigned)(s[1] & 0x3fu) << 6) | (unsigned)(s[2] & 0x3fu);
        *ps += 3;
    } else {
        cp = '?';
        *ps += 1;
    }
    return cp;
}

static int cn_glyph_index(unsigned cp)
{
    int lo = 0, hi = (int)bpm_cn_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        unsigned at = bpm_cn_glyphs[mid].cp;
        if (at == cp)
            return mid;
        if (at < cp)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return -1;
}

static void draw_cn_glyph(hb_canvas *c, int x, int y, int index,
                          hb_color color)
{
    if (index < 0 || index >= (int)bpm_cn_count)
        return;
    const uint8_t *px = bpm_cn_masks + (unsigned)index * 120u;
    for (int row = 0; row < 15; row++) {
        int yy = y + row;
        if (yy < 0 || yy >= c->h)
            continue;
        hb_color *dst = c->pixels + yy * c->stride;
        for (int half = 0; half < 8; half++) {
            unsigned byte = px[row * 8 + half];
            for (int which = 0; which < 2; which++) {
                unsigned a = (byte >> (4 * which)) & 15u;
                int xx = x + half * 2 + which;
                if (a && xx >= 0 && xx < c->w)
                    dst[xx] = blend565(dst[xx], color, a * 17u);
            }
        }
    }
}

static int mixed_text_width(const char *s, int size)
{
    const Font705Glyph *g = font_of(size);
    int total = 0;
    while (*s) {
        unsigned cp = utf8_next(&s);
        if (cp < 128u)
            total += glyph_advance(g, (char)cp);
        else
            total += 16 << 6;
    }
    return total;
}

static void draw_text(hb_canvas *c, int x, int baseline, const char *s,
                      int size, hb_color color, int centred)
{
    const Font705Glyph *g = font_of(size);
    int total = mixed_text_width(s, size);
    int pen = (centred ? x - ((total + 32) >> 6) / 2 : x) << 6;
    while (*s) {
        unsigned cp = utf8_next(&s);
        if (cp < 128u) {
            unsigned char ch = (unsigned char)cp;
            if (ch < FONT705_FIRST || ch > FONT705_LAST)
                ch = '?';
            const Font705Glyph *gl = &g[ch - FONT705_FIRST];
            int gx = (pen >> 6) + gl->xoff;
            int gy = baseline + gl->yoff;
            if (gl->w && gl->h) {
                const uint8_t *px = font705_blob + gl->at;
                for (int row = 0; row < gl->h; row++) {
                    int y = gy + row;
                    if ((unsigned)y >= (unsigned)c->h)
                        continue;
                    hb_color *dst = c->pixels + y * c->stride;
                    for (int col = 0; col < gl->w; col++) {
                        unsigned a = px[row * gl->w + col];
                        int xx = gx + col;
                        if (!a || (unsigned)xx >= (unsigned)c->w)
                            continue;
                        dst[xx] = blend565(dst[xx], color, a);
                    }
                }
            }
            pen += gl->adv;
        } else {
            draw_cn_glyph(c, pen >> 6, baseline - 12, cn_glyph_index(cp),
                          color);
            pen += 16 << 6;
        }
    }
}

static char *put_2(char *p, unsigned v)
{
    p[0] = (char)('0' + (v / 10u) % 10u);
    p[1] = (char)('0' + v % 10u);
    return p + 2;
}

static char *put_4(char *p, unsigned v)
{
    p[0] = (char)('0' + (v / 1000u) % 10u);
    p[1] = (char)('0' + (v / 100u) % 10u);
    p[2] = (char)('0' + (v / 10u) % 10u);
    p[3] = (char)('0' + v % 10u);
    return p + 4;
}

static char *put_uint(char *p, unsigned v)
{
    char tmp[10];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v && n < (int)sizeof(tmp));
    while (n)
        *p++ = tmp[--n];
    return p;
}

static char *put_str(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    return p;
}

static void draw_key(hb_canvas *c, int x, int y, int w, int h,
                     hb_color fill, hb_color edge)
{
    hb_fill_rect(c, x, y, w, h, fill);
    hb_fill_rect(c, x, y, w, 1, edge);
    hb_fill_rect(c, x, y + h - 1, w, 1, edge);
    hb_fill_rect(c, x, y, 1, h, edge);
    hb_fill_rect(c, x + w - 1, y, 1, h, edge);
}

static unsigned selected_vfo(void)
{
    return (*(volatile uint8_t *)FW_VFO_SELECT_ADDR >> 7) & 1u;
}

static uint32_t current_frequency(void)
{
    const volatile uint8_t *p =
        (const volatile uint8_t *)(FW_VFO_STATE_BASE + selected_vfo() * 8u + 4u);
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void current_mode(uint8_t *mode, uint8_t *data)
{
    const volatile uint8_t *p =
        (const volatile uint8_t *)(FW_VFO_STATE_BASE + 8u + selected_vfo() * 8u);
    *mode = p[0];
    *data = p[1] & 1u;
}

static void capture_original(void)
{
    if (g_have_original)
        return;
    g_original_freq = current_frequency();
    current_mode(&g_original_mode, &g_original_data);
    g_have_original = 1;
    g_restored = 0;
}

static int civ_ready(void)
{
    volatile uint8_t *rx = FW_CIV_RXBUF;
    volatile uint8_t *drv = FW_CIV_DRIVER;
    return rx[0] == 0 && rx[0xca] == 0 && (drv[0] & 0x78u) == 0 && drv[2] == 0;
}

/* Feed one command body (command byte + data bytes) through the stock 1.43
 * CI-V RX parser and dispatcher.  This changes only live radio state. */
static int civ_send(const uint8_t *body, unsigned len)
{
    if (!len || len > 20)
        return 0;
    for (unsigned tries = 0; tries < 100u; ++tries) {
        if (civ_ready())
            break;
        if (tries + 1u == 100u)
            return 0;
        hb_yield();
    }

    uint8_t frame[24];
    frame[0] = 0xfe;
    frame[1] = 0xfe;
    frame[2] = FW_CIV_OWN_ADDRESS;
    frame[3] = 0xe0;
    for (unsigned i = 0; i < len; ++i)
        frame[4 + i] = body[i];
    frame[4 + len] = 0xfd;
    unsigned total = len + 5u;

    __asm__ volatile("cpsid i" ::: "memory");
    fw_civ_frame_rx_byte(0xfe, 1);
    for (unsigned i = 0; i < total; ++i)
        fw_civ_frame_rx_byte(frame[i], 0);
    __asm__ volatile("cpsie i" ::: "memory");
    fw_civ_dispatch_pending();
    FW_CIV_RXBUF[0xca] = 0;          /* suppress the synthetic OK reply */
    return 1;
}

static uint8_t bcd_pair(unsigned v)
{
    return (uint8_t)(((v / 10u) % 10u) << 4 | (v % 10u));
}

static int civ_set_frequency(uint32_t hz)
{
    uint8_t cmd[6] = {
        0x05,
        bcd_pair(hz % 100u),
        bcd_pair((hz / 100u) % 100u),
        bcd_pair((hz / 10000u) % 100u),
        bcd_pair((hz / 1000000u) % 100u),
        bcd_pair((hz / 100000000u) % 100u),
    };
    return civ_send(cmd, sizeof(cmd));
}

static int civ_set_mode(uint8_t mode, uint8_t filter)
{
    uint8_t cmd[3] = { 0x06, mode, filter };
    return civ_send(cmd, sizeof(cmd));
}

static int civ_set_data(int on)
{
    uint8_t cmd[4] = { 0x1a, 0x06, (uint8_t)(on ? 1 : 0),
                       (uint8_t)(on ? 1 : 0) };
    return civ_send(cmd, sizeof(cmd));
}

static int selected_matches(void)
{
    const station_t *s = current_station();
    uint8_t mode, data;
    current_mode(&mode, &data);
    uint32_t f = current_frequency();
    uint32_t diff = f > s->hz ? f - s->hz : s->hz - f;
    (void)data;
    return diff <= 100u && (mode & 0xf0u) == 0x60u;
}

static void tune_selected(void)
{
    const station_t *s = current_station();
    capture_original();
    g_restored = 0;
    g_have_rx_time = 0;
    int ok = civ_set_frequency(s->hz);
    hb_yield();
    ok = civ_set_mode(0x02, 0x01) && ok;      /* AM, filter 1 */
    hb_yield();
    hb_yield();
    g_tune_fail = !(ok && selected_matches());
    if (g_tune_fail)
        g_tune_retry_at = hb_millis() + 250u;
}

static void restore_original(void)
{
    if (!g_have_original || g_restored)
        return;
    int ok = civ_set_frequency(g_original_freq);
    hb_yield();
    uint8_t mode_code = 0;
    uint8_t filter = 1;
    switch (g_original_mode & 0xf0u) {
    case 0x00: mode_code = 0; break;          /* LSB */
    case 0x10:
        mode_code = 1;                        /* USB */
        filter = (g_original_mode & 0x0fu) == 1u ? 2 : 1;
        break;
    case 0x20: mode_code = 3; break;          /* CW */
    case 0x30: mode_code = 7; break;          /* CW-R */
    case 0x40: mode_code = 4; break;          /* RTTY */
    case 0x50: mode_code = 8; break;          /* RTTY-R */
    case 0x60: mode_code = 2; break;          /* AM */
    case 0x70: mode_code = 5; break;          /* FM */
    default: mode_code = 1; break;
    }
    ok = civ_set_mode(mode_code, filter) && ok;
    hb_yield();
    if (g_original_data) {
        ok = civ_set_data(1) && ok;
        hb_yield();
    }
    if (ok)
        g_restored = 1;
    g_tune_fail = !ok;
}

static const char *tr(const char *en, const char *zh)
{
    return g_lang_zh ? zh : en;
}

static unsigned days_in_month_local(unsigned year, unsigned month)
{
    static const uint8_t days[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    if (month < 1u || month > 12u)
        return 30u;
    if (month == 2u && (year % 4u) == 0u)
        return 29u;
    return days[month - 1u];
}

static void add_time_seconds(bpm_time_t *t, uint32_t seconds)
{
    uint32_t sec = t->second + seconds;
    t->second = sec % 60u;
    uint32_t min = t->minute + sec / 60u;
    t->minute = min % 60u;
    uint32_t hour = t->hour + min / 60u;
    t->hour = hour % 24u;
    uint32_t days = hour / 24u;
    while (days--) {
        t->day++;
        if (t->day > days_in_month_local(t->year, t->month)) {
            t->day = 1;
            t->month++;
            if (t->month > 12u) {
                t->month = 1;
                t->year++;
            }
        }
    }
}

static void add_time_minutes(bpm_time_t *t, int minutes)
{
    while (minutes > 0) {
        minutes--;
        t->minute++;
        if (t->minute < 60u)
            continue;
        t->minute = 0;
        t->hour++;
        if (t->hour < 24u)
            continue;
        t->hour = 0;
        t->day++;
        if (t->day > days_in_month_local(t->year, t->month)) {
            t->day = 1;
            t->month++;
            if (t->month > 12u) {
                t->month = 1;
                t->year++;
            }
        }
    }
    while (minutes < 0) {
        minutes++;
        if (t->minute > 0u) {
            t->minute--;
            continue;
        }
        t->minute = 59u;
        if (t->hour > 0u) {
            t->hour--;
            continue;
        }
        t->hour = 23u;
        if (t->day > 1u) {
            t->day--;
            continue;
        }
        if (t->month > 1u) {
            t->month--;
        } else {
            t->month = 12u;
            if (t->year > 2000u)
                t->year--;
        }
        t->day = days_in_month_local(t->year, t->month);
    }
}

static void adjust_timezone(int delta_minutes)
{
    int next = g_tz_minutes + delta_minutes;
    if (next < TZ_MIN)
        next = TZ_MIN;
    if (next > TZ_MAX)
        next = TZ_MAX;
    g_tz_minutes = next;
}

static void format_timezone(char *out, int minutes)
{
    char *p = out;
    if (minutes < 0) {
        *p++ = '-';
        minutes = -minutes;
    } else {
        *p++ = '+';
    }
    p = put_2(p, (unsigned)minutes / 60u);
    *p++ = ':';
    p = put_2(p, (unsigned)minutes % 60u);
    *p = 0;
}

static int rtc_snapshot_time(bpm_time_t *t)
{
    uint8_t raw[7];
    fw_rtc_snapshot(raw);
    if (raw[1] < 1 || raw[1] > 12 || raw[2] < 1 || raw[2] > 31 ||
        raw[4] >= 24 || raw[5] >= 60 || raw[6] >= 60)
        return 0;
    t->is_bpm = 1;
    t->year = 2000u + raw[0];
    t->month = raw[1];
    t->day = raw[2];
    t->hour = raw[4];
    t->minute = raw[5];
    t->second = raw[6];
    return 1;
}

static void resolve_coded_year(bpm_time_t *t)
{
    bpm_time_t rtc;
    if (!rtc_snapshot_time(&rtc))
        return;
    while (t->year + 50u < rtc.year)
        t->year += 100u;
    while (t->year > rtc.year + 50u)
        t->year -= 100u;
}

static void rtc_poll_second(uint32_t now)
{
    bpm_time_t t;
    if (!rtc_snapshot_time(&t))
        return;
    if (!g_rtc_sec_seen || t.second != g_rtc_last_sec) {
        g_rtc_sec_seen = 1;
        g_rtc_last_sec = (uint8_t)t.second;
        g_rtc_sec_change_ms = now;
    }
}

static void capture_mark_minute_base(void)
{
    bpm_time_t t;
    if (!rtc_snapshot_time(&t)) {
        g_mark_base_valid = 0;
        return;
    }
    if (t.second >= 30u)
        add_time_minutes(&t, 1);
    t.second = 0;
    g_mark_base = t;
    g_mark_base_valid = 1;
}

static int mark_time_now(unsigned seconds_after_minute, bpm_time_t *out)
{
    if (!g_mark_base_valid)
        return 0;
    *out = g_mark_base;
    add_time_seconds(out, seconds_after_minute);
    return 1;
}

static int fast_tick_time(uint32_t now, bpm_time_t *out)
{
    rtc_poll_second(now);
    if (!rtc_snapshot_time(out))
        return 0;
    if (!g_rtc_sec_seen)
        return 0;
    /* Snap the RTC to the nearest second at the BPM pulse.  The RTC's
     * date/hour/minute stay as set by the operator; the 1 kHz pulse only
     * resolves the second boundary. */
    if ((uint32_t)(now - g_rtc_sec_change_ms) >= 500u) {
        out->second++;
        if (out->second >= 60u) {
            out->second = 0;
            add_time_minutes(out, 1);
        }
    }
    return 1;
}

static void latch_received_time(const bpm_time_t *t, uint32_t now,
                                int source)
{
    g_last_time = *t;
    g_rx_anchor_ms = now;
    g_have_rx_time = 1;
    g_rx_source = source;
}

static int received_now(bpm_time_t *out)
{
    if (!g_have_rx_time)
        return 0;
    *out = g_last_time;
    uint32_t elapsed = (uint32_t)(hb_millis() - g_rx_anchor_ms) / 1000u;
    add_time_seconds(out, elapsed);
    return 1;
}

static unsigned sunday1_weekday(unsigned year, unsigned month, unsigned day)
{
    static const uint8_t t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (month < 3u)
        year--;
    return (year + year / 4u - year / 100u + year / 400u +
            t[month - 1u] + day) % 7u + 1u;
}

static void apply_received_time(const bpm_time_t *t)
{
    /* The radio's RTC is the operator's local clock.  Received BPM time is
     * canonical UTC, so add the configured timezone exactly once here. */
    bpm_time_t local = *t;
    add_time_minutes(&local, g_tz_minutes);
    uint8_t bcd[7];
    bcd[0] = bcd_pair(local.year % 100u);
    bcd[1] = bcd_pair(local.month);
    bcd[2] = bcd_pair(local.day);
    bcd[3] = (uint8_t)sunday1_weekday(local.year, local.month, local.day);
    bcd[4] = bcd_pair(local.hour);
    bcd[5] = bcd_pair(local.minute);
    bcd[6] = bcd_pair(local.second);
    fw_rtc_set_bcd(bcd, 0);
    g_last_time = *t;
    g_apply_count++;
}

static void reload_station(void)
{
    const station_t *s = current_station();
    bpm_decoder_reset_stream(&g_decoder, s->is_bpm);
    bpm_tick_reset(&g_tick);
    bpm_coded_reset(&g_bpmc);
    g_mark_base_valid = 0;
    g_rx_source = 0;
    g_rtc_sec_seen = 0;
    g_calibrating = 0;
    g_cal_result = 0;
    g_cal_ok_until = 0;
    g_cal_fail_until = 0;
    g_cal_started_ms = 0;
    g_restored = 0;
    g_have_rx_time = 0;
    tune_selected();
}

static void begin_calibration(void)
{
    uint32_t now = hb_millis();
    bpm_time_t ignored;
    if (bpm_decoder_take(&g_decoder, &ignored)) {
        latch_received_time(&ignored, now, 3);
    }
    if (!selected_matches()) {
        tune_selected();
        g_have_rx_time = 0;
        g_rx_source = 0;
    }
    if (g_calibrating)
        return;
    /* A complete date/time frame is authoritative and can be applied at once.
     * A previous 1 kHz tick lock is not sufficient for a fresh calibration:
     * always measure three new pulses so drift is actually corrected. */
    if (g_have_rx_time && g_rx_source == 3 &&
        (uint32_t)(now - g_rx_anchor_ms) <= 300000u) {
        bpm_time_t now_time;
        if (received_now(&now_time)) {
            apply_received_time(&now_time);
            g_calibrating = 0;
            g_cal_result = 2;
            g_cal_ok_until = now + 8000u;
            return;
        }
    }
    if (current_station()->is_bpm) {
        bpm_tick_reset(&g_tick);
        g_rtc_sec_seen = 0;
        g_rx_source = 0;
    }
    g_calibrating = 1;
    g_cal_result = 0;
    g_cal_ok_until = 0;
    g_cal_fail_until = 0;
    g_cal_started_ms = now;
}

static char *put_datetime(char *p, const bpm_time_t *t)
{
    p = put_4(p, t->year);
    *p++ = '-';
    p = put_2(p, t->month);
    *p++ = '-';
    p = put_2(p, t->day);
    *p++ = ' ';
    p = put_2(p, t->hour);
    *p++ = ':';
    p = put_2(p, t->minute);
    *p++ = ':';
    p = put_2(p, t->second);
    return p;
}

static void format_rtc_line(char *out)
{
    char *p = put_str(out, tr("LOCAL ", "本地时间 "));
    uint8_t t[7];
    fw_rtc_snapshot(t);
    if (t[1] < 1 || t[1] > 12 || t[2] < 1 || t[2] > 31 ||
        t[4] >= 24 || t[5] >= 60 || t[6] >= 60) {
        p = put_str(p, "--");
        *p = 0;
        return;
    }
    bpm_time_t now;
    now.year = 2000u + t[0];
    now.month = t[1];
    now.day = t[2];
    now.hour = t[4];
    now.minute = t[5];
    now.second = t[6];
    p = put_datetime(p, &now);
    *p = 0;
}

static void format_rx_line(char *out)
{
    char *p = put_str(out, tr("RX ", "接收时间 "));
    bpm_time_t now;
    if (!received_now(&now)) {
        p = put_str(p, "--");
        *p = 0;
        return;
    }
    add_time_minutes(&now, g_tz_minutes);
    p = put_datetime(p, &now);
    *p = 0;
}

static void format_status(char *out, uint32_t now)
{
    char *p = out;
    if (g_tune_fail) {
        p = put_str(p, tr("TUNE FAILED", "调谐失败"));
        *p = 0;
        return;
    }
    if (g_calibrating) {
        if (current_station()->is_bpm) {
            unsigned stage = bpm_coded_stage(&g_bpmc);
            if (stage > 0u) {
                p = put_str(p, tr("CAL BPMC ", "校准 时码 "));
                p = put_uint(p, stage);
                p = put_str(p, "/3");
            } else {
                stage = bpm_tick_stage(&g_tick);
                if (stage > 0u) {
                    p = put_str(p, tr("CAL 1kPPS ", "校准 时号 "));
                    p = put_uint(p, stage);
                    p = put_str(p, "/3");
                } else {
                    p = put_str(p, tr("SEARCHING SIGNAL", "搜索信号"));
                }
            }
        } else if (bpm_decoder_locked(&g_decoder)) {
            p = put_str(p, tr("CAL ", "校准 "));
            p = put_uint(p, bpm_decoder_segment(&g_decoder));
            p = put_str(p, "/59 Q ");
            p = put_uint(p, bpm_decoder_quality(&g_decoder));
            *p++ = '%';
        } else {
            p = put_str(p, tr("SEARCHING SIGNAL", "搜索信号"));
        }
        *p = 0;
        return;
    }
    if (g_cal_result == 3 && (int32_t)(g_cal_fail_until - now) > 0) {
        p = put_str(p, tr("CAL FAILED", "校准失败"));
        *p = 0;
        return;
    }
    if (g_cal_result == 2 && (int32_t)(g_cal_ok_until - now) > 0) {
        bpm_time_t local = g_last_time;
        add_time_minutes(&local, g_tz_minutes);
        p = put_str(p, tr("SYNCED ", "校准完成 "));
        p = put_2(p, local.hour);
        *p++ = ':';
        p = put_2(p, local.minute);
        *p++ = ':';
        p = put_2(p, local.second);
        *p = 0;
        return;
    }
    if (current_station()->is_bpm) {
        if (bpm_coded_locked(&g_bpmc))
            p = put_str(p, tr("BPMC LOCK", "时码锁定"));
        else if (bpm_tick_locked(&g_tick))
            p = put_str(p, tr("1kPPS LOCK", "时号锁定"));
        else
            p = put_str(p, tr("WAIT SIGNAL", "等待信号"));
        *p = 0;
    } else if (bpm_decoder_locked(&g_decoder)) {
        p = put_str(p, tr("LOCK ", "锁定 "));
        p = put_uint(p, bpm_decoder_segment(&g_decoder));
        p = put_str(p, "/59 Q ");
        p = put_uint(p, bpm_decoder_quality(&g_decoder));
        *p++ = '%';
        *p = 0;
    } else {
        p = put_str(p, tr("WAIT SIGNAL", "等待信号"));
        *p = 0;
    }
}

static void draw_right_label(hb_canvas *c, int x_right, int baseline,
                             const char *s, int size, hb_color color)
{
    int w = (mixed_text_width(s, size) + 32) >> 6;
    draw_text(c, x_right - w, baseline, s, size, color, 0);
}

static void draw_rail_key(hb_canvas *c, int y, int h,
                          const char *en, const char *zh,
                          hb_color fill, hb_color text)
{
    draw_key(c, RAIL_X, y, RAIL_W, h, fill, col_border);
    int size = g_lang_zh && h >= 28 ? 14 : 11;
    int baseline = y + h / 2 + 5;
    draw_text(c, RAIL_X + RAIL_W / 2, baseline, tr(en, zh), size, text, 1);
}

static void draw_main_page(hb_canvas *c)
{
    draw_text(c, 240, TITLE_TOP + 14,
              tr("BPM TIME SYNC", "BPM 授时"), 14, col_white, 1);

    const station_t *s = current_station();
    draw_key(c, 4, 170, 364, 27, col_panel, col_border);
    draw_text(c, 20, 188, "<", 14, col_green, 1);
    draw_text(c, 352, 188, ">", 14, col_green, 1);
    draw_text(c, 186, 188, g_lang_zh ? s->label_zh : s->label_en,
              12, col_white, 1);

    char rtc[48], rx[48];
    format_rtc_line(rtc);
    format_rx_line(rx);
    draw_text(c, 8, 214, rtc, 11, col_white, 0);
    draw_text(c, 8, 232, rx, 11, col_white, 0);

    uint32_t now = hb_millis();
    char status[64];
    format_status(status, now);
    int coded_lock = current_station()->is_bpm && bpm_coded_locked(&g_bpmc);
    int tick_lock = current_station()->is_bpm && bpm_tick_locked(&g_tick);
    int bcd_lock = !current_station()->is_bpm && bpm_decoder_locked(&g_decoder);
    hb_color sc = g_tune_fail ? col_red :
                  (g_cal_result == 3 &&
                   (int32_t)(g_cal_fail_until - now) > 0) ? col_red :
                  g_calibrating ? col_amber :
                  (g_cal_result == 2 || bcd_lock || tick_lock || coded_lock)
                      ? col_green : col_dim;
    draw_text(c, 8, 248, status, 11, sc, 0);

    unsigned quality = bpm_decoder_quality(&g_decoder);
    unsigned fill;
    if (g_calibrating && current_station()->is_bpm) {
        unsigned stage = bpm_coded_stage(&g_bpmc);
        if (!stage)
            stage = bpm_tick_stage(&g_tick);
        fill = (stage * 348u) / 3u;
    }
    else if (g_calibrating && bcd_lock)
        fill = (bpm_decoder_segment(&g_decoder) * 348u) / 59u;
    else if (current_station()->is_bpm)
        fill = (coded_lock || tick_lock) ? 348u : 0u;
    else
        fill = (quality * 348u) / 100u;
    if (fill > 348u)
        fill = 348u;
    hb_fill_rect(c, 8, 254, 348, 8, col_panel);
    hb_fill_rect(c, 8, 254, 348, 1, col_border);
    hb_fill_rect(c, 8, 261, 348, 1, col_border);
    hb_fill_rect(c, 8, 254, 1, 8, col_border);
    hb_fill_rect(c, 355, 254, 1, 8, col_border);
    if (fill)
        hb_fill_rect(c, 9, 255, (int)fill, 6, sc);

    hb_color cal_fill = g_calibrating ? col_amber : col_green;
    draw_rail_key(c, 170, 32,
                  g_calibrating ? "WAIT" : "CALIBRATE",
                  g_calibrating ? "校准中" : "校准",
                  cal_fill, HB_RGB(8, 12, 10));
    draw_rail_key(c, 204, 21, "RESTORE", "恢复", col_panel, col_white);
    draw_rail_key(c, 227, 21, "EXIT", "退出", col_panel, col_red);
    draw_rail_key(c, 250, 21, "MENU", "菜单", col_panel, col_white);
}

static void draw_settings_page(hb_canvas *c)
{
    draw_text(c, 240, TITLE_TOP + 14,
              tr("SETTINGS", "设置"), 14, col_white, 1);

    draw_key(c, 4, 170, 364, 28, col_panel, col_border);
    draw_text(c, 12, 188, tr("LANGUAGE", "语言"), 12, col_white, 0);
    draw_right_label(c, 360, 188, g_lang_zh ? "中文" : "EN", 12, col_green);

    draw_key(c, 4, 203, 364, 28, col_panel, col_border);
    draw_text(c, 12, 221, tr("REGION", "国家"), 12, col_white, 0);
    draw_right_label(c, 360, 221,
                     g_region == REGION_CN
                         ? tr("CHINA BPM", "中国 BPM")
                         : tr("USA WWV", "美国 WWV"),
                     12, col_green);

    draw_key(c, 4, TZ_ROW_Y, 364, 28, col_panel, col_border);
    draw_text(c, 12, 254, tr("TIMEZONE", "时区"), 12, col_white, 0);

    char tz[8];
    format_timezone(tz, g_tz_minutes);
    hb_color minus_color = g_tz_minutes > TZ_MIN ? col_green : col_dim;
    hb_color plus_color = g_tz_minutes < TZ_MAX ? col_green : col_dim;
    draw_key(c, TZ_MINUS_X, TZ_KEY_Y, TZ_KEY_W, TZ_KEY_H,
             col_panel, col_border);
    draw_text(c, TZ_MINUS_X + TZ_KEY_W / 2, 254, "-", 14,
              minus_color, 1);
    draw_text(c, TZ_VALUE_CX, 254, tz, 12, col_green, 1);
    draw_key(c, TZ_PLUS_X, TZ_KEY_Y, TZ_KEY_W, TZ_KEY_H,
             col_panel, col_border);
    draw_text(c, TZ_PLUS_X + TZ_KEY_W / 2, 254, "+", 14,
              plus_color, 1);

    draw_rail_key(c, 170, 28, "BACK", "返回", col_panel, col_white);
}

static void render(void)
{
    hb_canvas *c = hb_gfx_canvas();
    hb_clear(c, col_bg);
    hb_fill_rect(c, 0, TITLE_TOP, HB_SCREEN_W, 19, col_title);
    if (g_page == PAGE_SETTINGS)
        draw_settings_page(c);
    else
        draw_main_page(c);
    hb_gfx_present();
}

static int point_in(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void toggle_region(void)
{
    g_region = g_region == REGION_CN ? REGION_US : REGION_CN;
    reload_station();
}

static void cycle_band_step(int delta)
{
    int count = (int)bands_per_region[g_region];
    int next = (int)g_band_index[g_region] + delta;
    next %= count;
    if (next < 0)
        next += count;
    g_band_index[g_region] = (unsigned)next;
    reload_station();
}

static void handle_touch(int x, int y, int *exit_now)
{
    if (g_page == PAGE_SETTINGS) {
        if (point_in(x, y, 4, 170, 364, 28)) {
            g_lang_zh = !g_lang_zh;
            g_tz_minutes = g_lang_zh ? 8 * 60 : -5 * 60;
        } else if (point_in(x, y, 4, 203, 364, 28)) {
            toggle_region();
        } else if (point_in(x, y, TZ_MINUS_X, TZ_KEY_Y,
                            TZ_KEY_W, TZ_KEY_H)) {
            adjust_timezone(-TZ_STEP);
        } else if (point_in(x, y, TZ_PLUS_X, TZ_KEY_Y,
                            TZ_KEY_W, TZ_KEY_H)) {
            adjust_timezone(TZ_STEP);
        } else if (point_in(x, y, RAIL_X, 170, RAIL_W, 28)) {
            g_page = PAGE_MAIN;
        }
        return;
    }

    if (point_in(x, y, 4, 170, 38, 27)) {
        cycle_band_step(-1);
    } else if (point_in(x, y, 330, 170, 38, 27)) {
        cycle_band_step(1);
    } else if (point_in(x, y, RAIL_X, 170, RAIL_W, 32)) {
        if (!g_calibrating)
            begin_calibration();
    } else if (point_in(x, y, RAIL_X, 204, RAIL_W, 21)) {
        restore_original();
    } else if (point_in(x, y, RAIL_X, 227, RAIL_W, 21)) {
        *exit_now = 1;
    } else if (point_in(x, y, RAIL_X, 250, RAIL_W, 21)) {
        g_page = PAGE_SETTINGS;
    }
}

int main(void)
{
    if (!hb_gfx_open())
        return 0;
    if (!hb_audio_open()) {
        ui_message_box("RX audio unavailable");
        hb_gfx_close();
        return 0;
    }

    bpm_decoder_init(&g_decoder, current_station()->is_bpm);
    bpm_tick_init(&g_tick);
    bpm_coded_init(&g_bpmc);
    fw_operating_mode_change_dispatch(0);
    hb_gfx_set_top(TITLE_TOP);
    hb_input_set_grab(2);
    capture_original();
    tune_selected();

    hb_touch prev_touch = { 0 };
    bool exit_prev = false;
    bool visible = true;
    uint32_t last_draw = 0;

    for (;;) {
        if (hb_exit_requested())
            break;
        int16_t audio[256];
        int n = hb_audio_read(audio, 256);
        if (n > 0) {
            bpm_decoder_feed(&g_decoder, audio, (unsigned)n);
            if (current_station()->is_bpm) {
                bpm_tick_feed(&g_tick, audio, (unsigned)n);
                bpm_coded_feed(&g_bpmc, audio, (unsigned)n);
            }
        }

        uint32_t now = hb_millis();
        rtc_poll_second(now);
        if (current_station()->is_bpm) {
            bpm_time_t coded;
            while (bpm_coded_take_frame(&g_bpmc, &coded)) {
                resolve_coded_year(&coded);
                latch_received_time(&coded, now, 4);
            }
            while (bpm_coded_take_apply(&g_bpmc, &coded)) {
                resolve_coded_year(&coded);
                latch_received_time(&coded, now, 4);
                if (g_calibrating) {
                    apply_received_time(&coded);
                    g_calibrating = 0;
                    g_cal_result = 2;
                    g_cal_ok_until = now + 8000u;
                }
            }
        }
        if (bpm_tick_take_minute(&g_tick))
            capture_mark_minute_base();
        bpm_time_t decoded;
        if (bpm_decoder_take(&g_decoder, &decoded)) {
            latch_received_time(&decoded, now, 3);
            if (g_calibrating) {
                apply_received_time(&decoded);
                g_calibrating = 0;
                g_cal_result = 2;
                g_cal_ok_until = now + 8000u;
            }
        }
        unsigned mark_seconds;
        if (bpm_tick_take_sync(&g_tick, &mark_seconds)) {
            bpm_time_t mark_time;
            if (g_rx_source < 3 &&
                mark_time_now(mark_seconds, &mark_time)) {
                /* 1 kHz marks are anchored to the RTC's local clock.  Store
                 * them in the same UTC basis as decoded BPM frames so display
                 * and RTC application add the timezone only once. */
                add_time_minutes(&mark_time, -g_tz_minutes);
                latch_received_time(&mark_time, now, 2);
                if (g_calibrating) {
                    apply_received_time(&mark_time);
                    g_calibrating = 0;
                    g_cal_result = 2;
                    g_cal_ok_until = now + 8000u;
                }
            }
        }
        if (current_station()->is_bpm && bpm_tick_take_short(&g_tick) &&
            (g_calibrating || g_rx_source < 2) && bpm_tick_locked(&g_tick)) {
            bpm_time_t fast_time;
            if (fast_tick_time(now, &fast_time)) {
                add_time_minutes(&fast_time, -g_tz_minutes);
                latch_received_time(&fast_time, now, 1);
                if (g_calibrating) {
                    apply_received_time(&fast_time);
                    g_calibrating = 0;
                    g_cal_result = 2;
                    g_cal_ok_until = now + 8000u;
                }
            }
        }
        if (g_calibrating && current_station()->is_bpm &&
            (uint32_t)(now - g_cal_started_ms) >= 8000u) {
            g_calibrating = 0;
            g_cal_result = 3;
            g_cal_fail_until = now + 5000u;
            bpm_tick_reset(&g_tick);
            g_rtc_sec_seen = 0;
        }
        if (!selected_matches()) {
            bpm_tick_reset(&g_tick);
            bpm_coded_reset(&g_bpmc);
            g_mark_base_valid = 0;
            g_rx_source = 0;
            g_rtc_sec_seen = 0;
            g_have_rx_time = 0;
            if (g_calibrating) {
                g_calibrating = 0;
                g_cal_result = 0;
                g_cal_fail_until = 0;
                g_cal_started_ms = 0;
            }
        }
        if (g_tune_fail && (int32_t)(now - g_tune_retry_at) >= 0) {
            tune_selected();
        }

        bool exit_now = hb_key_down(HB_KEY_EXIT);
        bool exit_edge = exit_now && !exit_prev;
        exit_prev = exit_now;

        bool overlay = hb_radio_overlay_active() != 0;
        bool was_hidden = !visible;
        if (overlay && visible) {
            hb_gfx_set_visible(false);
            visible = false;
            prev_touch = (hb_touch){ 0 };
        } else if (!overlay && !visible) {
            hb_gfx_set_visible(true);
            visible = true;
        }
        if (!visible) {
            hb_yield();
            continue;
        }

        int leave = 0;
        if (exit_edge && !was_hidden) {
            if (g_page == PAGE_SETTINGS)
                g_page = PAGE_MAIN;
            else
                leave = 1;
        }
        hb_touch t;
        hb_touch_read(&t);
        if (t.down && t.y < TITLE_TOP)
            t.down = false;
        if (t.down && !prev_touch.down)
            handle_touch(t.x, t.y, &leave);
        prev_touch = t;

        if (leave)
            break;

        now = hb_millis();
        if (now - last_draw >= 80u) {
            render();
            last_draw = now;
        }
        hb_yield();
    }

    restore_original();
    hb_audio_close();
    hb_gfx_close();
    return 0;
}

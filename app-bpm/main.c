/* BPM / WWV time calibration for IC-7300 v1.43.
 *
 * Independent SD-card app (BPM.BIN).  It occupies the lower panel, listens to
 * the station's 100/125 Hz time-code subcarrier in the AM-demodulated receiver
 * audio, and writes the decoded UTC time through the stock 1.43 RTC path.
 * Frequency/mode changes are sent through the stock CI-V dispatcher only.
 */
#include <stdbool.h>
#include <stdint.h>

#include "hb/app.h"
#include "hb/audio.h"
#include "hb/firmware.h"
#include "hb/gfx.h"
#include "hb/input.h"

#include "bpm_decode.h"
#include "../app/font705.h"

#define TITLE_TOP     149
#define RAIL_X        374
#define RAIL_W        102
#define CONTENT_RIGHT 368
#define KEY_H         32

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
    const char *label;
    uint32_t hz;
    uint8_t is_bpm;
} station_t;

static const station_t stations[] = {
    { "CHINA BPM 5M",  5000000u, 1 },
    { "CHINA BPM 10M", 10000000u, 1 },
    { "CHINA BPM 15M", 15000000u, 1 },
    { "CHINA BPM 2.5M", 2500000u, 1 },
    { "USA WWV 5M",    5000000u, 0 },
    { "USA WWV 10M",   10000000u, 0 },
    { "USA WWV 15M",   15000000u, 0 },
    { "USA WWV 20M",   20000000u, 0 },
};

enum {
    STATION_COUNT = (int)(sizeof(stations) / sizeof(stations[0]))
};

static bpm_decoder_t g_decoder;
static int g_station;
static int g_calibrating;
static int g_cal_result;
static int g_tune_fail;
static uint32_t g_cal_ok_until;
static uint32_t g_tune_retry_at;
static bpm_time_t g_last_time;

static int g_have_original;
static uint32_t g_original_freq;
static uint8_t g_original_mode;
static uint8_t g_original_data;
static int g_restored;
static uint32_t g_apply_count;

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

static void draw_text_705_n(hb_canvas *c, int x, int baseline, const char *s,
                            int len, int size, uint16_t color, int centred)
{
    const Font705Glyph *g = font_of(size);
    int total = 0;
    for (int i = 0; i < len; i++)
        total += glyph_advance(g, s[i]);
    int pen = (centred ? x - ((total + 32) >> 6) / 2 : x) << 6;
    for (int i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)s[i];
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
    }
}

static void draw_text_705(hb_canvas *c, int x, int baseline, const char *s,
                          int size, uint16_t color, int centred)
{
    int len = 0;
    while (s[len])
        len++;
    draw_text_705_n(c, x, baseline, s, len, size, color, centred);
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
    const station_t *s = &stations[g_station];
    uint8_t mode, data;
    current_mode(&mode, &data);
    uint32_t f = current_frequency();
    uint32_t diff = f > s->hz ? f - s->hz : s->hz - f;
    (void)data;
    return diff <= 100u && (mode & 0xf0u) == 0x60u;
}

static void tune_selected(void)
{
    const station_t *s = &stations[g_station];
    capture_original();
    g_restored = 0;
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

static unsigned sunday1_weekday(unsigned year, unsigned month, unsigned day)
{
    static const uint8_t t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (month < 3u)
        year--;
    return (year + year / 4u - year / 100u + year / 400u +
            t[month - 1u] + day) % 7u + 1u;
}

static void apply_utc_time(const bpm_time_t *t)
{
    uint8_t bcd[7];
    bcd[0] = bcd_pair(t->year % 100u);
    bcd[1] = bcd_pair(t->month);
    bcd[2] = bcd_pair(t->day);
    bcd[3] = (uint8_t)sunday1_weekday(t->year, t->month, t->day);
    bcd[4] = bcd_pair(t->hour);
    bcd[5] = bcd_pair(t->minute);
    bcd[6] = bcd_pair(t->second);
    fw_rtc_set_bcd(bcd, 0);
    g_last_time = *t;
    g_apply_count++;
}

static void select_station(int delta)
{
    g_station = (g_station + delta + STATION_COUNT) % STATION_COUNT;
    bpm_decoder_reset_stream(&g_decoder, stations[g_station].is_bpm);
    g_calibrating = 0;
    g_cal_result = 0;
    g_restored = 0;
    tune_selected();
}

static void begin_calibration(void)
{
    bpm_time_t ignored;
    bpm_decoder_take(&g_decoder, &ignored);
    if (!selected_matches())
        tune_selected();
    g_calibrating = 1;
    g_cal_result = 0;
    g_cal_ok_until = 0;
}

static void format_rtc(char *out)
{
    uint8_t t[7];
    fw_rtc_snapshot(t);
    if (t[1] < 1 || t[1] > 12 || t[2] < 1 || t[2] > 31 ||
        t[4] >= 24 || t[5] >= 60 || t[6] >= 60) {
        put_str(out, "RTC --");
        return;
    }
    char *p = out;
    p = put_str(p, "RTC ");
    p = put_4(p, 2000u + t[0]);
    *p++ = '-';
    p = put_2(p, t[1]);
    *p++ = '-';
    p = put_2(p, t[2]);
    *p++ = ' ';
    p = put_2(p, t[4]);
    *p++ = ':';
    p = put_2(p, t[5]);
    *p++ = ':';
    p = put_2(p, t[6]);
    *p++ = ' ';
    p = put_str(p, "UTC");
    *p = 0;
}

static void format_status(char *out, uint32_t now)
{
    char *p = out;
    if (g_tune_fail) {
        put_str(p, "TUNE FAILED");
        return;
    }
    if (g_calibrating) {
        if (bpm_decoder_locked(&g_decoder)) {
            p = put_str(p, "CAL ");
            p = put_uint(p, bpm_decoder_segment(&g_decoder));
            p = put_str(p, "/59 Q ");
            p = put_uint(p, bpm_decoder_quality(&g_decoder));
            *p++ = '%';
        } else {
            p = put_str(p, "SEARCHING SIGNAL");
        }
        *p = 0;
        return;
    }
    if (g_cal_result == 2 && (int32_t)(g_cal_ok_until - now) > 0) {
        p = put_str(p, "SYNCED ");
        p = put_2(p, g_last_time.hour);
        *p++ = ':';
        p = put_2(p, g_last_time.minute);
        *p++ = ':';
        p = put_2(p, g_last_time.second);
        p = put_str(p, " UTC");
        *p = 0;
        return;
    }
    if (bpm_decoder_locked(&g_decoder)) {
        p = put_str(p, "LOCK ");
        p = put_uint(p, bpm_decoder_segment(&g_decoder));
        p = put_str(p, "/59 Q ");
        p = put_uint(p, bpm_decoder_quality(&g_decoder));
        *p++ = '%';
        *p = 0;
    } else {
        p = put_str(p, "SIGNAL ");
        p = put_uint(p, bpm_decoder_quality(&g_decoder));
        *p++ = '%';
        *p = 0;
    }
}

static void draw_arrow_button(hb_canvas *c, int x, int y, int w, int h,
                              const char *label)
{
    draw_key(c, x, y, w, h, col_panel, col_border);
    draw_text_705(c, x + w / 2, y + h / 2 + 4, label, 14, col_white, 1);
}

static void render(void)
{
    hb_canvas *c = hb_gfx_canvas();
    hb_clear(c, col_bg);

    /* Title strip. */
    hb_fill_rect(c, 0, TITLE_TOP, HB_SCREEN_W, 19, col_title);
    draw_text_705(c, 240, TITLE_TOP + 14, "BPM TIME SYNC", 14, col_white, 1);

    /* Station selector. */
    draw_arrow_button(c, 4, 174, 38, 31, "<");
    draw_arrow_button(c, 330, 174, 38, 31, ">");
    draw_key(c, 46, 174, 280, 31, col_panel, col_border);
    draw_text_705(c, 186, 195, stations[g_station].label, 12, col_white, 1);

    char rtc[32];
    format_rtc(rtc);
    draw_text_705(c, 8, 224, rtc, 12, col_white, 0);

    char status[40];
    format_status(status, hb_millis());
    hb_color sc = g_tune_fail ? col_red :
                  g_calibrating ? col_amber :
                  (g_cal_result == 2 || bpm_decoder_locked(&g_decoder))
                      ? col_green : col_dim;
    draw_text_705(c, 8, 245, status, 11, sc, 0);

    unsigned quality = bpm_decoder_quality(&g_decoder);
    unsigned fill = g_calibrating && bpm_decoder_locked(&g_decoder)
                        ? (bpm_decoder_segment(&g_decoder) * 348u) / 59u
                        : (quality * 348u) / 100u;
    if (fill > 348u)
        fill = 348u;
    hb_fill_rect(c, 8, 254, 348, 8, col_panel);
    hb_fill_rect(c, 8, 254, 348, 1, col_border);
    hb_fill_rect(c, 8, 261, 348, 1, col_border);
    hb_fill_rect(c, 8, 254, 1, 8, col_border);
    hb_fill_rect(c, 355, 254, 1, 8, col_border);
    if (fill)
        hb_fill_rect(c, 9, 255, (int)fill, 6, sc);

    /* Right-side actions. */
    hb_color cal_fill = g_calibrating ? col_amber : col_green;
    draw_key(c, RAIL_X, 172, RAIL_W, 34, cal_fill, col_border);
    draw_text_705(c, RAIL_X + RAIL_W / 2, 194,
                  g_calibrating ? "WAIT" : "CALIBRATE", 11,
                  HB_RGB(8, 12, 10), 1);
    draw_key(c, RAIL_X, 211, RAIL_W, 26, col_panel, col_border);
    draw_text_705(c, RAIL_X + RAIL_W / 2, 229, "RESTORE", 11, col_white, 1);
    draw_key(c, RAIL_X, 241, RAIL_W, 26, col_panel, col_border);
    draw_text_705(c, RAIL_X + RAIL_W / 2, 259, "EXIT", 11, col_red, 1);

    hb_gfx_present();
}

static int point_in(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void handle_touch(int x, int y, int *exit_now)
{
    if (point_in(x, y, 4, 174, 38, 31)) {
        select_station(-1);
    } else if (point_in(x, y, 330, 174, 38, 31)) {
        select_station(1);
    } else if (point_in(x, y, RAIL_X, 172, RAIL_W, 34)) {
        if (!g_calibrating)
            begin_calibration();
    } else if (point_in(x, y, RAIL_X, 211, RAIL_W, 26)) {
        restore_original();
    } else if (point_in(x, y, RAIL_X, 241, RAIL_W, 26)) {
        *exit_now = 1;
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

    bpm_decoder_init(&g_decoder, stations[0].is_bpm);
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
        int16_t audio[256];
        int n = hb_audio_read(audio, 256);
        if (n > 0)
            bpm_decoder_feed(&g_decoder, audio, (unsigned)n);

        bpm_time_t decoded;
        if (bpm_decoder_take(&g_decoder, &decoded) && g_calibrating) {
            apply_utc_time(&decoded);
            g_calibrating = 0;
            g_cal_result = 2;
            g_cal_ok_until = hb_millis() + 8000u;
        }

        uint32_t now = hb_millis();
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

        int leave = (exit_edge && !was_hidden);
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

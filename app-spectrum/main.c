/* SPECTRUM — full-screen AMOLED-style 3D RF spectrum app for IC-7300 1.43.
 *
 * This is a standalone SD-card plugin. It reads the stock 1.43 band-scope
 * sweep buffer and never modifies the loader, firmware, or other apps.
 *
 * Controls:
 *   SPAN / TILT / HOLD text: tap to cycle span, tilt, or freeze history.
 *   BAND / MODE / FILTER / 3D / MENU: bottom touch dock.
 *   Physical EXIT: leave the app and restore the prior scope on/off state.
 */
#include <stdbool.h>
#include <stdint.h>

#include "hb/app.h"
#include "hb/firmware.h"
#include "hb/gfx.h"
#include "hb/input.h"

#include "../app/font705.h"
#include "freq_font.h"

#define W 480
#define H 272

#define SCOPE_WAVE_ADDR       0x203defb1u
#define SCOPE_WAVE_POINTS     475u
#define SCOPE_CTRL_ADDR       0x203def98u
#define SCOPE_CTRL_ON         (*(volatile uint8_t *)(SCOPE_CTRL_ADDR + 4u))
#define SCOPE_CTRL_HALF       (*(volatile uint32_t *)(SCOPE_CTRL_ADDR + 0x0cu))
#define SCOPE_UI_ADDR         0x203fa170u
#define SCOPE_UI_HALF         (*(volatile uint32_t *)(SCOPE_UI_ADDR + 0x10u))
#define SCOPE_UI_CENTER       (*(volatile uint32_t *)(SCOPE_UI_ADDR + 0x1cu))

#define VFO_STATE_BASE        0x203deaacu
#define VFO_SELECT_ADDR       0x203902d6u
#define FW_TX_ADDR            0x203902d4u

#define WF_W                  456
#define WF_H                  140
#define ROWS                  24
#define SCAN_STEP_MS          32u
#define DRAW_STEP_MS          60u

#define COL_BG                HB_RGB(0, 0, 0)
#define COL_WHITE             HB_RGB(244, 247, 250)
#define COL_DIM               HB_RGB(125, 145, 155)
#define COL_FAINT             HB_RGB(38, 48, 56)
#define COL_GREEN             HB_RGB(34, 197, 94)
#define COL_CYAN              HB_RGB(34, 211, 238)
#define COL_AMBER             HB_RGB(245, 180, 60)
#define COL_RED               HB_RGB(205, 72, 72)
#define COL_GRID              HB_RGB(17, 31, 41)
#define COL_GRID_EDGE         HB_RGB(29, 51, 63)
#define COL_BTN               HB_RGB(7, 10, 13)
#define COL_BTN_EDGE          HB_RGB(63, 70, 77)
#define COL_PANEL             HB_RGB(8, 12, 16)

enum { OV_NONE, OV_BAND, OV_MODE, OV_MENU };

typedef struct {
    const char *label;
    uint32_t hz;
} band_item;

static const band_item g_bands[] = {
    { "160M", 1850000u }, { "80M", 3700000u }, { "60M", 5354000u },
    { "40M", 7100000u },  { "30M", 10120000u }, { "20M", 14100000u },
    { "17M", 18100000u }, { "15M", 21100000u }, { "12M", 24910000u },
    { "10M", 28500000u }, { "6M", 50100000u },
};

static const struct {
    const char *label;
    uint8_t code;
} g_modes[] = {
    { "LSB", 0u }, { "USB", 1u }, { "AM", 2u }, { "FM", 5u },
    { "CW", 3u },  { "CW-R", 7u }, { "RTTY", 4u }, { "RTTY-R", 8u },
};

static const uint32_t g_span_steps[] = {
    2500u, 5000u, 10000u, 25000u, 50000u, 100000u, 250000u
};

static const uint8_t g_tilt_deg[] = { 30u, 38u, 48u };

static const char *const g_smeter_labels[17] = {
    "S0", "S1", "S2", "S3", "S4", "S5", "S6", "S7", "S8", "S9",
    "S9+10", "S9+20", "S9+30", "S9+40", "S9+50", "S9+60", "S9+60"
};

static hb_color g_ramp[161];
static hb_color g_ramp_dark[4][161];

static uint8_t g_wf[WF_H][WF_W];
static unsigned g_wf_head;
static uint8_t g_overlay;
static bool g_use_3d = true;
static bool g_hold;
static uint8_t g_tilt_idx = 1u;
static uint32_t g_span_hz = 25000u;
static uint32_t g_orig_span_hz = 25000u;
static bool g_orig_scope_on;
static uint8_t g_filter = 1u;
static uint32_t g_last_scan_ms;
static uint32_t g_last_draw_ms;
static uint32_t g_scope_retry_at;
static uint32_t g_span_set_until;
static uint8_t g_scope_retries;
static char g_toast[24];
static uint32_t g_toast_until;
volatile uint32_t g_frames;

/* ---- small text helpers ------------------------------------------------------------- */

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

static inline hb_color blend565(hb_color dst, hb_color src, unsigned a)
{
    unsigned sr = (src >> 11) & 31u, sg = (src >> 5) & 63u, sb = src & 31u;
    unsigned dr = (dst >> 11) & 31u, dg = (dst >> 5) & 63u, db = dst & 31u;
    unsigned ia = 255u - a;
    unsigned r = (sr * a + dr * ia) / 255u;
    unsigned g = (sg * a + dg * ia) / 255u;
    unsigned b = (sb * a + db * ia) / 255u;
    return (hb_color)((r << 11) | (g << 5) | b);
}

static int text_width(const char *s, int size, int scale)
{
    const Font705Glyph *g = font_of(size);
    int total = 0;
    while (*s) {
        unsigned char ch = (unsigned char)*s++;
        if (ch < FONT705_FIRST || ch > FONT705_LAST) ch = '?';
        total += g[ch - FONT705_FIRST].adv;
    }
    return ((total * scale) + 32) >> 6;
}

static void draw_glyph(hb_canvas *c, int gx, int gy,
                       const Font705Glyph *gl, int scale, hb_color color)
{
    if (!gl->w || !gl->h)
        return;
    const uint8_t *px = font705_blob + gl->at;
    if (scale > 1) {
        int dw = gl->w * scale, dh = gl->h * scale;
        int xstep = 65536 / scale, ystep = 65536 / scale;
        int xstart = xstep / 2 - 32768;
        int ystart = ystep / 2 - 32768;
        int maxx = (gl->w - 1) << 16;
        int maxy = (gl->h - 1) << 16;
        for (int dy = 0; dy < dh; ++dy) {
            int y = gy + dy;
            if ((unsigned)y >= (unsigned)c->h)
                continue;
            int sy = ystart + dy * ystep;
            if (sy < 0) sy = 0;
            if (sy > maxy) sy = maxy;
            int y0 = sy >> 16, fy = (sy >> 8) & 255;
            int y1 = y0 < gl->h - 1 ? y0 + 1 : y0;
            hb_color *rowp = c->pixels + y * c->stride;
            for (int dx = 0; dx < dw; ++dx) {
                int x = gx + dx;
                if ((unsigned)x >= (unsigned)c->w)
                    continue;
                int sx = xstart + dx * xstep;
                if (sx < 0) sx = 0;
                if (sx > maxx) sx = maxx;
                int x0 = sx >> 16, fx = (sx >> 8) & 255;
                int x1 = x0 < gl->w - 1 ? x0 + 1 : x0;
                unsigned a00 = px[y0 * gl->w + x0];
                unsigned a01 = px[y0 * gl->w + x1];
                unsigned a10 = px[y1 * gl->w + x0];
                unsigned a11 = px[y1 * gl->w + x1];
                unsigned top = (a00 * (unsigned)(256 - fx) +
                                a01 * (unsigned)fx) >> 8;
                unsigned bot = (a10 * (unsigned)(256 - fx) +
                                a11 * (unsigned)fx) >> 8;
                unsigned a = (top * (unsigned)(256 - fy) +
                              bot * (unsigned)fy) >> 8;
                if (a)
                    rowp[x] = blend565(rowp[x], color, a);
            }
        }
        return;
    }
    for (int row = 0; row < gl->h; ++row) {
        int y0 = gy + row * scale;
        for (int col = 0; col < gl->w; ++col) {
            unsigned a = px[row * gl->w + col];
            if (!a)
                continue;
            int x0 = gx + col * scale;
            if ((unsigned)x0 < (unsigned)c->w &&
                (unsigned)y0 < (unsigned)c->h) {
                hb_color *d = c->pixels + y0 * c->stride + x0;
                *d = blend565(*d, color, a);
            }
        }
    }
}

/* align: 0 left, 1 centre, 2 right. baseline is the glyph baseline. */
static int draw_text(hb_canvas *c, int x, int baseline, const char *s,
                     int size, int scale, hb_color color, int align)
{
    int w = text_width(s, size, scale);
    if (align == 1) x -= w / 2;
    else if (align == 2) x -= w;
    int pen = x << 6;
    const Font705Glyph *g = font_of(size);
    while (*s) {
        unsigned char ch = (unsigned char)*s++;
        if (ch < FONT705_FIRST || ch > FONT705_LAST) ch = '?';
        const Font705Glyph *gl = &g[ch - FONT705_FIRST];
        int gx = (pen >> 6) + gl->xoff * scale;
        int gy = baseline + gl->yoff * scale;
        draw_glyph(c, gx, gy, gl, scale, color);
        pen += gl->adv * scale;
    }
    return w;
}

/* Native 46 px frequency glyphs: no upscaling / block artefacts. */
static void draw_frequency_hd(hb_canvas *c, int x, int baseline, const char *s)
{
    int pen = x;
    while (*s) {
        char ch = *s++;
        int idx;
        if (ch >= '0' && ch <= '9') idx = ch - '0';
        else if (ch == '.') idx = 10;
        else continue;
        const FreqGlyph *gl = &freq_glyphs[idx];
        int gx = pen + gl->xoff;
        int gy = baseline + gl->yoff;
        const uint8_t *px = freq_blob + gl->at;
        for (int row = 0; row < gl->h; ++row) {
            int y = gy + row;
            if ((unsigned)y >= (unsigned)c->h)
                continue;
            hb_color *dst = c->pixels + y * c->stride;
            for (int col = 0; col < gl->w; ++col) {
                unsigned a = px[row * gl->w + col];
                int xx = gx + col;
                if (a && (unsigned)xx < (unsigned)c->w)
                    dst[xx] = blend565(dst[xx], COL_WHITE, a);
            }
        }
        pen += gl->adv;
    }
}

static char *put_uint(char *p, uint32_t v)
{
    char tmp[12];
    int n = 0;
    if (!v) tmp[n++] = '0';
    while (v) {
        tmp[n++] = (char)('0' + v % 10u);
        v /= 10u;
    }
    while (n) *p++ = tmp[--n];
    return p;
}

static char *put_fixed(char *p, uint32_t v, int digits)
{
    for (int i = digits - 1; i >= 0; --i) {
        unsigned d = 1u;
        for (int k = 0; k < i; ++k) d *= 10u;
        *p++ = (char)('0' + (v / d) % 10u);
    }
    return p;
}

static void format_frequency(char *out, uint32_t hz)
{
    char *p = out;
    p = put_uint(p, hz / 1000000u);
    *p++ = '.';
    p = put_fixed(p, (hz / 1000u) % 1000u, 3);
    *p++ = '.';
    p = put_fixed(p, (hz / 10u) % 100u, 2);
    *p = 0;
}

static void format_mhz4(char *out, uint32_t hz)
{
    char *p = out;
    p = put_uint(p, hz / 1000000u);
    *p++ = '.';
    p = put_fixed(p, (hz % 1000000u) / 100u, 4);
    *p = 0;
}

static void format_span(char *out, uint32_t hz)
{
    char *p = out;
    unsigned khz = (unsigned)(hz / 1000u);
    unsigned tenth = (unsigned)((hz % 1000u) / 100u);
    p = put_uint(p, khz);
    if (tenth) {
        *p++ = '.';
        *p++ = (char)('0' + tenth);
    }
    *p++ = 'k';
    *p = 0;
}

static const char *band_name(uint32_t hz)
{
    if (hz >= 1800000u && hz < 2000000u) return "160M";
    if (hz >= 3500000u && hz < 4000000u) return "80M";
    if (hz >= 5000000u && hz < 5500000u) return "60M";
    if (hz >= 7000000u && hz < 7300000u) return "40M";
    if (hz >= 10100000u && hz < 10150000u) return "30M";
    if (hz >= 14000000u && hz < 14350000u) return "20M";
    if (hz >= 18068000u && hz < 18168000u) return "17M";
    if (hz >= 21000000u && hz < 21450000u) return "15M";
    if (hz >= 24890000u && hz < 24990000u) return "12M";
    if (hz >= 28000000u && hz < 29700000u) return "10M";
    if (hz >= 50000000u && hz < 54000000u) return "6M";
    return "GEN";
}

static const char *mode_name(uint8_t mode, uint8_t data)
{
    const char *m;
    switch (mode & 0xf0u) {
    case 0x00: m = "LSB"; break;
    case 0x10: m = "USB"; break;
    case 0x20: m = "CW"; break;
    case 0x30: m = "CW-R"; break;
    case 0x40: m = "RTTY"; break;
    case 0x50: m = "RTTY-R"; break;
    case 0x60: m = "AM"; break;
    case 0x70: m = "FM"; break;
    default: m = "USB"; break;
    }
    (void)data;
    return m;
}

static uint8_t mode_to_civ(uint8_t mode)
{
    switch (mode & 0xf0u) {
    case 0x00: return 0u;
    case 0x10: return 1u;
    case 0x20: return 3u;
    case 0x30: return 7u;
    case 0x40: return 4u;
    case 0x50: return 8u;
    case 0x60: return 2u;
    case 0x70: return 5u;
    default: return 1u;
    }
}

/* ---- stock radio state -------------------------------------------------------------- */

static unsigned selected_vfo(void)
{
    return (*(volatile uint8_t *)VFO_SELECT_ADDR >> 7) & 1u;
}

static uint32_t current_frequency(void)
{
    const volatile uint8_t *p =
        (const volatile uint8_t *)(VFO_STATE_BASE + selected_vfo() * 8u + 4u);
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void current_mode(uint8_t *mode, uint8_t *data)
{
    const volatile uint8_t *p =
        (const volatile uint8_t *)(VFO_STATE_BASE + 8u + selected_vfo() * 8u);
    *mode = p[0];
    *data = p[1] & 1u;
}

/* ---- CI-V (same stock live-state path used by the existing apps) -------------------- */

static int civ_ready(void)
{
    volatile uint8_t *rx = FW_CIV_RXBUF;
    volatile uint8_t *drv = FW_CIV_DRIVER;
    return rx[0] == 0 && rx[0xca] == 0 && (drv[0] & 0x78u) == 0 && drv[2] == 0;
}

static int civ_send(const uint8_t *body, unsigned len)
{
    if (!len || len > 20u)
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
    FW_CIV_RXBUF[0xca] = 0;
    return 1;
}

static uint8_t bcd_pair(unsigned v)
{
    return (uint8_t)((((v / 10u) % 10u) << 4) | (v % 10u));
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
    return civ_send(cmd, sizeof cmd);
}

static int civ_set_mode(uint8_t mode, uint8_t filter)
{
    uint8_t cmd[3] = { 0x06, mode, filter };
    return civ_send(cmd, sizeof cmd);
}

static int civ_scope_on(int on)
{
    uint8_t cmd[3] = { 0x27, 0x10, (uint8_t)(on ? 1u : 0u) };
    return civ_send(cmd, sizeof cmd);
}

static int civ_scope_span(uint32_t half_hz)
{
    uint8_t cmd[8] = { 0x27, 0x15, 0x00 };
    uint32_t v = half_hz;
    for (unsigned i = 0; i < 5u; ++i) {
        cmd[3 + i] = bcd_pair(v % 100u);
        v /= 100u;
    }
    return civ_send(cmd, sizeof cmd);
}

/* ---- spectrum pipeline -------------------------------------------------------------- */

static void build_palette(void)
{
    static const uint16_t pos[] = { 0, 28, 56, 84, 108, 130, 146, 160 };
    static const uint8_t rr[] = { 4, 10, 8, 12, 40, 150, 250, 255 };
    static const uint8_t gg[] = { 16, 48, 104, 168, 220, 240, 220, 190 };
    static const uint8_t bb[] = { 32, 76, 128, 150, 165, 110, 80, 60 };
    static const uint16_t shade[] = { 250, 220, 190, 160 };

    for (int i = 0; i <= 160; ++i) {
        int k = 0;
        while (k < 7 && i > pos[k + 1]) ++k;
        int span = pos[k + 1] - pos[k];
        int t = span ? ((i - pos[k]) * 256) / span : 0;
        int r = rr[k] + ((rr[k + 1] - rr[k]) * t) / 256;
        int g = gg[k] + ((gg[k + 1] - gg[k]) * t) / 256;
        int b = bb[k] + ((bb[k + 1] - bb[k]) * t) / 256;
        g_ramp[i] = HB_RGB(r, g, b);
        for (int s = 0; s < 4; ++s) {
            int q = shade[s];
            int dr = 1 + (r * q) / 256;
            int dg = 5 + (g * q) / 256;
            int db = 12 + (b * q) / 256;
            g_ramp_dark[s][i] = HB_RGB(dr, dg, db);
        }
    }
}

static unsigned wf_row_age(unsigned age)
{
    if (age >= WF_H)
        age = WF_H - 1u;
    int idx = (int)g_wf_head - 1 - (int)age;
    while (idx < 0)
        idx += WF_H;
    return (unsigned)idx;
}

static void read_scope(void)
{
    if (g_hold)
        return;
    const volatile uint8_t *p = (const volatile uint8_t *)SCOPE_WAVE_ADDR;
    uint8_t *dst = g_wf[g_wf_head];
    for (int x = 0; x < WF_W; ++x) {
        int pos = (x * (SCOPE_WAVE_POINTS - 1u) * 256) / (WF_W - 1);
        int i0 = pos >> 8;
        int frac = pos & 255;
        int i1 = i0 < (int)SCOPE_WAVE_POINTS - 1 ? i0 + 1 : i0;
        unsigned v0 = p[i0], v1 = p[i1];
        unsigned v = (v0 * (unsigned)(256 - frac) +
                      v1 * (unsigned)frac) >> 8;
        if (v < 8u) v = 8u;
        v = (v * 5u + 2u) / 4u;
        if (v > 160u) v = 160u;
        dst[x] = (uint8_t)v;
    }
    g_wf_head++;
    if (g_wf_head >= WF_H)
        g_wf_head = 0;
}

static int wf_peak(void)
{
    const uint8_t *p = g_wf[wf_row_age(0)];
    int peak = 0;
    for (int i = 0; i < WF_W; ++i)
        if ((int)p[i] > peak) peak = p[i];
    return peak;
}

static int depth_geometry(int row, int *half_w, int *floor_y, int *height)
{
    int tilt = g_tilt_deg[g_tilt_idx];
    int x_depth = tilt == 30 ? 72 : (tilt == 38 ? 96 : 124);
    int y_depth = tilt == 30 ? 68 : (tilt == 38 ? 86 : 100);
    int d = (row * 256) / (ROWS - 1);
    *half_w = 226 - ((x_depth * d) >> 8);
    *floor_y = 212 - ((y_depth * d) >> 8);
    *height = 60 - ((18 * d) >> 8);
    return d;
}

static void draw_grid(hb_canvas *c, int cx)
{
    int half_f, floor_f, h;
    int tilt = g_tilt_deg[g_tilt_idx];
    int x_depth = tilt == 30 ? 72 : (tilt == 38 ? 96 : 124);
    int y_depth = tilt == 30 ? 68 : (tilt == 38 ? 86 : 100);
    depth_geometry(0, &half_f, &floor_f, &h);
    int half_b = half_f - x_depth;
    int floor_b = floor_f - y_depth;
    int wall_top = floor_b - 36;

    for (int k = 0; k <= 5; ++k) {
        int d = (k * 256) / 5;
        int y = floor_f - ((y_depth * d) >> 8);
        int hw = half_f - ((x_depth * d) >> 8);
        hb_line(c, cx - hw, y, cx + hw, y, COL_GRID);
    }
    for (int k = 0; k <= 8; ++k) {
        int off = -half_f + (2 * half_f * k) / 8;
        int back = (off * half_b) / half_f;
        hb_line(c, cx + off, floor_f, cx + back, floor_b, COL_GRID);
    }
    for (int k = 0; k <= 8; ++k) {
        int x = cx - half_b + (2 * half_b * k) / 8;
        hb_line(c, x, floor_b, x, wall_top, COL_GRID);
    }
    for (int k = 0; k <= 3; ++k) {
        int y = wall_top + (k * 36) / 3;
        hb_line(c, cx - half_b, y, cx + half_b, y, COL_GRID);
    }
    hb_line(c, cx - half_f, floor_f, cx - half_b, floor_b, COL_GRID_EDGE);
    hb_line(c, cx + half_f, floor_f, cx + half_b, floor_b, COL_GRID_EDGE);
    hb_line(c, cx - half_b, floor_b, cx - half_b, wall_top, COL_GRID_EDGE);
    hb_line(c, cx + half_b, floor_b, cx + half_b, wall_top, COL_GRID_EDGE);
}

static void draw_surface_3d(hb_canvas *c, int cx)
{
    for (int r = ROWS - 1; r >= 0; --r) {
        int half, floor_y, height;
        depth_geometry(r, &half, &floor_y, &height);
        int nhalf = 0, nfloor = 0, nheight = 0;
        if (r < ROWS - 1)
            depth_geometry(r + 1, &nhalf, &nfloor, &nheight);
        int shade = ((ROWS - 1 - r) * 4) / ROWS;
        if (shade > 3) shade = 3;
        unsigned age = (unsigned)((ROWS - 1 - r) * (WF_H - 1)) / (ROWS - 1);
        const uint8_t *src = g_wf[wf_row_age(age)];
        const uint8_t *src_next = 0;
        if (r < ROWS - 1) {
            unsigned age2 = (unsigned)((ROWS - 2 - r) * (WF_H - 1)) / (ROWS - 1);
            src_next = g_wf[wf_row_age(age2)];
        }
        int left = cx - half;
        int span = 2 * half;
        int nleft = cx - nhalf;
        int nspan = 2 * nhalf;

        for (int x = left; x <= cx + half; ++x) {
            int pos = ((x - left) * (WF_W - 1) * 256) / span;
            int bi = pos >> 8;
            int frac = pos & 255;
            if (bi >= WF_W - 1) {
                bi = WF_W - 2;
                frac = 255;
            }
            unsigned a0 = src[bi];
            unsigned a1 = src[bi + 1];
            unsigned amp = (a0 * (unsigned)(256 - frac) +
                            a1 * (unsigned)frac) >> 8;
            unsigned al = src[bi > 2 ? bi - 2 : 0];
            unsigned ar = src[bi + 3 < WF_W ? bi + 3 : WF_W - 1];
            amp = (al + amp * 2u + ar) >> 2;
            if (amp > 160u) amp = 160u;
            int yfix = floor_y * 16 -
                       (int)((amp * (unsigned)height * 16u) / 160u);
            int ytop = yfix >> 4;
            int yfrac = yfix & 15;

            int ybot;
            if (r == ROWS - 1) {
                ybot = floor_y + 1;
            } else if (x < cx - nhalf || x > cx + nhalf) {
                ybot = nfloor;
            } else {
                int pos2 = ((x - nleft) * (WF_W - 1) * 256) / nspan;
                int bj = pos2 >> 8;
                int frac2 = pos2 & 255;
                if (bj >= WF_W - 1) {
                    bj = WF_W - 2;
                    frac2 = 255;
                }
                unsigned b0 = src_next[bj];
                unsigned b1 = src_next[bj + 1];
                unsigned amp2 = (b0 * (unsigned)(256 - frac2) +
                                 b1 * (unsigned)frac2) >> 8;
                unsigned bl = src_next[bj > 2 ? bj - 2 : 0];
                unsigned br = src_next[bj + 3 < WF_W ? bj + 3 : WF_W - 1];
                amp2 = (bl + amp2 * 2u + br) >> 2;
                if (amp2 > 160u) amp2 = 160u;
                ybot = nfloor - (int)((amp2 * (unsigned)nheight) / 160u);
            }
            int lo = ytop < ybot ? ytop : ybot;
            int hi = ytop > ybot ? ytop : ybot;
            if (lo < 0) lo = 0;
            if (hi > 211) hi = 211;

            hb_color fill = g_ramp_dark[shade][amp];
            hb_color fill_lo = g_ramp_dark[shade < 3 ? shade + 1 : 3][amp];
            int mid = (lo + hi) / 2;
            for (int y = lo; y < mid; ++y) {
                if ((unsigned)y < (unsigned)c->h)
                    c->pixels[y * c->stride + x] = fill;
            }
            for (int y = mid; y <= hi; ++y) {
                if ((unsigned)y < (unsigned)c->h)
                    c->pixels[y * c->stride + x] = fill_lo;
            }
            if ((unsigned)ytop < (unsigned)c->h) {
                unsigned a1 = (unsigned)(16 - yfrac) * 16u;
                if (a1 > 255u) a1 = 255u;
                hb_color *p = &c->pixels[ytop * c->stride + x];
                *p = blend565(*p, g_ramp[amp], a1);
                if (yfrac && ytop + 1 < H) {
                    p = &c->pixels[(ytop + 1) * c->stride + x];
                    *p = blend565(*p, g_ramp[amp], (unsigned)yfrac * 16u);
                }
            }
        }
    }
}

static void draw_surface_2d(hb_canvas *c)
{
    const int x0 = 12, y0 = 94, y1 = 210;
    const int ph = y1 - y0;
    for (int yy = 0; yy < ph; ++yy) {
        unsigned age = (unsigned)(yy * (WF_H - 1)) / (ph - 1);
        const uint8_t *src = g_wf[wf_row_age(age)];
        hb_color *dst = c->pixels + (y0 + yy) * c->stride + x0;
        for (int x = 0; x < WF_W; ++x)
            dst[x] = g_ramp[src[x]];
    }
}

/* ---- UI ----------------------------------------------------------------------------- */

static bool in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void draw_button(hb_canvas *c, int x, int y, int w, int h,
                        const char *label, bool active, hb_color text)
{
    hb_color fill = active ? HB_RGB(24, 185, 92) : COL_BTN;
    hb_color edge = active ? HB_RGB(70, 235, 145) : COL_BTN_EDGE;
    hb_fill_rect(c, x, y, w, h, fill);
    hb_fill_rect(c, x, y, w, 1, edge);
    hb_fill_rect(c, x, y + h - 1, w, 1, edge);
    hb_fill_rect(c, x, y, 1, h, edge);
    hb_fill_rect(c, x + w - 1, y, 1, h, edge);
    draw_text(c, x + w / 2, y + h / 2 + 5, label, 14, 1,
              active ? COL_WHITE : text, 1);
}

static void draw_degree(hb_canvas *c, int x, int y, hb_color col)
{
    hb_fill_rect(c, x + 1, y, 1, 1, col);
    hb_fill_rect(c, x, y + 1, 3, 1, col);
    hb_fill_rect(c, x + 1, y + 2, 1, 1, col);
}

static void draw_plus_minus(hb_canvas *c, int x, int y, hb_color col)
{
    hb_fill_rect(c, x, y - 7, 8, 1, col);
    hb_fill_rect(c, x + 4, y - 10, 1, 7, col);
    hb_fill_rect(c, x, y - 2, 8, 1, col);
}

static void set_toast(const char *s, uint32_t now)
{
    char *p = g_toast;
    while (*s) *p++ = *s++;
    *p = 0;
    g_toast_until = now + 1200u;
}

static void draw_scope_status(hb_canvas *c)
{
    char span[12];
    format_span(span, g_span_hz);

    draw_text(c, 294, 88, "SPAN", 11, 1, COL_WHITE, 0);
    draw_plus_minus(c, 329, 88, COL_CYAN);
    draw_text(c, 340, 88, span, 11, 1, COL_CYAN, 0);

    char tilt[8];
    char *tp = tilt;
    tp = put_uint(tp, g_tilt_deg[g_tilt_idx]);
    *tp = 0;
    draw_text(c, 373, 88, "TILT", 11, 1, g_use_3d ? COL_WHITE : COL_DIM, 0);
    int tw = draw_text(c, 399, 88, tilt, 11, 1,
                       g_use_3d ? COL_CYAN : COL_DIM, 0);
    draw_degree(c, 399 + tw + 2, 78, g_use_3d ? COL_CYAN : COL_DIM);

    draw_text(c, 432, 88, "HOLD", 11, 1, g_hold ? COL_GREEN : COL_WHITE, 0);
    if (g_hold)
        hb_fill_rect(c, 432, 90, 34, 1, COL_GREEN);
}

static void draw_top_bar(hb_canvas *c, int peak)
{
    uint32_t hz = current_frequency();
    uint8_t mode, data;
    current_mode(&mode, &data);
    bool tx = ((*(volatile uint8_t *)FW_TX_ADDR) >> 7) != 0;

    draw_text(c, 8, 20, tx ? "TX" : "RX", 14, 1, tx ? COL_RED : COL_GREEN, 0);
    draw_text(c, 43, 20, mode_name(mode, data), 14, 1, COL_WHITE, 0);
    draw_text(c, 88, 20, band_name(hz), 14, 1, COL_WHITE, 0);

    draw_text(c, 284, 22, selected_vfo() ? "VFO B" : "VFO A", 15, 1, COL_WHITE, 0);
    unsigned seg = ((unsigned)peak * 16u + 80u) / 160u;
    if (seg > 16u) seg = 16u;
    draw_text(c, 470, 22, g_smeter_labels[seg], 14, 1, COL_WHITE, 2);
    for (unsigned i = 0; i < 16u; ++i) {
        int x = 284 + (int)i * 11;
        hb_color col = i < seg ? COL_GREEN : HB_RGB(55, 61, 66);
        hb_fill_rect(c, x, 32, 9, 6, col);
    }

    char freq[20];
    format_frequency(freq, hz);
    draw_frequency_hd(c, 10, 72, freq);
}

static void draw_main_ui(hb_canvas *c)
{
    uint32_t hz = current_frequency();
    uint32_t half = g_span_hz;
    uint32_t center = SCOPE_UI_CENTER ? SCOPE_UI_CENTER : hz;
    if (SCOPE_UI_HALF && !g_overlay &&
        (int32_t)(g_span_set_until - hb_millis()) <= 0)
        g_span_hz = SCOPE_UI_HALF;
    half = g_span_hz;
    uint32_t low = center > half ? center - half : 0u;
    uint32_t high = center + half;

    int peak = wf_peak();

    draw_top_bar(c, peak);

    if (g_use_3d) {
        draw_grid(c, 240);
        draw_surface_3d(c, 240);
    } else {
        hb_fill_rect(c, 10, 94, 460, 118, HB_RGB(1, 4, 8));
        draw_surface_2d(c);
    }

    draw_scope_status(c);

    /* faint time labels along the right side of the surface */
    for (int s = 0; s < 6; ++s) {
        int y;
        if (g_use_3d) {
            int row = ((5 - s) * (ROWS - 1)) / 5;
            int half_w, floor_y, height;
            depth_geometry(row, &half_w, &floor_y, &height);
            y = floor_y - 2;
        } else {
            y = 100 + s * 20;
        }
        char sec[4] = { (char)('0' + s), 's', 0 };
        draw_text(c, 466, y, sec, 10, 1, COL_DIM, 2);
    }

    char left[16], mid[16], right[16];
    format_mhz4(left, low);
    format_mhz4(mid, center);
    format_mhz4(right, high);
    draw_text(c, 14, 226, left, 14, 1, COL_WHITE, 0);
    draw_text(c, 240, 226, mid, 14, 1, COL_WHITE, 1);
    draw_text(c, 466, 226, right, 14, 1, COL_WHITE, 2);
    hb_fill_rect(c, 239, 213, 2, 9, COL_GREEN);

    static const char *const keys[] = { "BAND", "MODE", "FILTER", "3D", "MENU" };
    for (int i = 0; i < 5; ++i) {
        int x = 8 + i * 94;
        bool active = (i == 3 && g_use_3d) ||
                      (i == 0 && g_overlay == OV_BAND) ||
                      (i == 1 && g_overlay == OV_MODE) ||
                      (i == 4 && g_overlay == OV_MENU);
        draw_button(c, x, 232, 88, 35, keys[i], active, COL_WHITE);
    }

    if (g_toast[0] && (int32_t)(g_toast_until - hb_millis()) > 0) {
        int tw = text_width(g_toast, 12, 1);
        hb_fill_rect(c, 240 - tw / 2 - 5, 202, tw + 10, 14, HB_RGB(10, 15, 19));
        draw_text(c, 240, 212, g_toast, 12, 1, COL_AMBER, 1);
    }
}

static void draw_overlay(hb_canvas *c)
{
    if (g_overlay == OV_NONE)
        return;

    if (g_overlay == OV_BAND) {
        hb_fill_rect(c, 56, 22, 368, 224, COL_PANEL);
        hb_fill_rect(c, 56, 22, 368, 1, COL_BTN_EDGE);
        hb_fill_rect(c, 56, 245, 368, 1, COL_BTN_EDGE);
        draw_text(c, 240, 48, "BAND", 14, 1, COL_WHITE, 1);
        for (int i = 0; i < 12; ++i) {
            int col = i & 1, row = i >> 1;
            int x = 66 + col * 176, y = 60 + row * 29;
            const char *label = i < 11 ? g_bands[i].label : "CLOSE";
            draw_button(c, x, y, 170, 24, label, false,
                        i == 11 ? COL_AMBER : COL_WHITE);
        }
    } else if (g_overlay == OV_MODE) {
        hb_fill_rect(c, 68, 38, 344, 198, COL_PANEL);
        hb_fill_rect(c, 68, 38, 344, 1, COL_BTN_EDGE);
        hb_fill_rect(c, 68, 235, 344, 1, COL_BTN_EDGE);
        draw_text(c, 240, 62, "MODE", 14, 1, COL_WHITE, 1);
        for (int i = 0; i < 9; ++i) {
            int col = i & 1, row = i >> 1;
            int x = 78 + col * 164, y = 74 + row * 29;
            const char *label = i < 8 ? g_modes[i].label : "CLOSE";
            draw_button(c, x, y, 158, 24, label, false,
                        i == 8 ? COL_AMBER : COL_WHITE);
        }
    } else if (g_overlay == OV_MENU) {
        hb_fill_rect(c, 76, 44, 328, 178, COL_PANEL);
        hb_fill_rect(c, 76, 44, 328, 1, COL_BTN_EDGE);
        hb_fill_rect(c, 76, 221, 328, 1, COL_BTN_EDGE);
        draw_text(c, 240, 68, "MENU", 14, 1, COL_WHITE, 1);
        draw_button(c, 86, 84, 146, 32, "HOLD", g_hold, COL_WHITE);
        draw_button(c, 240, 84, 146, 32, "RESET VIEW", false, COL_WHITE);
        draw_button(c, 86, 124, 146, 32, "CLOSE", false, COL_WHITE);
        draw_button(c, 240, 124, 146, 32, "EXIT", false, COL_RED);
    }
}

/* ---- actions ------------------------------------------------------------------------ */

static void cycle_span(void)
{
    int n = (int)(sizeof g_span_steps / sizeof g_span_steps[0]);
    int idx = 0;
    for (int i = 0; i < n; ++i)
        if (g_span_steps[i] >= g_span_hz) {
            idx = i;
            break;
        }
    idx = (idx + 1) % n;
    g_span_hz = g_span_steps[idx];
    g_span_set_until = hb_millis() + 1500u;
    civ_scope_span(g_span_hz);
}

static void cycle_tilt(void)
{
    g_tilt_idx = (uint8_t)((g_tilt_idx + 1u) % 3u);
}

static void cycle_filter(void)
{
    g_filter = (uint8_t)(g_filter >= 3u ? 1u : g_filter + 1u);
    uint8_t mode, data;
    current_mode(&mode, &data);
    civ_set_mode(mode_to_civ(mode), g_filter);
    char msg[8] = { 'F', 'I', 'L', ' ', (char)('0' + g_filter), 0 };
    set_toast(msg, hb_millis());
}

static bool handle_overlay_touch(int x, int y, bool *exit_app)
{
    if (g_overlay == OV_BAND) {
        for (int i = 0; i < 12; ++i) {
            int col = i & 1, row = i >> 1;
            int bx = 66 + col * 176, by = 60 + row * 29;
            if (!in_rect(x, y, bx, by, 170, 24))
                continue;
            if (i == 11) {
                g_overlay = OV_NONE;
            } else {
                civ_set_frequency(g_bands[i].hz);
                g_overlay = OV_NONE;
            }
            return true;
        }
    } else if (g_overlay == OV_MODE) {
        for (int i = 0; i < 9; ++i) {
            int col = i & 1, row = i >> 1;
            int bx = 78 + col * 164, by = 74 + row * 29;
            if (!in_rect(x, y, bx, by, 158, 24))
                continue;
            if (i == 8) {
                g_overlay = OV_NONE;
            } else {
                civ_set_mode(g_modes[i].code, g_filter);
                g_overlay = OV_NONE;
            }
            return true;
        }
    } else if (g_overlay == OV_MENU) {
        if (in_rect(x, y, 86, 84, 146, 32)) {
            g_hold = !g_hold;
            g_overlay = OV_NONE;
            return true;
        }
        if (in_rect(x, y, 240, 84, 146, 32)) {
            g_tilt_idx = 1u;
            g_use_3d = true;
            g_overlay = OV_NONE;
            return true;
        }
        if (in_rect(x, y, 86, 124, 146, 32)) {
            g_overlay = OV_NONE;
            return true;
        }
        if (in_rect(x, y, 240, 124, 146, 32)) {
            *exit_app = true;
            return true;
        }
    }
    return false;
}

static void handle_touch(int x, int y, bool *exit_app)
{
    if (g_overlay != OV_NONE) {
        (void)handle_overlay_touch(x, y, exit_app);
        return;
    }

    if (in_rect(x, y, 292, 74, 66, 20)) {
        cycle_span();
        return;
    }
    if (in_rect(x, y, 366, 74, 54, 20)) {
        cycle_tilt();
        return;
    }
    if (in_rect(x, y, 426, 74, 50, 20)) {
        g_hold = !g_hold;
        return;
    }

    for (int i = 0; i < 5; ++i) {
        int bx = 8 + i * 94;
        if (!in_rect(x, y, bx, 228, 88, 42))
            continue;
        switch (i) {
        case 0: g_overlay = OV_BAND; break;
        case 1: g_overlay = OV_MODE; break;
        case 2: cycle_filter(); break;
        case 3: g_use_3d = !g_use_3d; break;
        case 4: g_overlay = OV_MENU; break;
        default: break;
        }
        return;
    }
}

static void render(hb_canvas *c)
{
    hb_clear(c, COL_BG);
    draw_main_ui(c);
    draw_overlay(c);
}

int main(void)
{
    if (!hb_gfx_open())
        return 0;
    fw_operating_mode_change_dispatch(0);
    hb_input_set_grab(1);

    build_palette();
    g_orig_scope_on = SCOPE_CTRL_ON != 0;
    uint32_t hs = SCOPE_CTRL_HALF;
    g_orig_span_hz = (hs >= 1000u && hs <= 500000u) ? hs : 25000u;
    g_span_hz = g_orig_span_hz;

    bool exit_prev = false;
    hb_touch prev_touch = { 0 };
    uint32_t now = hb_millis();
    for (int r = 0; r < WF_H; ++r)
        for (int x = 0; x < WF_W; ++x)
            g_wf[r][x] = (uint8_t)(16u + ((r * 5u + x * 3u) & 3u));
    g_last_draw_ms = now;
    g_last_scan_ms = now;

    for (;;) {
        now = hb_millis();
        if (hb_exit_requested())
            break;

        if (!SCOPE_CTRL_ON && g_scope_retries < 12u &&
            (int32_t)(now - g_scope_retry_at) >= 0) {
            civ_scope_on(1);
            g_scope_retries++;
            g_scope_retry_at = now + 400u;
        }

        if ((uint32_t)(now - g_last_scan_ms) >= SCAN_STEP_MS) {
            read_scope();
            g_last_scan_ms = now;
        }

        bool exit_now = hb_key_down(HB_KEY_EXIT);
        bool exit_edge = exit_now && !exit_prev;
        exit_prev = exit_now;
        if (exit_edge) {
            if (g_overlay != OV_NONE) {
                g_overlay = OV_NONE;
            } else {
                break;
            }
        }

        hb_touch t;
        hb_touch_read(&t);
        bool exit_app = false;
        if (t.down && !prev_touch.down)
            handle_touch(t.x, t.y, &exit_app);
        prev_touch = t;
        if (exit_app)
            break;

        if ((uint32_t)(now - g_last_draw_ms) >= DRAW_STEP_MS) {
            render(hb_gfx_canvas());
            hb_gfx_present();
            g_frames++;
            g_last_draw_ms = now;
        }
        hb_yield();
    }

    if (g_span_hz != g_orig_span_hz)
        civ_scope_span(g_orig_span_hz);
    if (!g_orig_scope_on)
        civ_scope_on(0);
    hb_gfx_close();
    return 0;
}

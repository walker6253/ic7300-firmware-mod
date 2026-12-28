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
#define FW_MULTI_CALL_SITE    0x20052f24u
#define FW_MULTI_ORIGINAL     0x20018ed0u
#define FW_MULTI_COUNTER      0x1du

#define WF_W                  456
#define WF_H                  140
#define D3_TRACES             33
#define D3_STEP               3
#define D3_BASE               0
#define D3_EDGE_BASE          12
#define D3_QUIET              (D3_BASE + 4)
#define D3_RIBBON             3
#define D3_X0                 0
#define D3_Y0                 38
#define D3_W                  432
#define D3_H                  166
#define D3_SS                 1
#define D3_SH                 (D3_H * D3_SS)
#define D3_TINT               255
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
#define COL_GRID              HB_RGB(44, 56, 72)
#define COL_WALL              HB_RGB(34, 44, 58)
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
    500u, 1000u, 2500u, 5000u, 10000u, 25000u, 50000u, 100000u, 250000u
};

static const uint8_t g_tilt_deg[] = { 30u, 38u, 48u };
static const uint16_t g_rf_scales[] = { 330u, 440u, 580u };

static const char *const g_smeter_labels[17] = {
    "S0", "S1", "S2", "S3", "S4", "S5", "S6", "S7", "S8", "S9",
    "S9+10", "S9+20", "S9+30", "S9+40", "S9+50", "S9+60", "S9+60"
};

static hb_color g_ramp[256];
static hb_color g_pal_fill[8][256];
static hb_color g_pal_ridge[8][256];
static hb_color g_pal_noise[8];

static uint8_t g_wf[WF_H][WF_W];
static uint8_t g_view_wf[WF_H][WF_W];
static uint8_t g_wf_lv[WF_H][D3_W];
static uint32_t g_wf_center[WF_H];
static uint32_t g_wf_half[WF_H];
static uint32_t g_cache_center;
static uint32_t g_cache_half;
static bool g_cache_valid;
static unsigned g_wf_head;
static int32_t g_d3_peak[W];
static bool g_d3_peak_valid;
static uint32_t g_d3_peak_ms;
static hb_color g_d3_ss[D3_W * D3_SH];
static uint8_t g_overlay;
static bool g_use_3d = true;
static bool g_hold;
static uint8_t g_tilt_idx = 1u;
static uint8_t g_rf_idx = 1u;
static uint32_t g_span_hz = 25000u;
static uint32_t g_orig_span_hz = 25000u;
static uint32_t g_last_hw_half = 25000u;
static bool g_orig_scope_on;
static uint8_t g_filter = 1u;
static uint32_t g_last_scan_ms;
static uint32_t g_last_draw_ms;
static uint32_t g_scope_retry_at;
static uint32_t g_span_set_until;
static uint8_t g_scope_retries;
static char g_toast[24];
static uint32_t g_toast_until;
static uint8_t g_multi_seen;
static uint32_t g_multi_orig_insn;
static volatile int g_multi_capture;
static volatile int g_multi_patched;
static volatile int g_multi_pending;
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

static void __attribute__((used, noinline)) spectrum_multi_hook(void)
{
    volatile uint8_t *r = fw_fp_regs;
    uint8_t current = r[FW_MULTI_COUNTER];
    if (!g_multi_capture) {
        FW_FN(FW_MULTI_ORIGINAL, void, (void))();
        return;
    }
    int delta = (int8_t)(uint8_t)(current - g_multi_seen);
    g_multi_seen = current;
    fw_fp_latched[FW_MULTI_COUNTER] = current;
    g_multi_pending += delta;
}

static void sync_instruction_line(uint32_t addr)
{
    uint32_t line = addr & ~31u;
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(line) : "memory");
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 1" :: "r"(line) : "memory");
    __asm__ volatile("dsb\n\tisb" ::: "memory");
}

static void multi_hook_install(void)
{
    volatile uint32_t *site = (volatile uint32_t *)FW_MULTI_CALL_SITE;
    g_multi_orig_insn = *site;
    if ((g_multi_orig_insn & 0xff000000u) != 0xeb000000u)
        return;
    int32_t diff = (int32_t)((uint32_t)&spectrum_multi_hook -
                             (FW_MULTI_CALL_SITE + 8u));
    if (diff < -(1 << 25) || diff >= (1 << 25))
        return;
    *site = 0xeb000000u | (((uint32_t)(diff >> 2)) & 0x00ffffffu);
    sync_instruction_line(FW_MULTI_CALL_SITE);
    g_multi_patched = 1;
    g_multi_seen = fw_fp_regs[FW_MULTI_COUNTER];
    fw_fp_latched[FW_MULTI_COUNTER] = g_multi_seen;
    g_multi_capture = 1;
}

static void multi_hook_restore(void)
{
    g_multi_capture = 0;
    if (!g_multi_patched)
        return;
    *(volatile uint32_t *)FW_MULTI_CALL_SITE = g_multi_orig_insn;
    sync_instruction_line(FW_MULTI_CALL_SITE);
    g_multi_patched = 0;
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

/* The 3D scene follows the perspective-trace approach used by OpenX6X00's
 * waterfall: shaped rows, floor-cut traces, depth scaling and a per-column
 * horizon so traces in front cover those behind them. The code below is an
 * independent RGB565 implementation for the IC-7300 SDK. */

static inline hb_color dim565(hb_color c, unsigned a)
{
    if (a >= 256u)
        return c;
    unsigned r = (c >> 11) & 31u;
    unsigned g = (c >> 5) & 63u;
    unsigned b = c & 31u;
    r = (r * a) >> 8;
    g = (g * a) >> 8;
    b = (b * a) >> 8;
    return (hb_color)((r << 11) | (g << 5) | b);
}

static inline hb_color light565(hb_color c)
{
    unsigned r5 = (c >> 11) & 31u;
    unsigned g6 = (c >> 5) & 63u;
    unsigned b5 = c & 31u;
    unsigned r = (r5 << 3) | (r5 >> 2);
    unsigned g = (g6 << 2) | (g6 >> 4);
    unsigned b = (b5 << 3) | (b5 >> 2);
    r += (255u - r) / 3u;
    g += (255u - g) / 3u;
    b += (255u - b) / 3u;
    return HB_RGB(r, g, b);
}

static void build_palette(void)
{
    static const uint8_t stops[8][3] = {
        { 0, 16, 72 },   { 0, 48, 192 }, { 0, 144, 255 }, { 0, 224, 192 },
        { 64, 240, 64 }, { 216, 240, 0 }, { 255, 160, 0 }, { 255, 48, 0 }
    };

    for (int i = 0; i < 256; ++i) {
        int pos = i * 7;
        int seg = pos / 255;
        int t = pos % 255;
        if (seg >= 7) {
            seg = 6;
            t = 255;
        }
        int r = stops[seg][0] +
                ((int)stops[seg + 1][0] - stops[seg][0]) * t / 255;
        int g = stops[seg][1] +
                ((int)stops[seg + 1][1] - stops[seg][1]) * t / 255;
        int b = stops[seg][2] +
                ((int)stops[seg + 1][2] - stops[seg][2]) * t / 255;
        g_ramp[i] = HB_RGB(r, g, b);
    }

    for (int d = 0; d < 8; ++d) {
        int tq = d * 256 / 7;
        int fog = 256 - (tq * 150) / 256;
        int fill_bright = fog;
        for (int i = 0; i < 256; ++i) {
            g_pal_ridge[d][i] = dim565(light565(g_ramp[i]), (unsigned)fog);
            g_pal_fill[d][i] = blend565(
                COL_PANEL, dim565(g_ramp[i], (unsigned)fill_bright), D3_TINT);
        }
        g_pal_noise[d] = dim565(g_ramp[D3_QUIET / 2], (unsigned)fill_bright);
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

static inline int shape_height(int v, int lo, int hi, int scale)
{
    if (v <= lo || hi <= lo)
        return 0;
    if (v < hi)
        return ((v - lo) * D3_EDGE_BASE) / (hi - lo);
    int h = D3_EDGE_BASE + (((v - hi) * scale) >> 8);
    return h > 255 ? 255 : h;
}

/* Seven-tap smoothing keeps the noise floor calm while a narrow CW carrier is
 * restored from its raw sample, so one-pixel signals stay tall. */
static void shape_buffer(const uint8_t *raw, uint8_t *out)
{
    static const uint8_t k[7] = { 1, 6, 15, 20, 15, 6, 1 };
    uint16_t hist[256] = { 0 };
    uint8_t full[WF_W];

    for (int i = 0; i < WF_W; ++i)
        hist[raw[i]]++;

    int floor = 0;
    unsigned n = 0;
    while (floor < 255) {
        n += hist[floor];
        if (n >= WF_W * 3u / 4u)
            break;
        floor++;
    }
    int lo_floor = floor + 4;
    int hi_floor = floor + 12;
    if (lo_floor > 255) lo_floor = 255;
    if (hi_floor > 255) hi_floor = 255;
    int scale = g_rf_scales[g_rf_idx];

    for (int i = 0; i < WF_W; ++i) {
        int sum = 0;
        for (int j = -3; j <= 3; ++j) {
            int p = i + j;
            if (p < 0) p = 0;
            if (p >= WF_W) p = WF_W - 1;
            sum += k[j + 3] * raw[p];
        }
        int h = shape_height((sum + 32) >> 6, lo_floor, hi_floor, scale);
        if (raw[i] > hi_floor) {
            int p = shape_height(raw[i], lo_floor, hi_floor, scale);
            if (p > h)
                h = p;
        }
        full[i] = (uint8_t)h;
    }

    for (int x = 0; x < D3_W; ++x) {
        int pos = x * (WF_W - 1) * 256 / (D3_W - 1);
        int i0 = pos >> 8;
        int frac = pos & 255;
        int i1 = i0 < WF_W - 1 ? i0 + 1 : i0;
        out[x] = (uint8_t)((full[i0] * (unsigned)(256 - frac) +
                            full[i1] * (unsigned)frac + 128u) >> 8);
    }
}

/* Re-map one captured row from its centre/span to the currently displayed
 * frequency axis. This keeps old rows aligned while tuning or changing span. */
static void map_row_to_view(unsigned row, uint32_t view_center,
                            uint32_t view_half, uint8_t *out)
{
    uint32_t row_half = g_wf_half[row];
    uint32_t row_center = g_wf_center[row];
    if (!row_half) {
        for (int x = 0; x < WF_W; ++x)
            out[x] = 0;
        return;
    }
    if (view_center == row_center && view_half == row_half) {
        for (int x = 0; x < WF_W; ++x)
            out[x] = g_wf[row][x];
        return;
    }

    int64_t row_lo = (int64_t)row_center - row_half;
    int64_t row_hi = (int64_t)row_center + row_half;
    int64_t view_lo = (int64_t)view_center - view_half;
    int64_t view_hi = (int64_t)view_center + view_half;
    if (row_hi <= view_lo || row_lo >= view_hi || !view_half) {
        for (int x = 0; x < WF_W; ++x)
            out[x] = 0;
        return;
    }

    int64_t base_q8 = (view_lo - row_lo) * (WF_W - 1) * 256 /
                      ((int64_t)row_half * 2);
    int64_t step_q8 = (int64_t)view_half * 256 / row_half;
    const int64_t last_q8 = (WF_W - 1) << 8;

    for (int x = 0; x < WF_W; ++x) {
        int64_t pos_q8 = base_q8 + x * step_q8;
        if (pos_q8 < 0 || pos_q8 > last_q8) {
            out[x] = 0;
            continue;
        }
        int i0 = (int)(pos_q8 >> 8);
        int frac = (int)(pos_q8 & 255);
        int i1 = i0 < WF_W - 1 ? i0 + 1 : i0;
        unsigned a = g_wf[row][i0];
        unsigned b = g_wf[row][i1];
        out[x] = (uint8_t)((a * (unsigned)(256 - frac) +
                            b * (unsigned)frac + 128u) >> 8);
    }
}

static void ensure_view_cache(uint32_t center, uint32_t half)
{
    if (!half)
        half = 1;
    if (g_cache_valid && g_cache_center == center && g_cache_half == half)
        return;

    for (int r = 0; r < WF_H; ++r) {
        map_row_to_view((unsigned)r, center, half, g_view_wf[r]);
        shape_buffer(g_view_wf[r], g_wf_lv[r]);
    }
    g_cache_center = center;
    g_cache_half = half;
    g_cache_valid = true;
}

static void read_scope(void)
{
    if (g_hold)
        return;
    uint32_t cap_half = SCOPE_UI_HALF;
    if (cap_half < 1000u || cap_half > 500000u)
        cap_half = SCOPE_CTRL_HALF;
    if (cap_half < 1000u || cap_half > 500000u)
        cap_half = g_span_hz;
    uint32_t cap_center = SCOPE_UI_CENTER;
    if (cap_center < 100000u || cap_center > 100000000u)
        cap_center = current_frequency();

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
    g_wf_center[g_wf_head] = cap_center;
    g_wf_half[g_wf_head] = cap_half;
    if (g_cache_valid && g_cache_center == cap_center &&
        g_cache_half == cap_half) {
        for (int x = 0; x < WF_W; ++x)
            g_view_wf[g_wf_head][x] = dst[x];
        shape_buffer(g_view_wf[g_wf_head], g_wf_lv[g_wf_head]);
    } else {
        g_cache_valid = false;
    }
    g_wf_head++;
    if (g_wf_head >= WF_H)
        g_wf_head = 0;
}

static int wf_peak(void)
{
    const uint8_t *p = g_view_wf[wf_row_age(0)];
    int peak = 0;
    for (int i = 0; i < WF_W; ++i)
        if ((int)p[i] > peak) peak = p[i];
    return peak;
}

typedef struct {
    int hv_q8;
    int amp_q8;
    int rise_q8;
    int shrink_q8;
    int cx;
} d3_scene;

static inline int tilt_level(void)
{
    return g_tilt_idx == 0 ? 2 : (g_tilt_idx == 1 ? 5 : 8);
}

static void scene_init(d3_scene *sc)
{
    int t = tilt_level();
    sc->hv_q8 = D3_SH << 8;
    sc->amp_q8 = sc->hv_q8 * (75 - 4 * t) / 100;
    sc->rise_q8 = sc->hv_q8 - sc->amp_q8 - (4 << 8);
    sc->shrink_q8 = (90 - 5 * t) * 256 / 100;
    sc->cx = D3_W / 2;
}

static inline int d3_s_at(const d3_scene *sc, int tq)
{
    return 256 - (((256 - sc->shrink_q8) * tq) >> 8);
}

static inline int d3_foot_at(const d3_scene *sc, int tq)
{
    return (sc->hv_q8 - (2 << 8)) - ((sc->rise_q8 * tq) >> 8);
}

static inline int d3_project_x(const d3_scene *sc, int x, int s_q8)
{
    return ((sc->cx << 8) + (x - sc->cx) * s_q8) >> 8;
}

typedef struct {
    hb_color *pixels;
    int stride;
} d3_target;

static inline void d3_pixel(d3_target *t, int x, int y,
                            hb_color color, unsigned alpha)
{
    if ((unsigned)x >= (unsigned)D3_W ||
        (unsigned)y >= (unsigned)D3_SH ||
        !alpha)
        return;
    hb_color *p = t->pixels + y * t->stride + x;
    *p = alpha >= 255u ? color : blend565(*p, color, alpha);
}

static void d3_line_fade(d3_target *t, int x0, int y0, int x1, int y1,
                         hb_color color, int op0, int op1)
{
    int dx = x1 - x0, dy = y1 - y0;
    int adx = dx < 0 ? -dx : dx;
    int ady = dy < 0 ? -dy : dy;
    int steps = adx > ady ? adx : ady;
    if (steps <= 0) {
        d3_pixel(t, x0, y0, color, (unsigned)(op0 > op1 ? op0 : op1));
        return;
    }

    int xstep = (dx << 16) / steps;
    int ystep = (dy << 16) / steps;
    int ostep = ((op1 - op0) << 16) / steps;
    int xq = x0 << 16, yq = y0 << 16, oq = op0 << 16;
    for (int i = 0; i <= steps; ++i, xq += xstep, yq += ystep, oq += ostep) {
        int ix = xq >> 16, iy = yq >> 16;
        unsigned fx = (unsigned)((xq >> 8) & 255);
        unsigned fy = (unsigned)((yq >> 8) & 255);
        unsigned op = (unsigned)(oq >> 16);
        if (op > 255u) op = 255u;
        unsigned a00 = op * (256u - fx) * (256u - fy) >> 16;
        unsigned a01 = op * fx * (256u - fy) >> 16;
        unsigned a10 = op * (256u - fx) * fy >> 16;
        unsigned a11 = op * fx * fy >> 16;
        d3_pixel(t, ix, iy, color, a00);
        d3_pixel(t, ix + 1, iy, color, a01);
        d3_pixel(t, ix, iy + 1, color, a10);
        d3_pixel(t, ix + 1, iy + 1, color, a11);
    }
}

static void d3_join(d3_target *t, int x, int ya_q8, int yb_q8,
                    int thickness, hb_color color, unsigned op)
{
    int lo = ya_q8 < yb_q8 ? ya_q8 : yb_q8;
    int hi = (ya_q8 > yb_q8 ? ya_q8 : yb_q8) + (thickness << 8);
    int y0 = lo >> 8;
    int y1 = (hi + 255) >> 8;
    if (y0 < 0) y0 = 0;
    if (y1 > D3_SH) y1 = D3_SH;
    for (int y = y0; y < y1; ++y) {
        int p0 = y << 8, p1 = (y + 1) << 8;
        int a = (p1 < hi ? p1 : hi) - (p0 > lo ? p0 : lo);
        if (a <= 0)
            continue;
        unsigned alpha = op * (unsigned)(a > 256 ? 256 : a) >> 8;
        d3_pixel(t, x, y, color, alpha);
    }
}

static inline int d3_fade(int tq)
{
    return 256 - (204 * tq >> 8);
}

static inline int d3_op(int op)
{
    op *= D3_SS;
    return op > 255 ? 255 : op;
}

static void draw_grid(d3_target *t, const d3_scene *sc)
{
    int foot_f = d3_foot_at(sc, 0);
    int s_back = sc->shrink_q8;
    int foot_b = d3_foot_at(sc, 256);
    int left_b = d3_project_x(sc, 0, s_back);
    int right_b = d3_project_x(sc, D3_W - 1, s_back);
    int amp_back = (sc->amp_q8 * s_back) >> 8;
    int top_b = foot_b - amp_back;
    int fade_back = d3_fade(256);

    for (int k = 0; k <= 4; ++k) {
        int tq = k * 64;
        int s = d3_s_at(sc, tq);
        int foot = d3_foot_at(sc, tq) >> 8;
        int left = d3_project_x(sc, 0, s);
        int right = d3_project_x(sc, D3_W - 1, s);
        int op = ((k == 0 ? 230 : 153) * d3_fade(tq)) >> 8;
        d3_line_fade(t, left, foot, right, foot,
                     COL_GRID, d3_op(op), d3_op(op));
    }

    int foot_f_px = foot_f >> 8;
    int foot_b_px = foot_b >> 8;
    d3_line_fade(t, 0, foot_f_px, left_b, foot_b_px,
                 COL_GRID, d3_op(204), d3_op((204 * fade_back) >> 8));
    d3_line_fade(t, D3_W - 1, foot_f_px, right_b, foot_b_px,
                 COL_GRID, d3_op(204), d3_op((204 * fade_back) >> 8));

    for (int k = 1; k <= 4; ++k) {
        int yb = foot_b - amp_back * k / 4;
        d3_line_fade(t, left_b, yb >> 8, right_b, yb >> 8,
                     COL_WALL, d3_op(108), d3_op(108));
    }
    int corner_op = d3_op(124);
    d3_line_fade(t, left_b, foot_b >> 8, left_b, top_b >> 8,
                 COL_WALL, corner_op, corner_op);
    d3_line_fade(t, right_b, foot_b >> 8, right_b, top_b >> 8,
                 COL_WALL, corner_op, corner_op);
}

static void d3_trace(d3_target *t, const d3_scene *sc, const uint8_t *lv,
                     int tq, int depth, int mesh, int16_t *horizon,
                     int32_t *front_q8)
{
    int s = 256;
    int foot_q8 = d3_foot_at(sc, tq);
    int amp_s_q8 = (sc->amp_q8 * s) >> 8;
    int foot_px = foot_q8 >> 8;
    int x0 = d3_project_x(sc, 0, s);
    int x1 = d3_project_x(sc, D3_W - 1, s);
    if (x0 < 0) x0 = 0;
    if (x1 >= D3_W) x1 = D3_W - 1;

    hb_color fill_lut[D3_SH + 1];
    for (int k = 0; k <= D3_SH; ++k) {
        int lq8 = amp_s_q8 > 0 ? (k * 255 * 256 + amp_s_q8 / 2) / amp_s_q8 : 0;
        int l = lq8 >> 8;
        if (l > 255) l = 255;
        fill_lut[k] = g_pal_fill[depth][l];
    }

    int step_q8 = (256 * 256) / s;
    int u_q8 = (sc->cx << 8) + ((x0 - sc->cx) * 65536) / s;
    int prev = -1;
    int quiet = mesh ? D3_QUIET : 0;

    for (int x = x0; x <= x1; ++x, u_q8 += step_q8) {
        int i0 = u_q8 >> 8;
        int i1 = (u_q8 + step_q8) >> 8;
        if (i0 < 0) i0 = 0;
        if (i0 >= D3_W) i0 = D3_W - 1;
        if (i1 < i0) i1 = i0;
        if (i1 >= D3_W) i1 = D3_W - 1;

        int v;
        if (i1 > i0 + 1) {
            v = lv[i0];
            for (int i = i0 + 1; i < i1; ++i)
                if (lv[i] > v) v = lv[i];
        } else if (i1 > i0) {
            int frac = u_q8 & 255;
            v = lv[i0] + ((((int)lv[i1] - lv[i0]) * frac + 128) >> 8);
            if (v < 0) v = 0;
            if (v > 255) v = 255;
        } else {
            v = lv[i0];
        }

        int top_q8 = foot_q8 - ((v * amp_s_q8) >> 8);
        if (front_q8)
            front_q8[x] = top_q8 < 0 ? 0 : top_q8;
        if (v == 0) {
            prev = -1;
            continue;
        }

        if (quiet && v <= quiet) {
            int top = top_q8 >> 8;
            if (top >= horizon[x]) {
                prev = -1;
                continue;
            }
            if (top < 0) top = 0;
            int bottom = foot_px + 1;
            if (bottom > horizon[x]) bottom = horizon[x];
            if (bottom > top + D3_RIBBON) bottom = top + D3_RIBBON;
            d3_pixel(t, x, top, g_pal_ridge[depth][v], 255);
            for (int y = top + 1; y < bottom; ++y)
                d3_pixel(t, x, y, g_pal_noise[depth], 255);
            horizon[x] = (int16_t)top;
            prev = top + 1;
            continue;
        }
        if (!mesh && v <= D3_QUIET) {
            prev = -1;
            continue;
        }

        int top = top_q8 >> 8;
        if (top >= horizon[x]) {
            prev = -1;
            continue;
        }
        unsigned top_cov = top_q8 < 0 ? 255u : (unsigned)(256 - (top_q8 & 255));
        if (top < 0) {
            top = 0;
            top_cov = 255u;
        }
        int bottom = foot_px + 1;
        if (bottom > horizon[x]) bottom = horizon[x];
        if (bottom <= top) {
            prev = -1;
            continue;
        }

        int r0 = prev >= 0 ? (top + 1 < prev ? top + 1 : prev) : top + 1;
        int r1 = prev >= 0 ? (top + 1 > (prev < bottom - 1 ? prev : bottom - 1)
                             ? top + 1
                             : (prev < bottom - 1 ? prev : bottom - 1))
                           : top + 1;
        hb_color ridge = g_pal_ridge[depth][v];

        d3_pixel(t, x, top, ridge, top_cov);
        for (int y = r0; y < top; ++y)
            d3_pixel(t, x, y, ridge, 255);
        int y = top + 1;
        int ridge_end = r1 + 1;
        if (ridge_end > bottom) ridge_end = bottom;
        for (; y < ridge_end; ++y)
            d3_pixel(t, x, y, ridge, 255);

        for (; y < bottom; ++y) {
            int k = foot_px - y;
            if (k < 0) k = 0;
            if (k > D3_SH) k = D3_SH;
            d3_pixel(t, x, y, fill_lut[k], 255);
        }
        horizon[x] = (int16_t)(r0 < top ? r0 : top);
        prev = top + 1;
    }
}

static void draw_peaks(d3_target *t, const d3_scene *sc, int32_t *front_q8)
{
    int floor_q8 = (sc->hv_q8 - (2 << 8));
    uint32_t now = hb_millis();
    if (!g_d3_peak_valid) {
        for (int x = 0; x < D3_W; ++x)
            g_d3_peak[x] = front_q8[x] >= 0 ? front_q8[x] : floor_q8;
        g_d3_peak_ms = now;
        g_d3_peak_valid = true;
        return;
    }

    uint32_t dt = now - g_d3_peak_ms;
    if (dt > 250u) dt = 250u;
    g_d3_peak_ms = now;
    int fall = (int)((dt * 90u * (unsigned)sc->amp_q8 + 127500u) / 255000u);
    hb_color peak_col = light565(HB_RGB(255, 72, 36));

    int last_x = -1, last_peak = 0, last_height = 0;
    for (int x = 0; x < D3_W; ++x) {
        if (front_q8[x] < 0) {
            last_x = -1;
            continue;
        }
        int p = g_d3_peak[x] + fall;
        if (p > front_q8[x]) p = front_q8[x];
        if (p > floor_q8) p = floor_q8;
        g_d3_peak[x] = p;
        int height = front_q8[x] - p;
        if (last_x >= 0 && (height > 255 || last_height > 255)) {
            d3_join(t, x, last_peak, p, D3_SS, peak_col, 140);
        }
        last_x = x;
        last_peak = p;
        last_height = height;
    }
}

static void draw_newest(d3_target *t, int32_t *front_q8)
{
    const hb_color accent = HB_RGB(255, 72, 36);
    for (int x = 0; x < D3_W; ++x) {
        if (front_q8[x] < 0)
            continue;
        int prev = x > 0 && front_q8[x - 1] >= 0 ? front_q8[x - 1] : front_q8[x];
        int top = prev < front_q8[x] ? prev : front_q8[x];
        int bot = prev > front_q8[x] ? prev : front_q8[x];
        int y0 = (top >> 8) - 2 * D3_SS;
        int y1 = (bot >> 8) + 2 * D3_SS + 2;
        if (y0 < 0) y0 = 0;
        if (y1 >= D3_SH) y1 = D3_SH - 1;
        for (int y = y0; y <= y1; ++y)
            d3_pixel(t, x, y, accent, 102);
    }
    for (int x = 0; x < D3_W; ++x) {
        if (front_q8[x] < 0)
            continue;
        int prev = x > 0 && front_q8[x - 1] >= 0 ? front_q8[x - 1] : front_q8[x];
        d3_join(t, x, prev, front_q8[x], 2 * D3_SS, accent, 255);
    }
}

static inline hb_color average565(hb_color a, hb_color b)
{
    unsigned r = (((a >> 11) & 31u) + ((b >> 11) & 31u) + 1u) >> 1;
    unsigned g = (((a >> 5) & 63u) + ((b >> 5) & 63u) + 1u) >> 1;
    unsigned bl = ((a & 31u) + (b & 31u) + 1u) >> 1;
    return (hb_color)((r << 11) | (g << 5) | bl);
}

static void draw_surface_3d(hb_canvas *c)
{
    d3_target target = { g_d3_ss, D3_SH };
    hb_color *clear = target.pixels;
    for (int i = 0; i < D3_W * D3_SH; ++i)
        clear[i] = COL_BG;

    d3_scene sc;
    scene_init(&sc);
    draw_grid(&target, &sc);

    int16_t horizon[D3_W];
    int32_t front_q8[D3_W];
    for (int x = 0; x < D3_W; ++x) {
        horizon[x] = D3_SH;
        front_q8[x] = -1;
    }

    for (int i = 0; i < D3_TRACES; ++i) {
        unsigned age = (unsigned)(i * D3_STEP);
        int tq = i * 256 / (D3_TRACES - 1);
        int depth = i * 7 / (D3_TRACES - 1);
        int mesh = i == 0 || (i & 1) == 0;
        d3_trace(&target, &sc, g_wf_lv[wf_row_age(age)], tq, depth, mesh,
                 horizon, i == 0 ? front_q8 : 0);
    }
    draw_peaks(&target, &sc, front_q8);
    draw_newest(&target, front_q8);

    for (int y = 0; y < D3_H; ++y) {
#if D3_SS == 1
        hb_color *dst = c->pixels + (D3_Y0 + y) * c->stride + D3_X0;
        for (int x = 0; x < D3_W; ++x)
            dst[x] = g_d3_ss[y * D3_SH + x];
#else
        hb_color *a = g_d3_ss + y * D3_SS * D3_SH;
        hb_color *b = a + D3_SH;
        hb_color *dst = c->pixels + (D3_Y0 + y) * c->stride + D3_X0;
        for (int x = 0; x < D3_W; ++x)
            dst[x] = average565(a[x], b[x]);
#endif
    }
}

static void draw_surface_2d(hb_canvas *c)
{
    const int x0 = D3_X0, y0 = D3_Y0, ph = D3_H;
    for (int yy = 0; yy < ph; ++yy) {
        unsigned age = (unsigned)(yy * (WF_H - 1)) / (ph - 1);
        const uint8_t *src = g_view_wf[wf_row_age(age)];
        hb_color *dst = c->pixels + (y0 + yy) * c->stride + x0;
        for (int x = 0; x < D3_W; ++x) {
            int pos = x * (WF_W - 1) * 256 / (D3_W - 1);
            int i0 = pos >> 8;
            int frac = pos & 255;
            int i1 = i0 < WF_W - 1 ? i0 + 1 : i0;
            unsigned val = ((unsigned)src[i0] * (unsigned)(256 - frac) +
                            (unsigned)src[i1] * (unsigned)frac) >> 8;
            unsigned idx = (val * 255u + 80u) / 160u;
            if (idx > 255u) idx = 255u;
            dst[x] = g_ramp[idx];
        }
    }
}

static int passband_width_hz(void)
{
    uint8_t mode, data;
    current_mode(&mode, &data);
    (void)data;
    switch ((mode & 0xf0u) >> 4) {
    case 0x0:
    case 0x1:
        return g_filter == 1 ? 2400 : (g_filter == 2 ? 1800 : 3000);
    case 0x2:
    case 0x3:
        return g_filter == 1 ? 500 : (g_filter == 2 ? 300 : 1200);
    case 0x4:
    case 0x5:
        return g_filter == 1 ? 500 : (g_filter == 2 ? 300 : 1200);
    case 0x6:
        return 9000;
    case 0x7:
        return 15000;
    default:
        return 2400;
    }
}

static void draw_vfo_overlay(hb_canvas *c, uint32_t half)
{
    const hb_color vfo = HB_RGB(255, 32, 32);
    int band = passband_width_hz();
    int bw = (int)((int64_t)band * D3_W / ((int64_t)half * 2));
    if (bw > D3_W / 4)
        bw = D3_W / 4;
    if (bw < 1)
        bw = 1;
    int cx = D3_X0 + D3_W / 2;
    int x1 = cx - bw / 2;
    int x2 = x1 + bw;
    if (x1 < D3_X0) x1 = D3_X0;
    if (x2 > D3_X0 + D3_W) x2 = D3_X0 + D3_W;

    for (int y = D3_Y0; y < D3_Y0 + D3_H; ++y) {
        hb_color *row = c->pixels + y * c->stride;
        for (int x = x1; x < x2; ++x)
            row[x] = blend565(row[x], vfo, 51);
    }
    hb_fill_rect(c, cx, D3_Y0, 2, D3_H, vfo);
}

/* ---- UI ----------------------------------------------------------------------------- */

static bool in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void draw_button(hb_canvas *c, int x, int y, int w, int h,
                        const char *label, bool active, hb_color text)
{
    hb_color fill = active ? HB_RGB(10, 38, 16) : COL_BTN;
    hb_color edge = active ? HB_RGB(48, 228, 98) : COL_BTN_EDGE;
    hb_fill_rect(c, x, y, w, h, fill);
    hb_fill_rect(c, x, y, w, 1, edge);
    hb_fill_rect(c, x, y + h - 1, w, 1, edge);
    hb_fill_rect(c, x, y, 1, h, edge);
    hb_fill_rect(c, x + w - 1, y, 1, h, edge);
    hb_fill_rect(c, x, y, 2, 2, COL_BG);
    hb_fill_rect(c, x + w - 2, y, 2, 2, COL_BG);
    hb_fill_rect(c, x, y + h - 2, 2, 2, COL_BG);
    hb_fill_rect(c, x + w - 2, y + h - 2, 2, 2, COL_BG);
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

static void draw_sidebar(hb_canvas *c)
{
    char span[12];
    format_span(span, g_span_hz);

    char tilt[8];
    char *tp = tilt;
    tp = put_uint(tp, g_tilt_deg[g_tilt_idx]);
    *tp = 0;

    hb_fill_rect(c, 432, 37, 1, 168, HB_RGB(31, 37, 42));
    draw_text(c, 439, 82, "SPAN", 11, 1, COL_WHITE, 0);
    draw_plus_minus(c, 439, 103, COL_GREEN);
    draw_text(c, 451, 103, span, 12, 1, COL_GREEN, 0);
    hb_fill_rect(c, 439, 114, 33, 1, HB_RGB(54, 63, 69));

    draw_text(c, 439, 136, "TILT", 11, 1, g_use_3d ? COL_WHITE : COL_DIM, 0);
    int tw = draw_text(c, 439, 156, tilt, 12, 1,
                       g_use_3d ? COL_GREEN : COL_DIM, 0);
    draw_degree(c, 439 + tw + 2, 146, g_use_3d ? COL_GREEN : COL_DIM);
    hb_fill_rect(c, 439, 166, 33, 1, HB_RGB(54, 63, 69));

    draw_text(c, 439, 190, "HOLD", 11, 1, g_hold ? COL_GREEN : COL_WHITE, 0);
    hb_fill_rect(c, 439, 197, 31, 1, g_hold ? COL_GREEN : HB_RGB(54, 63, 69));
}

static void draw_top_bar(hb_canvas *c, int peak)
{
    uint32_t hz = current_frequency();
    uint8_t mode, data;
    current_mode(&mode, &data);
    bool tx = ((*(volatile uint8_t *)FW_TX_ADDR) >> 7) != 0;

    hb_fill_rect(c, 0, 0, W, 37, COL_BG);
    hb_fill_rect(c, 0, 36, W, 1, HB_RGB(37, 46, 51));

    hb_fill_rect(c, 5, 3, 32, 30, COL_BG);
    hb_fill_rect(c, 5, 3, 32, 1, HB_RGB(28, 102, 56));
    hb_fill_rect(c, 5, 32, 32, 1, HB_RGB(28, 102, 56));
    hb_fill_rect(c, 5, 3, 1, 30, HB_RGB(28, 102, 56));
    hb_fill_rect(c, 36, 3, 1, 30, HB_RGB(28, 102, 56));
    draw_text(c, 21, 24, tx ? "TX" : "RX", 14, 1,
              tx ? COL_RED : COL_GREEN, 1);

    hb_fill_rect(c, 42, 3, 42, 30, COL_BG);
    hb_fill_rect(c, 42, 3, 42, 1, HB_RGB(53, 62, 68));
    hb_fill_rect(c, 42, 32, 42, 1, HB_RGB(53, 62, 68));
    hb_fill_rect(c, 42, 3, 1, 30, HB_RGB(53, 62, 68));
    hb_fill_rect(c, 83, 3, 1, 30, HB_RGB(53, 62, 68));
    draw_text(c, 63, 24, mode_name(mode, data), 12, 1, COL_WHITE, 1);

    hb_fill_rect(c, 89, 3, 40, 30, COL_BG);
    hb_fill_rect(c, 89, 3, 40, 1, HB_RGB(53, 62, 68));
    hb_fill_rect(c, 89, 32, 40, 1, HB_RGB(53, 62, 68));
    hb_fill_rect(c, 89, 3, 1, 30, HB_RGB(53, 62, 68));
    hb_fill_rect(c, 128, 3, 1, 30, HB_RGB(53, 62, 68));
    draw_text(c, 109, 24, band_name(hz), 12, 1, COL_WHITE, 1);

    char freq[20];
    format_frequency(freq, hz);
    draw_frequency_hd(c, 135, 30, freq);

    hb_fill_rect(c, 270, 7, 1, 26, HB_RGB(40, 48, 54));
    draw_text(c, 281, 25, selected_vfo() ? "VFO B" : "VFO A", 14, 1, COL_WHITE, 0);
    hb_fill_rect(c, 321, 7, 1, 26, HB_RGB(40, 48, 54));

    unsigned seg = ((unsigned)peak * 12u + 80u) / 160u;
    if (seg > 12u) seg = 12u;
    for (unsigned i = 0; i < 12u; ++i) {
        int x = 330 + (int)i * 7;
        hb_color col = i < seg ? COL_GREEN : HB_RGB(53, 60, 65);
        hb_fill_rect(c, x, 13, 5, 11, col);
    }

    unsigned label_seg = seg * 16u / 12u;
    if (label_seg > 16u) label_seg = 16u;
    draw_text(c, 474, 20, g_smeter_labels[label_seg], 12, 1, COL_WHITE, 2);
    draw_text(c, 474, 34, "AGC-M", 11, 1, COL_DIM, 2);
}

static void draw_main_ui(hb_canvas *c)
{
    uint32_t hz = current_frequency();
    uint32_t half = g_span_hz;
    uint32_t center = SCOPE_UI_CENTER ? SCOPE_UI_CENTER : hz;
    uint32_t stock_half = SCOPE_UI_HALF;
    if (stock_half >= 500u && !g_overlay &&
        (int32_t)(g_span_set_until - hb_millis()) <= 0 &&
        stock_half != g_last_hw_half) {
        g_last_hw_half = stock_half;
        g_span_hz = stock_half < 500u ? 500u : stock_half;
    }
    half = g_span_hz;
    uint32_t low = center > half ? center - half : 0u;
    uint32_t high = center + half;

    ensure_view_cache(center, half);
    int peak = wf_peak();

    draw_top_bar(c, peak);

    if (g_use_3d) {
        draw_surface_3d(c);
    } else {
        hb_fill_rect(c, D3_X0, D3_Y0, D3_W, D3_H, HB_RGB(1, 4, 8));
        draw_surface_2d(c);
    }
    draw_vfo_overlay(c, half);

    draw_sidebar(c);

    char left[16], mid[16], right[16];
    format_mhz4(left, low);
    format_mhz4(mid, center);
    format_mhz4(right, high);
    draw_text(c, 24, 214, left, 14, 1, COL_WHITE, 0);
    draw_text(c, 216, 214, mid, 14, 1, COL_WHITE, 1);
    draw_text(c, 408, 214, right, 14, 1, COL_WHITE, 2);
    hb_fill_rect(c, 215, 203, 2, 8, COL_GREEN);

    static const char *const keys[] = {
        "BAND", "MODE", "FILTER", "3D", "RF", "MENU"
    };
    for (int i = 0; i < 6; ++i) {
        int x = 10 + i * 77;
        bool active = (i == 3 && g_use_3d) ||
                      (i == 0 && g_overlay == OV_BAND) ||
                      (i == 1 && g_overlay == OV_MODE) ||
                      (i == 5 && g_overlay == OV_MENU);
        draw_button(c, x, 224, 72, 43, keys[i], active, COL_WHITE);
    }

    if (g_toast[0] && (int32_t)(g_toast_until - hb_millis()) > 0) {
        int tw = text_width(g_toast, 12, 1);
        hb_fill_rect(c, 216 - tw / 2 - 5, 188, tw + 10, 14, HB_RGB(10, 15, 19));
        draw_text(c, 216, 198, g_toast, 12, 1, COL_AMBER, 1);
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

static int span_index(void)
{
    int n = (int)(sizeof g_span_steps / sizeof g_span_steps[0]);
    for (int i = 0; i < n; ++i) {
        if (g_span_steps[i] >= g_span_hz)
            return i;
    }
    return n - 1;
}

static void set_span_index(int idx)
{
    int n = (int)(sizeof g_span_steps / sizeof g_span_steps[0]);
    if (idx < 0) idx = 0;
    if (idx >= n) idx = n - 1;
    uint32_t next = g_span_steps[idx];
    if (next == g_span_hz)
        return;
    g_span_hz = next;
    g_span_set_until = hb_millis() + 1500u;
    g_d3_peak_valid = false;
    uint32_t hw_half = g_span_hz < 5000u ? 5000u : g_span_hz;
    if (hw_half != g_last_hw_half) {
        g_last_hw_half = hw_half;
        civ_scope_span(hw_half);
    }
}

static void cycle_span(void)
{
    int n = (int)(sizeof g_span_steps / sizeof g_span_steps[0]);
    set_span_index((span_index() + 1) % n);
}

static void adjust_span_steps(int delta)
{
    if (delta > 20) delta = 20;
    if (delta < -20) delta = -20;
    set_span_index(span_index() + delta);
}

static void cycle_tilt(void)
{
    g_tilt_idx = (uint8_t)((g_tilt_idx + 1u) % 3u);
    g_d3_peak_valid = false;
}

static void cycle_rf(void)
{
    g_rf_idx = (uint8_t)((g_rf_idx + 1u) % 3u);
    g_cache_valid = false;
    g_d3_peak_valid = false;
    static const char *const msg[] = { "RF LOW", "RF MID", "RF HIGH" };
    set_toast(msg[g_rf_idx], hb_millis());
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
            g_d3_peak_valid = false;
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

    if (in_rect(x, y, 432, 65, 48, 45)) {
        cycle_span();
        return;
    }
    if (in_rect(x, y, 432, 119, 48, 44)) {
        cycle_tilt();
        return;
    }
    if (in_rect(x, y, 432, 168, 48, 38)) {
        g_hold = !g_hold;
        return;
    }

    for (int i = 0; i < 6; ++i) {
        int bx = 10 + i * 77;
        if (!in_rect(x, y, bx, 224, 72, 43))
            continue;
        switch (i) {
        case 0: g_overlay = OV_BAND; break;
        case 1: g_overlay = OV_MODE; break;
        case 2: cycle_filter(); break;
        case 3:
            g_use_3d = !g_use_3d;
            g_d3_peak_valid = false;
            break;
        case 4: cycle_rf(); break;
        case 5: g_overlay = OV_MENU; break;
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
    multi_hook_install();

    build_palette();
    g_orig_scope_on = SCOPE_CTRL_ON != 0;
    uint32_t hs = SCOPE_CTRL_HALF;
    g_orig_span_hz = (hs >= 500u && hs <= 500000u) ? hs : 25000u;
    g_span_hz = g_orig_span_hz < 500u ? 500u : g_orig_span_hz;
    g_last_hw_half = g_orig_span_hz;

    bool exit_prev = false;
    hb_touch prev_touch = { 0 };
    uint32_t now = hb_millis();
    uint32_t init_center = SCOPE_UI_CENTER ? SCOPE_UI_CENTER : current_frequency();
    for (int r = 0; r < WF_H; ++r) {
        for (int x = 0; x < WF_W; ++x)
            g_wf[r][x] = (uint8_t)(16u + ((r * 5u + x * 3u) & 3u));
        g_wf_center[r] = init_center;
        g_wf_half[r] = g_span_hz;
    }
    ensure_view_cache(init_center, g_span_hz);
    g_last_draw_ms = now;
    g_last_scan_ms = now;

    for (;;) {
        now = hb_millis();
        if (hb_exit_requested())
            break;

        if (!SCOPE_CTRL_ON && g_scope_retries < 12u &&
            (int32_t)(now - g_scope_retry_at) >= 0) {
            civ_scope_on(1);
            uint32_t hw_half = g_span_hz < 5000u ? 5000u : g_span_hz;
            if (hw_half != g_last_hw_half) {
                g_last_hw_half = hw_half;
                civ_scope_span(hw_half);
            }
            g_scope_retries++;
            g_scope_retry_at = now + 400u;
        }

        if ((uint32_t)(now - g_last_scan_ms) >= SCAN_STEP_MS) {
            read_scope();
            g_last_scan_ms = now;
        }

        int multi_delta;
        __asm__ volatile("cpsid i" ::: "memory");
        multi_delta = g_multi_pending;
        g_multi_pending = 0;
        __asm__ volatile("cpsie i" ::: "memory");
        if (multi_delta && g_overlay == OV_NONE)
            adjust_span_steps(multi_delta);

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

    if (g_span_hz != g_orig_span_hz || g_last_hw_half != g_orig_span_hz)
        civ_scope_span(g_orig_span_hz);
    if (!g_orig_scope_on)
        civ_scope_on(0);
    multi_hook_restore();
    hb_gfx_close();
    return 0;
}

/* CW DECODE for the IC-7300 (homebrew app, ABI v4 SDK).
 *
 * Decoder: the IC-705 CW decoder core (cw-arm.c) - 9-bin Goertzel tone detector +
 * adaptive dot/dash timing state machine, with a lower WIDE silence gate for the
 * IC-7300's lower-level RX tap.  The IC-7300 RX audio tap is 12 kHz mono int16
 * (hb_audio_open); the 705 decoder runs at 8 kHz / 80-sample blocks, so every
 * input sample goes through ICAP's 12k->8k FIR resampler first.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "hb/app.h"
#include "hb/audio.h"
#include "hb/gfx.h"
#include "hb/input.h"
#include "hb/firmware.h"

#include "resample/resample.h"

/* The 705 session ABI: cw_feed(d, pcm, fixed_dot) plus cw_feed_fixed() and its
 * FixedFilter state (hann-windowed Goertzel with an adaptive floor). */
#define CW_SESSION
#include "cw-arm.c"
#include "cw-audio-spectrum.h"

void *memset(void *dst, int c, size_t n);

#define TEXT_MAX 768
static char g_text[TEXT_MAX];
static int g_len;

static Decoder g_dec;
static icap_resampler g_rs;
static int16_t g_block[80];
static int g_fill;
static uint32_t g_wpm;
static uint32_t g_updates;
uint32_t g_gaps, g_overruns;         /* diagnostics, read by the emulator test */
static bool g_hold;
static int g_hold_len;

/* ---- 705 CW receive page (cw-j140-lab.c rx_page_layout) ---------------------------
 * The 705 lays the decoded text out by pixel width, not character count: a row holds
 * RX_WIDTH = (287-8-2)*64 = 277 px of the size-15 face, lines break at the last space
 * when possible, and once a fifth line appears the whole first line is dropped so the
 * newest text lands on the bottom row. We keep the same live/held page pair the 705
 * has (HOLD shows the frozen copy). */
enum { RX_ROWS = 4, RX_TEXT = 384, RX_WIDTH = (287 - 8 - 2) * 64 };
typedef struct {
    unsigned length, rows;
    unsigned short start[RX_ROWS], length_at[RX_ROWS];
    char text[RX_TEXT];
} RxPage;
static RxPage g_page, g_held_page;

/* ---- filter modes (same enum + defaults as the 705 lab session) ------------------ */
enum { FILTER_WIDE, FILTER_AUTO, FILTER_FIX, TRACK_DELAY = 4 };
enum { SETUP_NONE, SETUP_FILTER };
enum { INITIAL_HZ = 600, MIN_LEVEL = 350, LEVEL_STEP = 250, MAX_LEVEL = 9850 };

static FixedFilter g_rx_filter;
static CwAudioSpectrum g_spectrum_work;
static int16_t g_delay[TRACK_DELAY][80];
static unsigned g_delay_head;
static unsigned g_pitch, g_strength, g_candidate, g_quiet;
static unsigned g_filter_mode = FILTER_FIX;
static unsigned g_fix_hz = INITIAL_HZ;
static unsigned g_threshold = MIN_LEVEL;
static unsigned g_manual_threshold;

static unsigned peak_pitch(const uint8_t *levels, unsigned bin)
{
    unsigned center = 300 + 50 * bin;
    if (!bin || bin + 1 == CW_SPECTRUM_BINS)
        return center;
    int left = levels[bin - 1], right = levels[bin + 1];
    int slope = right - left, curve = 2 * levels[bin] - left - right;
    int magnitude = slope < 0 ? -slope : slope;
    unsigned step = 5 * magnitude > 3 * curve ? 20 : 5 * magnitude > curve ? 10 : 0;
    return slope < 0 ? center - step : center + step;
}

static unsigned pitch_bin(unsigned pitch) { return (pitch - 300 + 25) / 50; }

static void track_pitch(const uint8_t *levels)
{
    unsigned best = 0, sum = 0;
    for (unsigned i = 0; i < CW_SPECTRUM_BINS; ++i) {
        if (levels[i] > levels[best])
            best = i;
        sum += levels[i];
    }
    unsigned peak = levels[best];
    if (g_strength > 2)
        g_strength -= 2;
    if (peak < 78 || peak < sum / CW_SPECTRUM_BINS + 42) {
        if (g_quiet < 10)
            ++g_quiet;
        g_candidate = 0;
        return;
    }
    unsigned previous = g_pitch ? pitch_bin(g_pitch) : 0;
    if (!g_pitch || g_quiet == 10 || (peak >= g_strength + 24 && g_candidate == best + 1)) {
        g_pitch = peak_pitch(levels, best);
        g_strength = peak;
        g_candidate = 0;
    } else {
        if (levels[previous] > g_strength)
            g_strength = levels[previous];
        g_candidate = peak >= g_strength + 24 ? best + 1 : 0;
    }
    g_quiet = 0;
}

static void reset_decoder(void)
{
    memset(&g_dec, 0, sizeof g_dec);
    memset(&g_rx_filter, 0, sizeof g_rx_filter);
    memset(g_delay, 0, sizeof g_delay);
    g_delay_head = 0;
    g_pitch = g_strength = g_candidate = g_quiet = 0;
    cw_spectrum_reset(&g_spectrum_work);
    g_fill = 0;
}

static void decoder_setting_change(unsigned mode, unsigned hz, unsigned threshold, unsigned manual)
{
    if (mode != g_filter_mode || hz != g_fix_hz ||
        (mode != FILTER_WIDE && (threshold != g_threshold || manual != g_manual_threshold))) {
        reset_decoder();
    }
    g_filter_mode = mode;
    g_fix_hz = hz;
    g_threshold = threshold;
    g_manual_threshold = manual;
}

/* Called with one complete 8 kHz, 80-sample block. Mirrors the 705 session's worker. */
static unsigned g_speed_mode, g_locked_dot;
static unsigned speed_dot(void) { return g_speed_mode ? g_locked_dot : 0; }

static void scope_push_block(void);
static void spectrum_record(const uint8_t *levels);

static uint32_t decode_block(void)
{
    uint8_t levels[CW_SPECTRUM_BINS];
    int new_row = cw_spectrum_feed(&g_spectrum_work, g_block, levels);
    if (new_row)
        spectrum_record(levels);
    unsigned setting = (g_manual_threshold ? 0 : FIXED_AUTO_LEVEL) | (g_threshold << 16);
    unsigned pitch = g_fix_hz;
    unsigned n;

    if (g_filter_mode == FILTER_AUTO) {
        unsigned previous = g_pitch;
        if (new_row)
            track_pitch(levels);
        pitch = g_pitch;
        int changed_station = previous && pitch_bin(pitch) != pitch_bin(previous);
        if (changed_station) {
            memset(&g_dec, 0, sizeof g_dec);
            g_rx_filter.peak = 0;
            g_rx_filter.noise = 0;
            g_rx_filter.marks = 0;
        }
        int16_t *delayed = g_delay[g_delay_head];
        unsigned verify = (setting & FIXED_AUTO_LEVEL) ? FIXED_AUTO_TRACK : 0;
        n = pitch ? cw_feed_fixed(&g_dec, delayed, &g_rx_filter, setting | pitch | verify, speed_dot()) : 0;
        for (unsigned j = 0; j < 80; ++j)
            delayed[j] = g_block[j];
        g_delay_head = (g_delay_head + 1) % TRACK_DELAY;
    } else if (g_filter_mode == FILTER_FIX) {
        n = cw_feed_fixed(&g_dec, g_block, &g_rx_filter, setting | g_fix_hz, speed_dot());
    } else {
        n = cw_feed(&g_dec, g_block, speed_dot());
    }
    return n;
}

static void *mem_move(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (d < s) {
        while (n--)
            *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--)
            *--d = *--s;
    }
    return dst;
}

/* Stock TX flag: while transmitting the RX tap can carry our own CW sidetone. */
#define FW_TX ((*(volatile uint8_t *)0x203902d4u) >> 7)
/* Stock KEYER transmit-memory screen: M1-M8 stored CW messages and EDIT/SET. */
#define FW_KEYER_MEMORY_SCREEN 0x0du

static unsigned receive_advance(unsigned char ch)
{
    /* J140's stock size-15 typeface advances in 1/64 pixels (same table as the 705). */
    static const uint16_t letters[] = {
        800,710,681,808,618,564,804,802,328,431,738,562,1060,826,868,654,868,715,574,619,806,741,1118,743,736,626
    };
    if (ch >= 'A' && ch <= 'Z')
        return letters[ch - 'A'];
    if (ch >= '0' && ch <= '9')
        return 629;
    switch (ch) {
    case ' ': return 293;
    case '.': case ',': case ':': return 313;
    case '?': return 596;
    case '/': return 480;
    case '=': return 629;
    case '-': return 319;
    case '\'': return 215;
    case '"': return 380;
    default: return 780;
    }
}

static void rx_page_reset(RxPage *p)
{
    p->length = p->rows = 0;
    for (unsigned i = 0; i < RX_ROWS; ++i)
        p->start[i] = p->length_at[i] = 0;
}

static void rx_page_copy(RxPage *to, const RxPage *from)
{
    to->length = from->length;
    to->rows = from->rows;
    for (unsigned i = 0; i < RX_ROWS; ++i) {
        to->start[i] = from->start[i];
        to->length_at[i] = from->length_at[i];
    }
    for (unsigned i = 0; i < from->length; ++i)
        to->text[i] = from->text[i];
}

static void rx_page_layout(RxPage *p)
{
    for (;;) {
        unsigned start = 0, row = 0, first_next = 0;
        for (unsigned i = 0; i < RX_ROWS; ++i)
            p->start[i] = p->length_at[i] = 0;
        while (start < p->length && row < RX_ROWS) {
            unsigned remaining = p->length - start, n = 0, width = 0;
            while (n < remaining) {
                width += receive_advance((unsigned char)p->text[start + n]);
                if (width > RX_WIDTH)
                    break;
                ++n;
            }
            if (remaining > n && p->text[start + n] != ' ') {
                unsigned split = n;
                while (split && p->text[start + split] != ' ')
                    --split;
                if (split)
                    n = split;
            }
            if (!n)
                n = 1;
            p->start[row] = start;
            p->length_at[row++] = n;
            start += n;
            if (start < p->length && p->text[start] == ' ')
                ++start;
            if (row == 1)
                first_next = start;
        }
        p->rows = row;
        if (start == p->length)
            return;
        /* The fifth line starts a new bottom row: discard a whole first row. */
        for (unsigned i = first_next; i < p->length; ++i)
            p->text[i - first_next] = p->text[i];
        p->length -= first_next;
    }
}

static void rx_page_append(RxPage *p, char ch)
{
    if (p->length < RX_TEXT)
        p->text[p->length++] = ch;
    rx_page_layout(p);
}

static void append_decoded(uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        char ch = g_dec.output[i];
        if (g_len >= TEXT_MAX - 1) {
            /* drop the oldest line */
            int cut = 0;
            while (cut < g_len - 1 && g_text[cut] != '\n')
                cut++;
            if (g_text[cut] == '\n')
                cut++;
            mem_move(g_text, g_text + cut, (size_t)(g_len - cut));
            g_len -= cut;
        }
        g_text[g_len++] = ch;
        rx_page_append(&g_page, (ch >= 32 && ch <= 126) ? ch : ' ');
        g_updates++;
    }
}

static void feed_audio(const int16_t *in, int n)
{
    for (int i = 0; i < n; i++) {
        int16_t out;
        if (!icap_resample_push(&g_rs, in[i], &out))
            continue;
        g_block[g_fill++] = out;
        if (g_fill < 80)
            continue;
        g_fill = 0;
        scope_push_block();
        uint32_t got = decode_block();
        if (got)
            append_decoded(got);
        g_wpm = g_dec.dot ? (uint32_t)(120 / g_dec.dot) : 0;
    }
}

/* ---- display: the IC-705 CW DECODE page ----------------------------------------
 *
 * Layout, font sizes, colours and positions are taken from the IC-705 lab session
 * (samples/cw-j140-lab.c, cw_lab_draw / cw_lab_scope_draw) and measured against the
 * 705 screenshot docs/images/native-demos/cw-19.png. The glyphs come from the same
 * TrueType face the 705 uses (ICOMp_UD_Medium_JP, chunk1 of the 7300 firmware).
 */

#define TITLE_TOP 149
#define BODY_BOTTOM 238
#define PANEL_BOTTOM 272
#define SET_Y 241
#define KEY_STEP 96
#define KEY_W 93
#define KEY_H 29
#define HOLD_X 98
#define SCOPE_X 291
#define SCOPE_Y 176
#define SCOPE_W 184
#define SCOPE_H 60
#define WAVE_W 88
#define FFT_X (387 - SCOPE_X)
#define FFT_W 87
#define FFT_H 27
#define HISTORY (SCOPE_H - FFT_H)
#define SPEED_X 331
#define PICK_X 12
#define PICK_W 86
#define PICK_Y 217
#define PICK_H 21

#include "font705.h"
#include "strip705.h"
#include "cw-scope-pixels.h"

static const uint16_t color_title_bg = 0x2941;   /* 41,40,41 */
static const uint16_t color_border = 0x4a49;     /* 74,73,74 */
static const uint16_t color_white = 0xffff;

/* ---- UI state, shared with the touch handler (main_tail.c) ---------------------- */
enum { SPEED_AUTO, SPEED_LOCK, SPEED_MANUAL };
#define SETUP_THRESH 2
enum { COLOR_FFT, COLOR_WAVE, COLOR_RX, COLOR_COUNT };
static const uint32_t color_default[COLOR_COUNT] = {0x5ae7ffffu, 0x00ff00ffu, 0x00dc00ffu};

static unsigned g_menu_two, g_adjust, g_setup, g_speed_picker;
static unsigned g_auto_dot;
static unsigned g_color_open, g_color_item, g_color_channel;
static uint32_t g_colors[COLOR_COUNT];
static unsigned g_tracked_hz;

static uint16_t rgb565(uint32_t rgba)
{
    return (uint16_t)(((rgba >> 16) & 0xf800u) | ((rgba >> 13) & 0x07e0u) | ((rgba >> 11) & 0x001fu));
}

static uint32_t display_color(unsigned item)
{
    return g_colors[item] ? g_colors[item] : color_default[item];
}

static uint16_t color_rx(void)   { return rgb565(display_color(COLOR_RX)); }
static uint16_t color_wave(void) { return rgb565(display_color(COLOR_WAVE)); }
static uint16_t color_fft(void)  { return rgb565(display_color(COLOR_FFT)); }

/* ---- the 705 scope buffers ---------------------------------------------------- */
typedef struct { int16_t low, high; } WaveRange;
static WaveRange g_scope[80];
static unsigned g_scope_next, g_scope_count, g_scope_pending;
static WaveRange g_scope_partial;
static uint8_t g_spec_rows[HISTORY][CW_SPECTRUM_BINS];
static unsigned g_spec_next, g_spec_count;
static int16_t g_wave_low, g_wave_high;

static uint16_t g_scope_canvas[SCOPE_H][SCOPE_W];

/* ---- scope capture (mirrors the 705 worker's per-sample bookkeeping) ---------- */
void scope_push_block(void)
{
    /* 705 keeps 80 groups of 64 samples = 640 ms at 8 kHz. */
    for (unsigned i = 0; i < 80; i++) {
        int16_t v = g_block[i];
        if (!g_scope_pending) {
            g_scope_partial.low = v;
            g_scope_partial.high = v;
        } else {
            if (v < g_scope_partial.low)
                g_scope_partial.low = v;
            if (v > g_scope_partial.high)
                g_scope_partial.high = v;
        }
        if (++g_scope_pending == 64) {
            g_scope[g_scope_next++] = g_scope_partial;
            if (g_scope_next == 80)
                g_scope_next = 0;
            if (g_scope_count < 80)
                ++g_scope_count;
            g_scope_pending = 0;
        }
    }
}

void spectrum_record(const uint8_t *levels)
{
    for (unsigned bin = 0; bin < CW_SPECTRUM_BINS; ++bin)
        g_spec_rows[g_spec_next][bin] = levels[bin];
    if (++g_spec_next == HISTORY)
        g_spec_next = 0;
    if (g_spec_count < HISTORY)
        ++g_spec_count;
}

/* ---- font ---------------------------------------------------------------------- */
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

static int text_width(const char *s, int size)
{
    const Font705Glyph *g = font_of(size);
    int w = 0;
    while (*s)
        w += glyph_advance(g, *s++);
    return (w + 32) >> 6;
}

/* Blend an 8-bit coverage value into an RGB565 pixel (source-over, opaque colour). */
static inline uint16_t blend565(uint16_t dst, uint16_t src, unsigned a)
{
    unsigned sr = (src >> 11) & 31, sg = (src >> 5) & 63, sb = src & 31;
    unsigned dr = (dst >> 11) & 31, dg = (dst >> 5) & 63, db = dst & 31;
    unsigned r = (sr * a + dr * (255 - a)) / 255;
    unsigned g = (sg * a + dg * (255 - a)) / 255;
    unsigned b = (sb * a + db * (255 - a)) / 255;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* Draw `len` characters with the 705 face. x/baseline in screen pixels; advance is 1/64 px. */
static void draw_text_705_n(hb_canvas *c, int x, int baseline, const char *s, int len,
                            int size, uint16_t color, int centred)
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

/* Draw text with the 705 face. x/baseline in screen pixels; advance is 1/64 px. */
static void draw_text_705(hb_canvas *c, int x, int baseline, const char *s, int size,
                          uint16_t color, int centred)
{
    int len = 0;
    while (s[len])
        len++;
    draw_text_705_n(c, x, baseline, s, len, size, color, centred);
}

/* ---- 705-identical key tiles --------------------------------------------------- */
static void draw_key_box(hb_canvas *c, int x, int y)
{
    for (int row = 0; row < KEY_H; row++) {
        int yy = y + row;
        if ((unsigned)yy >= (unsigned)c->h)
            continue;
        hb_color *dst = c->pixels + yy * c->stride;
        unsigned level;
        if (row == 0)
            level = 74;
        else if (row == KEY_H - 1)
            level = 49;
        else
            level = (unsigned)(42 - (row * 26) / (KEY_H - 1));
        if (level < 16)
            level = 16;
        uint16_t v = (uint16_t)(((level >> 3) << 11) | ((level >> 2) << 5) | (level >> 3));
        for (int col = 0; col < KEY_W; col++) {
            int xx = x + col;
            if ((unsigned)xx >= (unsigned)c->w)
                continue;
            uint16_t colr = v;
            if (row != 0 && row != KEY_H - 1 && (col == 0 || col == KEY_W - 1))
                colr = (uint16_t)(0x4a49);
            dst[xx] = colr;
        }
    }
}

static void draw_key_label(hb_canvas *c, const char *text, unsigned column, uint16_t color)
{
    int size = text[0] && text[1] && text[2] && text[3] && text[4] && text[5] &&
               text[6] && text[7] ? 15 : 17;
    draw_text_705(c, 48 + (int)column * KEY_STEP, SET_Y + 20, text, size, color, 1);
}

/* ---- waveform / spectrum / waterfall ------------------------------------------- */
static unsigned power_at_705(const uint8_t *levels, unsigned scaled)
{
    unsigned bin = scaled >> 8, frac = scaled & 255;
    return bin == CW_SPECTRUM_BINS - 1 ? levels[bin]
           : (levels[bin] * (256 - frac) + levels[bin + 1] * frac) >> 8;
}

static void scope_draw(void)
{
    /* chronological window, oldest first, exactly as cw_lab_scope_draw builds `points` */
    WaveRange points[80];
    /* partial is a flag (0 or 1), as in the 705 (live && scope_pending). g_scope_pending is
     * the number of samples collected into the in-progress group (0..63); using that value
     * directly left points[80-partial .. 78] uninitialised -- the right edge of the waveform
     * showed stale stack data and appeared frozen. */
    unsigned count = g_scope_count, partial = g_scope_pending != 0;
    for (unsigned x = 0; x < 80 - partial; ++x) {
        unsigned at = x + count + partial;
        unsigned index = at - 80 + (count == 80 ? g_scope_next : 0);
        points[x] = at < 80 ? (WaveRange){0, 0}
                            : g_scope[index >= 80 ? index - 80 : index];
    }
    if (partial)
        points[79] = g_scope_partial;

    for (int i = 0; i < SCOPE_H * SCOPE_W; i++)
        ((uint16_t *)g_scope_canvas)[i] = 0;
    for (int y = 0; y < SCOPE_H; y++)
        g_scope_canvas[y][FFT_X] = 0x8c51;

    /* newest history row first, as the 705 scope does (rows[0] = most recent) */
    unsigned newest = g_spec_next;
    unsigned fft_previous = FFT_H - 1;
    for (unsigned x = 0; x < WAVE_W; x++) {
        WaveRange p = points[(x * 80) / WAVE_W];
        int top = 27 - p.high * 26 / 32768;
        int bottom = 27 - p.low * 26 / 32768;
        for (int y = top; y <= bottom; y++)
            if ((unsigned)y < SCOPE_H)
                g_scope_canvas[y][x] = color_wave();
        if (x >= FFT_W)
            continue;
        unsigned position = fft_positions[x];
        unsigned level = g_spec_count
            ? power_at_705(g_spec_rows[(newest + HISTORY - 1) % HISTORY], position) : 0;
        unsigned fft_next = FFT_H - 1 - ((level * (FFT_H - 2) * 257 + 257) >> 16);
        if (!x)
            fft_previous = fft_next;
        unsigned lo = fft_next < fft_previous ? fft_next : fft_previous;
        unsigned hi = fft_next > fft_previous ? fft_next : fft_previous;
        for (unsigned y = lo; y <= hi; y++)
            if (y < SCOPE_H)
                g_scope_canvas[y][FFT_X + x] = color_fft();
        fft_previous = fft_next;
        for (unsigned y = 0; y < g_spec_count && y < HISTORY; y++)
            g_scope_canvas[FFT_H + y][FFT_X + x] =
                waterfall_palette[power_at_705(g_spec_rows[(newest + HISTORY - 1 - y) % HISTORY], position)];
    }
}

/* ---- page --------------------------------------------------------------------- */
/* 705's cw_lab_draw(): same strings, sizes, positions and key columns. */
static void draw_chrome(hb_canvas *c)
{
    /* title strip background: the stock RTTY strip's horizontal gradient (measured on the 705:
     * 8-bit grey rising from 0 at the edges to 49 at the centre) */
    for (int y = TITLE_TOP; y < TITLE_TOP + 16; y++)
        for (int x = 2; x <= 478 && x < c->w; x++) {
            unsigned d = (unsigned)(x < 240 ? 240 - x : x - 240);
            unsigned v = d >= 240 ? 0 : 49u * (240 - d) / 240u;
            c->pixels[y * c->stride + x] =
                (uint16_t)(((v >> 3) << 11) | ((v >> 2) << 5) | (v >> 3));
        }
    for (int x = 2; x <= 478 && x < c->w; x++) {
        c->pixels[TITLE_TOP * c->stride + x] = color_border;
        c->pixels[(TITLE_TOP + 15) * c->stride + x] = color_border;
    }
    for (int y = TITLE_TOP + 16; y < BODY_BOTTOM; y++) {
        c->pixels[y * c->stride + 2] = color_border;
        c->pixels[y * c->stride + 287] = color_border;
        c->pixels[y * c->stride + 382] = color_border;
        c->pixels[y * c->stride + 478] = color_border;
    }
    for (int x = 2; x <= 478; x++)
        c->pixels[(BODY_BOTTOM - 1) * c->stride + x] = color_border;
}

static void draw_scope_window(hb_canvas *c)
{
    scope_draw();
    for (int y = 0; y < SCOPE_H; y++) {
        int yy = SCOPE_Y + y;
        if (yy >= BODY_BOTTOM - 1)
            break;
        for (int x = 0; x < SCOPE_W; x++) {
            int xx = SCOPE_X + x;
            if ((unsigned)xx >= (unsigned)c->w)
                break;
            c->pixels[yy * c->stride + xx] = g_scope_canvas[y][x];
        }
    }
}

/* value digits, 705's `digits()`: write at the end of the range, right aligned */
static char *digits(char *end, unsigned number)
{
    for (; number; ) {
        unsigned next = number / 10;
        *--end = (char)('0' + number - 10 * next);
        number = next;
    }
    return end;
}

static void draw_color_settings(hb_canvas *c)
{
    static const char *const labels[] = {"FFT Scope Color", "Signal Wave Color", "RX Font Color"};
    draw_text_705(c, 240, TITLE_TOP + 12, "CW DECODE SET", 14, color_white, 1);
    for (unsigned i = 0; i < COLOR_COUNT; ++i) {
        unsigned rgb = display_color(i);
        char values[] = "R000 G000 B000";
        digits(values + 4, rgb >> 24);
        digits(values + 9, (rgb >> 16) & 255);
        digits(values + 14, (rgb >> 8) & 255);
        draw_text_705(c, 8, 178 + 16 * (int)i, i == g_color_item ? ">" : " ", 12, color_white, 0);
        draw_text_705(c, 19, 178 + 16 * (int)i, labels[i], 12, color_white, 0);
        /* 705: draw_rgb_line("##", 2, 139, 178+16*i, 12, rgb) */
        draw_text_705(c, 139, 178 + 16 * (int)i, "##", 12, rgb565(rgb), 0);
        draw_text_705(c, 169, 178 + 16 * (int)i, values, 12, color_white, 0);
    }
    /* 705: fill_rect(border, 14, 220, 256, 1) while the colour page is open */
    for (int xx = 14; xx < 14 + 256 && xx < c->w; xx++)
        c->pixels[220 * c->stride + xx] = color_border;
    draw_text_705(c, 14, 234, "0", 10, color_white, 0);
    draw_text_705(c, 252, 234, "255", 10, color_white, 0);
    unsigned level = (display_color(g_color_item) >> (24 - 8 * g_color_channel)) & 255;
    draw_text_705(c, 12 + (int)level, 224, "|", 10, color_white, 0);
    /* 705: draw_key("RGB"+i, 1, i, i == channel ? 53 : 15) -- one letter, green when active */
    static const char *const rgb_keys[] = {"R", "G", "B"};
    for (unsigned i = 0; i < 3; ++i) {
        draw_key_box(c, 2 + (int)i * KEY_STEP, SET_Y);
        draw_key_label(c, rgb_keys[i], i, i == g_color_channel ? color_rx() : color_white);
    }
    draw_key_box(c, 2 + 3 * KEY_STEP, SET_Y);
    draw_key_label(c, "DEF", 3, color_white);
    draw_key_box(c, 2 + 4 * KEY_STEP, SET_Y);
    draw_key_label(c, "SET", 4, color_white);
    draw_text_705(c, 292, 176, "AF 640 ms", 10, color_white, 0);
    draw_text_705(c, 387, 176, "300-1250", 10, color_white, 0);
}

static void draw_picker_row(hb_canvas *c, unsigned selected, const char *const *labels,
                            const unsigned *lengths)
{
    /* 705: fill_rect(title, PICK_X, PICK_Y-15, 3*PICK_W, 15) then 3 boxes */
    for (int yy = PICK_Y - 15; yy < PICK_Y && yy < c->h; yy++)
        for (int xx = PICK_X; xx < PICK_X + 3 * PICK_W && xx < c->w; xx++)
            c->pixels[yy * c->stride + xx] = color_title_bg;
    for (unsigned i = 0; i < 3; ++i) {
        int bx = PICK_X + (int)i * PICK_W;
        for (int yy = PICK_Y; yy < PICK_Y + PICK_H && yy < c->h; yy++)
            for (int xx = bx; xx < bx + PICK_W && xx < c->w; xx++)
                c->pixels[yy * c->stride + xx] =
                    (xx == bx || xx == bx + PICK_W - 1 || yy == PICK_Y || yy == PICK_Y + PICK_H - 1)
                        ? color_border : (i == selected ? color_border : color_title_bg);
        draw_text_705(c, bx + PICK_W / 2, PICK_Y + 14, labels[i], 11, color_white, 1);
        (void)lengths;
    }
}

static void render(void)
{
    hb_canvas *c = hb_gfx_canvas();
    hb_clear(c, HB_BLACK);

    draw_chrome(c);
    draw_scope_window(c);

    if (g_color_open) {
        draw_color_settings(c);
        hb_gfx_present();
        return;
    }

    draw_text_705(c, 240, TITLE_TOP + 12, "CW DECODE", 14, color_white, 1);

    /* green RX text: the 705 receive page (four rows at y=182/198/214/230, size 15),
     * wrapped by pixel width inside the x=287 border and scrolled a whole row at a
     * time. When the speed picker or a setup page is open only the first two rows
     * show, as on the 705. */
    {
        static const int row_y[4] = {182, 198, 214, 230};
        const RxPage *page = g_hold ? &g_held_page : &g_page;
        unsigned visible_rows = (g_speed_picker || g_setup) ? 2u : 4u;
        for (unsigned row = 0; row < page->rows && row < visible_rows; ++row) {
            draw_text_705_n(c, 8, row_y[row], page->text + page->start[row],
                            page->length_at[row], 15, color_rx(), 0);
        }
    }

    /* title strip right side: AUTO/LOCK/MANUAL and speed */
    static const char *const modes[] = {"AUTO", "LOCK", "MANUAL"};
    draw_text_705(c, 392, TITLE_TOP + 12, modes[g_speed_mode], 11, color_white, 1);
    {
        unsigned dot = g_speed_mode == SPEED_LOCK ? g_locked_dot : g_auto_dot;
        unsigned wpm = dot ? 120 / dot : 0;
        char speed[8] = " -- WPM";
        if (wpm) {
            if (wpm >= 100) {
                speed[0] = '1';
                wpm -= 100;
            }
            speed[1] = (unsigned char)((wpm >= 10 || speed[0] != ' ') ? '0' : ' ');
            for (; wpm >= 10; wpm -= 10)
                speed[1]++;
            speed[2] = (char)('0' + wpm);
        }
        draw_text_705(c, 449, TITLE_TOP + 12, speed + (speed[0] == ' ' ? 1 : 0), 11,
                      color_white, 1);
    }

    /* scope labels */
    draw_text_705(c, 292, 176, "AF 640 ms", 10, color_white, 0);
    draw_text_705(c, 387, 176, "300-1250", 10, color_white, 0);

    if (g_hold)
        draw_text_705(c, 10, 162, "HOLD", 11, color_white, 0);

    /* softkeys, 705 page 1 / page 2 / adjust */
    if (g_adjust) {
        draw_key_box(c, 2, SET_Y);            draw_key_label(c, "THRESH", 0, color_white);
        draw_key_box(c, 2 + KEY_STEP, SET_Y); draw_key_label(c, "FILTER", 1, color_white);
        draw_key_box(c, 2 + 2 * KEY_STEP, SET_Y); draw_key_label(c, "SPEED", 2, color_white);
        draw_key_box(c, 2 + 3 * KEY_STEP, SET_Y); draw_key_label(c, "ADJ", 3, color_white);
    } else if (g_menu_two) {
        draw_key_box(c, 2, SET_Y);            draw_key_label(c, "< 2 >", 0, color_white);
        draw_key_box(c, 2 + 3 * KEY_STEP, SET_Y); draw_key_label(c, "ADJ", 3, color_white);
    } else {
        draw_key_box(c, 2, SET_Y);            draw_key_label(c, "< 1 >", 0, color_white);
        draw_key_box(c, 2 + KEY_STEP, SET_Y); draw_key_label(c, "HOLD/CLR", 1, color_white);
        /* key 2 (x = 194) is intentionally empty, as on the 705 page one */
        draw_key_box(c, 2 + 3 * KEY_STEP, SET_Y); draw_key_label(c, "TX MEM", 3, color_white);
    }
    if (!g_adjust) {
        draw_key_box(c, 2 + 4 * KEY_STEP, SET_Y);
        draw_key_label(c, "SET", 4, color_white);
    }

    if (g_speed_picker) {
        static const char *const picks[] = {"AUTO", "LOCK", "MANUAL"};
        static const unsigned pick_len[] = {4, 4, 6};
        draw_text_705(c, PICK_X + 7, PICK_Y - 4, "SPEED", 11, color_white, 0);
        draw_picker_row(c, g_speed_mode, picks, pick_len);
    } else if (g_setup == SETUP_FILTER) {
        if (g_filter_mode == FILTER_FIX) {
            char label[] = "FILTER FIX      HZ";
            digits(label + 15, g_fix_hz);
            draw_text_705(c, PICK_X + 7, PICK_Y - 4, label, 11, color_white, 0);
        } else if (g_filter_mode == FILTER_AUTO) {
            draw_text_705(c, PICK_X + 7, PICK_Y - 4, "FILTER AUTO", 11, color_white, 0);
        } else {
            draw_text_705(c, PICK_X + 7, PICK_Y - 4, "FILTER WIDE", 11, color_white, 0);
        }
        static const char *const flt[] = {"AUTO", "FIX", "WIDE"};
        static const unsigned flt_len[] = {4, 3, 4};
        draw_picker_row(c, g_filter_mode == FILTER_WIDE ? 2 : g_filter_mode - 1, flt, flt_len);
    } else if (g_setup == SETUP_THRESH) {
        char label[] = "THRESH     ";
        digits(label + 11, g_threshold);
        if (g_filter_mode != FILTER_WIDE) {
            draw_text_705(c, PICK_X + 7, PICK_Y - 4, label, 11, color_white, 0);
            draw_text_705(c, 24, 231, g_manual_threshold ? "MANUAL" : "AUTO", 11, color_white, 0);
            draw_text_705(c, 147, 231, "-", 11, color_white, 0);
            draw_text_705(c, 233, 231, "+", 11, color_white, 0);
        } else {
            draw_text_705(c, PICK_X + 7, PICK_Y - 4, "THRESH: AUTO OR FIX", 11, color_white, 0);
        }
    }

    hb_gfx_present();
}

/* ---- 705 touch state machine (cw_lab_touch) ------------------------------------ */
enum { TOUCH_IDLE, TOUCH_OTHER, TOUCH_HOLD };
enum { AUTO, LOCK, MANUAL };

static int hold_elapsed(uint32_t start)
{
    return hb_millis() - start >= 1000u;
}

static void end_hold_touch(int clear_text)
{
    if (clear_text) {
        g_len = 0;
        g_hold = false;
        g_hold_len = 0;
        rx_page_reset(&g_page);
        rx_page_reset(&g_held_page);
        reset_decoder();
        icap_resample_reset(&g_rs);
        g_wpm = 0;
    } else if ((g_hold = !g_hold)) {
        g_hold_len = g_len;
        rx_page_copy(&g_held_page, &g_page);
    }
}

/* One colour-page tap (705's color_touch). */
static int color_touch(unsigned col, int x, int y)
{
    if (col == 4) {
        g_color_open = 0;
    } else if (col == 3) {
        g_colors[g_color_item] = 0;
    } else if (col < 3) {
        g_color_channel = col;
    } else if (x >= 8 && x < 280 && y >= 165 && y < 213) {
        g_color_item = (unsigned)(y - 165) / 16;
    } else if (x >= 14 && x <= 269 && y >= 214 && y < 236) {
        unsigned shift = 24 - 8 * g_color_channel;
        uint32_t rgb = display_color(g_color_item);
        g_colors[g_color_item] =
            (rgb & ~(255u << shift)) | ((uint32_t)(x - 14) << shift);
    } else {
        return 0;
    }
    return 1;
}

/* One tap that is not the hold key: mirrors 705's cw_lab_touch column/area dispatch. */
static void cw_tap(int x, int y)
{
    int bottom = y >= SET_Y && y < SET_Y + KEY_H;
    unsigned col = 5;
    if (bottom)
        for (unsigned k = 0; k < 5; ++k)
            if (x >= 2 + (int)k * KEY_STEP && x < 2 + (int)k * KEY_STEP + KEY_W)
                col = k;
    if (g_color_open) {
        color_touch(col, x, y);
    } else if (!g_adjust && col == 4) {
        g_color_open = 1;
        g_setup = SETUP_NONE;
        g_speed_picker = 0;
    } else if ((x >= SPEED_X && x < 480 && y >= TITLE_TOP && y < TITLE_TOP + 16) ||
               (g_adjust && col == 2)) {
        g_speed_picker ^= 1;
        g_setup = SETUP_NONE;
    } else if ((g_menu_two || g_adjust) && col == 3) {
        g_adjust ^= 1;
        g_setup = SETUP_NONE;
        g_speed_picker = 0;
    } else if (!g_adjust && !g_menu_two && col == 3) {
        g_setup = SETUP_NONE;
        g_speed_picker = 0;
        fw_operating_mode_change_dispatch(FW_KEYER_MEMORY_SCREEN);
    } else if (!g_adjust && col == 0) {
        g_menu_two ^= 1;
        g_setup = SETUP_NONE;
        g_speed_picker = 0;
    } else if ((g_adjust && col < 2) || (!g_speed_picker && y >= SCOPE_Y && y < SCOPE_Y + SCOPE_H &&
               ((x >= SCOPE_X && x < SCOPE_X + WAVE_W) ||
                (x >= SCOPE_X + FFT_X && x < SCOPE_X + FFT_X + FFT_W)))) {
        unsigned next = (g_adjust && col < 2 ? col == 1 : x >= SCOPE_X + FFT_X)
                            ? SETUP_FILTER : SETUP_THRESH;
        if (g_setup == SETUP_FILTER && next == SETUP_FILTER && !bottom && g_fix_hz) {
            unsigned hz = 300 + ((unsigned)(x - (SCOPE_X + FFT_X)) * 95 +
                                 (FFT_W - 1) / 2) / (FFT_W - 1) * 10;
            decoder_setting_change(FILTER_FIX, hz, g_threshold, g_manual_threshold);
        } else {
            g_setup = g_setup == next ? SETUP_NONE : next;
            g_speed_picker = 0;
        }
    } else if (g_speed_picker) {
        if (x >= PICK_X && x < PICK_X + 3 * PICK_W && y >= PICK_Y && y < PICK_Y + PICK_H) {
            unsigned mode = x < PICK_X + PICK_W ? AUTO
                          : x < PICK_X + 2 * PICK_W ? LOCK : MANUAL;
            if (mode == AUTO ||
                (mode == LOCK && (g_speed_mode == LOCK || g_auto_dot)) ||
                (mode == MANUAL && g_dec.dot)) {
                if (mode == LOCK && g_speed_mode != LOCK)
                    g_locked_dot = g_auto_dot;
                g_speed_mode = mode;
            }
        }
        g_speed_picker = 0;
    } else if (g_setup && x >= PICK_X && x < PICK_X + 3 * PICK_W &&
               y >= PICK_Y && y < PICK_Y + PICK_H) {
        unsigned choice = (unsigned)(x - PICK_X) / PICK_W;
        if (g_setup == SETUP_FILTER) {
            unsigned mode = choice == 0 ? FILTER_AUTO : choice == 1 ? FILTER_FIX : FILTER_WIDE;
            unsigned hz = mode == FILTER_FIX ? (g_fix_hz ? g_fix_hz : INITIAL_HZ) : 0;
            decoder_setting_change(mode, hz, g_threshold, g_manual_threshold);
        } else if (g_filter_mode != FILTER_WIDE) {
            unsigned level = g_threshold;
            if (choice == 1 && level > MIN_LEVEL)
                level -= LEVEL_STEP;
            if (choice == 2 && level < MAX_LEVEL)
                level += LEVEL_STEP;
            decoder_setting_change(g_filter_mode, g_fix_hz, level,
                                   choice == 0 ? !g_manual_threshold : g_manual_threshold);
        }
    } else if (g_setup) {
        g_setup = SETUP_NONE;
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
    icap_resample_reset(&g_rs);
    reset_decoder();
    /* like the 705 page: the radio's own main screen stays visible above our panel */
    ((void (*)(unsigned))0x20058098u)(0);
    /* GR3's graphics area covers screen rows from TITLE_TOP down only; with DISP_SEL=3 the
     * rows above it fall outside the area and show the lower layer (GR2 = radio UI). */
    hb_gfx_set_top(TITLE_TOP);
    /* Only own the lower panel: keys (except EXIT) and touches above TITLE_TOP belong to the
     * radio, so frequency / mode / MENU / FUNCTION keep working like the IC-705 overlay. */
    hb_input_set_grab(2);

    hb_touch prev_touch = {0};
    unsigned touch_state = TOUCH_IDLE;
    uint32_t hold_started = 0;
    bool cw_visible = true;
    bool exit_prev = false;

    uint32_t last_draw = 0;
    for (;;) {
        if (hb_exit_requested())
            break;
        g_gaps = hb_audio_gaps();
        g_overruns = hb_audio_overruns();
        int16_t in[240];
        if (!FW_TX) {
            int n = hb_audio_read(in, 240);
            if (n > 0)
                feed_audio(in, n);
        } else {
            hb_audio_read(in, 240);
        }
        if (!g_dec.dot)
            g_auto_dot = 0;
        else if (g_speed_mode == SPEED_AUTO)
            g_auto_dot = g_dec.dot;

        /* EXIT edge, sampled before the overlay update. An EXIT pressed while the radio's own
         * overlay is up belongs to the radio (it closes the menu); only a fresh EXIT edge
         * that arrives while the CW panel is already showing closes the app. */
        bool exit_now = hb_key_down(HB_KEY_EXIT);
        bool exit_edge = exit_now && !exit_prev;
        exit_prev = exit_now;

        /* When the radio shows one of its own overlays (MENU / FUNCTION / mode selection /
         * BAND STACKING REGISTER / dialogs / SET screens), hide the CW panel and hand ALL
         * input back to the radio, exactly like the IC-705 overlay. Back on the plain main
         * screen the panel returns. 0x2039035e = firmware touch page (0 on main screen,
         * 5 MENU, 6 FUNCTION, 1 mode select), 0x2039c584+0 = active dialog, 0x203de17f =
         * current screen id. */
        bool overlay = hb_radio_overlay_active() != 0;
        bool was_hidden = !cw_visible;
        if (overlay && cw_visible) {
            hb_gfx_set_visible(false);
            cw_visible = false;
            prev_touch = (hb_touch){0};
            touch_state = TOUCH_IDLE;
        } else if (!overlay && !cw_visible) {
            hb_gfx_set_visible(true);
            cw_visible = true;
        }
        if (!cw_visible) {
            /* The radio owns everything while an overlay is up; keep decoding in the
             * background and do not react to EXIT/touch until we are back on the main screen. */
            hb_yield();
            continue;
        }

        if (exit_edge && !was_hidden)
            break;

        hb_touch t;
        hb_touch_read(&t);
        int x = t.x, y = t.y;
        /* Ignore touches the radio owns (the partial grab already hides the lower panel from
         * the firmware; anything above TITLE_TOP is handled by the firmware, not us). */
        if (t.down && y < TITLE_TOP)
            t.down = false;
        if (t.down && !prev_touch.down) {
            int hold_key = x >= HOLD_X && x < HOLD_X + KEY_W &&
                           y >= SET_Y && y < SET_Y + KEY_H;
            if (hold_key && !g_menu_two && !g_adjust && !g_color_open) {
                touch_state = TOUCH_HOLD;
                hold_started = hb_millis();
            } else {
                touch_state = TOUCH_OTHER;
                cw_tap(x, y);
            }
        } else if (t.down && touch_state == TOUCH_HOLD && hold_elapsed(hold_started)) {
            int hold_key = x >= HOLD_X && x < HOLD_X + KEY_W &&
                           y >= SET_Y && y < SET_Y + KEY_H;
            if (hold_key) {
                end_hold_touch(1);
                touch_state = TOUCH_OTHER;
            }
        } else if (!t.down && prev_touch.down) {
            if (touch_state == TOUCH_HOLD)
                end_hold_touch(hold_elapsed(hold_started));
            touch_state = TOUCH_IDLE;
        }
        prev_touch = t;

        uint32_t now = hb_millis();
        if (now - last_draw >= 80) {
            render();
            last_draw = now;
        }
        hb_yield();
    }
    hb_audio_close();
    hb_gfx_close();
    return 0;
}

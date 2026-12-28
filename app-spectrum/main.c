/* SPECTRUM — full-screen AMOLED-style 3D RF spectrum app for IC-7300 1.43.
 *
 * This is a standalone SD-card plugin. It reads the stock 1.43 band-scope
 * sweep buffer and never modifies the loader, firmware, or other apps.
 *
 * Controls:
 *   MODE caption: tap to open/close the mode list.
 *   FIL1/2/3 caption: tap to cycle the live filter.
 *   Bottom quick bar: SPAN / 3D / HOLD / TILT / RF / PWR; tap PWR, then
 *   turn MULTI to adjust RF power.
 *   Main frequency: tap to open/close the band list.
 *   Status cards: live firmware switches; matching front-panel keys toggle
 *   the same circuits.
 *   Physical MENU: open/close the full-screen settings menu.
 *   Physical FUNCTION: open/close the stock radio-function shortcuts.
 *   Physical EXIT: close overlays / PWR adjustment, then leave the app.
 */
#include <stdbool.h>
#include <stdint.h>

#include "hb/app.h"
#include "hb/firmware.h"
#include "hb/gfx.h"
#include "hb/input.h"

#include "../app/font705.h"
#include "freq_font.h"
#include "spectrum_palettes.inc"
#include "spectrum_cn_assets.inc"

#define W 480
#define H 272
#define MENU_COLS             4
#define MENU_GRID_X           6
#define MENU_GRID_Y           70
#define MENU_CARD_W           114
#define MENU_CARD_H           60
#define MENU_CARD_GAP_X       4
#define MENU_CARD_GAP_Y       6
#define MENU_CARD_STEP_X      (MENU_CARD_W + MENU_CARD_GAP_X)
#define MENU_CARD_STEP_Y      (MENU_CARD_H + MENU_CARD_GAP_Y)
#define MENU_TAB_X            10
#define MENU_TAB_Y            228
#define MENU_TAB_W            225
#define MENU_TAB_H            36
#define MENU_TAB_STEP         235

#define FUNC_COLS             2
#define FUNC_GRID_X           8
#define FUNC_GRID_Y           52
#define FUNC_CARD_W           228
#define FUNC_CARD_H           47
#define FUNC_CARD_GAP_X       8
#define FUNC_CARD_GAP_Y       6
#define FUNC_CARD_STEP_X      (FUNC_CARD_W + FUNC_CARD_GAP_X)
#define FUNC_CARD_STEP_Y      (FUNC_CARD_H + FUNC_CARD_GAP_Y)

#define QUICK_COUNT           6
#define QUICK_BAR_Y           232
#define QUICK_BAR_H           34
#define FREQUENCY_LABEL_Y     225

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
#define FW_TX_METER_GET       FW_FN(0x20045268u, uint8_t, (int))
#define FW_FUNC_STATE_BASE    0x203de174u
#define FW_FUNC_EXT_BASE      0x203de4ccu
#define FW_POWER_RAW_ADDR     0x203902e1u
#define FW_AGC_STATE_ADDR     0x203902f8u
#define FW_PAMP_STATE_ADDR    0x203902f9u
#define FW_PAMP_SET           FW_FN(0x2002ffc4u, void, (uint8_t))
#define FW_ATT_SET            FW_FN(0x20030000u, void, (uint8_t))
#define FW_TUNER_COMMAND      FW_FN(0x2000e0f4u, int, (int))
#define FW_TUNER_START        FW_FN(0x20066470u, void, (void))
#define FW_AB_TOGGLE          FW_FN(0x200327e0u, int, (void))
#define FW_VM_TOGGLE          FW_FN(0x20032de8u, void, (void))
#define FW_SYSTEM_COMMAND     FW_FN(0x2002edc0u, void, (uint16_t))
#define FW_MULTI_CALL_SITE    0x20052f24u
#define FW_MULTI_ORIGINAL     0x20018ed0u
#define FW_MULTI_COUNTER      0x1du

#define WF_W                  456
#define WF_H                  140
#define D3_TRACES             33
#define D3_STEP               3
#define D3_DEPTH              32
#define D3_SPAN               (D3_DEPTH * D3_STEP)
#define D3_BASE               24
#define D3_QUIET              (D3_BASE + 4)
#define D3_RIBBON             3
#define D3_X0                 0
#define D3_Y0                 94
#define D3_W                  W
#define D3_H                  120
#define D3_SS                 1
#define D3_SW                 (D3_W * D3_SS)
#define D3_SH                 (D3_H * D3_SS)
#define D3_TINT               180
#define D3_BLK                (D3_W / 8 + 1)
#define D3_GLOW_PX            2
#define D3_GLOW_OP            102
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
#define D3_PANEL_24           0x08090cu
#define D3_PANEL              HB_RGB(8, 9, 12)

enum { OV_NONE, OV_BAND, OV_MODE, OV_MENU, OV_FUNCTION };
enum { D3_STRENGTH, D3_WATERFALL, D3_BLUE };
enum { WF_THEME, WF_CLASSIC, WF_GAUSS, WF_GREY, WF_FIRE, WF_ICE, WF_RAINBOW };
enum {
    BP_GEN, BP_CW, BP_DIG, BP_ALL, BP_BCN, BP_BCST, BP_CB, BP_OUT
};
typedef struct {
    uint32_t start;
    uint32_t end;
    uint8_t type;
} band_plan_seg;

/*
 * IARU Region 3 HF/6 m plan plus the international shortwave broadcast
 * bands and CB. Frequencies not covered by a detailed segment use the
 * generic receiver band drawn underneath this table.
 */
static const band_plan_seg g_plan_segments[] = {
    {   153000u,   279000u, BP_BCST },
    {   531000u,  1701000u, BP_BCST },
    {  1800000u,  1830000u, BP_CW  }, {  1830000u,  1840000u, BP_DIG },
    {  1840000u,  2000000u, BP_ALL },
    {  2300000u,  2495000u, BP_BCST },
    {  3200000u,  3400000u, BP_BCST },
    {  3500000u,  3535000u, BP_CW  }, {  3535000u,  3900000u, BP_ALL },
    {  3900000u,  4000000u, BP_BCST },
    {  4750000u,  4995000u, BP_BCST },
    {  5351500u,  5354000u, BP_CW  }, {  5354000u,  5366000u, BP_ALL },
    {  5366000u,  5366500u, BP_DIG },
    {  5900000u,  6200000u, BP_BCST },
    {  7000000u,  7030000u, BP_CW  }, {  7030000u,  7200000u, BP_ALL },
    {  7200000u,  7450000u, BP_BCST },
    {  9400000u,  9900000u, BP_BCST },
    { 10100000u, 10130000u, BP_CW  }, { 10130000u, 10150000u, BP_DIG },
    { 11600000u, 12100000u, BP_BCST },
    { 13570000u, 13870000u, BP_BCST },
    { 14000000u, 14070000u, BP_CW  }, { 14070000u, 14099500u, BP_DIG },
    { 14099500u, 14100500u, BP_BCN }, { 14100500u, 14350000u, BP_ALL },
    { 15100000u, 15800000u, BP_BCST },
    { 17480000u, 17900000u, BP_BCST },
    { 18068000u, 18095000u, BP_CW  }, { 18095000u, 18109500u, BP_DIG },
    { 18109500u, 18110500u, BP_BCN }, { 18110500u, 18168000u, BP_ALL },
    { 18900000u, 19020000u, BP_BCST },
    { 21000000u, 21070000u, BP_CW  }, { 21070000u, 21149500u, BP_DIG },
    { 21149500u, 21150500u, BP_BCN }, { 21150500u, 21450000u, BP_ALL },
    { 21450000u, 21850000u, BP_BCST },
    { 24890000u, 24915000u, BP_CW  }, { 24915000u, 24929500u, BP_DIG },
    { 24929500u, 24930500u, BP_BCN }, { 24930500u, 24990000u, BP_ALL },
    { 25670000u, 26100000u, BP_BCST },
    { 26965000u, 27405000u, BP_CB   },
    { 28000000u, 28070000u, BP_CW  }, { 28070000u, 28190000u, BP_DIG },
    { 28190000u, 28225000u, BP_BCN }, { 28225000u, 29700000u, BP_ALL },
    { 50000000u, 50100000u, BP_CW  }, { 50100000u, 54000000u, BP_ALL },
};
enum {
    FN_NB, FN_NR, FN_NOTCH, FN_COMP,
    FN_MONITOR, FN_VOX, FN_BKIN, FN_TPF, FN_COUNT
};
enum { MENU_SPECTRUM, MENU_SYSTEM, MENU_CAT_COUNT };
enum { TX_THEME_POPUP, TX_THEME_MAIN };

static uint8_t g_d3_color;
static uint8_t g_wf_palette;
static bool g_lang_zh = true;

static const char *const g_d3_color_names_zh[] = {
    "3D 强度", "3D 瀑布", "3D 蓝色"
};
static const char *const g_d3_color_names_en[] = {
    "3D STRENGTH", "3D WATERFALL", "3D BLUE"
};
static const char *const g_wf_palette_names_zh[] = {
    "瀑布主题", "瀑布经典", "瀑布高斯", "瀑布灰度",
    "瀑布火焰", "瀑布冰蓝", "瀑布彩虹"
};
static const char *const g_wf_palette_names_en[] = {
    "WF THEME", "WF CLASSIC", "WF GAUSS", "WF GREY",
    "WF FIRE", "WF ICE", "WF RAINBOW"
};

static inline const char *tr(const char *zh, const char *en)
{
    return g_lang_zh ? zh : en;
}

static const char *d3_color_name(void)
{
    return g_lang_zh ? g_d3_color_names_zh[g_d3_color]
                     : g_d3_color_names_en[g_d3_color];
}

static const char *wf_palette_name(void)
{
    return g_lang_zh ? g_wf_palette_names_zh[g_wf_palette]
                     : g_wf_palette_names_en[g_wf_palette];
}

static const char *function_label(int item)
{
    static const char *const zh[FN_COUNT] = {
        "噪声抑制", "降噪", "陷波", "压缩",
        "监听", "语音发射", "自动键控", "双峰滤波"
    };
    static const char *const en[FN_COUNT] = {
        "NB", "NR", "NOTCH", "COMP",
        "MONITOR", "VOX", "BK-IN", "TPF"
    };
    return g_lang_zh ? zh[item] : en[item];
}

static uint8_t function_state(int item)
{
    const volatile uint8_t *s =
        (const volatile uint8_t *)FW_FUNC_STATE_BASE;
    const volatile uint8_t *x =
        (const volatile uint8_t *)FW_FUNC_EXT_BASE;
    switch (item) {
    case FN_NB:      return s[2] ? 1u : 0u;
    case FN_NR:      return s[3] ? 1u : 0u;
    case FN_NOTCH:   return s[10] <= 2u ? s[10] : 0u;
    case FN_COMP:    return x[0x26a] ? 1u : 0u;
    case FN_MONITOR: return x[0x26c] ? 1u : 0u;
    case FN_VOX:     return (s[1] & 0x40u) ? 1u : 0u;
    case FN_BKIN:    return s[7] ? 1u : 0u;
    case FN_TPF:     return x[0x272] ? 1u : 0u;
    default:         return 0u;
    }
}

static bool function_active(int item)
{
    return function_state(item) != 0u;
}

static const char *function_state_text(int item)
{
    uint8_t v = function_state(item);
    if (item == FN_NOTCH) {
        if (v == 1u) return tr("自动", "AUTO");
        if (v == 2u) return tr("手动", "MAN");
        return tr("关", "OFF");
    }
    return v ? tr("开", "ON") : tr("关", "OFF");
}

static uint8_t rf_power_raw(void)
{
    return *(volatile uint8_t *)FW_POWER_RAW_ADDR;
}

static unsigned rf_power_watts(void)
{
    unsigned raw = rf_power_raw();
    if (raw >= 255u)
        return 100u;
    return (raw * 100u + 127u) / 255u;
}

static uint8_t agc_raw(void)
{
    uint8_t v = *(volatile uint8_t *)FW_AGC_STATE_ADDR;
    return v <= 2u ? v : 1u;
}

static const char *agc_label(void)
{
    static const char *const names[3] = { "AGC-F", "AGC-M", "AGC-S" };
    return names[agc_raw()];
}

static uint8_t pamp_bits(void)
{
    return *(volatile uint8_t *)FW_PAMP_STATE_ADDR;
}

static uint8_t pamp_mode(void)
{
    uint8_t s = pamp_bits();
    if (s & 4u)
        return 3u;                         /* 20 dB attenuator */
    return s & 3u;
}

static const char *pamp_label(void)
{
    uint8_t m = pamp_mode();
    if (m == 1u) return "P.AMP1";
    if (m == 2u) return "P.AMP2";
    if (m == 3u) return "ATT";
    return "P.AMP";
}

static const char *notch_label(void)
{
    uint8_t v = function_state(FN_NOTCH);
    if (v == 1u) return "AN";
    if (v == 2u) return "MN";
    return "NOTCH";
}

static uint8_t tuner_state(void)
{
    /* 0 off, 1 on, 2 tuning; same stock getter used by CI-V 1C 01. */
    return FW_FN(0x2000e2a0u, uint8_t, (void))();
}

static int band_plan_type_at(uint32_t hz)
{
    for (unsigned i = 0;
         i < sizeof g_plan_segments / sizeof g_plan_segments[0]; ++i) {
        if (hz >= g_plan_segments[i].start &&
            hz < g_plan_segments[i].end)
            return (int)g_plan_segments[i].type;
    }
    /* IC-7300 general-coverage receiver range: never leave the strip blank. */
    if (hz >= 30000u && hz < 74800000u)
        return BP_GEN;
    return -1;
}

static const char *band_plan_label(int type)
{
    switch (type) {
    case BP_GEN:  return "GEN";
    case BP_CW:  return "CW";
    case BP_DIG: return "DIG";
    case BP_ALL: return "SSB";
    case BP_BCN: return "BCN";
    case BP_BCST: return "BCST";
    case BP_CB:   return "CB";
    default:     return "";
    }
}

static hb_color band_plan_color(int type)
{
    switch (type) {
    case BP_GEN:  return HB_RGB(72, 92, 112);
    case BP_CW:  return HB_RGB(74, 163, 255);
    case BP_DIG: return HB_RGB(255, 210, 74);
    case BP_ALL: return HB_RGB(96, 208, 96);
    case BP_BCN: return HB_RGB(255, 96, 96);
    case BP_BCST: return HB_RGB(235, 158, 72);
    case BP_CB:   return HB_RGB(174, 116, 220);
    default:     return COL_DIM;
    }
}

/* IARU Region 3 amateur bands, used to detect a band-to-band jump even
 * when both frequencies are in the same SSB/all-mode plan type. */
static int amateur_band_at(uint32_t hz)
{
    static const uint32_t edges[][2] = {
        {  1800000u,  2000000u }, {  3500000u,  3900000u },
        {  5351500u,  5366500u }, {  7000000u,  7200000u },
        { 10100000u, 10150000u }, { 14000000u, 14350000u },
        { 18068000u, 18168000u }, { 21000000u, 21450000u },
        { 24890000u, 24990000u }, { 28000000u, 29700000u },
        { 50000000u, 54000000u },
    };
    for (unsigned i = 0; i < sizeof edges / sizeof edges[0]; ++i) {
        if (hz >= edges[i][0] && hz < edges[i][1])
            return (int)i;
    }
    return -1;
}

typedef struct {
    const char *label;
    const char *label_zh;
    uint32_t hz;
} band_item;

static const band_item g_bands[] = {
    { "160M", "160米", 1850000u }, { "80M", "80米", 3700000u },
    { "60M", "60米", 5354000u },   { "40M", "40米", 7100000u },
    { "30M", "30米", 10120000u },  { "20M", "20米", 14100000u },
    { "17M", "17米", 18100000u },  { "15M", "15米", 21100000u },
    { "12M", "12米", 24910000u },  { "10M", "10米", 28500000u },
    { "6M", "6米", 50100000u },
};

static const struct {
    const char *label;
    const char *label_zh;
    uint8_t code;
} g_modes[] = {
    { "LSB", "下边带", 0u }, { "USB", "上边带", 1u },
    { "AM", "调幅", 2u },    { "FM", "调频", 5u },
    { "CW", "等幅", 3u },    { "CW-R", "反等幅", 7u },
    { "RTTY", "电传", 4u },  { "RTTY-R", "反电传", 8u },
};

static const uint8_t g_tilt_deg[] = { 30u, 38u, 48u };
static const uint16_t g_rf_scales[] = { 330u, 440u, 580u };

static const char *const g_smeter_labels[17] = {
    "S0", "S1", "S2", "S3", "S4", "S5", "S6", "S7", "S8", "S9",
    "S9+10", "S9+20", "S9+30", "S9+40", "S9+50", "S9+60", "S9+60"
};

static hb_color g_ramp[256];
static uint32_t g_ramp24[256];
static hb_color g_wf_ramp[256];
static uint32_t g_wf_ramp24[256];
static uint32_t g_d3_accent_24 = 0xff4020u;

static uint8_t g_wf[WF_H][WF_W];
static uint8_t g_view_wf[WF_H][WF_W];
static uint8_t g_wf_lv[WF_H][D3_W];
static uint8_t g_wf_blk[WF_H][D3_BLK];
static uint8_t g_wf_floor[WF_H];
static uint32_t g_wf_num[WF_H];
static uint32_t g_wf_seq;
static uint32_t g_wf_center[WF_H];
static uint32_t g_wf_half[WF_H];
static uint32_t g_cache_center;
static uint32_t g_cache_half;
static bool g_cache_valid;
static unsigned g_wf_head;
static int32_t g_d3_peak[W];
static bool g_d3_peak_valid;
static uint32_t g_d3_peak_ms;
static hb_color g_d3_ss[D3_SW * D3_SH];
static uint8_t g_overlay;
static bool g_use_3d = true;
static bool g_hold;
static uint8_t g_tilt_idx = 1u;
static uint8_t g_rf_idx = 1u;
static uint32_t g_span_hz = 25000u;
static uint32_t g_orig_span_hz = 25000u;
static uint32_t g_acquire_half_hz = 25000u;
static uint32_t g_last_hw_half = 25000u;
static bool g_orig_scope_on;
static uint8_t g_filter = 1u;
static uint32_t g_last_scan_ms;
static uint32_t g_last_draw_ms;
static uint32_t g_scope_retry_at;
static uint8_t g_scope_retries;
static char g_toast[24];
static uint32_t g_toast_until;
static uint32_t g_zoom_steps[24];
static int g_zoom_count;
static uint8_t g_multi_seen;
static uint32_t g_multi_orig_insn;
static volatile int g_multi_capture;
static volatile int g_multi_patched;
static volatile int g_multi_pending;
static uint8_t g_func_sel;
static uint8_t g_menu_cat;
static uint8_t g_tx_theme;
static bool g_pwr_adjust;
static bool g_plan_prev_valid;
static uint32_t g_plan_prev_hz;
static uint32_t g_app_start_ms;
static bool g_tx_prev;
static uint32_t g_tx_start_ms;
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

static unsigned utf8_next(const char **ps)
{
    const unsigned char *s = (const unsigned char *)*ps;
    unsigned cp;
    if (s[0] < 0x80u) {
        cp = s[0];
        *ps += 1;
    } else if ((s[0] & 0xe0u) == 0xc0u && s[1]) {
        cp = ((unsigned)(s[0] & 0x1fu) << 6) |
              (unsigned)(s[1] & 0x3fu);
        *ps += 2;
    } else if ((s[0] & 0xf0u) == 0xe0u && s[1] && s[2]) {
        cp = ((unsigned)(s[0] & 0x0fu) << 12) |
             ((unsigned)(s[1] & 0x3fu) << 6) |
              (unsigned)(s[2] & 0x3fu);
        *ps += 3;
    } else {
        cp = '?';
        *ps += 1;
    }
    return cp;
}

static int cn_glyph_index(unsigned cp)
{
    int lo = 0, hi = (int)spectrum_cn_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        unsigned at = spectrum_cn_glyphs[mid].cp;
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
                          int scale, hb_color color)
{
    if (index < 0 || index >= (int)spectrum_cn_count)
        return;
    const uint8_t *px = spectrum_cn_masks + (unsigned)index * 120u;
    for (int row = 0; row < 15; ++row) {
        for (int half = 0; half < 8; ++half) {
            unsigned byte = px[row * 8 + half];
            for (int which = 0; which < 2; ++which) {
                unsigned a = (byte >> (4 * which)) & 15u;
                if (!a)
                    continue;
                for (int sy = 0; sy < scale; ++sy) {
                    int yy = y + row * scale + sy;
                    if ((unsigned)yy >= (unsigned)c->h)
                        continue;
                    hb_color *dst = c->pixels + yy * c->stride;
                    for (int sx = 0; sx < scale; ++sx) {
                        int xx = x + (half * 2 + which) * scale + sx;
                        if ((unsigned)xx < (unsigned)c->w)
                            dst[xx] = blend565(dst[xx], color, a * 17u);
                    }
                }
            }
        }
    }
}

static int text_width(const char *s, int size, int scale)
{
    const Font705Glyph *g = font_of(size);
    int total = 0;
    while (*s) {
        unsigned cp = utf8_next(&s);
        if (cp < 128u) {
            unsigned char ch = (unsigned char)cp;
            if (ch < FONT705_FIRST || ch > FONT705_LAST) ch = '?';
            total += g[ch - FONT705_FIRST].adv;
        } else {
            total += 16 << 6;
        }
    }
    return ((total * scale) + 32) >> 6;
}

static int font_size_index(int size)
{
    switch (size) {
    case 10: return 0;
    case 11: return 1;
    case 12: return 2;
    case 14: return 3;
    case 15: return 4;
    case 17: return 5;
    default: return -1;
    }
}

/* Normalise the tiny UI face: the generated glyphs contain one-pixel
 * antialias overshoot differences (U/S/B and mixed case words were visibly
 * uneven).  Capitals/digits share one cap height; lowercase keeps separate
 * x-height, ascender and descender baselines. */
static void glyph_metrics(int size, unsigned char ch,
                          const Font705Glyph *gl, int *yoff, int *height)
{
    static const uint8_t cap_h[6] = { 8, 9, 10, 11, 12, 14 };
    static const uint8_t x_h[6] = { 6, 7, 7, 8, 9, 10 };
    static const uint8_t asc_h[6] = { 9, 10, 11, 12, 13, 15 };
    static const uint8_t desc_y[6] = { 4, 4, 5, 5, 5, 6 };

    *yoff = gl->yoff;
    *height = gl->h;
    int idx = font_size_index(size);
    if (idx < 0 || !gl->w || !gl->h)
        return;

    if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
        int top = 1 - cap_h[idx];
        int bottom = 1;
        if (ch == 'Q' && gl->yoff + gl->h > 1)
            bottom = gl->yoff + gl->h;
        *yoff = top;
        *height = bottom - top;
        return;
    }

    if (ch >= 'a' && ch <= 'z') {
        int orig_bottom = gl->yoff + gl->h;
        if (ch == 'j') {
            int top = 1 - cap_h[idx];
            *yoff = top;
            *height = desc_y[idx] - top;
            return;
        }
        if (orig_bottom >= 3) {
            int top = 1 - x_h[idx];
            *yoff = top;
            *height = desc_y[idx] - top;
            return;
        }
        int top = gl->h >= asc_h[idx] - 1 ? 1 - asc_h[idx]
                                           : 1 - x_h[idx];
        *yoff = top;
        *height = 1 - top;
    }
}

static void draw_glyph(hb_canvas *c, int gx, int gy,
                       const Font705Glyph *gl, int target_h,
                       int scale, hb_color color)
{
    if (!gl->w || !gl->h || target_h <= 0)
        return;
    const uint8_t *px = font705_blob + gl->at;
    int dw = gl->w * scale;
    int dh = target_h * scale;
    for (int row = 0; row < dh; ++row) {
        int y0 = gy + row;
        if ((unsigned)y0 >= (unsigned)c->h)
            continue;
        /* Preserve both the top and final row when normalising a 1 px
         * taller glyph.  Flooring row*h/dh dropped the bottom closure of
         * U/S/B and made every optimised letter look cut off. */
        int sy = dh > 1
               ? (row * (gl->h - 1) + (dh - 1) / 2) / (dh - 1)
               : 0;
        if (sy >= gl->h)
            sy = gl->h - 1;
        const uint8_t *src = px + sy * gl->w;
        for (int col = 0; col < gl->w; ++col) {
            unsigned a = src[col];
            if (!a)
                continue;
            int x0 = gx + col * scale;
            for (int sx = 0; sx < scale; ++sx) {
                int x = x0 + sx;
                if ((unsigned)x >= (unsigned)c->w ||
                    col >= dw)
                    continue;
                hb_color *d = c->pixels + y0 * c->stride + x;
                *d = a >= 255u ? color : blend565(*d, color, a);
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
        unsigned cp = utf8_next(&s);
        if (cp < 128u) {
            unsigned char ch = (unsigned char)cp;
            if (ch < FONT705_FIRST || ch > FONT705_LAST) ch = '?';
            const Font705Glyph *gl = &g[ch - FONT705_FIRST];
            int gx = (pen >> 6) + gl->xoff * scale;
            int gyoff, gh;
            glyph_metrics(size, ch, gl, &gyoff, &gh);
            int gy = baseline + gyoff * scale;
            draw_glyph(c, gx, gy, gl, gh, scale, color);
            pen += gl->adv * scale;
        } else {
            draw_cn_glyph(c, pen >> 6, baseline - 12 * scale,
                          cn_glyph_index(cp), scale, color);
            pen += (16 << 6) * scale;
        }
    }
    return w;
}

/* Align the actual glyph ink inside a box, not just the advance box. */
static void draw_text_box(hb_canvas *c, int bx, int by, int bw, int bh,
                          const char *s, int size, int scale,
                          hb_color color, int align)
{
    const Font705Glyph *g = font_of(size);
    int pen = 0;
    int minx = 0x7fff, maxx = -0x7fff;
    int miny = 0x7fff, maxy = -0x7fff;
    const char *p = s;
    while (*p) {
        unsigned cp = utf8_next(&p);
        if (cp < 128u) {
            unsigned char ch = (unsigned char)cp;
            if (ch < FONT705_FIRST || ch > FONT705_LAST) ch = '?';
            const Font705Glyph *gl = &g[ch - FONT705_FIRST];
            if (gl->w && gl->h) {
                int gyoff, gh;
                glyph_metrics(size, ch, gl, &gyoff, &gh);
                int l = (pen >> 6) + gl->xoff * scale;
                int r = l + gl->w * scale;
                int t = gyoff * scale;
                int b = t + gh * scale;
                if (l < minx) minx = l;
                if (r > maxx) maxx = r;
                if (t < miny) miny = t;
                if (b > maxy) maxy = b;
            }
            pen += gl->adv * scale;
        } else {
            int l = pen >> 6;
            int r = l + 16 * scale;
            int t = -12 * scale;
            int b = 3 * scale;
            if (l < minx) minx = l;
            if (r > maxx) maxx = r;
            if (t < miny) miny = t;
            if (b > maxy) maxy = b;
            pen += (16 << 6) * scale;
        }
    }
    if (maxx <= minx || maxy <= miny) {
        int x = bx + bw / 2;
        if (align == 0) x = bx;
        else if (align == 2) x = bx + bw;
        draw_text(c, x, by + bh / 2 + size / 3,
                  s, size, scale, color, align);
        return;
    }
    int ink_w = maxx - minx;
    int x;
    if (align == 1) x = bx + (bw - ink_w) / 2 - minx;
    else if (align == 2) x = bx + bw - ink_w - minx;
    else x = bx - minx;
    int baseline = by + (bh - (maxy - miny)) / 2 - miny;
    draw_text(c, x, baseline, s, size, scale, color, 0);
}

static void draw_text_centered_box(hb_canvas *c, int bx, int by, int bw,
                                   int bh, const char *s, int size,
                                   int scale, hb_color color)
{
    draw_text_box(c, bx, by, bw, bh, s, size, scale, color, 1);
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

static int frequency_width(const char *s)
{
    int width = 0;
    while (*s) {
        char ch = *s++;
        int idx;
        if (ch >= '0' && ch <= '9') idx = ch - '0';
        else if (ch == '.') idx = 10;
        else continue;
        width += freq_glyphs[idx].adv;
    }
    return width;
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

static void format_power_value(char *out)
{
    char *p = out;
    p = put_uint(p, rf_power_watts());
    *p++ = 'W';
    *p = 0;
}

static void format_clock(char *out)
{
    unsigned hh = 0, mm = 0, ss = 0;
    uint8_t t[7];
    fw_rtc_snapshot(t);
    if (t[1] >= 1u && t[1] <= 12u && t[2] >= 1u && t[2] <= 31u &&
        t[4] < 24u && t[5] < 60u && t[6] < 60u) {
        hh = t[4]; mm = t[5]; ss = t[6];
    } else {
        unsigned secs = (hb_millis() - g_app_start_ms) / 1000u;
        hh = (secs / 3600u) % 24u;
        mm = (secs / 60u) % 60u;
        ss = secs % 60u;
    }
    out[0] = (char)('0' + (hh / 10u) % 10u);
    out[1] = (char)('0' + hh % 10u);
    out[2] = ':';
    out[3] = (char)('0' + (mm / 10u) % 10u);
    out[4] = (char)('0' + mm % 10u);
    out[5] = ':';
    out[6] = (char)('0' + (ss / 10u) % 10u);
    out[7] = (char)('0' + ss % 10u);
    out[8] = 0;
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
    unsigned frac = (unsigned)(hz % 1000u);
    p = put_uint(p, khz);
    if (frac) {
        *p++ = '.';
        char d0 = (char)('0' + (frac / 100u) % 10u);
        char d1 = (char)('0' + (frac / 10u) % 10u);
        char d2 = (char)('0' + frac % 10u);
        *p++ = d0;
        if (d1 != '0' || d2 != '0') {
            *p++ = d1;
            if (d2 != '0')
                *p++ = d2;
        }
    }
    *p++ = 'k';
    *p = 0;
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
    return (*(volatile uint8_t *)(VFO_STATE_BASE + 0x15u) >> 1) & 1u;
}

static bool memory_mode_active(void)
{
    return (*(volatile uint8_t *)(VFO_STATE_BASE + 0x15u) & 1u) != 0u;
}

static const char *vfo_caption(void)
{
    if (memory_mode_active())
        return "MEMO";
    return selected_vfo() ? "VFO B" : "VFO A";
}

static uint32_t current_frequency(void)
{
    /*
     * The stock A/B action swaps the active and standby VFO blocks
     * (base+4 / base+12), then toggles the A/B identity bit at base+0x15.
     * The active frequency is therefore always the first block; indexing it
     * by selected_vfo() would undo the swap and leave the displayed
     * frequency unchanged.
     */
    const volatile uint8_t *p =
        (const volatile uint8_t *)(VFO_STATE_BASE + 4u);
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void current_mode(uint8_t *mode, uint8_t *data)
{
    const volatile uint8_t *p =
        (const volatile uint8_t *)(VFO_STATE_BASE + 8u);
    *mode = p[0];
    *data = p[1] & 1u;
}

static bool cw_break_in_mode(void)
{
    uint8_t mode, data;
    current_mode(&mode, &data);
    uint8_t base = mode & 0xF0u;
    return base == 0x20u || base == 0x30u;
}

static bool tx_active_now(void)
{
    return ((*(volatile uint8_t *)FW_TX_ADDR) & 0x80u) != 0u;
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

static uint8_t default_filter_for_mode(uint8_t code)
{
    switch (code) {
    case 0u:
    case 1u: return 2u;             /* LSB / USB -> FIL2 */
    case 2u:
    case 5u: return 1u;             /* AM / FM   -> FIL1 */
    case 3u:
    case 7u: return 3u;             /* CW / CW-R -> FIL3 */
    default: return 0u;             /* RTTY: leave user choice */
    }
}

static void apply_mode_with_default_filter(uint8_t code)
{
    uint8_t filter = default_filter_for_mode(code);
    if (filter)
        g_filter = filter;
    else
        filter = g_filter;
    civ_set_mode(code, filter);
}

static int civ_set_function(uint8_t sub, uint8_t value)
{
    uint8_t cmd[3] = { 0x16, sub, value };
    return civ_send(cmd, sizeof cmd);
}

static int civ_set_power_watts(unsigned watts)
{
    if (watts > 100u)
        watts = 100u;
    unsigned raw = (watts * 255u + 50u) / 100u;
    if (raw > 255u)
        raw = 255u;
    uint8_t cmd[4] = {
        0x14, 0x0A, bcd_pair(raw / 100u), bcd_pair(raw % 100u)
    };
    return civ_send(cmd, sizeof cmd);
}

/*
 * Follow the plan when the dial enters another segment or jumps to another
 * amateur band. AM/FM/RTTY are never replaced automatically, but the filter
 * follows the mode defaults when such a transition happens.
 */
static void follow_band_plan(void)
{
    uint32_t hz = current_frequency();
    if (!g_plan_prev_valid) {
        g_plan_prev_hz = hz;
        g_plan_prev_valid = true;
        return;
    }
    if (hz == g_plan_prev_hz)
        return;
    if (!civ_ready())
        return;

    int from = band_plan_type_at(g_plan_prev_hz);
    int to = band_plan_type_at(hz);
    int from_band = amateur_band_at(g_plan_prev_hz);
    int to_band = amateur_band_at(hz);
    g_plan_prev_hz = hz;
    bool plan_changed = to >= 0 && to != from;
    bool band_changed = to_band >= 0 && to_band != from_band;
    if (!plan_changed && !band_changed)
        return;

    uint8_t mode, data;
    current_mode(&mode, &data);
    uint8_t base = mode & 0xF0u;
    bool ssb = base == 0x00u || base == 0x10u;
    bool cw = base == 0x20u || base == 0x30u;
    uint8_t target = mode_to_civ(mode);

    if (to == BP_CW && ssb)
        target = 3u;                         /* CW */
    else if (to == BP_ALL && (ssb || cw))
        target = hz < 10000000u ? 0u : 1u;  /* LSB / USB */

    apply_mode_with_default_filter(target);
}

static void function_toggle(int item)
{
    if (item == FN_NOTCH) {
        uint8_t mode = function_state(FN_NOTCH);
        if (mode == 0u) {
            civ_set_function(0x41, 1u);          /* AUTO notch */
        } else if (mode == 1u) {
            civ_set_function(0x41, 0u);
            civ_set_function(0x48, 1u);          /* MANUAL notch */
        } else {
            civ_set_function(0x48, 0u);
        }
        return;
    }

    static const uint8_t sub[FN_COUNT] = {
        0x22, 0x40, 0x00, 0x44, 0x45, 0x46, 0x47, 0x4F
    };
    uint8_t value = function_active(item) ? 0u : 1u;
    civ_set_function(sub[item], value);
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

static inline uint32_t d3_dim24(uint32_t c, unsigned a)
{
    uint32_t rb = ((c & 0x00ff00ffu) * a >> 8) & 0x00ff00ffu;
    uint32_t g = ((c & 0x0000ff00u) * a >> 8) & 0x0000ff00u;
    return rb | g;
}

static inline uint32_t d3_light24(uint32_t c)
{
    unsigned r = (c >> 16) & 255u;
    unsigned g = (c >> 8) & 255u;
    unsigned b = c & 255u;
    r += (255u - r) / 3u;
    g += (255u - g) / 3u;
    b += (255u - b) / 3u;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

static inline uint32_t d3_blend24(uint32_t dst, uint32_t src, unsigned a)
{
    uint32_t rb = ((dst & 0x00ff00ffu) * (255u - a) +
                   (src & 0x00ff00ffu) * a + 0x00800080u) >> 8;
    uint32_t g = ((dst & 0x0000ff00u) * (255u - a) +
                  (src & 0x0000ff00u) * a + 0x00008000u) >> 8;
    return (rb & 0x00ff00ffu) | (g & 0x0000ff00u);
}

static inline hb_color rgb24_to_565(uint32_t c)
{
    return HB_RGB((int)((c >> 16) & 255u),
                  (int)((c >> 8) & 255u),
                  (int)(c & 255u));
}

static void make_ramp(const uint32_t *stops, int n, hb_color *out565,
                      uint32_t *out24)
{
    for (int i = 0; i < 256; ++i) {
        int pos = i * (n - 1);
        int seg = pos / 255;
        int t = pos % 255;
        if (seg >= n - 1) {
            seg = n - 2;
            t = 255;
        }
        uint32_t c = 0;
        for (int sh = 0; sh <= 16; sh += 8) {
            int a0 = (stops[seg] >> sh) & 255;
            int b0 = (stops[seg + 1] >> sh) & 255;
            c |= (uint32_t)(a0 + (b0 - a0) * t / 255) << sh;
        }
        out24[i] = c;
        out565[i] = rgb24_to_565(c);
    }
}

static void copy_ramp(const uint32_t *src, hb_color *out565, uint32_t *out24)
{
    for (int i = 0; i < 256; ++i) {
        out24[i] = src[i];
        out565[i] = rgb24_to_565(src[i]);
    }
}

static void build_waterfall_palette(void)
{
    static const uint32_t grey[]    = {0x000000, 0xffffff};
    static const uint32_t fire[]    = {0x000000, 0x400000, 0xa00000, 0xff4000,
                                       0xffa000, 0xffff60, 0xffffff};
    static const uint32_t ice[]     = {0x000000, 0x001040, 0x0040a0, 0x0090ff,
                                       0x40e0ff, 0xffffff};
    static const uint32_t rainbow[] = {0x000000, 0x0000a0, 0x0080ff, 0x00e0a0,
                                       0x80ff00, 0xffe000, 0xff4000, 0xff0000};
    switch (g_wf_palette) {
    case WF_CLASSIC:
        copy_ramp(wf_palette_legacy, g_wf_ramp, g_wf_ramp24);
        break;
    case WF_GAUSS:
    case WF_THEME:
        copy_ramp(wf_palette_gauss, g_wf_ramp, g_wf_ramp24);
        break;
    case WF_GREY:
        make_ramp(grey, 2, g_wf_ramp, g_wf_ramp24);
        break;
    case WF_FIRE:
        make_ramp(fire, 7, g_wf_ramp, g_wf_ramp24);
        break;
    case WF_ICE:
        make_ramp(ice, 6, g_wf_ramp, g_wf_ramp24);
        break;
    case WF_RAINBOW:
        make_ramp(rainbow, 8, g_wf_ramp, g_wf_ramp24);
        break;
    default:
        copy_ramp(wf_palette_gauss, g_wf_ramp, g_wf_ramp24);
        break;
    }
}

static void rebuild_palettes(void)
{
    static const uint32_t strength[] = {
        0x001048, 0x0030c0, 0x0090ff, 0x00e0c0,
        0x40f040, 0xd8f000, 0xffa000, 0xff3000
    };
    static const uint32_t blue[] = {
        0x000a28, 0x0028a0, 0x1070ff, 0x60b0ff, 0xd8f0ff
    };

    build_waterfall_palette();
    switch (g_d3_color) {
    case D3_WATERFALL:
        for (int i = 0; i < 256; ++i) {
            g_ramp[i] = g_wf_ramp[i];
            g_ramp24[i] = g_wf_ramp24[i];
        }
        g_d3_accent_24 = 0xffffffu;
        break;
    case D3_BLUE:
        make_ramp(blue, 5, g_ramp, g_ramp24);
        g_d3_accent_24 = 0xe8f6ffu;
        break;
    case D3_STRENGTH:
    default:
        make_ramp(strength, 8, g_ramp, g_ramp24);
        g_d3_accent_24 = 0xff4020u;
        break;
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

static inline int shape_height(int v, int floor, int base, int scale)
{
    if (v <= floor)
        return floor > 0 ? v * base / floor : base;
    int h = base + (((v - floor) * scale) >> 8);
    return h > 255 ? 255 : h;
}

/* 75th percentile of a row, used by the source 3D shape for its noise base. */
static uint8_t row_floor_of(const uint8_t *raw, int n)
{
    uint16_t hist[256] = { 0 };
    unsigned count = 0;
    int id = 0;

    for (int i = 0; i < n; ++i)
        hist[raw[i]]++;
    while (id < 255 && (count += hist[id]) < (unsigned)n * 3u / 4u)
        id++;
    return (uint8_t)id;
}

/* The reference shape: smooth the noise with a seven-tap kernel, keep the
 * raw peak above floor + 10, press the floor into a low base and scale only
 * the signal above it.  blk[] records 8-pixel blocks for the trace renderer. */
static void shape_buffer(const uint8_t *raw, uint8_t floor,
                         uint8_t *out, uint8_t *blk)
{
    static const uint8_t k[7] = { 1, 6, 15, 20, 15, 6, 1 };
    uint8_t raw_d3[D3_W];
    int scale = g_rf_scales[g_rf_idx];

    for (int x = 0; x < D3_W; ++x) {
        int pos = x * (WF_W - 1) * 256 / (D3_W - 1);
        int i0 = pos >> 8;
        int frac = pos & 255;
        int i1 = i0 < WF_W - 1 ? i0 + 1 : i0;
        raw_d3[x] = (uint8_t)((raw[i0] * (unsigned)(256 - frac) +
                               raw[i1] * (unsigned)frac + 128u) >> 8);
    }

    for (int i = 0; i < D3_W; ++i) {
        int sum = 0;
        for (int j = -3; j <= 3; ++j) {
            int p = i + j;
            if (p < 0) p = 0;
            if (p >= D3_W) p = D3_W - 1;
            sum += k[j + 3] * raw_d3[p];
        }
        int h = shape_height((sum + 32) >> 6, floor, D3_BASE, scale);
        if (raw_d3[i] > floor + 10) {
            int p = shape_height(raw_d3[i], floor, D3_BASE, scale);
            if (p > h)
                h = p;
        }
        out[i] = (uint8_t)h;
    }

    for (int i = 0; i < D3_BLK; ++i)
        blk[i] = 0;
    for (int i = 0; i < D3_W; ++i) {
        uint8_t kind = !out[i] ? 0u : out[i] <= D3_QUIET ? 1u : 2u;
        if (kind > blk[i >> 3])
            blk[i >> 3] = kind;
        if (i > 0 && kind > blk[(i - 1) >> 3])
            blk[(i - 1) >> 3] = kind;
    }
}

/* Re-map one captured row from its centre/span to the currently displayed
 * frequency axis. This keeps old rows aligned while tuning or changing span. */
static void map_row_to_view(unsigned row, uint32_t view_center,
                            uint32_t view_half, uint8_t *out)
{
    uint32_t row_half = g_wf_half[row];
    uint32_t row_center = g_wf_center[row];
    uint8_t row_floor = g_wf_floor[row];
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
        for (int x = 0; x < WF_W; ++x) {
            unsigned at = ((unsigned)x * 197u + row * 97u) % WF_W;
            uint8_t v = g_wf[row][at];
            out[x] = v < row_floor ? v : row_floor;
        }
        return;
    }

    int64_t base_q8 = (view_lo - row_lo) * (WF_W - 1) * 256 /
                      ((int64_t)row_half * 2);
    int64_t step_q8 = (int64_t)view_half * 256 / row_half;
    const int64_t last_q8 = (WF_W - 1) << 8;

    for (int x = 0; x < WF_W; ++x) {
        int64_t pos_q8 = base_q8 + x * step_q8;
        if (pos_q8 < 0 || pos_q8 > last_q8) {
            unsigned at = ((unsigned)x * 197u + row * 97u) % WF_W;
            uint8_t v = g_wf[row][at];
            out[x] = v < row_floor ? v : row_floor;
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
        shape_buffer(g_view_wf[r], g_wf_floor[r],
                     g_wf_lv[r], g_wf_blk[r]);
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
        cap_half = g_acquire_half_hz;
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
    g_wf_floor[g_wf_head] = row_floor_of(dst, WF_W);
    g_wf_num[g_wf_head] = ++g_wf_seq;
    if (g_cache_valid) {
        map_row_to_view(g_wf_head, g_cache_center, g_cache_half,
                        g_view_wf[g_wf_head]);
        shape_buffer(g_view_wf[g_wf_head], g_wf_floor[g_wf_head],
                     g_wf_lv[g_wf_head], g_wf_blk[g_wf_head]);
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
    int steep = (dy < 0 ? -dy : dy) > (dx < 0 ? -dx : dx);
    if (steep) {
        int q = x0; x0 = y0; y0 = q;
        q = x1; x1 = y1; y1 = q;
    }
    if (x0 > x1) {
        int q = x0; x0 = x1; x1 = q;
        q = y0; y0 = y1; y1 = q;
        q = op0; op0 = op1; op1 = q;
    }
    dx = x1 - x0;
    if (dx == 0) {
        int op = op0 > op1 ? op0 : op1;
        d3_pixel(t, x0, y0, color, (unsigned)(op < 0 ? 0 : op > 255 ? 255 : op));
        return;
    }

    int yq = y0 << 8;
    int oq = op0 << 8;
    int ystep = ((y1 - y0) << 8) / dx;
    int ostep = ((op1 - op0) << 8) / dx;
    for (int x = x0; x <= x1; ++x, yq += ystep, oq += ostep) {
        int y = yq >> 8;
        unsigned f = (unsigned)(yq & 255);
        int oper = oq >> 8;
        if (oper < 0) oper = 0;
        if (oper > 255) oper = 255;
        unsigned a0 = (unsigned)oper * (256u - f) >> 8;
        unsigned a1 = (unsigned)oper * f >> 8;
        if (steep) {
            d3_pixel(t, y, x, color, a0);
            d3_pixel(t, y + 1, x, color, a1);
        } else {
            d3_pixel(t, x, y, color, a0);
            d3_pixel(t, x, y + 1, color, a1);
        }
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

static int freq_grid_refs(uint32_t center, uint32_t half, int *xs)
{
    static const int mult[3] = { 1, 2, 5 };
    int64_t left = (int64_t)center - half;
    int64_t span = (int64_t)half * 2;
    int64_t step = 0;
    for (int64_t dec = 1000; !step; dec *= 10) {
        for (int i = 0; i < 3; ++i) {
            if (dec * mult[i] * 7 >= span) {
                step = dec * mult[i];
                break;
            }
        }
    }

    int edge_gap = D3_W * 100 / 800;
    int n = 0;
    for (int64_t f = (left / step + 1) * step;
         f < left + span && n < 8; f += step) {
        int x = (int)((f - left) * D3_W / span);
        if (x < edge_gap || x > D3_W - edge_gap)
            continue;
        xs[n++] = x;
    }
    return n;
}

static void draw_grid(d3_target *t, const d3_scene *sc,
                      const int *refs, int n_refs)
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
                     COL_GRID, op, op);
    }

    int foot_f_px = foot_f >> 8;
    int foot_b_px = foot_b >> 8;
    d3_line_fade(t, 0, foot_f_px, left_b, foot_b_px,
                 COL_GRID, 204, (204 * fade_back) >> 8);
    d3_line_fade(t, D3_W - 1, foot_f_px, right_b, foot_b_px,
                 COL_GRID, 204, (204 * fade_back) >> 8);
    for (int i = 0; i < n_refs; ++i) {
        int xb = d3_project_x(sc, refs[i], s_back);
        d3_line_fade(t, refs[i], foot_f_px, xb, foot_b_px,
                     COL_GRID, 178, (178 * fade_back) >> 8);
    }

    for (int k = 1; k <= 4; ++k) {
        int yb = (foot_b - amp_back * k / 4) >> 8;
        int yf = (foot_f - sc->amp_q8 * k / 4) >> 8;
        int back_op = (204 * fade_back) >> 8;
        d3_line_fade(t, left_b, yb, right_b, yb,
                     COL_WALL, back_op, back_op);
        d3_line_fade(t, 0, yf, left_b, yb,
                     COL_WALL, 128, (128 * fade_back) >> 8);
        d3_line_fade(t, D3_W - 1, yf, right_b, yb,
                     COL_WALL, 128, (128 * fade_back) >> 8);
    }
    int corner_op = (230 * fade_back) >> 8;
    d3_line_fade(t, left_b, foot_b >> 8, left_b, top_b >> 8,
                 COL_WALL, corner_op, corner_op);
    d3_line_fade(t, right_b, foot_b >> 8, right_b, top_b >> 8,
                 COL_WALL, corner_op, corner_op);
}

static void d3_trace(d3_target *t, const d3_scene *sc,
                     const uint8_t *lv, const uint8_t *blk, int tq,
                     int16_t *horizon, int32_t *front_q8, int quiet)
{
    int s = d3_s_at(sc, tq);
    int foot_q8 = d3_foot_at(sc, tq);
    int amp_s_q8 = (sc->amp_q8 * s) >> 8;
    int foot_px = foot_q8 >> 8;
    int foot_frac_q8 = foot_q8 & 255;
    int left_q8 = (sc->cx << 8) - sc->cx * s;
    int right_q8 = (sc->cx << 8) + (D3_W - 1 - sc->cx) * s;
    int x0 = (left_q8 + 255) >> 8;
    int x1 = right_q8 >> 8;
    if (x0 < 0) x0 = 0;
    if (x1 >= D3_W) x1 = D3_W - 1;
    if (x0 > x1)
        return;

    int fog = 256 - ((tq * 150) >> 8);
    if (fog < 0) fog = 0;
    if (fog > 256) fog = 256;
    int fill_bright = (fog * 3) / 4;
    int bottom_max = foot_px + 1;
    hb_color fill_lut[D3_SH + 1];
    int fill_n = 0;
    hb_color noise_fill = rgb24_to_565(
        d3_dim24(g_ramp24[D3_QUIET / 2], (unsigned)fill_bright));
    uint8_t skip = quiet ? 0u : 1u;

    int step_q8 = 65536 / s;
    int u_q8 = (sc->cx << 8) +
               (((x0 - sc->cx) << 16) / s);
    int prev = -1;

    for (int x = x0; x <= x1; ++x, u_q8 += step_q8) {
        int i0 = u_q8 >> 8;
        int i1 = (u_q8 + step_q8) >> 8;
        if (i0 < 0) i0 = 0;
        if (i0 >= D3_W) i0 = D3_W - 1;
        if (i1 < i0) i1 = i0;
        if (i1 >= D3_W) i1 = D3_W - 1;

        uint8_t b0 = blk[i0 >> 3], b1 = blk[i1 >> 3];
        if (b0 <= skip && b1 <= skip) {
            int maxb = (D3_W - 1) >> 3;
            int b = (i1 >> 3) + 1;
            while (b <= maxb && !blk[b])
                b++;
            int xn;
            if (b > maxb) {
                xn = x1 + 1;
            } else {
                int step_px = (step_q8 + 255) >> 8;
                int target_px = (b << 3) - 1 - step_px;
                int xq = (sc->cx << 8) + (target_px - sc->cx) * s;
                xn = (xq + 255) >> 8;
            }
            if (xn < x + 1) xn = x + 1;
            if (xn > x1 + 1) xn = x1 + 1;
            if (front_q8) {
                for (int k = x; k < xn; ++k)
                    front_q8[k] = foot_q8;
            }
            prev = -1;
            x = xn - 1;
            u_q8 = (sc->cx << 8) +
                   (((x - sc->cx) << 16) / s);
            continue;
        }

        if (quiet && b0 == 1u && b1 == 1u) {
            int v = lv[i0] > lv[i1] ? lv[i0] : lv[i1];
            int top_q8 = foot_q8 - ((v * amp_s_q8) >> 8);
            if (front_q8)
                front_q8[x] = top_q8;
            int top = top_q8 >> 8;
            if (top >= horizon[x]) {
                prev = -1;
                continue;
            }
            if (top < 0) top = 0;
            int bottom = horizon[x] < bottom_max
                       ? horizon[x] : bottom_max;
            if (bottom > top + D3_RIBBON)
                bottom = top + D3_RIBBON;
            hb_color ridge = rgb24_to_565(
                d3_dim24(d3_light24(g_ramp24[v]), (unsigned)fog));
            d3_pixel(t, x, top, ridge, 255);
            for (int y = top + 1; y < bottom; ++y)
                d3_pixel(t, x, y, noise_fill, 255);
            horizon[x] = (int16_t)top;
            prev = top + 1;
            continue;
        }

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

        int raw_top_q8 = foot_q8 - ((v * amp_s_q8) >> 8);
        if (front_q8)
            front_q8[x] = raw_top_q8;
        int topf_q8 = raw_top_q8 > 0 ? raw_top_q8 : 0;
        int top = topf_q8 >> 8;
        if (v == 0 || top >= horizon[x]) {
            prev = -1;
            continue;
        }
        int bottom = horizon[x] < bottom_max
                   ? horizon[x] : bottom_max;
        int r0 = prev >= 0
               ? (top + 1 < prev ? top + 1 : prev)
               : top + 1;
        int r1 = prev >= 0
               ? (top + 1 > (prev < bottom - 1 ? prev : bottom - 1)
                  ? top + 1
                  : (prev < bottom - 1 ? prev : bottom - 1))
               : top + 1;
        hb_color ridge = rgb24_to_565(
            d3_dim24(d3_light24(g_ramp24[v]), (unsigned)fog));
        unsigned top_cov = (unsigned)(256 - (topf_q8 & 255));

        d3_pixel(t, x, top, ridge, top_cov);
        for (int y = r0; y < top; ++y)
            d3_pixel(t, x, y, ridge, 255);
        int y = top + 1;
        int ridge_end = r1 + 1;
        if (ridge_end > bottom)
            ridge_end = bottom;
        for (; y < ridge_end; ++y)
            d3_pixel(t, x, y, ridge, 255);

        for (; y < bottom; ++y) {
            int k = foot_px - y;
            if (k < 0) k = 0;
            if (k > D3_SH) k = D3_SH;
            while (fill_n <= k) {
                int l;
                if (amp_s_q8 > 0) {
                    int num = ((fill_n << 8) + foot_frac_q8) * 255;
                    l = num / amp_s_q8;
                } else {
                    l = 255;
                }
                if (l < 0) l = 0;
                if (l > 255) l = 255;
                uint32_t fill24 = d3_blend24(
                    D3_PANEL_24,
                    d3_dim24(g_ramp24[l], (unsigned)fill_bright),
                    D3_TINT);
                fill_lut[fill_n] = rgb24_to_565(fill24);
                fill_n++;
            }
            d3_pixel(t, x, y, fill_lut[k], 255);
        }
        horizon[x] = (int16_t)(r0 < top ? r0 : top);
        prev = top + 1;
    }
}

static void draw_peaks(d3_target *t, const d3_scene *sc, int32_t *front_q8)
{
    int floor_q8 = d3_foot_at(sc, 0);
    uint32_t now = hb_millis();
    uint32_t dt = g_d3_peak_valid ? now - g_d3_peak_ms : 0u;
    uint64_t fall64 = (uint64_t)dt * 90u * (uint32_t)sc->amp_q8;
    int fall = (int)(fall64 / 255000u);
    bool reset = !g_d3_peak_valid || fall > sc->amp_q8 ||
                 (int32_t)sc->amp_q8 <= 0;

    if (reset) {
        for (int x = 0; x < D3_W; ++x)
            g_d3_peak[x] = floor_q8;
        fall = 0;
        g_d3_peak_valid = true;
    }
    g_d3_peak_ms = now;

    for (int x = 0; x < D3_W; ++x) {
        int y = front_q8[x] < 0 ? floor_q8 : front_q8[x];
        int p = g_d3_peak[x] + fall;
        if (p > floor_q8) p = floor_q8;
        if (p > y) p = y;
        g_d3_peak[x] = p;
    }

    hb_color peak_col = rgb24_to_565(d3_light24(g_d3_accent_24));
    int low = floor_q8 - 256;
    for (int x = 1; x < D3_W; ++x) {
        if (g_d3_peak[x] < low || g_d3_peak[x - 1] < low)
            d3_join(t, x, g_d3_peak[x - 1], g_d3_peak[x],
                    D3_SS, peak_col, 140);
    }
}

static void draw_newest(d3_target *t, int32_t *front_q8)
{
    const hb_color accent = rgb24_to_565(g_d3_accent_24);
    for (int x = 0; x < D3_W; ++x) {
        if (front_q8[x] < 0)
            continue;
        int ya = x > 0 && front_q8[x - 1] >= 0
               ? front_q8[x - 1] : front_q8[x];
        int y0 = ((ya < front_q8[x] ? ya : front_q8[x]) >> 8)
               - D3_GLOW_PX;
        int y1 = ((ya > front_q8[x] ? ya : front_q8[x]) >> 8)
               + 2 + D3_GLOW_PX;
        if (y0 < 0) y0 = 0;
        if (y1 >= D3_SH) y1 = D3_SH - 1;
        for (int y = y0; y <= y1; ++y)
            d3_pixel(t, x, y, accent, D3_GLOW_OP);
    }
    for (int x = 0; x < D3_W; ++x) {
        if (front_q8[x] < 0)
            continue;
        int prev = x > 0 && front_q8[x - 1] >= 0
                 ? front_q8[x - 1] : front_q8[x];
        d3_join(t, x, prev, front_q8[x], 2 * D3_SS, accent, 255);
    }
}

static void draw_surface_3d(hb_canvas *c, uint32_t center, uint32_t half)
{
    d3_target target = { g_d3_ss, D3_SW };
    hb_color *clear = target.pixels;
    for (int i = 0; i < D3_SW * D3_SH; ++i)
        clear[i] = D3_PANEL;

    d3_scene sc;
    scene_init(&sc);
    int refs[8];
    int n_refs = freq_grid_refs(center, half, refs);
    draw_grid(&target, &sc, refs, n_refs);

    int16_t horizon[D3_W];
    int32_t front_q8[D3_W];
    for (int x = 0; x < D3_W; ++x) {
        horizon[x] = D3_SH;
        front_q8[x] = -1;
    }

    for (int age = 0; age <= D3_SPAN; ++age) {
        unsigned row = wf_row_age((unsigned)age);
        uint32_t num = g_wf_num[row];
        if (!num)
            continue;
        if (age > 0 && num % D3_STEP)
            continue;
        int tq = age * 256 / D3_SPAN;
        int mesh = age == 0 || ((num / D3_STEP) & 1u) == 0u;
        int quiet = mesh ? D3_QUIET : 0;
        d3_trace(&target, &sc, g_wf_lv[row], g_wf_blk[row], tq,
                 horizon, age == 0 ? front_q8 : 0, quiet);
    }
    if (g_wf_num[wf_row_age(0)] != 0u) {
        draw_peaks(&target, &sc, front_q8);
        draw_newest(&target, front_q8);
    }

    for (int y = 0; y < D3_H; ++y) {
#if D3_SS == 1
        hb_color *dst = c->pixels + (D3_Y0 + y) * c->stride + D3_X0;
        for (int x = 0; x < D3_W; ++x)
            dst[x] = g_d3_ss[y * D3_SW + x];
#else
        hb_color *dst = c->pixels + (D3_Y0 + y) * c->stride + D3_X0;
        for (int x = 0; x < D3_W; ++x) {
            unsigned r = 0, g = 0, b = 0;
            for (int sy = 0; sy < D3_SS; ++sy) {
                hb_color *p = g_d3_ss + (y * D3_SS + sy) * D3_SW +
                              x * D3_SS;
                for (int sx = 0; sx < D3_SS; ++sx) {
                    r += (p[sx] >> 11) & 31u;
                    g += (p[sx] >> 5) & 63u;
                    b += p[sx] & 31u;
                }
            }
            unsigned n = (unsigned)D3_SS * D3_SS;
            dst[x] = (hb_color)(((r / n) << 11) |
                               ((g / n) << 5) | (b / n));
        }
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
            dst[x] = g_wf_ramp[idx];
        }
    }
}

static int passband_width_hz(uint8_t mode)
{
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

/* Filter passband relative to the VFO line, in the same convention as the
 * reference waterfall: LSB below, USB above, CW and AM/FM around the line. */
static void passband_edges_hz(int *from, int *to)
{
    uint8_t mode, data;
    current_mode(&mode, &data);
    (void)data;
    int w = passband_width_hz(mode);

    switch (mode & 0xf0u) {
    case 0x00: *from = -w;      *to = 0;       break; /* LSB */
    case 0x10: *from = 0;       *to = w;       break; /* USB */
    case 0x20:
    case 0x30: *from = -w / 2;  *to = w - w / 2; break; /* CW / CW-R */
    case 0x40: *from = -w;      *to = 0;       break; /* RTTY */
    case 0x50: *from = 0;       *to = w;       break; /* RTTY-R */
    default:   *from = -w / 2;  *to = w - w / 2; break; /* AM / FM */
    }
}

static void draw_vfo_overlay(hb_canvas *c, uint32_t half)
{
    const hb_color vfo = HB_RGB(255, 32, 32);
    int from, to;
    passband_edges_hz(&from, &to);
    int cx = D3_X0 + D3_W / 2;
    int64_t span = (int64_t)half * 2;
    int x1 = cx + (int)((int64_t)from * D3_W / span);
    int x2 = cx + (int)((int64_t)to * D3_W / span);
    if (x2 < x1) {
        int q = x1; x1 = x2; x2 = q;
    }
    if (x1 < D3_X0) x1 = D3_X0;
    if (x2 > D3_X0 + D3_W) x2 = D3_X0 + D3_W;

    for (int y = D3_Y0; y < D3_Y0 + D3_H; ++y) {
        hb_color *row = c->pixels + y * c->stride;
        for (int x = x1; x < x2; ++x)
            row[x] = blend565(row[x], vfo, 51);
    }

    int line_w = 3;
    int lx = cx - line_w / 2;
    hb_fill_rect(c, lx, D3_Y0, line_w, D3_H, vfo);
}

/* ---- UI ----------------------------------------------------------------------------- */

static bool in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

/* Solid 1 px bordered box. Corners are filled, never cut out. */
static void draw_round_box(hb_canvas *c, int x, int y, int w, int h,
                           hb_color fill, hb_color edge)
{
    if (w <= 0 || h <= 0)
        return;
    hb_fill_rect(c, x, y, w, h, edge);
    if (w > 2 && h > 2)
        hb_fill_rect(c, x + 1, y + 1, w - 2, h - 2, fill);
}

static void draw_button(hb_canvas *c, int x, int y, int w, int h,
                        const char *label, bool active, hb_color text)
{
    hb_color fill = active ? HB_RGB(10, 38, 16) : COL_BTN;
    hb_color edge = active ? HB_RGB(48, 228, 98) : COL_BTN_EDGE;
    draw_round_box(c, x, y, w, h, fill, edge);
    draw_text_centered_box(c, x, y, w, h, label, 14, 1,
                           active ? COL_WHITE : text);
}

enum {
    QI_SPAN, QI_3D, QI_HOLD, QI_TILT, QI_RF, QI_PWR
};

static const uint16_t g_quick_x[QUICK_COUNT] = { 8, 86, 164, 242, 320, 398 };
static const uint8_t g_quick_w[QUICK_COUNT] = { 74, 74, 74, 74, 74, 74 };

static const char *rf_level_name(void);

static void draw_ui_pixel(hb_canvas *c, int x, int y, hb_color col)
{
    if ((unsigned)x < (unsigned)c->w && (unsigned)y < (unsigned)c->h)
        c->pixels[y * c->stride + x] = col;
}

static void draw_ui_line(hb_canvas *c, int x0, int y0, int x1, int y1,
                         hb_color col)
{
    int dx = x1 >= x0 ? x1 - x0 : x0 - x1;
    int dy = y1 >= y0 ? y1 - y0 : y0 - y1;
    int sx = x1 >= x0 ? 1 : -1;
    int sy = y1 >= y0 ? 1 : -1;
    int err = (dx >= dy ? dx : -dy) / 2;
    for (;;) {
        draw_ui_pixel(c, x0, y0, col);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = err;
        if (e2 > -dx) { err -= dy; x0 += sx; }
        if (e2 < dy)  { err += dx; y0 += sy; }
    }
}

static void draw_quick_icon(hb_canvas *c, int x, int y, int icon,
                            hb_color col)
{
    switch (icon) {
    case QI_SPAN:
        for (int i = 0; i < 16; i += 4)
            draw_ui_line(c, x + i, y + 8, x + i + 2, y + 8, col);
        draw_ui_line(c, x, y + 4, x, y + 12, col);
        draw_ui_line(c, x + 15, y + 4, x + 15, y + 12, col);
        break;
    case QI_3D:
        draw_ui_line(c, x, y + 13, x + 4, y + 4, col);
        draw_ui_line(c, x + 4, y + 4, x + 7, y + 10, col);
        draw_ui_line(c, x + 7, y + 10, x + 11, y + 2, col);
        draw_ui_line(c, x + 11, y + 2, x + 15, y + 13, col);
        break;
    case QI_HOLD:
        hb_fill_rect(c, x + 3, y + 3, 3, 11, col);
        hb_fill_rect(c, x + 10, y + 3, 3, 11, col);
        break;
    case QI_TILT:
        draw_ui_line(c, x + 1, y + 13, x + 14, y + 13, col);
        draw_ui_line(c, x + 2, y + 12, x + 12, y + 2, col);
        break;
    case QI_RF:
        hb_fill_rect(c, x + 1, y + 9, 3, 6, col);
        hb_fill_rect(c, x + 6, y + 6, 3, 9, col);
        hb_fill_rect(c, x + 11, y + 3, 3, 12, col);
        break;
    case QI_PWR:
        draw_ui_line(c, x + 9, y + 1, x + 4, y + 8, col);
        draw_ui_line(c, x + 4, y + 8, x + 8, y + 8, col);
        draw_ui_line(c, x + 8, y + 8, x + 6, y + 15, col);
        draw_ui_line(c, x + 6, y + 15, x + 13, y + 6, col);
        draw_ui_line(c, x + 13, y + 6, x + 9, y + 6, col);
        draw_ui_line(c, x + 9, y + 6, x + 11, y + 1, col);
        break;
    default:
        break;
    }
}

static void draw_quick_control(hb_canvas *c, int x, int w,
                               const char *value, const char *label,
                               int icon, bool active, hb_color accent,
                               hb_color value_col, bool amber_underline)
{
    const int y = QUICK_BAR_Y;
    const int h = QUICK_BAR_H;
    hb_color fill = HB_RGB(12, 16, 21);
    if (active)
        fill = accent == COL_CYAN ? HB_RGB(4, 22, 29)
             : accent == COL_AMBER ? HB_RGB(34, 27, 10)
                                   : HB_RGB(8, 30, 15);
    hb_color edge = active ? accent : HB_RGB(45, 53, 61);
    draw_round_box(c, x, y, w, h, fill, edge);

    int value_w = text_width(value, 12, 1);
    int label_w = text_width(label, 10, 1);
    int text_w = value_w > label_w ? value_w : label_w;
    int content_w = 16 + 5 + text_w;
    int group_x = x + (w - content_w) / 2;
    if (group_x < x + 4)
        group_x = x + 4;
    int text_x = group_x + 21;
    int text_cx = text_x + text_w / 2;

    draw_quick_icon(c, group_x, y + (h - 16) / 2, icon,
                    active ? accent : HB_RGB(175, 184, 191));
    draw_text(c, text_cx, y + 15, value, 12, 1, value_col, 1);
    draw_text(c, text_cx, y + 29, label, 10, 1, COL_DIM, 1);
    if (amber_underline) {
        hb_color under = g_pwr_adjust
                             ? COL_AMBER
                             : blend565(fill, COL_AMBER, 140);
        hb_fill_rect(c, x + 2, y + h - 2, w - 4, 1, under);
    }
}

static void draw_quick_bar(hb_canvas *c)
{
    hb_fill_rect(c, 0, QUICK_BAR_Y - 3, W, 1, HB_RGB(30, 36, 42));

    char span[12];
    format_span(span, g_span_hz);
    char tilt[8];
    char *tp = put_uint(tilt, g_tilt_deg[g_tilt_idx]);
    *tp = 0;
    char pwr[12];
    format_power_value(pwr);

    const char *values[QUICK_COUNT] = {
        span,
        g_use_3d ? tr("开", "ON") : tr("关", "OFF"),
        g_hold ? tr("开", "ON") : tr("关", "OFF"),
        tilt,
        rf_level_name(),
        pwr
    };
    const char *labels[QUICK_COUNT] = {
        "SPAN", "3D", "HOLD", "TILT", "RF", "PWR"
    };
    const int icons[QUICK_COUNT] = {
        QI_SPAN, QI_3D, QI_HOLD, QI_TILT, QI_RF, QI_PWR
    };
    for (int i = 0; i < QUICK_COUNT; ++i) {
        bool active = (i == 1 && g_use_3d) ||
                      (i == 2 && g_hold) ||
                      (i == 5 && g_pwr_adjust);
        hb_color accent = i == 1 ? COL_GREEN
                        : i == 2 ? COL_AMBER
                        : i == 4 ? COL_CYAN
                        : i == 5 ? COL_AMBER
                                 : HB_RGB(185, 194, 201);
        hb_color value_col = i == 1 ? (g_use_3d ? COL_GREEN : COL_DIM)
                           : i == 2 ? (g_hold ? COL_AMBER : COL_DIM)
                           : i == 4 ? COL_CYAN
                           : i == 5 ? COL_GREEN
                                    : COL_WHITE;
        draw_quick_control(c, g_quick_x[i], g_quick_w[i],
                           values[i], labels[i], icons[i],
                           active, accent, value_col, i == 5);
    }
}

static void set_toast(const char *s, uint32_t now)
{
    char *p = g_toast;
    while (*s) *p++ = *s++;
    *p = 0;
    g_toast_until = now + 1200u;
}

static void draw_status_card(hb_canvas *c, int x, int y, int w, int h,
                             const char *label, bool active,
                             hb_color accent)
{
    hb_color fill = active ? HB_RGB(7, 25, 13) : COL_BTN;
    if (active && accent == COL_CYAN)
        fill = HB_RGB(4, 22, 29);
    hb_color edge = active ? accent : COL_BTN_EDGE;
    draw_round_box(c, x, y, w, h, fill, edge);
    draw_text_centered_box(c, x + 2, y, w - 4, h, label, 10, 1,
                           active ? COL_WHITE : COL_DIM);
}

static void draw_comp_progress_card(hb_canvas *c, int x, int y, int w, int h)
{
    uint8_t raw = FW_TX_METER_GET(4);
    unsigned level = raw >= 241u ? 255u
                                 : ((unsigned)raw * 255u + 120u) / 241u;
    int fill_w = (int)(((unsigned)(w - 2) * level + 127u) / 255u);
    draw_round_box(c, x, y, w, h, HB_RGB(8, 12, 16), COL_BTN_EDGE);
    if (fill_w > 0)
        hb_fill_rect(c, x + 1, y + 1, fill_w, h - 2, HB_RGB(7, 78, 96));
    if (fill_w > 0 && fill_w < w - 2)
        hb_fill_rect(c, x + 1 + fill_w, y + 1, 1, h - 2, COL_CYAN);
    draw_text_centered_box(c, x + 2, y, w - 4, h, "COMP",
                           10, 1, COL_WHITE);
}

static void draw_status_cards(hb_canvas *c)
{
    bool break_in = cw_break_in_mode();
    const char *labels[8] = {
        "TUNER", "NB", "NR", notch_label(),
        agc_label(), pamp_label(), "COMP", break_in ? "BK-IN" : "VOX"
    };
    bool active[8] = {
        tuner_state() != 0u, function_active(FN_NB), function_active(FN_NR),
        function_active(FN_NOTCH), true, pamp_mode() != 0u,
        function_active(FN_COMP), function_active(break_in ? FN_BKIN : FN_VOX)
    };
    for (int i = 0; i < 8; ++i) {
        int x = 5 + i * 59;
        int y = 40;
        if (i == 6 && tx_active_now()) {
            draw_comp_progress_card(c, x, y, 56, 18);
            continue;
        }
        hb_color accent = i == 4 ? COL_CYAN : COL_GREEN;
        draw_status_card(c, x, y, 56, 18, labels[i], active[i], accent);
    }
}

static void draw_band_plan_strip(hb_canvas *c, uint32_t center,
                                 uint32_t half)
{
    const int y = 64;
    const int h = 11;
    hb_fill_rect(c, 0, y - 1, W, h + 2, COL_BG);
    if (!half)
        return;
    int64_t left = (int64_t)center - (int64_t)half;
    int64_t span = (int64_t)half * 2;

    /* General-coverage base keeps every tunable frequency populated. */
    hb_color gen_accent = band_plan_color(BP_GEN);
    hb_fill_rect(c, 0, y, W, h, blend565(COL_BG, gen_accent, 54));
    hb_fill_rect(c, 0, y, W, 1, blend565(COL_BG, gen_accent, 105));

    int cursor = 0;
    for (unsigned i = 0;
         i < sizeof g_plan_segments / sizeof g_plan_segments[0]; ++i) {
        const band_plan_seg *seg = &g_plan_segments[i];
        if ((int64_t)seg->end <= left || (int64_t)seg->start >= left + span)
            continue;
        int64_t a = ((int64_t)seg->start - left) * W / span;
        int64_t b = ((int64_t)seg->end - left) * W / span;
        if (a < 0) a = 0;
        if (b > W) b = W;
        int x = (int)a;
        int stop = (int)b;
        if (stop <= x)
            continue;

        if (x > cursor) {
            const char *gen = band_plan_label(BP_GEN);
            if (x - cursor >= text_width(gen, 10, 1) + 6)
                draw_text_centered_box(c, cursor, y, x - cursor, h,
                                       gen, 10, 1, HB_RGB(150, 164, 178));
        }

        int w = stop - x;
        if (w > 1)
            w -= 1;
        hb_color accent = band_plan_color(seg->type);
        hb_color fill = blend565(COL_BG, accent, 74);
        hb_fill_rect(c, x, y, w, h, fill);
        hb_fill_rect(c, x, y, w, 1, blend565(COL_BG, accent, 150));
        const char *label = band_plan_label(seg->type);
        if (label[0] && w >= text_width(label, 10, 1) + 6)
            draw_text_centered_box(c, x, y, w, h, label, 10, 1, COL_WHITE);
        if (stop > cursor)
            cursor = stop;
    }

    if (cursor < W) {
        const char *gen = band_plan_label(BP_GEN);
        if (W - cursor >= text_width(gen, 10, 1) + 6)
            draw_text_centered_box(c, cursor, y, W - cursor, h,
                                   gen, 10, 1, HB_RGB(150, 164, 178));
    }
}

static hb_color s_meter_color(unsigned pos)
{
    const hb_color c0 = HB_RGB(20, 182, 210);
    const hb_color c1 = HB_RGB(34, 197, 94);
    const hb_color c2 = HB_RGB(232, 202, 58);
    const hb_color c3 = HB_RGB(240, 132, 45);
    const hb_color c4 = HB_RGB(205, 72, 72);
    if (pos < 48u)
        return blend565(c0, c1, pos * 255u / 48u);
    if (pos < 112u)
        return blend565(c1, c2, (pos - 48u) * 255u / 64u);
    if (pos < 192u)
        return blend565(c2, c3, (pos - 112u) * 255u / 80u);
    return blend565(c3, c4, (pos - 192u) * 255u / 63u);
}

static void draw_s_meter_bar(hb_canvas *c, int x, int y, int w, int h,
                             uint8_t peak)
{
    hb_fill_rect(c, x, y, w, h, HB_RGB(19, 24, 29));
    int level = peak;
    if (level > 160) level = 160;
    int fill_w = (w - 2) * level / 160;
    int denom = w > 3 ? w - 3 : 1;
    for (int i = 0; i < fill_w; ++i) {
        unsigned pos = (unsigned)i * 255u / (unsigned)denom;
        hb_fill_rect(c, x + 1 + i, y + 1, 1, h - 2,
                     s_meter_color(pos));
    }
    for (int i = 1; i < 8; ++i) {
        int tx = x + i * w / 8;
        hb_fill_rect(c, tx, y, 1, 2, HB_RGB(55, 65, 75));
        hb_fill_rect(c, tx, y + h - 2, 1, 2, HB_RGB(55, 65, 75));
    }
    if (level > 0) {
        int mx = x + fill_w;
        if (mx >= x + w) mx = x + w - 1;
        hb_fill_rect(c, mx, y, 1, h, COL_WHITE);
    }
}

static void draw_top_bar(hb_canvas *c, int peak)
{
    uint32_t hz = current_frequency();
    uint8_t mode, data;
    current_mode(&mode, &data);

    hb_fill_rect(c, 0, 0, W, 37, COL_BG);
    hb_fill_rect(c, 0, 36, W, 1, HB_RGB(37, 46, 51));

    draw_text_centered_box(c, 4, 1, 54, 34, mode_name(mode, data),
                           14, 1, COL_WHITE);

    char filter[6] = {
        'F', 'I', 'L', (char)('0' + g_filter), 0
    };
    draw_text_centered_box(c, 58, 1, 40, 34, filter,
                           12, 1, COL_CYAN);

    char freq[20];
    format_frequency(freq, hz);
    int fx = 304 - frequency_width(freq);
    draw_text(c, fx - 4, 17, vfo_caption(),
              10, 1, COL_DIM, 2);
    draw_frequency_hd(c, fx, 27, freq);

    hb_fill_rect(c, 336, 5, 1, 28, HB_RGB(40, 48, 54));

    unsigned seg = ((unsigned)peak * 10u + 80u) / 160u;
    if (seg > 10u) seg = 10u;
    draw_s_meter_bar(c, 340, 11, 68, 10, peak);

    unsigned label_seg = seg * 16u / 10u;
    if (label_seg > 16u) label_seg = 16u;
    draw_text(c, 474, 20, g_smeter_labels[label_seg],
              12, 1, COL_WHITE, 2);
    char clock[12];
    format_clock(clock);
    draw_text(c, 474, 32, clock, 12, 1, COL_WHITE, 2);
}

static void draw_main_ui(hb_canvas *c)
{
    uint32_t hz = current_frequency();
    uint32_t half = g_span_hz;
    uint32_t center = SCOPE_UI_CENTER ? SCOPE_UI_CENTER : hz;
    uint32_t low = center > half ? center - half : 0u;
    uint32_t high = center + half;

    ensure_view_cache(center, half);
    int peak = wf_peak();

    draw_top_bar(c, peak);
    draw_status_cards(c);
    draw_band_plan_strip(c, center, half);

    if (g_use_3d) {
        draw_surface_3d(c, center, half);
    } else {
        hb_fill_rect(c, D3_X0, D3_Y0, D3_W, D3_H, HB_RGB(1, 4, 8));
        draw_surface_2d(c);
    }
    draw_vfo_overlay(c, half);

    char left[16], mid[16], right[16];
    format_mhz4(left, low);
    format_mhz4(mid, center);
    format_mhz4(right, high);
    draw_text(c, 20, FREQUENCY_LABEL_Y, left, 10, 1, COL_WHITE, 0);
    draw_text(c, W / 2, FREQUENCY_LABEL_Y, mid, 10, 1, COL_WHITE, 1);
    draw_text(c, W - 20, FREQUENCY_LABEL_Y, right, 10, 1, COL_WHITE, 2);
    draw_quick_bar(c);

    if (g_toast[0] && (int32_t)(g_toast_until - hb_millis()) > 0) {
        int tw = text_width(g_toast, 12, 1);
        hb_fill_rect(c, 216 - tw / 2 - 5, 148, tw + 10, 14, HB_RGB(10, 15, 19));
        draw_text(c, 216, 158, g_toast, 12, 1, COL_AMBER, 1);
    }
}

static void draw_function_button(hb_canvas *c, int x, int y, int w, int h,
                                 int item)
{
    bool active = function_active(item);
    bool selected = (int)g_func_sel == item;
    hb_color fill = active ? HB_RGB(10, 38, 16) : HB_RGB(12, 16, 21);
    hb_color edge = selected ? COL_CYAN
                             : active ? HB_RGB(48, 228, 98)
                                      : HB_RGB(45, 53, 61);
    draw_round_box(c, x, y, w, h, fill, edge);
    draw_text_box(c, x + 14, y, w - 84, h, function_label(item),
                  14, 1, COL_WHITE, 0);
    draw_text_box(c, x + w - 82, y, 68, h, function_state_text(item),
                  14, 1, active ? COL_GREEN : COL_DIM, 2);
}

static const char *menu_category_name(int category)
{
    return category == MENU_SPECTRUM
               ? tr("频谱", "SPECTRUM")
               : tr("系统", "SYSTEM");
}

static const char *rf_level_name(void)
{
    static const char *const zh[3] = { "低", "中", "高" };
    static const char *const en[3] = { "LOW", "MID", "HIGH" };
    return g_lang_zh ? zh[g_rf_idx] : en[g_rf_idx];
}

static bool text_has_cjk(const char *s)
{
    for (; *s; ++s) {
        uint8_t ch = (uint8_t)*s;
        if (ch >= 0xE4u && ch <= 0xE9u)
            return true;
    }
    return false;
}

static void draw_menu_card(hb_canvas *c, int x, int y, int w, int h,
                           const char *title, const char *value,
                           bool active, hb_color accent)
{
    hb_color fill = active ? HB_RGB(10, 34, 17) : HB_RGB(12, 16, 21);
    hb_color edge = active ? HB_RGB(48, 228, 98) : HB_RGB(45, 53, 61);
    hb_color mark = accent == COL_RED ? COL_RED
                                     : active ? COL_GREEN : accent;
    draw_round_box(c, x, y, w, h, fill, edge);
    hb_fill_rect(c, x + 7, y + 11, 3, h - 22, mark);
    draw_text_box(c, x + 14, y + 5, w - 20, 18, title, 12, 1,
                  accent == COL_RED ? COL_RED : COL_WHITE, 1);
    int value_size = text_has_cjk(value) ? 10 : 12;
    draw_text_box(c, x + 14, y + 27, w - 20, 22, value, value_size, 1,
                  active ? COL_GREEN : accent, 1);
}

static void draw_overlay(hb_canvas *c)
{
    if (g_overlay == OV_NONE)
        return;

    if (g_overlay == OV_BAND) {
        hb_fill_rect(c, 56, 22, 368, 202, COL_PANEL);
        hb_fill_rect(c, 56, 22, 368, 1, COL_BTN_EDGE);
        hb_fill_rect(c, 56, 223, 368, 1, COL_BTN_EDGE);
        draw_text(c, 240, 48, tr("波段", "BAND"), 14, 1, COL_WHITE, 1);
        for (int i = 0; i < 11; ++i) {
            int col = i & 1, row = i >> 1;
            int x = 66 + col * 176, y = 60 + row * 26;
            const char *label = g_lang_zh ? g_bands[i].label_zh
                                          : g_bands[i].label;
            draw_button(c, x, y, 170, 24, label, false,
                        COL_WHITE);
        }
    } else if (g_overlay == OV_MODE) {
        hb_fill_rect(c, 68, 38, 344, 176, COL_PANEL);
        hb_fill_rect(c, 68, 38, 344, 1, COL_BTN_EDGE);
        hb_fill_rect(c, 68, 213, 344, 1, COL_BTN_EDGE);
        draw_text(c, 240, 62, "MODE", 14, 1, COL_WHITE, 1);
        for (int i = 0; i < 8; ++i) {
            int col = i & 1, row = i >> 1;
            int x = 78 + col * 164, y = 74 + row * 29;
            draw_button(c, x, y, 158, 24, g_modes[i].label, false,
                        COL_WHITE);
        }
    } else if (g_overlay == OV_MENU) {
        hb_fill_rect(c, 0, 0, W, H, COL_PANEL);
        hb_fill_rect(c, 0, 41, W, 1, COL_BTN_EDGE);
        hb_fill_rect(c, 0, 222, W, 1, COL_BTN_EDGE);
        draw_text_box(c, 0, 0, W, 44, tr("菜单", "MENU"),
                      14, 1, COL_WHITE, 1);

        if (g_menu_cat == MENU_SPECTRUM) {
            char span[12];
            format_span(span, g_span_hz);
            char tilt[8];
            char *tp = tilt;
            tp = put_uint(tp, g_tilt_deg[g_tilt_idx]);
            *tp = 0;
            const char *labels[8] = {
                tr("跨度", "SPAN"),
                tr("倾角", "TILT"),
                tr("灵敏度", "RF"),
                tr("3D 配色", "3D COLOR"),
                tr("瀑布配色", "WF COLOR"),
                tr("保持", "HOLD"),
                tr("重置视图", "RESET VIEW"),
                tr("3D 频谱", "3D VIEW")
            };
            const char *values[8] = {
                span, tilt, rf_level_name(), d3_color_name(), wf_palette_name(),
                g_hold ? tr("开", "ON") : tr("关", "OFF"),
                tr("执行", "RUN"),
                g_use_3d ? tr("开", "ON") : tr("关", "OFF")
            };
            for (int i = 0; i < 8; ++i) {
                int col = i % MENU_COLS, row = i / MENU_COLS;
                int x = MENU_GRID_X +
                        col * MENU_CARD_STEP_X;
                int y = MENU_GRID_Y + row * MENU_CARD_STEP_Y;
                draw_menu_card(c, x, y, MENU_CARD_W, MENU_CARD_H,
                               labels[i], values[i],
                               (i == 5 && g_hold) || (i == 7 && g_use_3d),
                               COL_WHITE);
            }
        } else {
            const char *titles[3] = {
                tr("发射弹窗", "TX DISPLAY"),
                tr("语言", "LANGUAGE"),
                tr("退出", "EXIT")
            };
            const char *values[3] = {
                g_tx_theme == TX_THEME_POPUP
                    ? tr("居中", "CENTER")
                    : tr("右上", "TOP RIGHT"),
                tr("中文", "ENGLISH"),
                tr("关闭插件", "EXIT APP")
            };
            const hb_color accents[3] = { COL_CYAN, COL_CYAN, COL_RED };
            for (int i = 0; i < 3; ++i) {
                int col = i % MENU_COLS, row = i / MENU_COLS;
                int x = MENU_GRID_X +
                        col * MENU_CARD_STEP_X;
                int y = MENU_GRID_Y + row * MENU_CARD_STEP_Y;
                draw_menu_card(c, x, y, MENU_CARD_W, MENU_CARD_H,
                               titles[i], values[i], false, accents[i]);
            }
        }

        for (int i = 0; i < MENU_CAT_COUNT; ++i) {
            draw_button(c, MENU_TAB_X + i * MENU_TAB_STEP, MENU_TAB_Y,
                        MENU_TAB_W, MENU_TAB_H,
                        menu_category_name(i), g_menu_cat == (uint8_t)i,
                        COL_WHITE);
        }
    } else if (g_overlay == OV_FUNCTION) {
        hb_fill_rect(c, 0, 0, W, H, COL_PANEL);
        hb_fill_rect(c, 0, 44, W, 1, COL_BTN_EDGE);
        draw_text_box(c, 0, 0, W, 44, tr("功能", "FUNCTION"),
                      14, 1, COL_WHITE, 1);
        for (int i = 0; i < FN_COUNT; ++i) {
            int col = i % FUNC_COLS, row = i / FUNC_COLS;
            int x = FUNC_GRID_X + col * FUNC_CARD_STEP_X;
            int y = FUNC_GRID_Y + row * FUNC_CARD_STEP_Y;
            draw_function_button(c, x, y, FUNC_CARD_W, FUNC_CARD_H, i);
        }
    }
}

/* ---- actions ------------------------------------------------------------------------ */

static void build_zoom_steps(uint32_t anchor)
{
    static const uint32_t ref[] = {
        500000u, 400000u, 315000u, 250000u, 200000u, 160000u,
        125000u, 100000u, 50000u, 25000u, 12500u,
        6250u, 3125u, 1562u, 781u, 500u
    };
    if (anchor < 500u) anchor = 500u;
    if (anchor > 500000u) anchor = 500000u;
    int n = 0;
    bool placed = false;
    for (unsigned i = 0; i < sizeof ref / sizeof ref[0]; ++i) {
        uint32_t v = ref[i];
        if (!placed && anchor > v) {
            if (!n || g_zoom_steps[n - 1] != anchor)
                g_zoom_steps[n++] = anchor;
            placed = true;
        }
        if (v == anchor)
            placed = true;
        if (!n || g_zoom_steps[n - 1] != v)
            g_zoom_steps[n++] = v;
    }
    if (!placed && (!n || g_zoom_steps[n - 1] != anchor))
        g_zoom_steps[n++] = anchor;
    g_zoom_count = n;
}

static uint32_t span_at_zoom_level(int level)
{
    if (level < 0) level = 0;
    if (level >= g_zoom_count) level = g_zoom_count - 1;
    return g_zoom_steps[level];
}

static int zoom_level_count(void)
{
    return g_zoom_count;
}

static int current_zoom_level(void)
{
    int n = zoom_level_count();
    int best = 0;
    uint32_t best_diff = UINT32_MAX;
    for (int i = 0; i < n; ++i) {
        uint32_t v = span_at_zoom_level(i);
        uint32_t diff = v > g_span_hz ? v - g_span_hz : g_span_hz - v;
        if (diff < best_diff) {
            best = i;
            best_diff = diff;
        }
    }
    return best;
}

static void apply_hardware_span(uint32_t half)
{
    if (half < 5000u) half = 5000u;
    if (half > 500000u) half = 500000u;
    if (half == g_acquire_half_hz && half == g_last_hw_half)
        return;
    g_acquire_half_hz = half;
    g_last_hw_half = half;
    civ_scope_span(half);
}

/* Stop zooming in once the whole receive passband no longer fits inside the
 * view. A small margin keeps both filter edges visible, like the reference UI. */
static int narrowest_zoom_level(void)
{
    int from, to;
    passband_edges_hz(&from, &to);
    int edge = from < 0 ? -from : from;
    int other = to < 0 ? -to : to;
    if (other > edge) edge = other;
    uint32_t need = (uint32_t)edge * 5u / 4u;
    if (need < 500u) need = 500u;

    int last = 0;
    for (int i = 0; i < g_zoom_count; ++i) {
        if (g_zoom_steps[i] >= need)
            last = i;
        else
            break;
    }
    return last;
}

static void set_zoom_level(int level)
{
    int n = zoom_level_count();
    if (level < 0) level = 0;
    int min_level = narrowest_zoom_level();
    if (level >= n) level = n - 1;
    if (level > min_level) level = min_level;
    uint32_t next = span_at_zoom_level(level);
    if (next == g_span_hz)
        return;
    g_span_hz = next;
    g_cache_valid = false;
    g_d3_peak_valid = false;

    if (next > g_acquire_half_hz) {
        apply_hardware_span(next);
    } else if ((uint64_t)next * 8u < g_acquire_half_hz) {
        static const uint32_t hw[] = {
            5000u, 10000u, 25000u, 50000u, 100000u, 250000u, 500000u
        };
        uint32_t target = next * 8u;
        uint32_t pick = 0;
        for (unsigned i = 0; i < sizeof hw / sizeof hw[0]; ++i) {
            if (hw[i] >= target && hw[i] < g_acquire_half_hz) {
                pick = hw[i];
                break;
            }
        }
        if (pick)
            apply_hardware_span(pick);
    }
}

static void cycle_span(void)
{
    int idx = current_zoom_level();
    int narrowest = narrowest_zoom_level();
    set_zoom_level(idx >= narrowest ? 0 : idx + 1);
}

static void adjust_zoom_steps(int zoom_delta)
{
    if (zoom_delta > 20) zoom_delta = 20;
    if (zoom_delta < -20) zoom_delta = -20;
    set_zoom_level(current_zoom_level() + zoom_delta);
}

static void adjust_power_steps(int delta)
{
    if (delta > 100) delta = 100;
    if (delta < -100) delta = -100;
    int watts = (int)rf_power_watts() + delta;
    if (watts < 1) watts = 1;
    if (watts > 100) watts = 100;
    if ((unsigned)watts == rf_power_watts())
        return;
    civ_set_power_watts((unsigned)watts);
    char msg[16] = { 'P', 'W', 'R', ' ' };
    char *p = put_uint(msg + 4, (uint32_t)watts);
    *p++ = 'W';
    *p = 0;
    set_toast(msg, hb_millis());
}

static void toggle_tuner(void)
{
    uint8_t state = tuner_state();
    uint8_t next = state != 0u ? 0u : 1u;
    FW_TUNER_COMMAND(next);
    set_toast(next ? tr("天调开", "TUNER ON") : tr("天调关", "TUNER OFF"),
              hb_millis());
}

static void start_tuner_tune(void)
{
    if (tuner_state() == 0u)
        FW_TUNER_COMMAND(1);
    if (FW_TUNER_COMMAND(2) != 0)
        FW_TUNER_START();
    set_toast(tr("开始调谐", "TUNING"), hb_millis());
}

static void toggle_vm_mode(void)
{
    FW_VM_TOGGLE();
}

static void dispatch_system_command(uint16_t command)
{
    FW_SYSTEM_COMMAND(command);
}

static void cycle_agc(void)
{
    uint8_t next = (uint8_t)((agc_raw() + 1u) % 3u);
    civ_set_function(0x12, (uint8_t)(next + 1u));
    set_toast(agc_label(), hb_millis());
}

static void cycle_pamp_short(void)
{
    uint8_t s = pamp_bits();
    if (s & 4u) {
        FW_ATT_SET(0);
        s = pamp_bits();
    }
    uint8_t cur = s & 3u;
    uint8_t next = cur == 1u ? 2u : cur == 2u ? 0u : 1u;
    FW_PAMP_SET(next);
    set_toast(pamp_label(), hb_millis());
}

static void toggle_pamp_att_long(void)
{
    bool att = (pamp_bits() & 4u) != 0u;
    FW_ATT_SET(att ? 0u : 1u);
    set_toast(pamp_label(), hb_millis());
}

static void toggle_vox_bkin_key(void)
{
    uint8_t mode, data;
    current_mode(&mode, &data);
    uint8_t base = mode & 0xF0u;
    bool cw = base == 0x20u || base == 0x30u;
    function_toggle(cw ? FN_BKIN : FN_VOX);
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
    static const char *const zh[] = { "灵敏度低", "灵敏度中", "灵敏度高" };
    static const char *const en[] = { "RF LOW", "RF MID", "RF HIGH" };
    set_toast(g_lang_zh ? zh[g_rf_idx] : en[g_rf_idx], hb_millis());
}

static void cycle_language(void)
{
    g_lang_zh = !g_lang_zh;
}

static void cycle_d3_color(void)
{
    g_d3_color = (uint8_t)((g_d3_color + 1u) % 3u);
    rebuild_palettes();
    g_d3_peak_valid = false;
}

static void cycle_wf_palette(void)
{
    g_wf_palette = (uint8_t)((g_wf_palette + 1u) % 7u);
    rebuild_palettes();
    g_d3_peak_valid = false;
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

static void function_select_step(int delta)
{
    int value = (int)g_func_sel + delta;
    while (value < 0) value += FN_COUNT;
    while (value >= FN_COUNT) value -= FN_COUNT;
    g_func_sel = (uint8_t)value;
}

static bool handle_overlay_touch(int x, int y, bool *exit_app)
{
    if (g_overlay == OV_BAND) {
        for (int i = 0; i < 11; ++i) {
            int col = i & 1, row = i >> 1;
            int bx = 66 + col * 176, by = 60 + row * 26;
            if (!in_rect(x, y, bx, by, 170, 24))
                continue;
            civ_set_frequency(g_bands[i].hz);
            g_overlay = OV_NONE;
            return true;
        }
    } else if (g_overlay == OV_MODE) {
        for (int i = 0; i < 8; ++i) {
            int col = i & 1, row = i >> 1;
            int bx = 78 + col * 164, by = 74 + row * 29;
            if (!in_rect(x, y, bx, by, 158, 24))
                continue;
            apply_mode_with_default_filter(g_modes[i].code);
            g_overlay = OV_NONE;
            return true;
        }
    } else if (g_overlay == OV_MENU) {
        for (int i = 0; i < MENU_CAT_COUNT; ++i) {
            if (!in_rect(x, y, MENU_TAB_X + i * MENU_TAB_STEP, MENU_TAB_Y,
                         MENU_TAB_W, MENU_TAB_H))
                continue;
            g_menu_cat = (uint8_t)i;
            return true;
        }
        if (g_menu_cat == MENU_SPECTRUM) {
            for (int i = 0; i < 8; ++i) {
                int col = i % MENU_COLS, row = i / MENU_COLS;
                int bx = MENU_GRID_X +
                         col * MENU_CARD_STEP_X;
                int by = MENU_GRID_Y + row * MENU_CARD_STEP_Y;
                if (!in_rect(x, y, bx, by, MENU_CARD_W, MENU_CARD_H))
                    continue;
                switch (i) {
                case 0: cycle_span(); break;
                case 1: cycle_tilt(); break;
                case 2: cycle_rf(); break;
                case 3: cycle_d3_color(); break;
                case 4: cycle_wf_palette(); break;
                case 5: g_hold = !g_hold; break;
                case 6:
                    g_tilt_idx = 1u;
                    g_use_3d = true;
                    g_hold = false;
                    g_d3_peak_valid = false;
                    break;
                default:
                    g_use_3d = !g_use_3d;
                    g_d3_peak_valid = false;
                    break;
                }
                return true;
            }
        } else {
            for (int i = 0; i < 3; ++i) {
                int col = i % MENU_COLS, row = i / MENU_COLS;
                int bx = MENU_GRID_X + col * MENU_CARD_STEP_X;
                int by = MENU_GRID_Y + row * MENU_CARD_STEP_Y;
                if (!in_rect(x, y, bx, by, MENU_CARD_W, MENU_CARD_H))
                    continue;
                if (i == 0)
                    g_tx_theme = g_tx_theme == TX_THEME_POPUP
                                     ? TX_THEME_MAIN : TX_THEME_POPUP;
                else if (i == 1)
                    cycle_language();
                else
                    *exit_app = true;
                return true;
            }
        }
    } else if (g_overlay == OV_FUNCTION) {
        for (int i = 0; i < FN_COUNT; ++i) {
            int col = i % FUNC_COLS, row = i / FUNC_COLS;
            int bx = FUNC_GRID_X + col * FUNC_CARD_STEP_X;
            int by = FUNC_GRID_Y + row * FUNC_CARD_STEP_Y;
            if (!in_rect(x, y, bx, by, FUNC_CARD_W, FUNC_CARD_H))
                continue;
            g_func_sel = (uint8_t)i;
            function_toggle(i);
            return true;
        }
    }
    return false;
}

static bool handle_quick_touch(int x, int y)
{
    if (y < QUICK_BAR_Y - 5 ||
        y >= QUICK_BAR_Y + QUICK_BAR_H + 5)
        return false;
    for (int i = 0; i < QUICK_COUNT; ++i) {
        if (!in_rect(x, y, g_quick_x[i], QUICK_BAR_Y - 5,
                     g_quick_w[i], QUICK_BAR_H + 10))
            continue;
        if (i != 5)
            g_pwr_adjust = false;
        switch (i) {
        case 0: cycle_span(); break;
        case 1:
            g_use_3d = !g_use_3d;
            g_d3_peak_valid = false;
            break;
        case 2:
            g_hold = !g_hold;
            break;
        case 3:
            cycle_tilt();
            break;
        case 4:
            cycle_rf();
            break;
        default:
            g_pwr_adjust = !g_pwr_adjust;
            g_overlay = OV_NONE;
            break;
        }
        return true;
    }
    return false;
}

static void handle_touch(int x, int y, bool *exit_app)
{
    if (g_overlay == OV_MODE && in_rect(x, y, 4, 1, 56, 35)) {
        g_overlay = OV_NONE;
        return;
    }
    if (g_overlay == OV_BAND && in_rect(x, y, 176, 1, 160, 35)) {
        g_overlay = OV_NONE;
        return;
    }
    if (g_overlay != OV_NONE) {
        (void)handle_overlay_touch(x, y, exit_app);
        return;
    }
    if (handle_quick_touch(x, y))
        return;

    for (int i = 0; i < 8; ++i) {
        int bx = 5 + i * 59;
        if (!in_rect(x, y, bx, 40, 56, 18))
            continue;
        switch (i) {
        case 0: toggle_tuner(); break;
        case 1: function_toggle(FN_NB); break;
        case 2: function_toggle(FN_NR); break;
        case 3: function_toggle(FN_NOTCH); break;
        case 4: cycle_agc(); break;
        case 5: cycle_pamp_short(); break;
        case 6: function_toggle(FN_COMP); break;
        case 7: toggle_vox_bkin_key(); break;
        default: break;
        }
        return;
    }

    if (in_rect(x, y, 4, 1, 56, 35)) {
        g_pwr_adjust = false;
        g_overlay = g_overlay == OV_MODE ? OV_NONE : OV_MODE;
        return;
    }
    if (in_rect(x, y, 58, 1, 40, 35)) {
        g_pwr_adjust = false;
        cycle_filter();
        return;
    }
    if (in_rect(x, y, 100, 1, 236, 35)) {
        g_pwr_adjust = false;
        g_overlay = g_overlay == OV_BAND ? OV_NONE : OV_BAND;
        return;
    }

    if (g_overlay != OV_NONE) {
        (void)handle_overlay_touch(x, y, exit_app);
        return;
    }
}

static char *put_dec1(char *p, int tenths, const char *unit)
{
    if (tenths < 0) tenths = 0;
    p = put_uint(p, (uint32_t)(tenths / 10));
    *p++ = '.';
    *p++ = (char)('0' + tenths % 10);
    while (*unit)
        *p++ = *unit++;
    *p = 0;
    return p;
}

typedef struct {
    uint8_t raw;
    uint16_t tenths;
} meter_point;

static uint16_t meter_interpolate(const meter_point *points, int count,
                                  uint8_t raw)
{
    if (raw <= points[0].raw)
        return points[0].tenths;
    for (int i = 1; i < count; ++i) {
        if (raw > points[i].raw)
            continue;
        unsigned span = (unsigned)points[i].raw - points[i - 1].raw;
        int delta = (int)points[i].tenths - points[i - 1].tenths;
        int part = (int)raw - points[i - 1].raw;
        if (delta <= 0 || !span)
            return points[i - 1].tenths;
        return (uint16_t)(points[i - 1].tenths +
                          ((uint32_t)part * (unsigned)delta + span / 2u) /
                              span);
    }
    return points[count - 1].tenths;
}

typedef struct {
    uint8_t pwr_raw, swr_raw, alc_raw, comp_raw;
    uint16_t pwr_tenths, swr_tenths, alc_tenths, comp_tenths;
    uint8_t bar[4];
} tx_readings;

static void read_tx_meters(tx_readings *r)
{
    static const meter_point power_cal[] = {
        {0, 0},     {21, 50},   {43, 100}, {65, 150},
        {83, 200},  {95, 250},  {105, 300}, {114, 350},
        {124, 400}, {143, 500}, {183, 750}, {213, 1000},
        {255, 1200}
    };
    static const meter_point swr_cal[] = {
        {0, 10}, {48, 15}, {80, 20}, {120, 30}, {240, 60}, {255, 60}
    };
    static const meter_point alc_cal[] = {
        {0, 0}, {120, 100}, {255, 100}
    };
    static const meter_point comp_cal[] = {
        {0, 0}, {130, 150}, {241, 300}, {255, 300}
    };

    r->pwr_raw = FW_TX_METER_GET(1);
    r->swr_raw = FW_TX_METER_GET(2);
    r->alc_raw = FW_TX_METER_GET(3);
    r->comp_raw = FW_TX_METER_GET(4);
    r->pwr_tenths = meter_interpolate(
        power_cal, (int)(sizeof power_cal / sizeof power_cal[0]), r->pwr_raw);
    r->swr_tenths = meter_interpolate(
        swr_cal, (int)(sizeof swr_cal / sizeof swr_cal[0]), r->swr_raw);
    r->alc_tenths = meter_interpolate(
        alc_cal, (int)(sizeof alc_cal / sizeof alc_cal[0]), r->alc_raw);
    r->comp_tenths = meter_interpolate(
        comp_cal, (int)(sizeof comp_cal / sizeof comp_cal[0]), r->comp_raw);

    r->bar[0] = r->pwr_tenths >= 1000u
                    ? 255u
                    : (uint8_t)(((int)r->pwr_tenths * 255 + 500) / 1000);
    r->bar[1] = r->swr_raw;
    r->bar[2] = r->alc_raw >= 120u
                    ? 255u
                    : (uint8_t)(((int)r->alc_raw * 255 + 60) / 120);
    r->bar[3] = r->comp_raw >= 241u
                    ? 255u
                    : (uint8_t)(((int)r->comp_raw * 255 + 120) / 241);
}

static hb_color tx_meter_color(int kind, unsigned pos)
{
    if (kind == 1) {
        if (pos < 128u)
            return blend565(HB_RGB(34, 197, 94), COL_AMBER, pos * 2u);
        return blend565(COL_AMBER, COL_RED,
                        (pos - 128u) * 255u / 127u);
    }
    if (kind == 2u)
        return blend565(HB_RGB(10, 78, 120), COL_CYAN, pos);
    if (pos < 176u)
        return blend565(HB_RGB(34, 197, 94), HB_RGB(225, 200, 55),
                        pos * 255u / 176u);
    return blend565(HB_RGB(225, 200, 55), COL_AMBER,
                    (pos - 176u) * 255u / 79u);
}

static void draw_tx_bar(hb_canvas *c, int x, int y, int w, int h,
                        uint8_t raw, int kind)
{
    hb_fill_rect(c, x, y, w, h, HB_RGB(20, 26, 32));
    int fill_w = (w * (int)raw + 127) / 255;
    if (fill_w < 0) fill_w = 0;
    if (fill_w > w) fill_w = w;
    int denom = w > 1 ? w - 1 : 1;
    for (int i = 0; i < fill_w; ++i) {
        unsigned pos = (unsigned)i * 255u / (unsigned)denom;
        hb_fill_rect(c, x + i, y, 1, h, tx_meter_color(kind, pos));
    }
    hb_fill_rect(c, x, y, w, 1, HB_RGB(45, 53, 61));
    hb_fill_rect(c, x, y + h - 1, w, 1, HB_RGB(45, 53, 61));
    if (fill_w > 0) {
        int mx = fill_w < w ? x + fill_w : x + w - 1;
        hb_fill_rect(c, mx, y, 1, h, COL_WHITE);
    }
}

static void blend_black_rect(hb_canvas *c, int x, int y, int w, int h,
                             unsigned alpha)
{
    for (int yy = 0; yy < h; ++yy) {
        int py = y + yy;
        if ((unsigned)py >= (unsigned)c->h)
            continue;
        for (int xx = 0; xx < w; ++xx) {
            int px = x + xx;
            if ((unsigned)px >= (unsigned)c->w)
                continue;
            hb_color *p = c->pixels + py * c->stride + px;
            *p = blend565(*p, HB_RGB(0, 0, 0), alpha);
        }
    }
}

static void draw_hud_border(hb_canvas *c, int x, int y, int w, int h)
{
    hb_fill_rect(c, x, y, w, 1, COL_RED);
    hb_fill_rect(c, x, y + h - 1, w, 1, COL_RED);
    hb_fill_rect(c, x, y, 1, h, COL_RED);
    hb_fill_rect(c, x + w - 1, y, 1, h, COL_RED);
}

static void format_tx_time(char *tm, uint32_t secs)
{
    if (secs > 99u * 60u + 59u)
        secs = 99u * 60u + 59u;
    tm[0] = (char)('0' + (secs / 60u) / 10u);
    tm[1] = (char)('0' + (secs / 60u) % 10u);
    tm[2] = ':';
    tm[3] = (char)('0' + (secs % 60u) / 10u);
    tm[4] = (char)('0' + (secs % 60u) % 10u);
    tm[5] = 0;
}

static void draw_tx_meter_row(hb_canvas *c, int inner_x, int inner_w,
                              int bar_y, const char *name,
                              const char *value, uint8_t raw, int kind,
                              hb_color value_color)
{
    const int col_w = 30;
    const int gap = 5;
    const int row_h = 10;
    const int bar_w = inner_w - col_w * 2 - gap * 2;
    const int bar_x = inner_x + col_w + gap;

    draw_text_box(c, inner_x, bar_y - 2, col_w, row_h,
                  name, 10, 1, COL_WHITE, 0);
    draw_tx_bar(c, bar_x, bar_y, bar_w, 6, raw, kind);
    draw_text_box(c, inner_x + inner_w - col_w, bar_y - 2, col_w, row_h,
                  value, 10, 1, value_color, 2);
}

static void draw_tx_popup(hb_canvas *c, const tx_readings *readings,
                          uint32_t secs)
{
    const int px = 90, py = 92, pw = 300, ph = 72;
    const int inner_x = px + 8;
    const int inner_w = pw - 16;
    blend_black_rect(c, px, py, pw, ph, 130);
    draw_hud_border(c, px, py, pw, ph);
    draw_round_box(c, px + 8, py + 4, 24, 14,
                   HB_RGB(16, 4, 4), COL_RED);
    draw_text_centered_box(c, px + 8, py + 4, 24, 14, "TX",
                           10, 1, COL_RED);

    char title[36];
    char *tp = title;
    const char *mode = mode_name(
        *(volatile uint8_t *)(VFO_STATE_BASE + 8u),
        *(volatile uint8_t *)(VFO_STATE_BASE + 9u) & 1u);
    while (*mode)
        *tp++ = *mode++;
    *tp++ = ' ';
    char freq[20];
    format_frequency(freq, current_frequency());
    for (int i = 0; freq[i]; ++i)
        *tp++ = freq[i];
    *tp = 0;
    draw_text_box(c, inner_x, py + 4, inner_w, 14,
                  title, 10, 1, COL_WHITE, 1);

    char tm[8];
    format_tx_time(tm, secs);
    draw_text_box(c, inner_x + inner_w - 30, py + 4, 30, 14,
                  tm, 10, 1, COL_WHITE, 2);
    hb_fill_rect(c, px + 8, py + 18, pw - 16, 1, HB_RGB(70, 50, 54));

    static const char *const names[3] = { "PWR", "SWR", "ALC" };
    char value[16];
    for (int row = 0; row < 3; ++row) {
        int bar_y = py + 24 + row * 15;
        if (row == 0)
            put_dec1(value, readings->pwr_tenths, "W");
        else if (row == 1)
            put_dec1(value, readings->swr_tenths, "");
        else
            put_dec1(value, readings->alc_tenths, "");
        hb_color vc = row == 1 && readings->swr_raw >= 120 ? COL_RED
                    : row == 1 && readings->swr_raw >= 80 ? COL_AMBER
                                                          : COL_WHITE;
        draw_tx_meter_row(c, inner_x, inner_w, bar_y,
                          names[row], value, readings->bar[row], row, vc);
    }
}

static void draw_tx_compact(hb_canvas *c, const tx_readings *readings,
                            uint32_t secs)
{
    const int px = 293, py = 80, pw = 179, ph = 80;
    const int inner_x = px + 8;
    const int inner_w = pw - 16;
    blend_black_rect(c, px, py, pw, ph, 130);
    draw_hud_border(c, px, py, pw, ph);
    draw_round_box(c, px + 8, py + 4, 24, 14,
                   HB_RGB(16, 4, 4), COL_RED);
    draw_text_centered_box(c, px + 8, py + 4, 24, 14, "TX",
                           10, 1, COL_RED);

    char tm[8];
    format_tx_time(tm, secs);
    draw_text_box(c, inner_x + inner_w - 30, py + 4, 30, 14,
                  tm, 10, 1, COL_WHITE, 2);
    hb_fill_rect(c, px + 8, py + 21, pw - 16, 1, HB_RGB(70, 50, 54));

    static const char *const names[3] = { "PWR", "SWR", "ALC" };
    char value[16];
    for (int r = 0; r < 3; ++r) {
        int bar_y = py + 27 + r * 17;
        if (r == 0)
            put_dec1(value, readings->pwr_tenths, "W");
        else if (r == 1)
            put_dec1(value, readings->swr_tenths, "");
        else
            put_dec1(value, readings->alc_tenths, "");
        hb_color vc = r == 1 && readings->swr_raw >= 120 ? COL_RED
                    : r == 1 && readings->swr_raw >= 80 ? COL_AMBER
                                                        : COL_WHITE;
        draw_tx_meter_row(c, inner_x, inner_w, bar_y,
                          names[r], value, readings->bar[r], r, vc);
    }
}

static void draw_tx_status(hb_canvas *c)
{
    bool tx = tx_active_now();
    if (!tx) {
        g_tx_prev = false;
        return;
    }
    uint32_t now = hb_millis();
    if (!g_tx_prev) {
        g_tx_prev = true;
        g_tx_start_ms = now;
    }

    tx_readings readings;
    read_tx_meters(&readings);
    uint32_t secs = (now - g_tx_start_ms) / 1000u;
    if (g_tx_theme == TX_THEME_MAIN)
        draw_tx_compact(c, &readings, secs);
    else
        draw_tx_popup(c, &readings, secs);
}

static void render(hb_canvas *c)
{
    hb_clear(c, COL_BG);
    draw_main_ui(c);
    draw_overlay(c);
    draw_tx_status(c);
}

int main(void)
{
    if (!hb_gfx_open())
        return 0;
    fw_operating_mode_change_dispatch(0);
    hb_input_set_grab(1);
    multi_hook_install();

    rebuild_palettes();
    g_orig_scope_on = SCOPE_CTRL_ON != 0;
    uint32_t hs = SCOPE_CTRL_HALF;
    g_orig_span_hz = (hs >= 500u && hs <= 500000u) ? hs : 25000u;
    g_acquire_half_hz = g_orig_span_hz < 500u ? 500u : g_orig_span_hz;
    g_span_hz = g_orig_span_hz < 500u ? 500u : g_orig_span_hz;
    if (g_span_hz > g_acquire_half_hz)
        g_span_hz = g_acquire_half_hz;
    build_zoom_steps(g_acquire_half_hz);
    g_last_hw_half = g_orig_span_hz;

    g_app_start_ms = hb_millis();
    bool exit_prev = hb_key_down(HB_KEY_EXIT);
    bool function_prev = hb_key_down(HB_KEY_FUNCTION);
    bool multi_push_prev = hb_key_down(HB_KEY_MULTI_PUSH);
    bool menu_prev = hb_key_down(HB_KEY_MENU);
    bool tuner_prev = hb_key_down(HB_KEY_TUNER);
    bool nb_prev = hb_key_down(HB_KEY_NB);
    bool nr_prev = hb_key_down(HB_KEY_NR);
    bool notch_prev = hb_key_down(HB_KEY_NOTCH);
    bool pamp_prev = hb_key_down(HB_KEY_PAMP_ATT);
    bool vox_prev = hb_key_down(HB_KEY_VOX);
    bool vm_prev = hb_key_down(HB_KEY_VM);
    bool auto_tune_prev = hb_key_down(HB_KEY_AUTO_TUNE);
    bool ab_prev = hb_key_down(HB_KEY_AB);
    bool mch_up_prev = hb_key_down(HB_KEY_MCH_UP);
    bool mch_dn_prev = hb_key_down(HB_KEY_MCH_DN);
    bool mic_up_prev = hb_key_down(39);
    bool mic_dn_prev = hb_key_down(38);
    bool tuner_held = false;
    bool tuner_long_fired = false;
    uint32_t tuner_down_ms = 0;
    bool pamp_held = false;
    bool pamp_long_fired = false;
    uint32_t pamp_down_ms = 0;
    hb_touch prev_touch = { 0 };
    uint32_t now = hb_millis();
    uint32_t init_center = SCOPE_UI_CENTER ? SCOPE_UI_CENTER : current_frequency();
    g_plan_prev_hz = current_frequency();
    g_plan_prev_valid = true;
    for (int r = 0; r < WF_H; ++r) {
        for (int x = 0; x < WF_W; ++x)
            g_wf[r][x] = (uint8_t)(16u + ((r * 5u + x * 3u) & 3u));
        g_wf_center[r] = init_center;
        g_wf_half[r] = g_acquire_half_hz;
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
            uint32_t hw_half = g_acquire_half_hz;
            if (hw_half != g_last_hw_half ||
                SCOPE_UI_HALF != hw_half) {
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
        if (multi_delta) {
            if (g_overlay == OV_FUNCTION)
                function_select_step(multi_delta);
            else if (g_overlay == OV_NONE) {
                if (g_pwr_adjust)
                    adjust_power_steps(multi_delta);
                else
                    adjust_zoom_steps(multi_delta);
            }
        }

        bool menu_now = hb_key_down(HB_KEY_MENU);
        bool menu_edge = menu_now && !menu_prev;
        menu_prev = menu_now;
        if (menu_edge) {
            g_pwr_adjust = false;
            if (g_overlay == OV_MENU) {
                g_overlay = OV_NONE;
            } else {
                g_menu_cat = MENU_SPECTRUM;
                g_overlay = OV_MENU;
            }
        }

        bool function_now = hb_key_down(HB_KEY_FUNCTION);
        bool function_edge = function_now && !function_prev;
        function_prev = function_now;
        if (function_edge) {
            g_pwr_adjust = false;
            g_overlay = g_overlay == OV_FUNCTION
                            ? OV_NONE : OV_FUNCTION;
        }

        bool tuner_now = hb_key_down(HB_KEY_TUNER);
        bool tuner_press = tuner_now && !tuner_prev;
        bool tuner_release = !tuner_now && tuner_prev;
        tuner_prev = tuner_now;
        bool nb_now = hb_key_down(HB_KEY_NB);
        bool nb_edge = nb_now && !nb_prev;
        nb_prev = nb_now;
        bool nr_now = hb_key_down(HB_KEY_NR);
        bool nr_edge = nr_now && !nr_prev;
        nr_prev = nr_now;
        bool notch_now = hb_key_down(HB_KEY_NOTCH);
        bool notch_edge = notch_now && !notch_prev;
        notch_prev = notch_now;
        bool pamp_now = hb_key_down(HB_KEY_PAMP_ATT);
        bool pamp_press = pamp_now && !pamp_prev;
        bool pamp_release = !pamp_now && pamp_prev;
        pamp_prev = pamp_now;
        bool vox_now = hb_key_down(HB_KEY_VOX);
        bool vox_edge = vox_now && !vox_prev;
        vox_prev = vox_now;
        bool vm_now = hb_key_down(HB_KEY_VM);
        bool vm_edge = vm_now && !vm_prev;
        vm_prev = vm_now;
        bool auto_tune_now = hb_key_down(HB_KEY_AUTO_TUNE);
        bool auto_tune_edge = auto_tune_now && !auto_tune_prev;
        auto_tune_prev = auto_tune_now;
        bool ab_now = hb_key_down(HB_KEY_AB);
        bool ab_edge = ab_now && !ab_prev;
        ab_prev = ab_now;
        bool mch_up_now = hb_key_down(HB_KEY_MCH_UP);
        bool mch_up_edge = mch_up_now && !mch_up_prev;
        mch_up_prev = mch_up_now;
        bool mch_dn_now = hb_key_down(HB_KEY_MCH_DN);
        bool mch_dn_edge = mch_dn_now && !mch_dn_prev;
        mch_dn_prev = mch_dn_now;
        bool mic_up_now = hb_key_down(39);
        bool mic_up_edge = mic_up_now && !mic_up_prev;
        mic_up_prev = mic_up_now;
        bool mic_dn_now = hb_key_down(38);
        bool mic_dn_edge = mic_dn_now && !mic_dn_prev;
        mic_dn_prev = mic_dn_now;
        if (g_overlay == OV_NONE) {
            if (nb_edge) function_toggle(FN_NB);
            if (nr_edge) function_toggle(FN_NR);
            if (notch_edge) function_toggle(FN_NOTCH);
            if (vox_edge) toggle_vox_bkin_key();
            if (vm_edge) toggle_vm_mode();
            if (auto_tune_edge) start_tuner_tune();
            if (ab_edge) FW_AB_TOGGLE();
            if (mch_up_edge) dispatch_system_command(0x14u);
            if (mch_dn_edge) dispatch_system_command(0x15u);
            if (mic_up_edge) dispatch_system_command(0x03u);
            if (mic_dn_edge) dispatch_system_command(0x04u);
            if (tuner_press) {
                tuner_held = true;
                tuner_long_fired = false;
                tuner_down_ms = now;
            }
            if (tuner_now && tuner_held && !tuner_long_fired &&
                (uint32_t)(now - tuner_down_ms) >= 700u) {
                start_tuner_tune();
                tuner_long_fired = true;
            }
            if (tuner_release && tuner_held) {
                if (!tuner_long_fired)
                    toggle_tuner();
                tuner_held = false;
                tuner_long_fired = false;
            }
            if (pamp_press) {
                pamp_held = true;
                pamp_long_fired = false;
                pamp_down_ms = now;
            }
            if (pamp_now && pamp_held && !pamp_long_fired &&
                (uint32_t)(now - pamp_down_ms) >= 700u) {
                toggle_pamp_att_long();
                pamp_long_fired = true;
            }
            if (pamp_release && pamp_held) {
                if (!pamp_long_fired)
                    cycle_pamp_short();
                pamp_held = false;
                pamp_long_fired = false;
            }
        } else {
            if (!tuner_now) {
                tuner_held = false;
                tuner_long_fired = false;
            }
            if (!pamp_now) {
                pamp_held = false;
                pamp_long_fired = false;
            }
        }

        bool multi_push_now = hb_key_down(HB_KEY_MULTI_PUSH);
        bool multi_push_edge = multi_push_now && !multi_push_prev;
        multi_push_prev = multi_push_now;
        if (multi_push_edge && g_overlay == OV_FUNCTION)
            function_toggle(g_func_sel);

        bool exit_now = hb_key_down(HB_KEY_EXIT);
        bool exit_edge = exit_now && !exit_prev;
        exit_prev = exit_now;
        if (exit_edge) {
            if (g_overlay != OV_NONE) {
                g_overlay = OV_NONE;
            } else if (g_pwr_adjust) {
                g_pwr_adjust = false;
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

        if (g_overlay == OV_NONE)
            follow_band_plan();

        if ((uint32_t)(now - g_last_draw_ms) >= DRAW_STEP_MS) {
            int idx = current_zoom_level();
            int narrowest = narrowest_zoom_level();
            if (idx > narrowest)
                set_zoom_level(narrowest);
            render(hb_gfx_canvas());
            hb_gfx_present();
            g_frames++;
            g_last_draw_ms = now;
        }
        hb_yield();
    }

    if (g_last_hw_half != g_orig_span_hz)
        civ_scope_span(g_orig_span_hz);
    if (!g_orig_scope_on)
        civ_scope_on(0);
    multi_hook_restore();
    hb_gfx_close();
    return 0;
}

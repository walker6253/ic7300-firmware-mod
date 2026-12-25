/* Full-screen graphics on VDC5 GR3 (see hb/gfx.h and hb/firmware.h).
 *
 * GR3 gets the same geometry as the firmware's own GR2 (copied from its live registers, so it
 * lines up with the panel whatever the timing), our framebuffer, and DISP_SEL = BLEND (3) with
 * no rectangular blend and no chroma key: the graphics area shows GR3, everything outside it
 * shows the lower layer (GR2, the radio's own UI). hb_gfx_set_top() shrinks the graphics area
 * to the screen rows the app wants, so the radio's UI stays visible above it (the IC-705 CW
 * page covers only the lower part of the display). hb_gfx_close() sets it back to LOWER and
 * turns its read off, exactly the state the firmware leaves it in.
 * Register sequence per the Renesas VDC5 driver (R_VDC_ReadDataControl + R_VDC_StartProcess,
 * r_vdc_register.c); DISP_SEL semantics from the RZ/A1H hardware manual table 35.18.
 */
#include "hb/firmware.h"
#include "hb/gfx.h"
#include "hb/input.h"
#include "runtime_internal.h"

#define GR2(off) FW_VDC5_REG(FW_VDC5_GR2, off)
#define GR3(off) FW_VDC5_REG(FW_VDC5_GR3, off)
#define STRIDE   (HB_SCREEN_W * 2)
#define FB_BYTES (STRIDE * HB_SCREEN_H)

static hb_canvas g_canvas[2] = {
    { (hb_color *)HB_FB0, HB_SCREEN_W, HB_SCREEN_H, HB_SCREEN_W },
    { (hb_color *)HB_FB1, HB_SCREEN_W, HB_SCREEN_H, HB_SCREEN_W },
};
static int g_back;
static bool g_open;
static bool g_hidden;
static uint32_t g_flip_ms;
static int g_top;                        /* first screen row the GR3 plane shows (0 = all) */
static uint32_t g_flm6_full;             /* uncropped GR3 input width */
static int g_clip_width = HB_SCREEN_W;

/* Write the CPU's cached pixels out to RAM, where the VDC5 reads them. Unverified on real
 * hardware (QEMU models no caches). */
static void dcache_clean(const void *p, uint32_t len)
{
    for (uint32_t a = (uint32_t)p & ~31u; a < (uint32_t)p + len; a += 32)
        __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(a) : "memory");  /* DCCMVAC */
    __asm__ volatile("dsb" ::: "memory");
}

static bool gr3_applied(void *arg)
{
    (void)arg;
    return (GR3(GR_UPDATE) & 0x111) == 0 || hb_millis() - g_flip_ms > 50;
}

static void gr3_update(uint32_t bits)
{
    GR3(GR_UPDATE) |= bits;
    g_flip_ms = hb_millis();
    hb_wait_until(gr3_applied, 0);
}

static bool touch_up(void *arg)
{
    (void)arg;
    hb_touch t;
    hb_touch_read(&t);
    return !t.down;
}

bool hb_gfx_open(void)
{
    if (g_open)
        return true;
    /* Only take over a panel laid out the way we expect. */
    if ((GR2(GR_FLM6) >> 28) != 0 || ((GR2(GR_FLM6) >> 16) & 0x7ff) != HB_SCREEN_W - 1 ||
        ((GR2(GR_FLM5) >> 16) & 0x7ff) != HB_SCREEN_H - 1 ||
        ((GR2(GR_FLM3) >> 16) & 0x7fff) != STRIDE)
        return false;

    for (int i = 0; i < 2; i++) {
        hb_clear(&g_canvas[i], HB_BLACK);
        dcache_clean(g_canvas[i].pixels, FB_BYTES);
    }
    GR3(GR_FLM1) = GR2(GR_FLM1);
    GR3(GR_FLM2) = HB_FB0;
    GR3(GR_FLM3) = GR2(GR_FLM3);
    GR3(GR_FLM4) = GR2(GR_FLM4);
    GR3(GR_FLM5) = GR2(GR_FLM5);
    GR3(GR_FLM6) = GR2(GR_FLM6);
    g_flm6_full = GR3(GR_FLM6);
    g_clip_width = HB_SCREEN_W;
    GR3(GR_AB2) = GR2(GR_AB2);
    GR3(GR_AB3) = GR2(GR_AB3);
    GR3(GR_AB4) = 0;                                    /* ARC area (ARC_ON = 0: unused) */
    GR3(GR_AB5) = 0;
    GR3(GR_AB6) = 0;
    GR3(GR_AB7) = 0x00ff0000;                           /* ARC_DEF=255, no chroma key */
    GR3(GR_BASE) = 0;                                   /* background colour: black */
    /* DISP_SEL = BLEND (3), not CURRENT (2). Per the RZ/A1H hardware manual table 35.18, with
     * DISP_SEL = 2 everything OUTSIDE the graphics area shows the background colour -- black --
     * which blanks whatever the firmware draws on GR2 above our panel. With DISP_SEL = 3 and no
     * rectangular blend (ARC_ON = 0) / chroma key (CK_ON = 0) the area outside the graphics
     * area shows the lower layer (GR2, the radio's own UI) and the area inside shows GR3
     * (RGB565 carries alpha = 255, so "alpha blending in one-pixel units" is opaque). */
    GR3(GR_AB1) = 3;                                    /* DISP_SEL = BLEND, no ARC / alpha mode */
    GR3(GR_FLM_RD) |= 1;
    g_back = 1;
    g_open = true;
    g_hidden = false;
    g_top = 0;
    hb__runtime_api()->input_grab = 1;
    hb__cleanup = hb_gfx_close;
    gr3_update(0x111);
    return true;
}

/* Show only screen rows [top, 272): the firmware's own UI stays visible above, like the IC-705
 * CW page which covers just the lower part of the display. */
void hb_gfx_set_top(int top)
{
    if (!g_open || top < 0 || top >= HB_SCREEN_H)
        return;
    g_top = top;
    uint32_t ab2 = GR2(GR_AB2);
    unsigned area_y = ab2 >> 16;
    GR3(GR_AB2) = ((area_y + (uint32_t)top) << 16) | (uint32_t)(HB_SCREEN_H - top);
    GR3(GR_FLM5) = (GR2(GR_FLM5) & ~(0x7ffu << 16)) | ((uint32_t)(HB_SCREEN_H - top - 1) << 16);
    gr3_update(0x111);
}

void hb_gfx_set_clip_width(int width)
{
    if (!g_open || width <= 0 || width > HB_SCREEN_W)
        return;
    if (width == g_clip_width)
        return;
    uint32_t area_x = GR2(GR_AB3) >> 16;
    GR3(GR_AB3) = (area_x << 16) | (uint32_t)width;
    GR3(GR_FLM6) = (g_flm6_full & ~(0x7ffu << 16)) |
                   ((uint32_t)(width - 1) << 16);
    g_clip_width = width;
    gr3_update(0x111);
}

void hb_gfx_set_visible(bool visible)
{
    if (!g_open)
        return;
    if (visible == !g_hidden)
        return;
    if (visible) {
        /* Restore the overlay: BLEND (inside = GR3, outside = GR2), read back on, and hand the
         * radio only what belongs to it (partial grab). */
        GR3(GR_AB1) = 3;
        GR3(GR_FLM_RD) |= 1;
        gr3_update(0x111);
        hb__runtime_api()->input_grab = 2;
        g_hidden = false;
    } else {
        /* Let the radio's own UI show everywhere and own all input until we come back. */
        GR3(GR_AB1) = 1;                                /* DISP_SEL = LOWER */
        GR3(GR_FLM_RD) &= ~1u;
        /* DISP_SEL and FLM_RD live in VDC5's shadow registers.  IBUS_VEN / P_VEN
         * alone only latch FLM2; without UPDATE (bit 8) the shadow values are not
         * committed on real hardware and GR3 stays visible over the radio UI. */
        gr3_update(0x111);
        hb__runtime_api()->input_grab = 0;
        g_hidden = true;
    }
}

void hb_gfx_close(void)
{
    if (!g_open)
        return;
    g_hidden = false;
    GR3(GR_AB1) = (GR3(GR_AB1) & ~3u) | 1;              /* DISP_SEL = LOWER */
    GR3(GR_FLM_RD) &= ~1u;
    /* Put the geometry back the way the firmware leaves it (copied from GR2). */
    GR3(GR_AB2) = GR2(GR_AB2);
    GR3(GR_FLM5) = GR2(GR_FLM5);
    GR3(GR_AB3) = GR2(GR_AB3);
    GR3(GR_FLM6) = GR2(GR_FLM6);
    gr3_update(0x111);
    g_flm6_full = GR2(GR_FLM6);
    g_clip_width = HB_SCREEN_W;
    g_top = 0;
    g_open = false;
    hb__cleanup = 0;
    /* Hold the grab until the finger lifts, or the lift would land on the radio's UI -- but
     * never forever: a stuck/blank touch report must not freeze the whole radio. */
    if (!touch_up(0)) {
        uint32_t start = hb_millis();
        while (!touch_up(0) && hb_millis() - start < 600)
            hb_yield();
    }
    hb__runtime_api()->input_grab = 0;
}

hb_canvas *hb_gfx_canvas(void)
{
    return &g_canvas[g_back];
}

void hb_gfx_present(void)
{
    if (!g_open)
        return;
    hb_canvas *c = &g_canvas[g_back];
    dcache_clean(c->pixels, FB_BYTES);
    GR3(GR_FLM2) = (uint32_t)(c->pixels + g_top * c->stride);
    /* GRn_FLM2 is updated when both IBUS_VEN and P_VEN are set (manual 35.2.26). */
    gr3_update(0x11);
    g_back ^= 1;
}

/* ---- drawing ------------------------------------------------------------------------ */

void hb_clear(hb_canvas *c, hb_color color)
{
    uint32_t v = (uint32_t)color | (uint32_t)color << 16;
    uint32_t *p = (uint32_t *)c->pixels;
    for (int n = c->stride * c->h / 2; n > 0; n--)
        *p++ = v;
}

static void hspan(hb_canvas *c, int y, int xa, int xb, hb_color color)
{
    if (y < 0 || y >= c->h)
        return;
    if (xa > xb) {
        int t = xa; xa = xb; xb = t;
    }
    if (xa < 0)
        xa = 0;
    if (xb > c->w - 1)
        xb = c->w - 1;
    hb_color *row = c->pixels + y * c->stride;
    for (int x = xa; x <= xb; x++)
        row[x] = color;
}

void hb_fill_rect(hb_canvas *c, int x, int y, int w, int h, hb_color color)
{
    for (int yy = y; yy < y + h; yy++)
        hspan(c, yy, x, x + w - 1, color);
}

void hb_line(hb_canvas *c, int x0, int y0, int x1, int y1, hb_color color)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if ((unsigned)x0 < (unsigned)c->w && (unsigned)y0 < (unsigned)c->h)
            c->pixels[y0 * c->stride + x0] = color;
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void hb_fill_triangle(hb_canvas *c, int x0, int y0, int x1, int y1, int x2, int y2,
                      hb_color color)
{
    /* sort by y: (x0,y0) top, (x2,y2) bottom */
#define SWAP(a, b) do { int t = a; a = b; b = t; } while (0)
    if (y1 < y0) { SWAP(x0, x1); SWAP(y0, y1); }
    if (y2 < y0) { SWAP(x0, x2); SWAP(y0, y2); }
    if (y2 < y1) { SWAP(x1, x2); SWAP(y1, y2); }
#undef SWAP
    if (y2 == y0) {
        int lo = x0 < x1 ? x0 : x1, hi = x0 > x1 ? x0 : x1;
        hspan(c, y0, lo < x2 ? lo : x2, hi > x2 ? hi : x2, color);
        return;
    }
    int ystart = y0 < 0 ? 0 : y0, yend = y2 > c->h - 1 ? c->h - 1 : y2;
    for (int y = ystart; y <= yend; y++) {
        int xa = x0 + (x2 - x0) * (y - y0) / (y2 - y0);                 /* long edge */
        int xb = y < y1 ? (y1 == y0 ? x1 : x0 + (x1 - x0) * (y - y0) / (y1 - y0))
                        : (y2 == y1 ? x1 : x1 + (x2 - x1) * (y - y1) / (y2 - y1));
        hspan(c, y, xa, xb, color);
    }
}

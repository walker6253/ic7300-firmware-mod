/* Touch and time (see hb/input.h).
 *
 * The front panel reports the touch as tag (+0x13) + X/Y. The stock reader (1.43 0x200640e4)
 * returns the coordinates only while the tag is 0, and 9999/9999 otherwise; the stock touch
 * state machine treats 9999/9999 (and an all-zero report) as "finger up". Reproducing that
 * test -- rather than tag == 0 alone -- matters on real hardware: the panel can leave the
 * tag byte at its power-on 0 while reporting the released coordinates, and a permanent
 * "down" both swallows every tap (no rising edge) and makes hb_gfx_close() wait forever.
 */
#include "hb/firmware.h"
#include "hb/input.h"
#include "runtime_internal.h"

#define TOUCH_NONE  9999

void hb_touch_read(hb_touch *t)
{
    volatile uint8_t *r = fw_fp_regs;
    /* The SCIF3 RX path can update the register file between these reads; a torn X/Y pair
     * is at worst one sample off, the next read is whole. */
    unsigned tag = r[FW_FP_TOUCH_TAG];
    int x = r[FW_FP_TOUCH_X] << 8 | r[FW_FP_TOUCH_X + 1];
    int y = r[FW_FP_TOUCH_Y] << 8 | r[FW_FP_TOUCH_Y + 1];
    bool valid = tag == 0 && x != TOUCH_NONE && y != TOUCH_NONE && (x | y) &&
                 (unsigned)x < 480u && (unsigned)y < 272u;
    t->down = valid;
    t->x = valid ? x : 0;
    t->y = valid ? y : 0;
}

bool hb_key_down(int key)
{
    if (key < 0 || key >= 8 * (FW_FP_KEYS_LAST - FW_FP_KEYS_FIRST + 1))
        return false;
    return fw_fp_regs[FW_FP_KEYS_FIRST + key / 8] >> (key % 8) & 1;
}

void hb_input_set_grab(int mode)
{
    struct hb_loader_api *api = hb__runtime_api();
    if (api)
        api->input_grab = (uint32_t)mode;
}

uint32_t hb_millis(void)
{
    return fw_tick_ms;
}

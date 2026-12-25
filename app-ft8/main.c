/* FT8 / FT4 decode for the IC-7300 (homebrew app, ABI v4 SDK).
 *
 * Panel geometry, glyphs, columns and colours follow the IC-705 FT8/FT4
 * receive page (1.8.1: samples/ftx/v140_operating.c + station.c).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

#include "hb/app.h"
#include "hb/audio.h"
#include "hb/gfx.h"
#include "hb/input.h"
#include "hb/heap.h"
#include "hb/firmware.h"

#include "ft8/decode.h"
#include "ft8/encode.h"
#include "ft8/message.h"
#include "ft8/constants.h"
#include "common/monitor.h"

#include "ftx_assets.h"
#include "ftx_tx.h"

void *malloc(size_t n);
void free(void *p);
void *calloc(size_t c, size_t s);
int printf(const char *fmt, ...);
char *strcpy(char *dst, const char *src);

/* ---- 705 FT page geometry ------------------------------------------------ */
#define LIST_HEADER_TOP 74        /* covers the stock -5.0k/+5.0k span row */
#define PANEL_TOP      LIST_HEADER_TOP
#define TOP           86          /* right rail/menu top, clear of the VFO indicator */
#define HEADER_H      16
#define LIST_TOP      (LIST_HEADER_TOP + HEADER_H)
#define ROW_H         17
#define PAGE_ROWS     10
#define MAX_ROWS      100         /* 10 pages x 10 rows, newest first */
#define MAX_CAND      140
#define LDPC_ITER     25
#define DEC_SNAP_BYTES (176u * 1024u)

#define COL_SLOT      3
#define COL_FLAG      18
#define COL_MSG       41
#define COL_MSG_END   211
#define COL_QTH       214
#define COL_QTH_END   298
#define COL_DB        294
#define COL_HZ        326
#define COL_KM        366
#define COL_RIGHT     407

#define RAIL_X        409
#define RAIL_W        67
#define KEY_H         33
#define KEY_GAP       3

/* Settings rows start directly below the header and flow downward. */
#define MENU_Y0       LIST_TOP
#define MENU_STEP     30
#define MENU_ROW_H    27
#define MENU_VISIBLE_ROWS 6
#define MENU_COUNT    10
#define MENU_STEP_X   325  /* minus/plus split for numeric stepper rows */
#define GRID_Y0       151
#define GRID_STEP_Y   28
#define GRID_KEY_W    37
#define GRID_KEY_H    25
#define GRID_STEP_X   39
#define GRID_CHARS    "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
#define KM_UNKNOWN    0xFFFFu
#define MULTI_VIEW_W  374
#define QSO_DECODE_GRACE_MS 300u
#define QSO_LATE_SLOT_MS    320u
#define REPLY_FAIL_MAX_DEFAULT 3
#define REPLY_FAIL_MAX_LIMIT   99
#define REPLY_FAIL_WAIT_GRACE_MS 500u
#define CQ_QUEUE_MAX        16
/* Finish RX this many blocks after the nominal FT8/FT4 waveform so search
 * and LDPC decoding start during the final guard time of the slot instead of
 * waiting for the next slot edge. */
#define EARLY_DECODE_EXTRA_FT8 1u
#define EARLY_DECODE_EXTRA_FT4 20u
#define TX_KEY_RETRY_MS     250u
#define TX_KEY_HOLD_MS      400u
#define TX_KEY_GIVEUP_MS    2000u
#define TX_KEY_AUDIO_SETTLE_MS  120u
#define TX_KEY_AUDIO_LATE_MAX_MS 1400u

#define FW_MULTI_CALL_SITE 0x20052f24u
#define FW_MULTI_ORIGINAL  0x20018ed0u
#define FW_MULTI_COUNTER   0x1d
/* Stock RF-power/MIC-gain side popup flags.  Both are 0 on the normal
 * operating and FT8 pages, become 1 while the stock popup is open, and
 * return to 0 when it is dismissed by either EXIT or the screen back arrow. */
#define FW_MULTI_POPUP_ACTIVE  ((volatile uint8_t *)0x20390279u)
#define FW_MULTI_POPUP_ACTIVE2 ((volatile uint8_t *)0x2039027au)
#define FW_TX              ((*(volatile uint8_t *)0x203902d4u) >> 7)
/* Stock DR_AF rings.  SSIF0 TX pops six int16 samples from each ring per
 * 0.75 ms block and interleaves them into its two CPU->DSP slots.  The first
 * ring is the speaker/monitor path; the second is the Voice-TX-memory path
 * that the 7300 feeds to the transmitter.  The free-space and push helpers
 * are the same ones voice_play_to_dsp_tick uses. */
#define FW_DR_AF_MON_RING         0x203fbcc0u
#define FW_DR_AF_MON_FREE_FN      0x2005f8dcu
#define FW_DR_AF_MON_PUSH_FN      0x2005f91cu
#define FW_DR_AF_TX_RING          0x203fbd5eu
#define FW_DR_AF_TX_FREE_FN       0x2005f9f0u
#define FW_DR_AF_TX_PUSH_FN       0x2005fa30u
/* 1.43 live DSP parameter table (24 words) and its shadow copy.  Slot 16 is
 * opcode 0x4b: the DSP multiplies DR_AF TX audio by byte1/255.  Stock Voice
 * TX sets 0x4b008000 while it plays and restores the prior word afterwards.
 * Without this, DR_AF TX audio reaches the DSP but is multiplied by zero. */
#define FW_DSP_PARAM_TABLE        0x20414c88u
#define FW_DSP_PARAM_SYNC_FN      0x200b11dcu
#define FW_DSP_TX_MOD_SLOT        16u
#define FW_DSP_TX_MOD_GAIN_CMD    0x4b008000u
/* Stock TX modulation chain, proven by a QEMU write watchpoint at
 * 0x2001fe68 and by playback of the stock Voice TX player:
 *   0x203de1c9 = 0x80 -> 0x203df208 = 0x80 -> opcode 0x4b byte1 = 0x80.
 * The stock loop recomputes the downstream two fields continuously, so the
 * upstream Voice-TX modulation level is the authoritative value to drive. */
#define FW_VOICE_TX_MOD_LEVEL     ((volatile uint8_t *)0x203de1c9u)
#define FW_DSP_TX_SOURCE_MOD      ((volatile uint8_t *)0x203df208u)
#define FW_VOICE_TX_MOD_VALUE     0x80u
/* Stock TX status pair.  0x203903f4 is authoritative; the updater at
 * 0x20065924 continuously mirrors its low 16 bits into 0x203903f6.  The
 * stock Voice TX player holds 0x9000 while it plays (bit 12 = Voice-TX
 * active, bit 15 = source/mode enable).  The modulation updater at
 * 0x2001fca8 selects the fixed 0x80 modulation byte only when bit 12 is
 * present in the mirrored word. */
#define FW_TX_STATUS_SOURCE       ((volatile uint16_t *)0x203903f4u)
#define FW_TX_STATUS_WORD         ((volatile uint16_t *)0x203903f6u)
#define FW_TX_STATUS_VOICE_TX     0x9000u
#define FW_TX_STATUS_MIRROR_SITE  0x2006594cu
#define FW_TX_STATUS_MIRROR_ORIG  0xe1c200b0u
#define FW_MY_CALL_TEXT    ((const char *)0x203de53cu)
#define FW_VFO_STATE_BASE  0x203deaacu
#define FW_VFO_SELECT_ADDR 0x203902d6u

enum { PAGE_LIST, PAGE_MENU, PAGE_GRID, PAGE_CALL, PAGE_TX, PAGE_SENT,
       PAGE_QSO_LOG };

enum { TX_KIND_CQ, TX_KIND_GRID, TX_KIND_REPORT, TX_KIND_RREPORT,
       TX_KIND_RR73, TX_KIND_73 };
enum { TX_IDLE, TX_WAIT, TX_KEY, TX_SOUND, TX_TAIL, TX_RELEASE };
enum {
    TX_MSG_NONE, TX_MSG_DONE, TX_MSG_CANCELED, TX_MSG_DENIED,
    TX_MSG_MISSED, TX_MSG_SET_CALL, TX_MSG_SET_GRID, TX_MSG_BAD_ROW,
    TX_MSG_BAD_MSG, TX_MSG_BUSY, TX_MSG_MODE, TX_MSG_CHANGED, TX_MSG_NO_REPLY
};

#define AUTO_MAX_DONE 8
#define SENT_MAX MAX_ROWS
#define QSO_LOG_MAX      200
#define QSO_LOG_REC_BUF  384
#define QSO_LOG_IO_CHUNK 512
#define QSO_LOG_DIR      "C:\\homebrew\\"
#define FT8_CFG_PATH     "C:\\homebrew\\FT8.CFG"
#define FT8_CFG_BUF      1024

static const char RX_CHARS[] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ+-./?<>dzm";
static const uint8_t RX_WIDTH[] = {
    0, 8, 5, 8, 7, 8, 8, 8, 7, 8, 8, 8, 8, 8, 8, 7, 7, 8, 8, 3, 6, 8,
    7, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 7, 5, 3, 5, 7, 6, 7,
    7, 6, 8
};

static monitor_t g_mon;
static monitor_config_t g_cfg = {
    .f_min = 200.0f,
    .f_max = 3000.0f,
    .sample_rate = 12000,
    .time_osr = 2,
    .freq_osr = 2,
    .protocol = FTX_PROTOCOL_FT8,
};

static int16_t g_in[2048];
/* Large enough to drain a full 90 ms decode-slice burst (~1080 samples)
 * in one pass so RX audio can never accumulate stale backlog. */
static int16_t g_rx_buf[8192];
static float g_fbuf[2048];
static unsigned g_fill;
static unsigned g_slots;
static int g_ft4;
static int g_cq_only;
static int g_lang_zh;
static int g_show_distance = 1;
static int g_selected;
static int g_sent_selected;
static int g_tx_selected_row = -1;
static unsigned g_browse_page;
static int g_page = PAGE_LIST;
static char g_home_grid[9];
static char g_grid_edit[9];
static char g_my_call[12];
static char g_call_edit[12];
static char g_tx_partner[12];
static uint16_t g_tx_partner_km = KM_UNKNOWN;
static char g_tx_source[FTX_MAX_MESSAGE_LENGTH];
static char g_tx_msg[FTX_MAX_MESSAGE_LENGTH];
static unsigned g_tx_hz = 1500;
static unsigned g_tx_tone = 1500;
static int g_tx_pref_parity;
static int g_tx_parity;
static int g_tx_kind = TX_KIND_CQ;
static int g_tx_report;
static int g_tx_state = TX_IDLE;
static int g_tx_status = TX_MSG_NONE;
static uint32_t g_tx_key_at;
static uint32_t g_tx_key_try_at;
static uint32_t g_tx_audio_at;
static uint32_t g_tx_tail_at;
static uint32_t g_tx_state_since;
static uint32_t g_tx_freq;
static unsigned g_tx_vfo;
static int g_tx_key_force;
static int g_tx_key_release_wait;
static uint32_t g_tx_key_release_at;
static int g_tx_stop_requested;
static int g_tx_start_pending;
static int g_edit_parent = PAGE_MENU;
static int g_menu_parent = PAGE_LIST;
static unsigned g_menu_page;
static int g_menu_selected = -1;
static unsigned g_tx_sent_snapshot;
static uint32_t g_notice_until;
static uint32_t g_qso_toast_until;
static unsigned g_qso_toast_hour, g_qso_toast_minute;
static char g_qso_toast_call[12];
static uint32_t g_app_start_ms;
static uint32_t g_rtc_anchor_ms;
static uint32_t g_rtc_day_base;
static unsigned g_rtc_sec, g_rtc_min;
static int g_rtc_valid;
static int g_rtc_ready;
static int g_capture_active;
static unsigned g_capture_slot;
static uint32_t g_capture_start_tick;
static uint32_t g_last_slot_check_ms;
static uint8_t g_key_shadow[FW_FP_KEYS_LAST - FW_FP_KEYS_FIRST + 1];
static uint8_t g_multi_seen;
static uint32_t g_multi_orig_insn;
static volatile int g_multi_capture;
static volatile int g_multi_patched;
static int g_multi_popup_hold;
static int g_multi_popup_seen;
static uint32_t g_multi_hold_since;
static int g_multi_open_pending;
static uint32_t g_multi_open_at;
static int g_multi_key_seen;
static uint32_t g_multi_release_at;
static int g_auto_enabled;
static int g_manual_loop;
static int g_hidden_key_drive;
static uint8_t g_hidden_key_orig;
static uint32_t g_overlay_exit_guard_until;
static int g_auto_active;
static int g_auto_user_selected;
static int g_auto_pending;
static int g_auto_tx_inflight;
static int g_auto_inflight_kind;
static unsigned g_auto_attempts;
static int g_reply_fail_max = REPLY_FAIL_MAX_DEFAULT;
static int g_cq_after_fail;
static int g_reply_waiting_fail;
static uint32_t g_reply_fail_at;
static char g_auto_target[12];
static char g_auto_done[AUTO_MAX_DONE][12];
static unsigned g_auto_done_next;
static int g_cq_session;
static int g_cq_force_next;
static uint32_t g_cq_session_serial;
static char g_cq_queue[CQ_QUEUE_MAX][12];
static unsigned g_cq_queue_count;
static uint32_t g_row_serial;
static uint32_t g_row_stamp[MAX_ROWS];
static uint32_t g_auto_seen_serial;
static int g_auto_seen_selected;
static int g_voice_tx;
static int g_voice_tx_mod;
static uint32_t g_voice_tx_mod_saved;
static uint8_t g_voice_tx_level_saved;
static uint8_t g_voice_tx_source_saved;
static uint16_t g_voice_tx_status_source_saved;
static uint16_t g_voice_tx_status_saved;
static uint32_t g_tx_status_orig_insn;
static int g_tx_status_patched;

typedef struct {
    char text[FTX_MAX_MESSAGE_LENGTH];
    uint16_t hz;
    int8_t db;
    uint8_t flag;
    uint32_t slot;
    uint16_t km;
} ftx_row_t;

enum { SENT_OUTGOING, SENT_INCOMING };

typedef struct {
    char text[FTX_MAX_MESSAGE_LENGTH];
    uint8_t kind;
    uint16_t hz;
    int8_t db;
    uint8_t flag;
    uint32_t slot;
    uint16_t km;
} ftx_sent_row_t;

typedef struct {
    uint16_t year;
    uint8_t month, day, hour, minute, second;
    uint8_t ft4;
    char my_call[12];
    char my_grid[9];
    char dx_call[12];
    char dx_grid[9];
    int8_t sent_db;
    int8_t rcvd_db;
    uint32_t freq_hz;
    uint16_t km;
} qso_log_t;

enum { DEC_IDLE, DEC_CAND };
/* Two waterfall snapshots let an in-flight decode finish while the next
 * completed slot waits in a one-deep queue.  Three candidate banks keep the
 * capture bank, pending bank and decode bank disjoint. */
static uint8_t g_dec_mag[2][DEC_SNAP_BYTES];
static ftx_waterfall_t g_dec_wf;
static ftx_waterfall_t g_pending_wf;
static ftx_candidate_t g_cand_bank[3][MAX_CAND];
static int g_capture_bank;
static int g_search_heap, g_search_next;
static int g_dec_bank;
static int g_dec_buf;
static int g_pending_valid;
static int g_pending_bank, g_pending_buf, g_pending_count;
static unsigned g_pending_slot;
static ftx_candidate_t g_dec_hits[MAX_ROWS];
static unsigned g_dec_hit_count;
static int g_dec_count, g_dec_next;
static int g_dec_state;
static unsigned g_dec_slot;
static unsigned g_dec_epoch;
static unsigned g_dec_published;
static unsigned g_list_epoch;

static void decode_job_cancel(void);
static void tx_request_stop(int status);
static void tx_prepare_cq(void);
static void tx_prepare_from_row(int row);
static void tx_service(uint32_t now);

static ftx_row_t g_rows[MAX_ROWS];
static unsigned g_row_count;
static ftx_sent_row_t g_sent_rows[SENT_MAX];
static unsigned g_sent_count;
static unsigned g_sent_browse_page;
static qso_log_t g_qso_logs[QSO_LOG_MAX];
static unsigned g_qso_count;
static unsigned g_qso_browse_page;
static int g_qso_selected = -1;
static int g_qso_log_loaded;
static uint32_t g_qso_open_scratch[9];
static char g_qso_io_buf[QSO_LOG_IO_CHUNK];
static char g_qso_line_buf[QSO_LOG_REC_BUF];
static char g_ft8_cfg_buf[FT8_CFG_BUF];
static char g_qso_log_path[64];
static char g_qso_loaded_path[64];
static uint32_t g_qso_file_size;
static int g_qso_meta_active;
static char g_qso_dx_grid[9];
static int g_qso_sent_db = -128;
static int g_qso_rcvd_db = -128;
static uint8_t g_qso_start_rtc[7];
static uint32_t g_qso_freq_hz;

static void auto_on_rows_cleared(void);
static void auto_disable(int stop_tx);
static void auto_toggle(void);
static void auto_service(uint32_t now);
static void tx_start_cq_mode(void);
static void sent_clear(void);
static void sent_add(const ftx_row_t *row, int kind);
static void sent_log_incoming(const ftx_row_t *row);
static uint16_t row_distance(const char *text);
static int row_other_call(const char *text, uint8_t flag, char *call,
                          size_t cap, char *extra, size_t extra_cap);
static int selected_row_index(void);
static void capture_finish_live(void);
static void voice_tx_audio_tick(void);
static void voice_tx_set_mod_gain(int enabled);
static void voice_tx_abort(void);
static void voice_tx_stop(void);
static int manual_send_start(void);
static void qso_meta_reset(void);
static void qso_meta_begin(const char *partner, const char *source);
static void qso_meta_note_incoming(const char *extra);
static void qso_meta_note_sent(int kind, int report);
static void qso_log_ensure_loaded(void);
static void qso_log_commit_current(void);
static void qso_select_step(int direction);
static void qso_page_range(unsigned *first, unsigned *show);
static void ft8_config_load(void);

static bool hash_lookup(ftx_callsign_hash_type_t type, uint32_t hash, char *callsign)
{
    (void)type; (void)hash; (void)callsign;
    return false;
}

static void hash_save(const char *callsign, uint32_t n22)
{
    (void)callsign; (void)n22;
}

static ftx_callsign_hash_interface_t g_hash_if = { hash_lookup, hash_save };

static void sent_clear(void)
{
    g_sent_count = 0;
    g_sent_browse_page = 0;
    g_sent_selected = -1;
}

static void menu_open(int parent)
{
    g_menu_parent = parent;
    g_menu_page = 0;
    g_menu_selected = -1;
    g_page = PAGE_MENU;
}

static void menu_select_step(int direction)
{
    if (g_page != PAGE_MENU || !direction)
        return;
    int current = g_menu_selected;
    if (current < 0)
        current = direction > 0 ? 0 : MENU_COUNT - 1;
    else
        current += direction;
    if (current < 0)
        current = 0;
    else if (current >= MENU_COUNT)
        current = MENU_COUNT - 1;
    g_menu_selected = current;
    g_menu_page = (unsigned)current / MENU_VISIBLE_ROWS;
}

static void sent_add(const ftx_row_t *row, int kind)
{
    if (!row || !row->text[0])
        return;
    unsigned keep = g_sent_count;
    if (keep >= SENT_MAX)
        keep = SENT_MAX - 1u;
    if (keep)
        memmove(&g_sent_rows[1], &g_sent_rows[0],
                keep * sizeof(g_sent_rows[0]));
    memset(&g_sent_rows[0], 0, sizeof(g_sent_rows[0]));
    strcpy(g_sent_rows[0].text, row->text);
    g_sent_rows[0].kind = (uint8_t)kind;
    g_sent_rows[0].hz = row->hz;
    g_sent_rows[0].db = row->db;
    g_sent_rows[0].flag = row->flag;
    g_sent_rows[0].slot = row->slot;
    g_sent_rows[0].km = row->km;
    if (g_sent_count < SENT_MAX)
        g_sent_count++;
    g_sent_browse_page = 0;
    g_sent_selected = -1;
}

static void list_clear_results(void)
{
    g_row_count = 0;
    g_selected = -1;
    g_browse_page = 0;
    g_row_serial = 0;
    g_auto_seen_serial = 0;
    memset(g_row_stamp, 0, sizeof(g_row_stamp));
    g_list_epoch++;
    auto_on_rows_cleared();
}

static void clear_rows(void)
{
    list_clear_results();
    sent_clear();
}

static int grid_valid(const char *g)
{
    size_t n = strlen(g);
    if (!n)
        return 1;
    if (n != 4 && n != 6)
        return 0;
    if (g[0] < 'A' || g[0] > 'R' || g[1] < 'A' || g[1] > 'R' ||
        g[2] < '0' || g[2] > '9' || g[3] < '0' || g[3] > '9')
        return 0;
    if (n == 6 && ((g[4] < 'A' || g[4] > 'X') || (g[5] < 'A' || g[5] > 'X')))
        return 0;
    return 1;
}

static int call_valid(const char *c)
{
    size_t n = strlen(c);
    if (n < 3 || n > 6)
        return 0;
    for (size_t i = 0; i < n; i++) {
        char ch = c[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')))
            return 0;
    }
    return pack_basecall(c, (int)n) >= 0;
}

static void sent_log_incoming(const ftx_row_t *row)
{
    if (!row || !call_valid(g_my_call) || !row->flag)
        return;
    if (!g_manual_loop && !g_auto_active)
        return;
    size_t own = strlen(g_my_call);
    if (strncmp(row->text, g_my_call, own) || row->text[own] != ' ')
        return;
    const char *sender = row->text + row->flag - 1;
    if (g_auto_active && g_auto_target[0] && !g_cq_session) {
        size_t target = strlen(g_auto_target);
        if (strncmp(sender, g_auto_target, target) ||
            (sender[target] && sender[target] != ' '))
            return;
    }
    sent_add(row, SENT_INCOMING);
}

static int grid_center(const char *g, float *lat, float *lon)
{
    if (!grid_valid(g) || !g[0])
        return 0;
    *lon = (float)(g[0] - 'A') * 20.0f + (float)(g[2] - '0') * 2.0f - 180.0f + 1.0f;
    *lat = (float)(g[1] - 'A') * 10.0f + (float)(g[3] - '0') - 90.0f + 0.5f;
    if (strlen(g) == 6) {
        *lon += ((float)(g[4] - 'A') + 0.5f) * (2.0f / 24.0f);
        *lat += ((float)(g[5] - 'A') + 0.5f) * (1.0f / 24.0f);
    }
    return 1;
}

static int find_sender_grid(const char *text, float *lat, float *lon)
{
    char tok[9];
    for (unsigned i = 0; text[i];) {
        while (text[i] == ' ')
            i++;
        unsigned start = i;
        while (text[i] && text[i] != ' ')
            i++;
        unsigned n = i - start;
        if ((n == 4 || n == 6) && n < sizeof(tok)) {
            memcpy(tok, text + start, n);
            tok[n] = 0;
            if (grid_center(tok, lat, lon))
                return 1;
        }
    }
    return 0;
}

static int haversine_km(float lat1, float lon1, float lat2, float lon2)
{
    const float rad = 0.01745329252f;
    lat1 *= rad;
    lon1 *= rad;
    lat2 *= rad;
    lon2 *= rad;
    float dlat = sinf(0.5f * (lat2 - lat1));
    float dlon = sinf(0.5f * (lon2 - lon1));
    float h = dlat * dlat + cosf(lat1) * cosf(lat2) * dlon * dlon;
    if (h < 0)
        h = 0;
    if (h > 1)
        h = 1;
    return (int)lroundf(6371.009f * 2.0f * asinf(sqrtf(h)));
}

static uint16_t row_distance(const char *text)
{
    if (!g_show_distance || !g_home_grid[0] || !grid_valid(g_home_grid))
        return KM_UNKNOWN;
    float home_lat, home_lon, dx_lat, dx_lon;
    if (!grid_center(g_home_grid, &home_lat, &home_lon) ||
        !find_sender_grid(text, &dx_lat, &dx_lon))
        return KM_UNKNOWN;
    int km = haversine_km(home_lat, home_lon, dx_lat, dx_lon);
    if (km < 0)
        return KM_UNKNOWN;
    return km >= (int)KM_UNKNOWN ? (uint16_t)(KM_UNKNOWN - 1) : (uint16_t)km;
}

static void recompute_distances(void)
{
    for (unsigned i = 0; i < g_row_count; i++) {
        g_rows[i].km = row_distance(g_rows[i].text);
    }
}

/* Millisecond time-of-day aligned to the radio's live RTC.  The QEMU image
 * leaves the RTC unset (month/day zero), so tests fall back to a monotonic
 * clock starting when the app opens.  FT8/FT4 slot boundaries are all in the
 * 15/7.5-second grid, which local timezone offsets cannot shift. */
static uint32_t radio_clock_ms(void)
{
    uint8_t t[7];
    fw_rtc_snapshot(t);
    if (t[1] >= 1 && t[1] <= 12 && t[2] >= 1 && t[2] <= 31 &&
        t[4] < 24 && t[5] < 60 && t[6] < 60) {
        uint32_t mono = hb_millis();
        int changed = g_rtc_valid &&
                      (t[6] != g_rtc_sec || t[5] != g_rtc_min);
        if (!g_rtc_valid || changed) {
            g_rtc_valid = 1;
            g_rtc_sec = t[6];
            g_rtc_min = t[5];
            g_rtc_anchor_ms = mono;
            g_rtc_day_base = ((uint32_t)t[4] * 3600u +
                              (uint32_t)t[5] * 60u) * 1000u;
            if (changed)
                g_rtc_ready = 1;
        }
        uint32_t sub = mono - g_rtc_anchor_ms;
        if (sub > 999u)
            sub = 999u;
        return g_rtc_day_base + (uint32_t)g_rtc_sec * 1000u + sub;
    }
    g_rtc_valid = 0;
    g_rtc_ready = 0;
    return hb_millis() - g_app_start_ms;
}

static uint32_t slot_period_ms(void)
{
    return g_ft4 ? 7500u : 15000u;
}

static unsigned early_finish_blocks(void)
{
    return g_ft4 ? (unsigned)(FT4_NN + EARLY_DECODE_EXTRA_FT4)
                 : (unsigned)(FT8_NN + EARLY_DECODE_EXTRA_FT8);
}

static uint32_t early_finish_ms(void)
{
    return g_ft4 ? (uint32_t)(FT4_NN + EARLY_DECODE_EXTRA_FT4) * 48u
                 : (uint32_t)(FT8_NN + EARLY_DECODE_EXTRA_FT8) * 160u;
}

/* Insert one newly decoded row into the live slot's prefix of the history.
 * slot_pos counts rows already published for the current slot: position 0
 * puts the slot's first result at the very top, later results for the same
 * slot go directly below it, and everything older shifts down.  The history
 * keeps at most MAX_ROWS (10 pages) entries and drops the oldest. */
static void rows_insert_live(const ftx_row_t *row, unsigned slot_pos)
{
    if (!row || slot_pos >= MAX_ROWS)
        return;
    unsigned keep = g_row_count;
    if (keep >= MAX_ROWS)
        keep = MAX_ROWS - 1;
    if (keep > slot_pos) {
        memmove(&g_rows[slot_pos + 1], &g_rows[slot_pos],
                (keep - slot_pos) * sizeof(g_rows[0]));
        memmove(&g_row_stamp[slot_pos + 1], &g_row_stamp[slot_pos],
                (keep - slot_pos) * sizeof(g_row_stamp[0]));
    }
    g_rows[slot_pos] = *row;
    g_row_stamp[slot_pos] = ++g_row_serial;
    if (g_row_count < MAX_ROWS)
        g_row_count++;
    g_selected = -1;
    sent_log_incoming(row);
}

/* Incremental sync search, following the IC-705 receiver: as each FFT block
 * enters the waterfall, scan the time offsets whose sync symbols have now
 * arrived and keep the bounded candidate heap alive in the capture bank.
 * At the slot edge finish=1 scans the short remaining tail and sorts. */
static void search_prepare(void)
{
    g_search_heap = 0;
    g_search_next = -10;
}

static void search_ready(int finish)
{
    int ft4 = g_mon.wf.protocol == FTX_PROTOCOL_FT4;
    int end = ft4 ? 28 : 20;
    if (!finish) {
        int ready = g_mon.wf.num_blocks - (ft4 ? 103 : 78);
        if (ready < end)
            end = ready;
        if (end <= g_search_next)
            return;
    }
    if (end < g_search_next)
        end = g_search_next;
    g_search_heap = ftx_sync_range(
        &g_mon.wf, g_cand_bank[g_capture_bank], g_search_heap, MAX_CAND, 10,
        g_search_next, end, finish);
    g_search_next = end;
}

static void ft8_set_protocol(int ft4)
{
    if (g_auto_enabled || g_tx_state != TX_IDLE)
        auto_disable(g_tx_state != TX_IDLE);
    if (g_page == PAGE_TX || g_page == PAGE_SENT)
        g_page = PAGE_LIST;
    decode_job_cancel();
    g_capture_bank = 0;
    search_prepare();
    monitor_free(&g_mon);
    g_cfg.protocol = ft4 ? FTX_PROTOCOL_FT4 : FTX_PROTOCOL_FT8;
    monitor_init(&g_mon, &g_cfg);
    g_fill = 0;
    g_slots = 0;
    g_capture_active = 0;
    g_capture_slot = 0;
    g_last_slot_check_ms = hb_millis();
    g_ft4 = ft4;
    clear_rows();
}

/* ---- 705 8x14 tile renderer --------------------------------------------- */
static inline uint16_t blend565(uint16_t dst, uint16_t src, unsigned a)
{
    unsigned sr = (src >> 11) & 31, sg = (src >> 5) & 63, sb = src & 31;
    unsigned dr = (dst >> 11) & 31, dg = (dst >> 5) & 63, db = dst & 31;
    unsigned r = (sr * a + dr * (15 - a)) / 15;
    unsigned g = (sg * a + dg * (15 - a)) / 15;
    unsigned b = (sb * a + db * (15 - a)) / 15;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static int tile_index(char ch)
{
    const char *p = strchr(RX_CHARS, ch);
    return p ? (int)(p - RX_CHARS) : 41;
}

static void draw_tile(hb_canvas *c, int x, int y, char ch, uint16_t color)
{
    int idx = tile_index(ch);
    const uint8_t *px = ftx_tiles + idx * 112;
    for (int row = 0; row < 14; row++) {
        int yy = y + row;
        if (yy < 0 || yy >= c->h)
            continue;
        hb_color *dst = c->pixels + yy * c->stride;
        for (int col = 0; col < 8; col++) {
            unsigned a = px[row * 8 + col];
            int xx = x + col;
            if (!a || xx < 0 || xx >= c->w)
                continue;
            dst[xx] = blend565(dst[xx], color, a);
        }
    }
}

static void draw_tile_text(hb_canvas *c, int x, int y, const char *s,
                           uint16_t color, int clip)
{
    for (; *s; s++) {
        if (*s == ' ') {
            x += 5;
            continue;
        }
        int idx = tile_index(*s);
        int w = RX_WIDTH[idx];
        if (x + w > clip)
            break;
        draw_tile(c, x, y, *s, color);
        x += w + 1;
    }
}

static unsigned utf8_next(const char **ps)
{
    const unsigned char *s = (const unsigned char *)*ps;
    unsigned cp;
    if (s[0] < 0x80) {
        cp = s[0];
        *ps += 1;
    } else if ((s[0] & 0xe0) == 0xc0 && s[1]) {
        cp = ((unsigned)(s[0] & 0x1f) << 6) | (unsigned)(s[1] & 0x3f);
        *ps += 2;
    } else if ((s[0] & 0xf0) == 0xe0 && s[1] && s[2]) {
        cp = ((unsigned)(s[0] & 0x0f) << 12) |
             ((unsigned)(s[1] & 0x3f) << 6) | (unsigned)(s[2] & 0x3f);
        *ps += 3;
    } else if ((s[0] & 0xf8) == 0xf0 && s[1] && s[2] && s[3]) {
        cp = ((unsigned)(s[0] & 7) << 18) | ((unsigned)(s[1] & 0x3f) << 12) |
             ((unsigned)(s[2] & 0x3f) << 6) | (unsigned)(s[3] & 0x3f);
        *ps += 4;
    } else {
        cp = '?';
        *ps += 1;
    }
    return cp;
}

static const char *tr(const char *en, const char *zh)
{
    return g_lang_zh ? zh : en;
}

static int cn_glyph_index(unsigned cp)
{
    int lo = 0, hi = (int)ftx_cn_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        unsigned at = ftx_cn_glyphs[mid].cp;
        if (at == cp)
            return mid;
        if (at < cp)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return -1;
}

static void draw_cn_glyph(hb_canvas *c, int x, int y, int index, uint16_t color)
{
    if (index < 0 || index >= (int)ftx_cn_count)
        return;
    const uint8_t *px = ftx_cn_masks + (unsigned)index * 120;
    for (int row = 0; row < 15; row++) {
        int yy = y + row;
        if (yy < 0 || yy >= c->h)
            continue;
        hb_color *dst = c->pixels + yy * c->stride;
        for (int half = 0; half < 8; half++) {
            unsigned byte = px[row * 8 + half];
            for (int which = 0; which < 2; which++) {
                unsigned a = (byte >> (4 * which)) & 15;
                int xx = x + half * 2 + which;
                if (a && xx >= 0 && xx < c->w)
                    dst[xx] = blend565(dst[xx], color, a);
            }
        }
    }
}

static unsigned utf8_text_width(const char *s)
{
    unsigned w = 0;
    while (*s) {
        unsigned cp = utf8_next(&s);
        if (cp == ' ')
            w += 5;
        else if (cp < 128)
            w += RX_WIDTH[tile_index((char)cp)] + 1;
        else
            w += 16;
    }
    return w ? w - 1 : 0;
}

static void draw_utf8_text(hb_canvas *c, int x, int y, const char *s,
                           uint16_t color, int clip)
{
    while (*s) {
        unsigned cp = utf8_next(&s);
        if (cp == ' ') {
            if (x + 5 > clip)
                break;
            x += 5;
            continue;
        }
        if (cp < 128) {
            int idx = tile_index((char)cp);
            int w = RX_WIDTH[idx];
            if (x + w > clip)
                break;
            draw_tile(c, x, y, (char)cp, color);
            x += w + 1;
        } else {
            if (x + 16 > clip)
                break;
            /* The 16x15 CJK masks have one blank top row and a full-height
             * bottom row, while the 8x14 Latin tiles carry padding above and
             * below their lit glyphs. Lift the CJK mask 2px so the visual
             * centre of mixed CN/EN rows matches exactly. */
            draw_cn_glyph(c, x, y - 2, cn_glyph_index(cp), color);
            x += 16;
        }
    }
}

static int ascii_text_width(const char *s)
{
    int w = 0;
    for (const char *p = s; *p; p++)
        w += (*p == ' ' ? 5 : RX_WIDTH[tile_index(*p)] + 1);
    return w ? w - 1 : 0;
}

static void draw_digits(hb_canvas *c, int x, int y, int value, uint16_t color)
{
    char tmp[10];
    unsigned n = 0;
    if (value < 0) {
        tmp[n++] = '-';
        value = -value;
    }
    char dig[10];
    unsigned m = 0;
    do {
        dig[m++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (m)
        tmp[n++] = dig[--m];
    tmp[n] = 0;
    for (unsigned i = 0; i < n; i++) {
        draw_tile(c, x, y, tmp[i], color);
        x += 8;
    }
}

static int digits_pixel_width(unsigned value)
{
    int digits = 1;
    while (value >= 10u) {
        value /= 10u;
        digits++;
    }
    return digits * 8;
}

static void fill_rect(hb_canvas *c, int x, int y, int w, int h, hb_color color)
{
    for (int yy = y; yy < y + h; yy++) {
        if (yy < 0 || yy >= c->h)
            continue;
        hb_color *dst = c->pixels + yy * c->stride;
        for (int xx = x; xx < x + w; xx++) {
            if (xx >= 0 && xx < c->w)
                dst[xx] = color;
        }
    }
}

/* ---- flag atlas ---------------------------------------------------------- */
static void draw_flag(hb_canvas *c, int x, int y, unsigned id)
{
    if (!id || id > 271)
        return;
    const uint8_t *blk = ftx_flag_data + (id - 1) * 128;
    const uint16_t *pal = (const uint16_t *)blk;
    const uint8_t *idx = blk + 32;
    for (int row = 0; row < 12; row++) {
        int yy = y + row;
        if (yy < 0 || yy >= c->h)
            continue;
        hb_color *dst = c->pixels + yy * c->stride;
        for (int col = 0; col < 16; col++) {
            unsigned byte = idx[row * 8 + col / 2];
            unsigned nib = (byte >> (4 * (col & 1))) & 15;
            int xx = x + col;
            if (xx >= 0 && xx < c->w)
                dst[xx] = pal[nib];
        }
    }
}

/* 64x48 high-resolution TX badge flag: 8-colour RGB565 palette followed by
 * (colour3 | length5) RLE tokens, length5=0 + byte for runs 32..287. */
static void draw_flag_hi(hb_canvas *c, int x, int y, unsigned id)
{
    if (!id || id > 271)
        return;
    const uint8_t *base = ftx_flag_hi_data;
    const uint8_t *op = base + (id - 1u) * 4u;
    uint32_t off = (uint32_t)op[0] | ((uint32_t)op[1] << 8) |
                   ((uint32_t)op[2] << 16) | ((uint32_t)op[3] << 24);
    const uint8_t *blk = base + off;
    uint16_t pal[8];
    for (int i = 0; i < 8; i++)
        pal[i] = (uint16_t)(blk[i * 2] | (blk[i * 2 + 1] << 8));
    const uint8_t *p = blk + 16;
    const int total = 64 * 48;
    int pos = 0, row = 0, col = 0;
    while (pos < total) {
        uint8_t tok = *p++;
        unsigned colour = tok >> 5;
        unsigned len = tok & 31u;
        if (!len)
            len = 32u + *p++;
        if (!len)
            break;
        if (len > (unsigned)(total - pos))
            len = (unsigned)(total - pos);
        hb_color rgb = pal[colour & 7u];
        unsigned left = len;
        while (left) {
            int yy = y + row;
            unsigned n = 64u - (unsigned)col;
            if (n > left)
                n = left;
            if (yy >= 0 && yy < c->h) {
                hb_color *dst = c->pixels + yy * c->stride;
                for (unsigned k = 0; k < n; k++) {
                    int xx = x + col + (int)k;
                    if (xx >= 0 && xx < c->w)
                        dst[xx] = rgb;
                }
            }
            col += (int)n;
            left -= n;
            pos += (int)n;
            if (col == 64) {
                col = 0;
                row++;
            }
        }
    }
}

/* ---- country lookup ------------------------------------------------------ */
static int country_by_prefix(const char *call)
{
    char key[16];
    unsigned n = 0;
    while (call[n] && call[n] != ' ' && call[n] != '/' && n < 11) {
        key[n] = (char)(call[n] >= 'a' ? call[n] - 'a' + 'A' : call[n]);
        n++;
    }
    key[n] = 0;
    while (n) {
        for (unsigned i = 0; i < ftx_prefix_count; i++) {
            if (!strcmp(ftx_prefixes[i].key, key))
                return ftx_prefixes[i].country;
        }
        key[--n] = 0;
    }
    return -1;
}

static const char *country_name(unsigned id)
{
    if (!id || id >= ftx_country_count)
        return "";
    return (const char *)ftx_country_names + ftx_country_name_off[id];
}

static const char *country_name_zh(unsigned id)
{
    if (!id || id >= ftx_country_count)
        return "";
    return (const char *)ftx_country_names_zh + ftx_country_name_zh_off[id];
}

static const char *country_code(unsigned id)
{
    if (!id || id >= ftx_country_count)
        return "";
    return ftx_country_code[id];
}

/* ---- decoding ------------------------------------------------------------ */
static int estimate_snr(const ftx_waterfall_t *wf, const ftx_candidate_t *c,
                        const ftx_message_t *msg)
{
    const int ft4 = wf->protocol == FTX_PROTOCOL_FT4;
    const int count = ft4 ? FT4_NN : FT8_NN;
    uint8_t tones[FT4_NN];
    unsigned short noise_hist[256] = {0};
    if (ft4)
        ft4_encode(msg->payload, tones);
    else
        ft8_encode(msg->payload, tones);

    float power = 0;
    int signal_count = 0, noise_count = 0;
    for (int s = 1; s < count - 1; ++s) {
        int t = c->time_offset + s, bin = c->freq_offset + tones[s];
        if (t < 0 || t >= wf->num_blocks || bin < 0 || bin >= wf->num_bins)
            continue;
        int start = ((t * wf->time_osr + c->time_sub) * wf->freq_osr +
                     c->freq_sub) * wf->num_bins;
        const uint8_t *bins = wf->mag + start;
        power += powf(10.0f, WF_ELEM_MAG(bins[bin]) / 10.0f);
        ++signal_count;
        for (int flank = 0; flank < 2; ++flank) {
            int edge = c->freq_offset + (flank ? (ft4 ? 4 : 8) + 2 : -3);
            for (int k = 0; k < 8; ++k) {
                int nearby = edge + (flank ? k : -k);
                if (nearby < 0 || nearby >= wf->num_bins)
                    continue;
                ++noise_hist[bins[nearby]];
                ++noise_count;
            }
        }
    }
    int median = 0, cumulative = 0;
    while (median < 255 && (cumulative += noise_hist[median]) * 2 < noise_count)
        ++median;
    if (!signal_count || !noise_count || median == 0)
        return -128;
    float noise = powf(10.0f, WF_ELEM_MAG(median) / 10.0f) / 0.69314718f;
    float excess = power / signal_count / noise - 1.0f;
    if (excess <= 0)
        return -128;
    return (int)lroundf(10.0f * log10f(excess * (1.5f * 12000.0f / g_mon.nfft) / 2500.0f));
}

static void decode_job_cancel(void)
{
    g_dec_state = DEC_IDLE;
    g_dec_hit_count = 0;
    g_dec_published = 0;
    g_dec_count = g_dec_next = 0;
    g_dec_bank = g_dec_buf = -1;
    g_pending_valid = 0;
    g_pending_bank = g_pending_buf = -1;
    g_pending_count = 0;
}

static int snapshot_slot(int buf, ftx_waterfall_t *out)
{
    if (!g_mon.wf.mag || !g_mon.wf.num_blocks || g_mon.wf.block_stride <= 0)
        return 0;
    size_t bytes = (size_t)g_mon.wf.num_blocks * (size_t)g_mon.wf.block_stride;
    if (bytes > sizeof(g_dec_mag[buf]))
        bytes = sizeof(g_dec_mag[buf]);
    memcpy(g_dec_mag[buf], g_mon.wf.mag, bytes);
    *out = g_mon.wf;
    out->mag = g_dec_mag[buf];
    return 1;
}

static void decode_job_begin(int buf, const ftx_waterfall_t *wf,
                             int bank, int count, unsigned slot)
{
    g_dec_wf = *wf;
    g_dec_wf.mag = g_dec_mag[buf];
    g_dec_buf = buf;
    g_dec_bank = bank;
    g_dec_count = count;
    g_dec_next = 0;
    g_dec_slot = slot;
    g_dec_epoch = g_list_epoch;
    g_dec_hit_count = 0;
    g_dec_published = 0;
    g_dec_state = count > 0 ? DEC_CAND : DEC_IDLE;
}

/* Start the one-deep queued slot, if any.  Keeps its snapshot buffer and
 * candidate bank; the previous decode's resources are already free. */
static void decode_start_pending(void)
{
    if (!g_pending_valid)
        return;
    int buf = g_pending_buf;
    int bank = g_pending_bank;
    int count = g_pending_count;
    unsigned slot = g_pending_slot;
    ftx_waterfall_t wf = g_pending_wf;
    g_pending_valid = 0;
    g_pending_bank = g_pending_buf = -1;
    g_pending_count = 0;
    if (count > 0 && wf.mag)
        decode_job_begin(buf, &wf, bank, count, slot);
}

static void decode_job_finish(void)
{
    g_dec_state = DEC_IDLE;
    g_dec_hit_count = 0;
    g_dec_published = 0;
    g_dec_count = g_dec_next = 0;
    g_dec_bank = g_dec_buf = -1;
    if (g_pending_valid)
        decode_start_pending();
}

/* Hand a completed slot to the decoder.  If a previous job is still running,
 * queue this slot instead of aborting the old job.  Only if both the active
 * and pending slots are full (decode > two slot periods) do we truncate the
 * oldest active job and promote the pending one, preserving every newer slot
 * instead of repeatedly losing the same tail candidates. */
static void decode_accept_slot(int bank, int count, unsigned slot)
{
    if (count <= 0)
        return;
    if (g_dec_state == DEC_IDLE) {
        int buf = (g_dec_buf == 0) ? 1 : 0;
        ftx_waterfall_t wf;
        if (snapshot_slot(buf, &wf))
            decode_job_begin(buf, &wf, bank, count, slot);
        return;
    }
    if (g_pending_valid)
        decode_job_finish();       /* promotes pending, frees old decoder buffer */
    if (g_dec_state == DEC_IDLE) {
        int buf = (g_dec_buf == 0) ? 1 : 0;
        ftx_waterfall_t wf;
        if (snapshot_slot(buf, &wf))
            decode_job_begin(buf, &wf, bank, count, slot);
        return;
    }
    int buf = (g_dec_buf == 0) ? 1 : 0;
    ftx_waterfall_t wf;
    if (snapshot_slot(buf, &wf)) {
        g_pending_wf = wf;
        g_pending_buf = buf;
        g_pending_bank = bank;
        g_pending_count = count;
        g_pending_slot = slot;
        g_pending_valid = 1;
    }
}

static int pick_capture_bank(void)
{
    for (int b = 0; b < 3; b++) {
        if (g_dec_state != DEC_IDLE && b == g_dec_bank)
            continue;
        if (g_pending_valid && b == g_pending_bank)
            continue;
        return b;
    }
    return g_capture_bank;
}

static void decode_job_step(void)
{
    if (g_dec_state == DEC_IDLE)
        return;
    uint32_t slice_start = hb_millis();
    unsigned start_slot = g_dec_slot;
    for (int budget = 0; budget < 8 && g_dec_state != DEC_IDLE; budget++) {
        if (g_dec_next >= g_dec_count) {
            decode_job_finish();
            return;
        }
        int i = g_dec_next++;
        const ftx_candidate_t *c = &g_cand_bank[g_dec_bank][i];
        /* Adjacent candidates around one strong FT8 signal otherwise each run
         * a full LDPC decode and produce four identical rows.  Once a candidate
         * in this slot has decoded, skip its small time/frequency neighbourhood
         * (within ~25 Hz and +/-2 symbols); independent signals stay separate. */
        int near = 0;
        for (unsigned h = 0; h < g_dec_hit_count; h++) {
            int dt = c->time_offset - g_dec_hits[h].time_offset;
            int df = c->freq_offset - g_dec_hits[h].freq_offset;
            if (dt < 0) dt = -dt;
            if (df < 0) df = -df;
            if (dt <= 2 && df <= 4) {
                near = 1;
                break;
            }
        }
        if (near) {
            if (g_dec_next >= g_dec_count) {
                decode_job_finish();
                return;
            }
        } else {
            ftx_message_t msg;
            ftx_decode_status_t st;
            if (ftx_decode_candidate(&g_dec_wf, c, LDPC_ITER, &msg, &st)) {
                ftx_message_offsets_t fields;
                char text[FTX_MAX_MESSAGE_LENGTH];
                if (ftx_message_decode(&msg, &g_hash_if, text, &fields) ==
                        FTX_MESSAGE_RC_OK &&
                    text[0]) {
                    ftx_row_t row;
                    memset(&row, 0, sizeof(row));
                    strcpy(row.text, text);
                    row.hz = (uint16_t)lroundf(
                        (g_mon.min_bin + c->freq_offset +
                         (float)c->freq_sub / g_dec_wf.freq_osr) /
                        g_mon.symbol_period);
                    row.db = (int8_t)estimate_snr(&g_dec_wf, c, &msg);
                    row.flag = fields.types[1] == FTX_FIELD_CALL
                                   ? (uint8_t)(fields.offsets[1] + 1) : 0;
                    row.slot = g_dec_slot;
                    row.km = row_distance(row.text);
                    if (g_dec_hit_count < MAX_ROWS)
                        g_dec_hits[g_dec_hit_count++] = *c;
                    /* IC-705 decode_one() dedup rule: same text within 15 Hz
                     * of a message already decoded for this slot is the same
                     * signal through a secondary candidate. */
                    int duplicate = 0;
                    for (unsigned j = 0;
                         j < g_dec_published && j < g_row_count; j++) {
                        int dhz = (int)row.hz - (int)g_rows[j].hz;
                        if (dhz < 0) dhz = -dhz;
                        if (dhz <= 15 && !strcmp(row.text, g_rows[j].text)) {
                            duplicate = 1;
                            break;
                        }
                    }
                    if (!duplicate && g_dec_epoch == g_list_epoch &&
                        g_dec_published < MAX_ROWS) {
                        /* Publish immediately, like IC-705 view_publish(). */
                        rows_insert_live(&row, g_dec_published);
                        g_dec_published++;
                    }
                }
            }
            if (g_dec_next >= g_dec_count) {
                decode_job_finish();
                return;
            }
            if (g_dec_slot != start_slot)
                return;                 /* pending job was promoted */
            if ((uint32_t)(hb_millis() - slice_start) >= 90u)
                return;                 /* bounded slice, let UI/audio run */
        }
    }
}

static void capture_finish_live(void)
{
    if (g_mon.wf.num_blocks > 0) {
        search_ready(1);
        int count = g_search_heap;
        decode_accept_slot(g_capture_bank, count, g_capture_slot);
        g_capture_bank = pick_capture_bank();
    }
    search_prepare();
    monitor_reset(&g_mon);
    g_fill = 0;
    g_slots++;
}

/* ---- panel drawing ------------------------------------------------------- */
static uint16_t gray565(int v)
{
    return (uint16_t)(((v >> 3) << 11) | ((v >> 2) << 5) | (v >> 3));
}

static void draw_key(hb_canvas *c, int x, int y, int w, int h, int disabled)
{
    for (int row = 0; row < h; row++) {
        int yy = y + row;
        if (yy < 0 || yy >= c->h)
            continue;
        hb_color *dst = c->pixels + yy * c->stride;
        int level = 100 - (row * 44) / (h - 1);
        if (disabled)
            level /= 2;
        uint16_t mid = gray565(level);
        uint16_t edge = gray565(level + (disabled ? 6 : 18));
        for (int col = 0; col < w; col++) {
            int xx = x + col;
            if (xx < 0 || xx >= c->w)
                continue;
            uint16_t v = mid;
            if (row == 0)
                v = edge;
            else if (row == h - 1)
                v = gray565(level - 8);
            else if (col == 0 || col == w - 1)
                v = edge;
            dst[xx] = v;
        }
    }
}

static void draw_key_red(hb_canvas *c, int x, int y, int w, int h)
{
    for (int row = 0; row < h; row++) {
        int yy = y + row;
        if (yy < 0 || yy >= c->h)
            continue;
        hb_color *dst = c->pixels + yy * c->stride;
        int level = 100 - (row * 44) / (h - 1);
        int t = level - 56;
        if (t < 0)
            t = 0;
        else if (t > 44)
            t = 44;
        uint16_t mid = HB_RGB(178 + t, 20 + t / 2, 20 + t / 2);
        uint16_t edge = HB_RGB(205 + t, 32 + t / 2, 32 + t / 2);
        for (int col = 0; col < w; col++) {
            int xx = x + col;
            if (xx < 0 || xx >= c->w)
                continue;
            uint16_t v = mid;
            if (row == 0)
                v = HB_RGB(255, 86, 86);
            else if (row == h - 1)
                v = HB_RGB(142, 14, 14);
            else if (col == 0 || col == w - 1)
                v = edge;
            dst[xx] = v;
        }
    }
}

static void key_label_h(hb_canvas *c, int x, int y, int w, int h,
                        const char *s, int disabled)
{
    unsigned tw = 0;
    for (const char *p = s; *p; p++)
        tw += (*p == ' ' ? 5 : RX_WIDTH[tile_index(*p)] + 1);
    if (tw)
        tw--;
    int tx = x + (w - (int)tw) / 2;
    int ty = y + (h - 14) / 2;
    uint16_t col = disabled ? gray565(118) : HB_RGB(247, 247, 247);
    draw_tile_text(c, tx, ty, s, col, x + w);
}

static void utf8_key_label_h(hb_canvas *c, int x, int y, int w, int h,
                             const char *s, int disabled)
{
    unsigned tw = utf8_text_width(s);
    int tx = x + (w - (int)tw) / 2;
    int ty = y + (h - 15) / 2;
    uint16_t col = disabled ? gray565(118) : HB_RGB(247, 247, 247);
    draw_utf8_text(c, tx, ty, s, col, x + w);
}

static void utf8_key_label(hb_canvas *c, int x, int y, int w,
                           const char *s, int disabled)
{
    utf8_key_label_h(c, x, y, w, KEY_H, s, disabled);
}

/* 705 v1.8.1 style: a two-pixel slot-progress strip spanning the full list
 * width directly above the title row. */
static void draw_slot_progress(hb_canvas *c, uint32_t period, uint32_t phase)
{
    int y = LIST_HEADER_TOP;
    fill_rect(c, 0, y, COL_RIGHT, 2, HB_RGB(14, 23, 31));
    unsigned fill = (unsigned)(((uint32_t)(COL_RIGHT + 1) * phase) / period);
    if (fill)
        fill_rect(c, 0, y, fill > COL_RIGHT ? COL_RIGHT : (int)fill, 2,
                  HB_RGB(56, 178, 229));
}

static unsigned list_collect_visible(unsigned *out)
{
    unsigned n = 0;
    for (unsigned i = 0; i < g_row_count; i++) {
        if (g_cq_only && strncmp(g_rows[i].text, "CQ ", 3))
            continue;
        if (out)
            out[n] = i;
        n++;
    }
    return n;
}

static void list_page_range(unsigned visible_count, unsigned *first, unsigned *count)
{
    unsigned pages = (visible_count + PAGE_ROWS - 1u) / PAGE_ROWS;
    if (!pages) {
        g_browse_page = 0;
        *first = *count = 0;
        return;
    }
    if (g_browse_page >= pages)
        g_browse_page = pages - 1u;
    *first = g_browse_page * PAGE_ROWS;
    unsigned remaining = visible_count - *first;
    *count = remaining > PAGE_ROWS ? PAGE_ROWS : remaining;
}

static void list_select_step(int direction)
{
    if (g_page != PAGE_LIST || !direction)
        return;
    unsigned visible_count = list_collect_visible(0);
    unsigned first, count;
    list_page_range(visible_count, &first, &count);
    if (!count) {
        g_selected = -1;
        return;
    }
    int current = g_selected;
    if (current < 0)
        current = direction > 0 ? 0 : (int)count - 1;
    else
        current += direction;
    if (current < 0) {
        if (g_browse_page) {
            g_browse_page--;
            list_page_range(visible_count, &first, &count);
            g_selected = count ? (int)count - 1 : -1;
        } else {
            g_selected = 0;
        }
    } else if (current >= (int)count) {
        unsigned pages = (visible_count + PAGE_ROWS - 1u) / PAGE_ROWS;
        if (g_browse_page + 1u < pages) {
            g_browse_page++;
            list_page_range(visible_count, &first, &count);
            g_selected = count ? 0 : -1;
        } else {
            g_selected = (int)count - 1;
        }
    } else {
        g_selected = current;
    }
}

static void draw_ft_list_header(hb_canvas *c, const char *title,
                                unsigned current_page, unsigned pages,
                                unsigned slot, uint16_t white)
{
    int hy = LIST_HEADER_TOP + 2;
    draw_utf8_text(c, 4, hy, title, white, COL_QTH - 2);
    int hx = 4 + (int)utf8_text_width(title) + 5;
    draw_digits(c, hx, hy, (int)current_page, white);
    hx += digits_pixel_width(current_page);
    draw_tile(c, hx, hy, '/', white);
    hx += RX_WIDTH[tile_index('/')] + 1;
    draw_digits(c, hx, hy, (int)pages, white);
    hx += digits_pixel_width(pages) + 5;
    draw_tile(c, hx, hy, slot ? 'B' : 'A', white);

    draw_utf8_text(c, 214, LIST_HEADER_TOP + 2,
                   tr("QTH", "国家"), white, 270);
    int db_x = g_lang_zh ? 291 : 294;
    int hz_x = g_lang_zh ? 329 : 326;
    int km_x = g_lang_zh ? 369 : 366;
    draw_utf8_text(c, db_x, LIST_HEADER_TOP + 2,
                   tr("dB", "强度"), white, hz_x);
    draw_utf8_text(c, hz_x, LIST_HEADER_TOP + 2,
                   tr("Hz", "频率"), white, km_x);
    draw_utf8_text(c, km_x, LIST_HEADER_TOP + 2,
                   tr("Km", "距离"), white, 404);
}

static void draw_ft_list_row(hb_canvas *c, const char *text, uint16_t hz,
                             int8_t db, uint8_t flag, uint32_t slot,
                             uint16_t km, uint16_t msg_col, int y, int selected)
{
    uint16_t white = HB_RGB(247, 247, 247);
    if (selected)
        fill_rect(c, 0, y, COL_RIGHT, ROW_H - 1, HB_RGB(32, 78, 58));
    draw_tile(c, COL_SLOT, y + 1, (slot & 1u) ? 'B' : 'A', white);

    unsigned cid = 0;
    if (flag) {
        const char *call = text + flag - 1u;
        int ci = country_by_prefix(call);
        if (ci >= 0) {
            cid = (unsigned)ci;
            draw_flag(c, COL_FLAG, y + 2, ftx_country_flag[cid]);
        }
    }
    draw_tile_text(c, COL_MSG, y + 1, text, msg_col, COL_MSG_END);
    if (cid) {
        const char *name = g_lang_zh ? country_name_zh(cid) : country_name(cid);
        if (utf8_text_width(name) <= (COL_QTH_END - COL_QTH))
            draw_utf8_text(c, COL_QTH, y + 1, name, white, COL_QTH_END);
        else
            draw_tile_text(c, COL_QTH, y + 1, country_code(cid), white,
                           COL_QTH_END);
    }
    if (db != -128)
        draw_digits(c, COL_DB, y + 1, db, white);
    draw_digits(c, COL_HZ, y + 1, hz, white);
    if (km != KM_UNKNOWN)
        draw_digits(c, COL_KM, y + 1, km, white);
    else
        draw_tile_text(c, COL_KM, y + 1, "--", white, COL_RIGHT);
}

static void draw_list(hb_canvas *c)
{
    /* background for the whole lower panel */
    fill_rect(c, 0, PANEL_TOP, COL_RIGHT, c->h - PANEL_TOP,
              HB_RGB(9, 14, 17));
    fill_rect(c, COL_RIGHT, PANEL_TOP, 73, c->h - PANEL_TOP, HB_RGB(8, 12, 16));
    fill_rect(c, 0, LIST_HEADER_TOP, COL_RIGHT, HEADER_H, HB_RGB(40, 40, 43));

    uint16_t white = HB_RGB(247, 247, 247);
    uint16_t yellow = HB_RGB(247, 215, 148);
    uint16_t green = HB_RGB(123, 247, 148);
    uint32_t period = slot_period_ms();
    uint32_t clock_ms = radio_clock_ms();
    uint32_t phase = clock_ms % period;
    unsigned slot = (unsigned)((clock_ms / period) & 1u);
    draw_slot_progress(c, period, phase);

    static unsigned visible[MAX_ROWS];
    unsigned visible_count = list_collect_visible(visible);
    unsigned first, show;
    list_page_range(visible_count, &first, &show);
    unsigned pages = (visible_count + PAGE_ROWS - 1u) / PAGE_ROWS;
    if (!pages)
        pages = 1u;
    unsigned current_page = 1u + g_browse_page;
    if (current_page > pages)
        current_page = pages;

    const char *listen = g_lang_zh
        ? (g_ft4 ? "守听FT4" : "守听FT8")
        : (g_ft4 ? "LISTEN FT4" : "LISTEN FT8");
    draw_ft_list_header(c, listen, current_page, pages, slot, white);

    /* Compact filtered rows, newest page first. */
    for (unsigned r = 0; r < PAGE_ROWS; r++) {
        int y = LIST_TOP + (int)r * ROW_H;
        if (r >= show)
            continue;
        const ftx_row_t *row = &g_rows[visible[first + r]];
        uint16_t msg_col = !strncmp(row->text, "CQ ", 3) ? yellow :
                           (row->db >= -5 ? green : white);
        draw_ft_list_row(c, row->text, row->hz, row->db, row->flag,
                         row->slot, row->km, msg_col, y,
                         (int)r == g_selected);
    }

    /* Right rail: CALL/REPLY aligns with the header row.  AUTO and TX LIST
     * live on the CALL/REPLY page. */
    int k1 = LIST_HEADER_TOP;
    draw_key(c, RAIL_X, k1, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, k1, RAIL_W,
                   selected_row_index() >= 0 ? tr("REPLY", "回应")
                                             : tr("CALL", "呼叫"), 0);

    int log_y = k1 + KEY_H + 3;
    draw_key(c, RAIL_X, log_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, log_y, RAIL_W, tr("LOG", "日志"), 0);

    int clear_y = log_y + KEY_H + 3;
    draw_key(c, RAIL_X, clear_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, clear_y, RAIL_W,
                   tr("CLEAR", "清理"), 0);

    int menu_y = TOP + 151;
    draw_key(c, RAIL_X, menu_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, menu_y, RAIL_W, tr("MENU", "菜单"), 0);
}

static void sent_page_range(unsigned *first, unsigned *show)
{
    unsigned pages = (g_sent_count + PAGE_ROWS - 1u) / PAGE_ROWS;
    if (!pages) {
        g_sent_browse_page = 0;
        *first = *show = 0;
        return;
    }
    if (g_sent_browse_page >= pages)
        g_sent_browse_page = pages - 1u;
    *first = g_sent_browse_page * PAGE_ROWS;
    unsigned remaining = g_sent_count - *first;
    *show = remaining > PAGE_ROWS ? PAGE_ROWS : remaining;
}

static int sent_reply_ready(void)
{
    unsigned first, show;
    sent_page_range(&first, &show);
    if (g_sent_selected < 0 || g_sent_selected >= (int)show)
        return 0;
    const ftx_sent_row_t *row =
        &g_sent_rows[first + (unsigned)g_sent_selected];
    if (!row->text[0])
        return 0;
    if (row->kind == SENT_OUTGOING && !strncmp(row->text, "CQ ", 3))
        return 1;
    char call[12], extra[20];
    return row_other_call(row->text, row->flag, call, sizeof(call),
                          extra, sizeof(extra));
}

static void sent_select_step(int direction)
{
    if (g_page != PAGE_SENT || !direction)
        return;
    unsigned pages = (g_sent_count + PAGE_ROWS - 1u) / PAGE_ROWS;
    if (!pages) {
        g_sent_browse_page = 0;
        g_sent_selected = -1;
        return;
    }
    unsigned first, show;
    sent_page_range(&first, &show);
    if (!show) {
        g_sent_selected = -1;
        return;
    }
    int current = g_sent_selected;
    if (current < 0)
        current = direction > 0 ? 0 : (int)show - 1;
    else
        current += direction;
    if (current < 0) {
        if (g_sent_browse_page) {
            g_sent_browse_page--;
            sent_page_range(&first, &show);
            g_sent_selected = show ? (int)show - 1 : -1;
        } else {
            g_sent_selected = 0;
        }
    } else if (current >= (int)show) {
        if (g_sent_browse_page + 1u < pages) {
            g_sent_browse_page++;
            g_sent_selected = 0;
        } else {
            g_sent_selected = (int)show - 1;
        }
    } else {
        g_sent_selected = current;
    }
}

static void draw_sent_list(hb_canvas *c)
{
    fill_rect(c, 0, PANEL_TOP, COL_RIGHT, c->h - PANEL_TOP,
              HB_RGB(9, 14, 17));
    fill_rect(c, COL_RIGHT, PANEL_TOP, 73, c->h - PANEL_TOP,
              HB_RGB(8, 12, 16));
    fill_rect(c, 0, LIST_HEADER_TOP, COL_RIGHT, HEADER_H,
              HB_RGB(40, 40, 43));

    uint32_t period = slot_period_ms();
    uint32_t clock_ms = radio_clock_ms();
    uint32_t phase = clock_ms % period;
    draw_slot_progress(c, period, phase);

    uint16_t white = HB_RGB(247, 247, 247);
    uint16_t red = HB_RGB(255, 88, 88);
    uint16_t gold = HB_RGB(255, 204, 72);
    unsigned slot = (unsigned)((clock_ms / period) & 1u);
    unsigned pages = (g_sent_count + PAGE_ROWS - 1u) / PAGE_ROWS;
    if (!pages)
        pages = 1u;
    unsigned current_page = 1u + g_sent_browse_page;
    if (current_page > pages)
        current_page = pages;

    const char *title = g_lang_zh
        ? (g_ft4 ? "发送列表 FT4" : "发送列表 FT8")
        : (g_ft4 ? "TX LIST FT4" : "TX LIST FT8");
    draw_ft_list_header(c, title, current_page, pages, slot, white);

    unsigned first, show;
    sent_page_range(&first, &show);
    for (unsigned r = 0; r < show; r++) {
        int y = LIST_TOP + (int)r * ROW_H;
        const ftx_sent_row_t *row = &g_sent_rows[first + r];
        draw_ft_list_row(c, row->text, row->hz, row->db, row->flag,
                         row->slot, row->km,
                         row->kind == SENT_OUTGOING ? red : gold,
                         y, (int)r == g_sent_selected);
    }

    /* REPLY sits directly above BACK; touching a gold incoming row (or
     * selecting it with MULTI) chooses the station to answer. */
    int reply_y = LIST_HEADER_TOP;
    draw_key(c, RAIL_X, reply_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, reply_y, RAIL_W, tr("REPLY", "回应"),
                   !sent_reply_ready());
    int back_y = reply_y + KEY_H + 3;
    draw_key(c, RAIL_X, back_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, back_y, RAIL_W, tr("BACK", "返回"), 0);
    int clear_y = back_y + KEY_H + 3;
    draw_key(c, RAIL_X, clear_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, clear_y, RAIL_W,
                   tr("CLEAR", "清空"), 0);
    int menu_y = TOP + 151;
    draw_key(c, RAIL_X, menu_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, menu_y, RAIL_W, tr("MENU", "菜单"), 0);
}

static void qso_time_label(const qso_log_t *rec, char *out)
{
    if (!rec || !rec->year || !rec->month || !rec->day) {
        strcpy(out, "--/-- --.--");
        return;
    }
    out[0] = (char)('0' + (rec->month / 10u) % 10u);
    out[1] = (char)('0' + rec->month % 10u);
    out[2] = '-';
    out[3] = (char)('0' + (rec->day / 10u) % 10u);
    out[4] = (char)('0' + rec->day % 10u);
    out[5] = ' ';
    out[6] = (char)('0' + (rec->hour / 10u) % 10u);
    out[7] = (char)('0' + rec->hour % 10u);
    out[8] = '.';
    out[9] = (char)('0' + (rec->minute / 10u) % 10u);
    out[10] = (char)('0' + rec->minute % 10u);
    out[11] = 0;
}

static void qso_report_label(int db, char *out)
{
    if (db <= -100) {
        strcpy(out, "---");
        return;
    }
    out[0] = db < 0 ? '-' : '+';
    if (db < 0)
        db = -db;
    out[1] = (char)('0' + (db / 10) % 10);
    out[2] = (char)('0' + db % 10);
    out[3] = 0;
}

static void draw_qso_log(hb_canvas *c)
{
    fill_rect(c, 0, PANEL_TOP, COL_RIGHT, c->h - PANEL_TOP,
              HB_RGB(9, 14, 17));
    fill_rect(c, COL_RIGHT, PANEL_TOP, 73, c->h - PANEL_TOP,
              HB_RGB(8, 12, 16));
    fill_rect(c, 0, LIST_HEADER_TOP, COL_RIGHT, HEADER_H,
              HB_RGB(40, 40, 43));

    uint16_t white = HB_RGB(247, 247, 247);
    uint16_t muted = gray565(138);
    unsigned pages = (g_qso_count + PAGE_ROWS - 1u) / PAGE_ROWS;
    if (!pages)
        pages = 1u;
    unsigned current_page = 1u + g_qso_browse_page;
    if (current_page > pages)
        current_page = pages;

    const char *title = tr("QSO LOG", "通联日志");
    draw_utf8_text(c, 4, LIST_HEADER_TOP + 2, title, white, 110);
    int hx = 4 + (int)utf8_text_width(title) + 5;
    draw_digits(c, hx, LIST_HEADER_TOP + 2, (int)current_page, white);
    hx += digits_pixel_width(current_page);
    draw_tile(c, hx, LIST_HEADER_TOP + 2, '/', white);
    hx += RX_WIDTH[tile_index('/')] + 1;
    draw_digits(c, hx, LIST_HEADER_TOP + 2, (int)pages, white);

    draw_utf8_text(c, 112, LIST_HEADER_TOP + 2,
                   tr("CALL", "呼号"), white, 162);
    draw_utf8_text(c, 164, LIST_HEADER_TOP + 2,
                   tr("GRID", "网格"), white, 208);
    draw_utf8_text(c, 210, LIST_HEADER_TOP + 2,
                   tr("RPT", "报告"), white, 266);
    draw_utf8_text(c, 268, LIST_HEADER_TOP + 2,
                   tr("KHZ", "频率"), white, 326);
    draw_utf8_text(c, 328, LIST_HEADER_TOP + 2,
                   tr("Km", "距离"), white, 368);
    draw_utf8_text(c, 370, LIST_HEADER_TOP + 2,
                   tr("MODE", "模式"), white, COL_RIGHT - 2);

    unsigned first, show;
    qso_page_range(&first, &show);
    if (!g_qso_count) {
        draw_utf8_text(c, 20, LIST_TOP + 8,
                       tr("NO QSO LOG", "暂无通联记录"), muted,
                       COL_RIGHT - 4);
    }
    for (unsigned r = 0; r < show; r++) {
        int y = LIST_TOP + (int)r * ROW_H;
        int index = (int)g_qso_count - 1 - (int)(first + r);
        if (index < 0 || index >= (int)g_qso_count)
            continue;
        const qso_log_t *rec = &g_qso_logs[index];
        if ((int)r == g_qso_selected)
            fill_rect(c, 0, y, COL_RIGHT, ROW_H - 1, HB_RGB(32, 78, 58));

        char time_buf[16];
        qso_time_label(rec, time_buf);
        draw_tile_text(c, 4, y + 1, time_buf, white, 87);

        int ci = country_by_prefix(rec->dx_call);
        if (ci >= 0)
            draw_flag(c, 88, y + 2, ftx_country_flag[ci]);

        draw_tile_text(c, 112, y + 1, rec->dx_call, white, 162);
        draw_tile_text(c, 164, y + 1,
                       rec->dx_grid[0] ? rec->dx_grid : "----",
                       white, 208);

        char sdb[4], rdb[4], rpt[10];
        qso_report_label(rec->sent_db, sdb);
        qso_report_label(rec->rcvd_db, rdb);
        int p = 0;
        for (const char *q = sdb; *q; q++)
            rpt[p++] = *q;
        rpt[p++] = '/';
        for (const char *q = rdb; *q; q++)
            rpt[p++] = *q;
        rpt[p] = 0;
        draw_tile_text(c, 210, y + 1, rpt, white, 266);

        if (rec->freq_hz) {
            unsigned khz = (rec->freq_hz + 500u) / 1000u;
            draw_digits(c, 268, y + 1, (int)khz, white);
        } else {
            draw_tile_text(c, 268, y + 1, "-----", white, 326);
        }
        if (rec->km != KM_UNKNOWN)
            draw_digits(c, 328, y + 1, (int)rec->km, white);
        else
            draw_tile_text(c, 328, y + 1, "----", white, 368);
        draw_tile_text(c, 370, y + 1, rec->ft4 ? "FT4" : "FT8", white,
                       COL_RIGHT - 1);
    }

    int back_y = LIST_HEADER_TOP;
    draw_key(c, RAIL_X, back_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, back_y, RAIL_W, tr("BACK", "返回"), 0);
    int menu_y = TOP + 151;
    draw_key(c, RAIL_X, menu_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, menu_y, RAIL_W, tr("MENU", "菜单"), 0);
}

/* ---- FT8/FT4 transmit draft, scheduling and safety ----------------------- */

static int selected_row_index(void)
{
    unsigned visible[MAX_ROWS];
    unsigned n = list_collect_visible(visible);
    unsigned first, count;
    list_page_range(n, &first, &count);
    if (g_selected < 0 || (unsigned)g_selected >= count)
        return -1;
    return (int)visible[first + (unsigned)g_selected];
}

static int token_take(const char *s, char *out, size_t cap, const char **rest)
{
    while (*s == ' ')
        s++;
    size_t n = 0;
    while (*s && *s != ' ') {
        if (n + 1 < cap)
            out[n++] = *s;
        s++;
    }
    out[n] = 0;
    while (*s == ' ')
        s++;
    if (rest)
        *rest = s;
    return n != 0;
}

/* Find the station to address from a decoded/logged message.  Decoded rows
 * carry flag = offset of the transmitting station's callsign + 1.  Outgoing
 * sent rows point flag at our own callsign, so fall back to the first valid
 * callsign token that is not ours. */
static int row_other_call(const char *text, uint8_t flag, char *call,
                          size_t cap, char *extra, size_t extra_cap)
{
    if (!text || !text[0] || !call || cap < 2)
        return 0;
    call[0] = 0;
    if (extra && extra_cap)
        extra[0] = 0;

    if (flag) {
        const char *p = text + flag - 1u;
        char cand[12];
        const char *rest = 0;
        if (token_take(p, cand, sizeof(cand), &rest)) {
            if (!call_valid(cand))
                return 0;       /* unresolved sender hash: do not guess */
            if (strcmp(cand, g_my_call)) {
                size_t n = strlen(cand);
                if (n >= cap)
                    n = cap - 1u;
                memcpy(call, cand, n);
                call[n] = 0;
                if (extra && extra_cap)
                    token_take(rest, extra, extra_cap, 0);
                return 1;
            }
        }
    }

    const char *p = text;
    char cand[12];
    const char *rest = 0;
    while (token_take(p, cand, sizeof(cand), &rest)) {
        if (call_valid(cand) && strcmp(cand, g_my_call)) {
            size_t n = strlen(cand);
            if (n >= cap)
                n = cap - 1u;
            memcpy(call, cand, n);
            call[n] = 0;
            if (extra && extra_cap)
                token_take(rest, extra, extra_cap, 0);
            return 1;
        }
        p = rest;
    }
    return 0;
}

static int text_has_call(const char *text, const char *call)
{
    char tok[12];
    const char *p = text;
    const char *rest = 0;
    while (token_take(p, tok, sizeof(tok), &rest)) {
        if (!strcmp(tok, call))
            return 1;
        p = rest;
    }
    return 0;
}

/* Distance to a heard station: first try the message itself, then its
 * recent decoded rows, then the active QSO's recorded grid. */
static uint16_t row_partner_km(const char *text, const char *partner)
{
    uint16_t km = text ? row_distance(text) : KM_UNKNOWN;
    if (km != KM_UNKNOWN || !partner || !partner[0])
        return km;
    for (unsigned i = 0; i < g_row_count; i++) {
        if (!text_has_call(g_rows[i].text, partner))
            continue;
        km = row_distance(g_rows[i].text);
        if (km != KM_UNKNOWN)
            return km;
    }
    if (g_qso_dx_grid[0] && g_home_grid[0]) {
        float lat1, lon1, lat2, lon2;
        if (grid_center(g_home_grid, &lat1, &lon1) &&
            grid_center(g_qso_dx_grid, &lat2, &lon2)) {
            int d = haversine_km(lat1, lon1, lat2, lon2);
            if (d >= 0)
                return d >= (int)KM_UNKNOWN ? (uint16_t)(KM_UNKNOWN - 1)
                                            : (uint16_t)d;
        }
    }
    return KM_UNKNOWN;
}

static uint8_t callsign_flag_offset(const char *text, const char *call)
{
    if (!text || !call || !call[0])
        return 0;
    size_t want = strlen(call);
    for (const char *p = text; *p;) {
        while (*p == ' ')
            p++;
        const char *start = p;
        while (*p && *p != ' ')
            p++;
        if ((size_t)(p - start) == want && !strncmp(start, call, want))
            return (uint8_t)((start - text) + 1);
    }
    return 0;
}

static int report_valid(const char *s)
{
    return (s[0] == '+' || s[0] == '-') &&
           s[1] >= '0' && s[1] <= '9' &&
           s[2] >= '0' && s[2] <= '9' &&
           (s[3] == 0 || s[3] == ' ');
}

static void format_report(char *out, int r, int with_r)
{
    char *p = out;
    int neg = r < 0;
    if (neg)
        r = -r;
    if (with_r)
        *p++ = 'R';
    *p++ = neg ? '-' : '+';
    *p++ = (char)('0' + (r / 10) % 10);
    *p++ = (char)('0' + r % 10);
    *p = 0;
}

static int tx_make_message(ftx_message_t *msg_out, char *text_out, size_t text_cap)
{
    char to[12] = {0};
    char extra[20] = {0};

    if (!call_valid(g_my_call)) {
        g_tx_status = TX_MSG_SET_CALL;
        return 0;
    }
    if (g_tx_kind == TX_KIND_CQ) {
        if (!grid_valid(g_home_grid) || !g_home_grid[0]) {
            g_tx_status = TX_MSG_SET_GRID;
            return 0;
        }
        strcpy(to, "CQ");
        memcpy(extra, g_home_grid, 4);
        extra[4] = 0;
    } else {
        if (!call_valid(g_tx_partner)) {
            g_tx_status = TX_MSG_BAD_ROW;
            return 0;
        }
        strcpy(to, g_tx_partner);
        switch (g_tx_kind) {
        case TX_KIND_GRID:
            if (!grid_valid(g_home_grid) || !g_home_grid[0]) {
                g_tx_status = TX_MSG_SET_GRID;
                return 0;
            }
            memcpy(extra, g_home_grid, 4);
            extra[4] = 0;
            break;
        case TX_KIND_REPORT:
            format_report(extra, g_tx_report, 0);
            break;
        case TX_KIND_RREPORT:
            format_report(extra, g_tx_report, 1);
            break;
        case TX_KIND_RR73:
            strcpy(extra, "RR73");
            break;
        case TX_KIND_73:
            strcpy(extra, "73");
            break;
        default:
            g_tx_status = TX_MSG_BAD_MSG;
            return 0;
        }
    }

    ftx_message_t msg;
    if (ftx_message_encode_std(&msg, &g_hash_if, to, g_my_call, extra) !=
        FTX_MESSAGE_RC_OK) {
        g_tx_status = TX_MSG_BAD_MSG;
        return 0;
    }

    char check[FTX_MAX_MESSAGE_LENGTH];
    ftx_message_offsets_t fields;
    if (ftx_message_decode(&msg, &g_hash_if, check, &fields) !=
            FTX_MESSAGE_RC_OK || !check[0]) {
        g_tx_status = TX_MSG_BAD_MSG;
        return 0;
    }

    char built[FTX_MAX_MESSAGE_LENGTH];
    size_t n = 0;
    const char *parts[3] = {to, g_my_call, extra};
    for (int i = 0; i < 3; i++) {
        if (!parts[i][0])
            continue;
        if (n && n + 1 < sizeof(built))
            built[n++] = ' ';
        for (const char *p = parts[i]; *p && n + 1 < sizeof(built); p++)
            built[n++] = *p;
    }
    built[n] = 0;
    if (n == 0 || n >= text_cap) {
        g_tx_status = TX_MSG_BAD_MSG;
        return 0;
    }
    strcpy(text_out, built);
    if (msg_out)
        *msg_out = msg;
    return 1;
}

static void tx_refresh_draft(void)
{
    g_tx_msg[0] = 0;
    if (tx_make_message(0, g_tx_msg, sizeof(g_tx_msg)))
        g_tx_status = TX_MSG_NONE;
}

static void tx_prepare_cq(void)
{
    if (!call_valid(g_my_call)) {
        strcpy(g_call_edit, g_my_call);
        g_edit_parent = PAGE_LIST;
        g_tx_status = TX_MSG_SET_CALL;
        g_page = PAGE_CALL;
        g_notice_until = hb_millis() + 2500u;
        return;
    }
    if (!grid_valid(g_home_grid) || !g_home_grid[0]) {
        strcpy(g_grid_edit, g_home_grid);
        g_edit_parent = PAGE_LIST;
        g_tx_status = TX_MSG_SET_GRID;
        g_page = PAGE_GRID;
        g_notice_until = hb_millis() + 2500u;
        return;
    }
    g_tx_kind = TX_KIND_CQ;
    g_tx_partner[0] = 0;
    g_tx_partner_km = KM_UNKNOWN;
    g_tx_source[0] = 0;
    g_tx_selected_row = -1;
    g_tx_parity = g_tx_pref_parity;
    g_tx_tone = g_tx_hz;
    g_tx_status = TX_MSG_NONE;
    tx_refresh_draft();
    g_page = PAGE_TX;
}

static int tx_prepare_from_ftx_row(const ftx_row_t *row, int open_tx)
{
    if (!row || !row->text[0]) {
        g_tx_status = TX_MSG_BAD_ROW;
        g_notice_until = hb_millis() + 2500u;
        return 0;
    }

    char who[12], extra[20];
    if (!row_other_call(row->text, row->flag, who, sizeof(who),
                        extra, sizeof(extra))) {
        g_tx_status = TX_MSG_BAD_ROW;
        g_notice_until = hb_millis() + 2500u;
        return 0;
    }

    size_t own = strlen(g_my_call);
    int to_me = own && !strncmp(row->text, g_my_call, own) &&
                row->text[own] == ' ';
    int is_cq = !strncmp(row->text, "CQ ", 3);

    if (is_cq && !to_me) {
        g_tx_kind = TX_KIND_GRID;
    } else if (to_me) {
        if (!strncmp(extra, "RR73", 4) || !strcmp(extra, "RRR"))
            g_tx_kind = TX_KIND_73;
        else if (extra[0] == 'R' && report_valid(extra + 1))
            g_tx_kind = TX_KIND_RR73;
        else if (report_valid(extra))
            g_tx_kind = TX_KIND_RREPORT;
        else if (extra[0] && grid_valid(extra))
            g_tx_kind = TX_KIND_REPORT;
        else
            g_tx_kind = TX_KIND_GRID;
    } else {
        /* A row between other stations (or one of our own logged outgoing
         * messages): call that station fresh with our grid. */
        g_tx_kind = TX_KIND_GRID;
    }

    strcpy(g_tx_partner, who);
    strcpy(g_tx_source, row->text);
    g_tx_partner_km = row_partner_km(row->text, who);
    int db = row->db;
    if (db < -50)
        db = -50;
    if (db > 49)
        db = 49;
    g_tx_report = db;
    g_tx_parity = 1 - (int)(row->slot & 1u);
    g_tx_tone = row->hz >= 200 && row->hz <= 2800 ? row->hz : g_tx_hz;
    g_tx_status = TX_MSG_NONE;
    tx_refresh_draft();
    if (open_tx) {
        g_tx_selected_row = -1;
        g_page = PAGE_TX;
    }
    return 1;
}

static int tx_prepare_from_row_ex(int index, int open_tx)
{
    if (index < 0 || index >= (int)g_row_count) {
        g_tx_status = TX_MSG_BAD_ROW;
        g_notice_until = hb_millis() + 2500u;
        return 0;
    }
    int ok = tx_prepare_from_ftx_row(&g_rows[index], open_tx);
    if (ok && open_tx)
        g_tx_selected_row = index;
    return ok;
}

static void tx_prepare_from_row(int index)
{
    (void)tx_prepare_from_row_ex(index, 1);
}

static const char *tx_status_text(void)
{
    if (g_tx_state == TX_WAIT)
        return g_tx_parity ? tr("WAIT TX B", "等待 B 时隙")
                           : tr("WAIT TX A", "等待 A 时隙");
    if (g_tx_state == TX_KEY)
        return tr("KEYING", "按键发射");
    if (g_tx_state == TX_SOUND)
        return tr("ON AIR", "正在发射");
    if (g_tx_state == TX_TAIL || g_tx_state == TX_RELEASE)
        return tr("RELEASING", "正在释放");
    switch (g_tx_status) {
    case TX_MSG_DONE: return tr("TX DONE", "发射完成");
    case TX_MSG_CANCELED: return tr("CANCELED", "已取消");
    case TX_MSG_DENIED: return tr("TX DENIED", "发射被拒绝");
    case TX_MSG_MISSED: return tr("SLOT MISSED", "错过时隙");
    case TX_MSG_SET_CALL: return tr("SET MY CALL", "请设置呼号");
    case TX_MSG_SET_GRID: return tr("SET MY GRID", "请设置网格");
    case TX_MSG_BAD_ROW: return tr("SELECT A CALL", "请选择呼号");
    case TX_MSG_BAD_MSG: return tr("BAD MESSAGE", "报文错误");
    case TX_MSG_BUSY: return tr("TX BUSY", "发射占用中");
    case TX_MSG_MODE: return tr("USE USB-D", "请切到 USB-D");
    case TX_MSG_CHANGED: return tr("TX ABORTED", "状态变化已停发");
    case TX_MSG_NO_REPLY: return tr("NO REPLY", "对方无应答");
    default: return tr("READY", "待发送");
    }
}

static void tx_finish(int status)
{
    voice_tx_stop();
    voice_tx_set_mod_gain(0);
    ftx_tx_stop();
    g_tx_key_force = 0;
    g_tx_key_release_wait = 0;
    g_tx_stop_requested = 0;
    g_tx_state = TX_IDLE;
    g_tx_status = status;
}

static void tx_request_stop(int status)
{
    if (g_tx_state == TX_IDLE) {
        g_tx_status = status;
        return;
    }
    voice_tx_abort();
    ftx_tx_stop();
    g_tx_stop_requested = 1;
    g_tx_status = status;
    if (g_tx_state == TX_WAIT) {
        tx_finish(status);
        return;
    }
    if (g_tx_state != TX_TAIL && g_tx_state != TX_RELEASE) {
        g_tx_state = TX_TAIL;
        g_tx_state_since = hb_millis();
        g_tx_tail_at = g_tx_state_since + 60u;
    }
}

static unsigned fw_selected_vfo(void)
{
    return (*(volatile uint8_t *)FW_VFO_SELECT_ADDR >> 7) & 1u;
}

static uint32_t fw_current_frequency(void)
{
    const volatile uint8_t *p =
        (const volatile uint8_t *)(FW_VFO_STATE_BASE + fw_selected_vfo() * 8u + 4u);
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- QSO metadata and SD-card log --------------------------------------- */

static char *qso_put_str(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    return p;
}

static char *qso_put_uint(char *p, uint32_t v)
{
    char tmp[12];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v && n < (int)sizeof(tmp));
    while (n)
        *p++ = tmp[--n];
    return p;
}

static char *qso_put_2(char *p, unsigned v)
{
    p[0] = (char)('0' + (v / 10u) % 10u);
    p[1] = (char)('0' + v % 10u);
    return p + 2;
}

static char *qso_put_4(char *p, unsigned v)
{
    p[0] = (char)('0' + (v / 1000u) % 10u);
    p[1] = (char)('0' + (v / 100u) % 10u);
    p[2] = (char)('0' + (v / 10u) % 10u);
    p[3] = (char)('0' + v % 10u);
    return p + 4;
}

static int qso_parse_int(const char *s)
{
    int sign = 1;
    if (*s == '-') {
        sign = -1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    int v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        s++;
    }
    return sign * v;
}

static void qso_copy_field(char *dst, size_t cap, const char *src)
{
    if (!cap)
        return;
    size_t n = 0;
    while (src && src[n] && n + 1u < cap) {
        dst[n] = src[n];
        n++;
    }
    dst[n] = 0;
}

static uint32_t qso_parse_adif_freq(const char *s)
{
    uint32_t whole = 0, frac = 0;
    int frac_digits = 0, dot = 0;
    for (const char *p = s; *p; p++) {
        if (*p == '.') {
            dot = 1;
            continue;
        }
        if (*p < '0' || *p > '9')
            continue;
        if (!dot) {
            whole = whole * 10u + (uint32_t)(*p - '0');
        } else if (frac_digits < 6) {
            frac = frac * 10u + (uint32_t)(*p - '0');
            frac_digits++;
        }
    }
    while (frac_digits < 6) {
        frac *= 10u;
        frac_digits++;
    }
    return whole * 1000000u + frac;
}

static void qso_adif_apply(qso_log_t *r, const char *name,
                           const char *val)
{
    size_t n = strlen(val);
    if (!strcmp(name, "QSO_DATE") && n >= 8) {
        int ok = 1;
        for (int i = 0; i < 8; i++)
            if (val[i] < '0' || val[i] > '9')
                ok = 0;
        if (ok) {
            r->year = (uint16_t)((val[0] - '0') * 1000 +
                                 (val[1] - '0') * 100 +
                                 (val[2] - '0') * 10 + (val[3] - '0'));
            r->month = (uint8_t)((val[4] - '0') * 10 + (val[5] - '0'));
            r->day = (uint8_t)((val[6] - '0') * 10 + (val[7] - '0'));
        }
    } else if (!strcmp(name, "TIME_ON") && n >= 4) {
        r->hour = (uint8_t)((val[0] - '0') * 10 + (val[1] - '0'));
        r->minute = (uint8_t)((val[2] - '0') * 10 + (val[3] - '0'));
        r->second = n >= 6
                        ? (uint8_t)((val[4] - '0') * 10 + (val[5] - '0'))
                        : 0;
    } else if (!strcmp(name, "MODE")) {
        r->ft4 = (uint8_t)(!strcmp(val, "FT4") ? 1 : 0);
    } else if (!strcmp(name, "FREQ")) {
        r->freq_hz = qso_parse_adif_freq(val);
    } else if (!strcmp(name, "CALL")) {
        qso_copy_field(r->dx_call, sizeof(r->dx_call), val);
    } else if (!strcmp(name, "GRIDSQUARE")) {
        qso_copy_field(r->dx_grid, sizeof(r->dx_grid), val);
    } else if (!strcmp(name, "MY_GRIDSQUARE")) {
        qso_copy_field(r->my_grid, sizeof(r->my_grid), val);
    } else if (!strcmp(name, "STATION_CALLSIGN")) {
        qso_copy_field(r->my_call, sizeof(r->my_call), val);
    } else if (!strcmp(name, "OPERATOR") && !r->my_call[0]) {
        qso_copy_field(r->my_call, sizeof(r->my_call), val);
    } else if (!strcmp(name, "RST_SENT")) {
        int v = qso_parse_int(val);
        r->sent_db = (int8_t)(v < -128 ? -128 : (v > 127 ? 127 : v));
    } else if (!strcmp(name, "RST_RCVD")) {
        int v = qso_parse_int(val);
        r->rcvd_db = (int8_t)(v < -128 ? -128 : (v > 127 ? 127 : v));
    }
}

static uint16_t qso_grid_distance(const char *my_grid, const char *dx_grid)
{
    float lat1, lon1, lat2, lon2;
    if (!grid_valid(my_grid) || !grid_valid(dx_grid) ||
        !my_grid[0] || !dx_grid[0] ||
        !grid_center(my_grid, &lat1, &lon1) ||
        !grid_center(dx_grid, &lat2, &lon2))
        return KM_UNKNOWN;
    int km = haversine_km(lat1, lon1, lat2, lon2);
    if (km < 0)
        return KM_UNKNOWN;
    return km >= (int)KM_UNKNOWN ? (uint16_t)(KM_UNKNOWN - 1) : (uint16_t)km;
}

static void qso_meta_reset(void)
{
    g_qso_meta_active = 0;
    g_qso_dx_grid[0] = 0;
    g_qso_sent_db = -128;
    g_qso_rcvd_db = -128;
    memset(g_qso_start_rtc, 0, sizeof(g_qso_start_rtc));
    g_qso_freq_hz = 0;
}

static void qso_meta_note_incoming(const char *extra)
{
    if (!g_qso_meta_active || !extra || !extra[0])
        return;
    if (extra[0] == 'R' && report_valid(extra + 1)) {
        g_qso_rcvd_db = qso_parse_int(extra + 1);
        return;
    }
    if (!strncmp(extra, "RR73", 4) || !strcmp(extra, "RRR"))
        return;
    if (report_valid(extra)) {
        g_qso_rcvd_db = qso_parse_int(extra);
        return;
    }
    if (!g_qso_dx_grid[0] && grid_valid(extra) && extra[0]) {
        qso_copy_field(g_qso_dx_grid, sizeof(g_qso_dx_grid), extra);
        uint16_t km = qso_grid_distance(g_home_grid, g_qso_dx_grid);
        if (km != KM_UNKNOWN)
            g_tx_partner_km = km;
    }
}

static void qso_meta_begin(const char *partner, const char *source)
{
    qso_meta_reset();
    if (!call_valid(partner))
        return;
    g_qso_meta_active = 1;
    fw_rtc_snapshot(g_qso_start_rtc);
    g_qso_freq_hz = fw_current_frequency();
    if (!g_qso_freq_hz)
        g_qso_freq_hz = g_tx_freq;
    if (!source || !source[0])
        return;
    uint8_t flag = callsign_flag_offset(source, partner);
    if (!flag)
        return;
    const char *sender = source + flag - 1u;
    char who[12], extra[20];
    const char *rest = 0;
    if (token_take(sender, who, sizeof(who), &rest) &&
        token_take(rest, extra, sizeof(extra), 0))
        qso_meta_note_incoming(extra);
}

static void qso_meta_note_sent(int kind, int report)
{
    if (!g_qso_meta_active)
        return;
    if (!g_qso_freq_hz && g_tx_freq)
        g_qso_freq_hz = g_tx_freq;
    if (kind == TX_KIND_REPORT || kind == TX_KIND_RREPORT) {
        if (report < -128)
            report = -128;
        if (report > 127)
            report = 127;
        g_qso_sent_db = report;
    }
}

static void qso_log_add_memory(const qso_log_t *rec)
{
    if (g_qso_count >= QSO_LOG_MAX) {
        memmove(&g_qso_logs[0], &g_qso_logs[1],
                (QSO_LOG_MAX - 1u) * sizeof(g_qso_logs[0]));
        g_qso_count = QSO_LOG_MAX - 1u;
    }
    g_qso_logs[g_qso_count++] = *rec;
    g_qso_browse_page = 0;
    g_qso_selected = -1;
}

static void qso_log_set_path_for(const char *call, uint16_t year,
                                 uint8_t month, uint8_t day)
{
    char *p = g_qso_log_path;
    p = qso_put_str(p, QSO_LOG_DIR);
    p = qso_put_str(p, call && call[0] ? call : "UNKNOWN");
    p = qso_put_4(p, year);
    p = qso_put_2(p, month);
    p = qso_put_2(p, day);
    p = qso_put_str(p, ".adi");
    *p = 0;
}

static void qso_log_set_path_for_record(const qso_log_t *rec)
{
    qso_log_set_path_for(rec->my_call, rec->year, rec->month, rec->day);
}

static void qso_log_set_today_path(void)
{
    uint8_t t[7];
    fw_rtc_snapshot(t);
    uint16_t year = (t[1] >= 1 && t[1] <= 12) ? (uint16_t)(2000u + t[0]) : 0;
    qso_log_set_path_for(g_my_call, year, t[1], t[2]);
}

static void qso_log_read_file(const char *path, uint32_t *size_out)
{
    int handle = -1;
    int rc = fw_file_open(path, FW_FILE_OPEN_READ, &handle,
                          g_qso_open_scratch);
    if (fw_rpc_wait(rc, FW_RPC_ERR_SELECT) != 0)
        return;
    uint32_t total = 0;
    qso_log_t rec;
    memset(&rec, 0, sizeof(rec));
    char tag[32], name[24], fname[24], value[32];
    int tag_len = 0, in_tag = 0;
    int need = 0, got = 0, vlen = 0;
    for (;;) {
        int32_t actual = 0;
        int post = fw_file_read(handle, g_qso_io_buf, sizeof(g_qso_io_buf),
                                &actual);
        if (fw_rpc_wait(post, FW_RPC_ERR_SELECT) != 0 || actual <= 0)
            break;
        total += (uint32_t)actual;
        for (int32_t i = 0; i < actual; i++) {
            char ch = g_qso_io_buf[i];
            if (need > 0) {
                if (vlen < (int)sizeof(value) - 1)
                    value[vlen++] = ch;
                got++;
                if (got >= need) {
                    value[vlen] = 0;
                    qso_adif_apply(&rec, fname, value);
                    need = got = vlen = 0;
                }
                continue;
            }
            if (in_tag) {
                if (ch != '>') {
                    if (tag_len < (int)sizeof(tag) - 1)
                        tag[tag_len++] = ch;
                    continue;
                }
                tag[tag_len] = 0;
                in_tag = 0;
                tag_len = 0;
                int nl = 0, flen = 0, have_len = 0, i2 = 0;
                while (tag[i2] && tag[i2] != ':' &&
                       nl < (int)sizeof(name) - 1)
                    name[nl++] = tag[i2++];
                name[nl] = 0;
                if (tag[i2] == ':') {
                    i2++;
                    while (tag[i2] >= '0' && tag[i2] <= '9') {
                        flen = flen * 10 + (tag[i2] - '0');
                        have_len = 1;
                        i2++;
                    }
                }
                if (!strcmp(name, "EOR")) {
                    if (rec.dx_call[0]) {
                        rec.km = qso_grid_distance(rec.my_grid, rec.dx_grid);
                        qso_log_add_memory(&rec);
                    }
                    memset(&rec, 0, sizeof(rec));
                } else if (!strcmp(name, "EOH")) {
                    memset(&rec, 0, sizeof(rec));
                } else if (have_len) {
                    qso_copy_field(fname, sizeof(fname), name);
                    need = flen;
                    got = 0;
                    vlen = 0;
                }
                continue;
            }
            if (ch == '<') {
                in_tag = 1;
                tag_len = 0;
            }
        }
        if ((uint32_t)actual < sizeof(g_qso_io_buf))
            break;
    }
    fw_rpc_wait(fw_file_close(handle, 0), FW_RPC_ERR_SELECT);
    if (size_out)
        *size_out = total;
}

static int qso_log_name_matches(const char *name)
{
    if (!name)
        return 0;
    int n = (int)strlen(name);
    if (n < 15 || n > 18)
        return 0;
    const char *ext = name + n - 4;
    if (ext[0] != '.' ||
        (ext[1] != 'a' && ext[1] != 'A') ||
        (ext[2] != 'd' && ext[2] != 'D') ||
        (ext[3] != 'i' && ext[3] != 'I'))
        return 0;
    for (int i = n - 12; i < n - 4; i++)
        if (name[i] < '0' || name[i] > '9')
            return 0;
    return 1;
}

static int qso_log_older(const qso_log_t *a, const qso_log_t *b)
{
    if (a->year != b->year)
        return a->year < b->year;
    if (a->month != b->month)
        return a->month < b->month;
    if (a->day != b->day)
        return a->day < b->day;
    if (a->hour != b->hour)
        return a->hour < b->hour;
    if (a->minute != b->minute)
        return a->minute < b->minute;
    return a->second < b->second;
}

static void qso_log_sort(void)
{
    for (unsigned i = 1; i < g_qso_count; i++) {
        qso_log_t key = g_qso_logs[i];
        int j = (int)i - 1;
        while (j >= 0 && qso_log_older(&key, &g_qso_logs[j])) {
            g_qso_logs[j + 1] = g_qso_logs[j];
            j--;
        }
        g_qso_logs[j + 1] = key;
    }
}

static void qso_log_ensure_loaded(void)
{
    if (!g_qso_log_path[0])
        qso_log_set_today_path();
    if (g_qso_log_loaded)
        return;
    g_qso_log_loaded = 1;
    qso_copy_field(g_qso_loaded_path, sizeof(g_qso_loaded_path),
                   g_qso_log_path);
    g_qso_count = 0;
    g_qso_file_size = 0;
    g_qso_browse_page = 0;
    g_qso_selected = -1;

    int dir = -1;
    int drc = fw_dir_open("C:\\homebrew", &dir, g_qso_open_scratch);
    if (fw_rpc_wait(drc, FW_RPC_ERR_SELECT) != 0)
        return;
    struct fw_dirent de;
    memset(&de, 0, sizeof(de));
    char dname[64];
    char lfn[64];
    lfn[0] = 0;
    int have_lfn = 0;
    de.next_pos = 0;
    for (int guard = 0; guard < 512; guard++) {
        de.pos = de.next_pos;
        de.name = dname;
        de.name_len = sizeof(dname);
        dname[0] = 0;
        if (fw_rpc_wait(fw_dir_read(dir, &de), FW_RPC_ERR_SELECT) != 0)
            break;
        dname[sizeof(dname) - 1] = 0;
        if (de.kind == 3) {
            qso_copy_field(lfn, sizeof(lfn), dname);
            have_lfn = 1;
            continue;
        }
        if (de.kind == FW_DIRENT_FILE) {
            const char *fn = have_lfn && lfn[0] ? lfn : dname;
            have_lfn = 0;
            if (!qso_log_name_matches(fn))
                continue;
            char full[96];
            char *p = full;
            p = qso_put_str(p, QSO_LOG_DIR);
            p = qso_put_str(p, fn);
            *p = 0;
            uint32_t size = 0;
            qso_log_read_file(full, &size);
            if (!strcmp(full, g_qso_log_path))
                g_qso_file_size = size;
        } else {
            have_lfn = 0;
        }
    }
    fw_rpc_wait(fw_dir_close(dir), FW_RPC_ERR_SELECT);
    qso_log_sort();
    g_qso_browse_page = 0;
    g_qso_selected = -1;
}

static char *qso_adif_field(char *p, const char *tag, const char *val)
{
    *p++ = '<';
    p = qso_put_str(p, tag);
    *p++ = ':';
    p = qso_put_uint(p, (uint32_t)strlen(val));
    *p++ = '>';
    p = qso_put_str(p, val);
    *p++ = '\r';
    *p++ = '\n';
    return p;
}

static const char QSO_ADIF_HEADER[] =
    "ADIF export from IC-7300 FT8/FT4\r\n"
    "<ADIF_VER:5>3.1.0\r\n"
    "<PROGRAMID:8>IC7300FT\r\n"
    "<PROGRAMVERSION:4>1.00\r\n"
    "<EOH>\r\n";

static uint32_t qso_log_format_adif(char *out, const qso_log_t *rec)
{
    char *p = out;
    char date[9], tim[7], freq[20], report[8];
    qso_put_4(date, rec->year);
    qso_put_2(date + 4, rec->month);
    qso_put_2(date + 6, rec->day);
    date[8] = 0;
    qso_put_2(tim, rec->hour);
    qso_put_2(tim + 2, rec->minute);
    qso_put_2(tim + 4, rec->second);
    tim[6] = 0;

    p = qso_adif_field(p, "QSO_DATE", date);
    p = qso_adif_field(p, "TIME_ON", tim);
    p = qso_adif_field(p, "MODE", rec->ft4 ? "FT4" : "FT8");
    if (rec->freq_hz) {
        char *fp = freq;
        fp = qso_put_uint(fp, rec->freq_hz / 1000000u);
        *fp++ = '.';
        uint32_t frac = rec->freq_hz % 1000000u;
        uint32_t div = 100000u;
        for (int i = 0; i < 6; i++) {
            *fp++ = (char)('0' + (frac / div) % 10u);
            if (div > 1)
                div /= 10u;
        }
        *fp = 0;
        p = qso_adif_field(p, "FREQ", freq);
    }
    if (rec->dx_call[0])
        p = qso_adif_field(p, "CALL", rec->dx_call);
    if (rec->dx_grid[0])
        p = qso_adif_field(p, "GRIDSQUARE", rec->dx_grid);
    if (rec->my_grid[0])
        p = qso_adif_field(p, "MY_GRIDSQUARE", rec->my_grid);
    if (rec->my_call[0]) {
        p = qso_adif_field(p, "STATION_CALLSIGN", rec->my_call);
        p = qso_adif_field(p, "OPERATOR", rec->my_call);
    }
    if (rec->sent_db > -100) {
        qso_report_label(rec->sent_db, report);
        p = qso_adif_field(p, "RST_SENT", report);
    }
    if (rec->rcvd_db > -100) {
        qso_report_label(rec->rcvd_db, report);
        p = qso_adif_field(p, "RST_RCVD", report);
    }
    p = qso_put_str(p, "<EOR>\r\n");
    *p = 0;
    return (uint32_t)(p - out);
}

/* Open create/read-write, explicitly seek to the known EOF from the loader,
 * append one ADIF record, and close.  Earlier records are never rewritten. */
static int qso_log_append_sd(const char *line, uint32_t len)
{
    int handle = -1;
    int rc = fw_file_open(g_qso_log_path, FW_FILE_OPEN_RW_CREATE, &handle,
                          g_qso_open_scratch);
    int ow = fw_rpc_wait(rc, FW_RPC_ERR_SELECT);
    if (ow != 0)
        return 0;
    int32_t seek_actual = 0;
    int spost = fw_file_seek(handle, g_qso_file_size, 0, &seek_actual);
    int swait = fw_rpc_wait(spost, FW_RPC_ERR_SELECT);
    if (swait != 0) {
        fw_rpc_wait(fw_file_close(handle, 0), FW_RPC_ERR_SELECT);
        return 0;
    }
    int32_t actual = 0;
    int post = fw_file_write(handle, line, len, &actual);
    int wrc = fw_rpc_wait(post, FW_RPC_ERR_SELECT);
    int crc = fw_rpc_wait(fw_file_close(handle, 0), FW_RPC_ERR_SELECT);
    if (wrc == 0 && actual == (int32_t)len && crc == 0) {
        g_qso_file_size += len;
        return 1;
    }
    return 0;
}

static void qso_toast_notify(const char *call, unsigned fallback_hour,
                             unsigned fallback_minute)
{
    unsigned hour = fallback_hour;
    unsigned minute = fallback_minute;
    uint8_t now[7];
    fw_rtc_snapshot(now);
    if (now[1] >= 1 && now[1] <= 12 && now[2] >= 1 && now[2] <= 31 &&
        now[4] < 24 && now[5] < 60) {
        hour = now[4];
        minute = now[5];
    }
    qso_copy_field(g_qso_toast_call, sizeof(g_qso_toast_call),
                   call ? call : "");
    g_qso_toast_hour = hour % 24u;
    g_qso_toast_minute = minute % 60u;
    g_qso_toast_until = hb_millis() + 3000u;
}

static void qso_log_commit_current(void)
{
    if (!g_qso_meta_active || !call_valid(g_auto_target))
        return;
    qso_log_t rec;
    memset(&rec, 0, sizeof(rec));
    if (g_qso_start_rtc[1] >= 1 && g_qso_start_rtc[1] <= 12 &&
        g_qso_start_rtc[2] >= 1 && g_qso_start_rtc[2] <= 31) {
        rec.year = (uint16_t)(2000u + g_qso_start_rtc[0]);
        rec.month = g_qso_start_rtc[1];
        rec.day = g_qso_start_rtc[2];
        rec.hour = g_qso_start_rtc[4];
        rec.minute = g_qso_start_rtc[5];
        rec.second = g_qso_start_rtc[6];
    } else {
        uint8_t now[7];
        fw_rtc_snapshot(now);
        if (now[1] >= 1 && now[1] <= 12 && now[2] >= 1 && now[2] <= 31) {
            rec.year = (uint16_t)(2000u + now[0]);
            rec.month = now[1];
            rec.day = now[2];
            rec.hour = now[4];
            rec.minute = now[5];
            rec.second = now[6];
        }
    }
    rec.ft4 = (uint8_t)(g_ft4 ? 1 : 0);
    qso_copy_field(rec.my_call, sizeof(rec.my_call), g_my_call);
    qso_copy_field(rec.my_grid, sizeof(rec.my_grid), g_home_grid);
    qso_copy_field(rec.dx_call, sizeof(rec.dx_call), g_auto_target);
    qso_copy_field(rec.dx_grid, sizeof(rec.dx_grid), g_qso_dx_grid);
    rec.sent_db = (int8_t)(g_qso_sent_db < -128 ? -128 :
                           (g_qso_sent_db > 127 ? 127 : g_qso_sent_db));
    rec.rcvd_db = (int8_t)(g_qso_rcvd_db < -128 ? -128 :
                           (g_qso_rcvd_db > 127 ? 127 : g_qso_rcvd_db));
    rec.freq_hz = g_qso_freq_hz;
    rec.km = qso_grid_distance(rec.my_grid, rec.dx_grid);

    qso_log_set_path_for_record(&rec);
    if (!g_qso_log_loaded ||
        strcmp(g_qso_loaded_path, g_qso_log_path))
        g_qso_log_loaded = 0;
    qso_log_ensure_loaded();
    uint32_t rec_len = qso_log_format_adif(g_qso_line_buf, &rec);
    const char *out = g_qso_line_buf;
    uint32_t out_len = rec_len;
    if (g_qso_file_size == 0) {
        size_t hlen = strlen(QSO_ADIF_HEADER);
        memcpy(g_qso_io_buf, QSO_ADIF_HEADER, hlen);
        memcpy(g_qso_io_buf + hlen, g_qso_line_buf, rec_len);
        out = g_qso_io_buf;
        out_len = (uint32_t)hlen + rec_len;
    }
    qso_log_append_sd(out, out_len);
    qso_log_add_memory(&rec);
    qso_log_sort();
    qso_toast_notify(rec.dx_call, rec.hour, rec.minute);
}

static void qso_page_range(unsigned *first, unsigned *show)
{
    unsigned pages = (g_qso_count + PAGE_ROWS - 1u) / PAGE_ROWS;
    if (!pages) {
        g_qso_browse_page = 0;
        *first = *show = 0;
        return;
    }
    if (g_qso_browse_page >= pages)
        g_qso_browse_page = pages - 1u;
    *first = g_qso_browse_page * PAGE_ROWS;
    unsigned remaining = g_qso_count - *first;
    *show = remaining > PAGE_ROWS ? PAGE_ROWS : remaining;
}

static void qso_select_step(int direction)
{
    if (g_page != PAGE_QSO_LOG || !direction)
        return;
    unsigned pages = (g_qso_count + PAGE_ROWS - 1u) / PAGE_ROWS;
    if (!pages) {
        g_qso_browse_page = 0;
        g_qso_selected = -1;
        return;
    }
    unsigned first, show;
    qso_page_range(&first, &show);
    if (!show) {
        g_qso_selected = -1;
        return;
    }
    int current = g_qso_selected;
    if (current < 0)
        current = direction > 0 ? 0 : (int)show - 1;
    else
        current += direction;
    if (current < 0) {
        if (g_qso_browse_page) {
            g_qso_browse_page--;
            qso_page_range(&first, &show);
            g_qso_selected = show ? (int)show - 1 : -1;
        } else {
            g_qso_selected = 0;
        }
    } else if (current >= (int)show) {
        if (g_qso_browse_page + 1u < pages) {
            g_qso_browse_page++;
            g_qso_selected = 0;
        } else {
            g_qso_selected = (int)show - 1;
        }
    } else {
        g_qso_selected = current;
    }
}

static const char FT8_CFG_TEMPLATE[] =
    "# IC-7300 FT8 configuration\r\n"
    "# Leave MY_CALL empty to use the radio MY CALL.\r\n"
    "# Leave MY_GRID empty to keep it unset.\r\n"
    "# TX_SLOT=A or B; TX_TONE=200..2800\r\n"
    "# LANGUAGE=EN or ZH; CQ_FILTER=ALL or CQ\r\n"
    "# FT_MODE=FT8 or FT4; DISTANCE=ON or OFF\r\n"
    "# REPLY_FAIL_MAX=1..99; CQ_AFTER_FAIL=YES or NO\r\n"
    "MY_CALL=\r\n"
    "MY_GRID=\r\n"
    "TX_SLOT=A\r\n"
    "TX_TONE=1500\r\n"
    "LANGUAGE=EN\r\n"
    "CQ_FILTER=ALL\r\n"
    "FT_MODE=FT8\r\n"
    "DISTANCE=ON\r\n"
    "REPLY_FAIL_MAX=3\r\n"
    "CQ_AFTER_FAIL=NO\r\n";

static char *ft8_cfg_trim(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                 s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
    return s;
}

static void ft8_cfg_upper(char *s)
{
    for (; *s; s++)
        if (*s >= 'a' && *s <= 'z')
            *s = (char)(*s - 'a' + 'A');
}

static int ft8_cfg_read_file(void)
{
    int handle = -1;
    int rc = fw_file_open(FT8_CFG_PATH, FW_FILE_OPEN_READ, &handle,
                          g_qso_open_scratch);
    if (fw_rpc_wait(rc, FW_RPC_ERR_SELECT) != 0)
        return -1;
    size_t total = 0;
    while (total < sizeof(g_ft8_cfg_buf) - 1) {
        int32_t actual = 0;
        uint32_t want = (uint32_t)(sizeof(g_ft8_cfg_buf) - 1 - total);
        int post = fw_file_read(handle, g_ft8_cfg_buf + total, want, &actual);
        if (fw_rpc_wait(post, FW_RPC_ERR_SELECT) != 0 || actual <= 0)
            break;
        total += (size_t)actual;
        if ((uint32_t)actual < want)
            break;
    }
    fw_rpc_wait(fw_file_close(handle, 0), FW_RPC_ERR_SELECT);
    g_ft8_cfg_buf[total] = 0;
    return (int)total;
}

static void ft8_cfg_create_template(void)
{
    int handle = -1;
    int rc = fw_file_open(FT8_CFG_PATH, FW_FILE_OPEN_RW_CREATE, &handle,
                          g_qso_open_scratch);
    if (fw_rpc_wait(rc, FW_RPC_ERR_SELECT) != 0)
        return;
    int32_t actual = 0;
    int spost = fw_file_seek(handle, 0, 0, &actual);
    if (fw_rpc_wait(spost, FW_RPC_ERR_SELECT) == 0) {
        uint32_t len = (uint32_t)strlen(FT8_CFG_TEMPLATE);
        int post = fw_file_write(handle, FT8_CFG_TEMPLATE, len, &actual);
        fw_rpc_wait(post, FW_RPC_ERR_SELECT);
    }
    fw_rpc_wait(fw_file_close(handle, 0), FW_RPC_ERR_SELECT);
}

static int ft8_cfg_contains(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    if (!n)
        return 1;
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && hay[i] == needle[i])
            i++;
        if (i == n)
            return 1;
    }
    return 0;
}

static void ft8_config_load(void)
{
    int bytes = ft8_cfg_read_file();
    if (bytes <= 0) {
        ft8_cfg_create_template();
        return;
    }

    int mode_request = -1;
    char *line = g_ft8_cfg_buf;
    while (*line) {
        char *next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        else
            next = line + strlen(line);
        char *s = ft8_cfg_trim(line);
        if (*s && *s != '#' && *s != ';') {
            char *eq = strchr(s, '=');
            if (eq) {
                *eq++ = 0;
                char *key = ft8_cfg_trim(s);
                char *val = ft8_cfg_trim(eq);
                for (char *p = val; *p; p++) {
                    if ((*p == '#' || *p == ';') &&
                        (p == val || p[-1] == ' ' || p[-1] == '\t')) {
                        *p = 0;
                        break;
                    }
                }
                val = ft8_cfg_trim(val);
                ft8_cfg_upper(key);
                char vu[64];
                qso_copy_field(vu, sizeof(vu), val);
                ft8_cfg_upper(vu);

                if (!strcmp(key, "MY_CALL")) {
                    if (vu[0] && call_valid(vu))
                        qso_copy_field(g_my_call, sizeof(g_my_call), vu);
                } else if (!strcmp(key, "MY_GRID")) {
                    if (vu[0] && grid_valid(vu))
                        qso_copy_field(g_home_grid, sizeof(g_home_grid), vu);
                } else if (!strcmp(key, "TX_SLOT")) {
                    if (vu[0] == 'A' || vu[0] == 'B')
                        g_tx_pref_parity = vu[0] == 'B';
                } else if (!strcmp(key, "TX_TONE")) {
                    int hz = qso_parse_int(val);
                    if (hz >= 200 && hz <= 2800)
                        g_tx_hz = (unsigned)hz;
                } else if (!strcmp(key, "LANGUAGE")) {
                    if (ft8_cfg_contains(vu, "ZH") ||
                        ft8_cfg_contains(vu, "CN") ||
                        ft8_cfg_contains(vu, "CHINESE") ||
                        ft8_cfg_contains(val, "中文"))
                        g_lang_zh = 1;
                    else if (ft8_cfg_contains(vu, "EN") ||
                             ft8_cfg_contains(val, "英文"))
                        g_lang_zh = 0;
                } else if (!strcmp(key, "CQ_FILTER")) {
                    if (ft8_cfg_contains(vu, "CQ") ||
                        ft8_cfg_contains(val, "仅"))
                        g_cq_only = 1;
                    else if (!strcmp(vu, "ALL") ||
                             ft8_cfg_contains(val, "全部"))
                        g_cq_only = 0;
                } else if (!strcmp(key, "FT_MODE")) {
                    if (ft8_cfg_contains(vu, "FT4"))
                        mode_request = 1;
                    else if (ft8_cfg_contains(vu, "FT8"))
                        mode_request = 0;
                } else if (!strcmp(key, "DISTANCE")) {
                    if (!strcmp(vu, "ON") || !strcmp(vu, "1") ||
                        !strcmp(vu, "TRUE") || !strcmp(vu, "YES") ||
                        ft8_cfg_contains(val, "开"))
                        g_show_distance = 1;
                    else if (!strcmp(vu, "OFF") || !strcmp(vu, "0") ||
                             !strcmp(vu, "FALSE") || !strcmp(vu, "NO") ||
                             ft8_cfg_contains(val, "关"))
                        g_show_distance = 0;
                } else if (!strcmp(key, "REPLY_FAIL_MAX")) {
                    int n = qso_parse_int(val);
                    if (n >= 1 && n <= REPLY_FAIL_MAX_LIMIT)
                        g_reply_fail_max = n;
                } else if (!strcmp(key, "CQ_AFTER_FAIL")) {
                    if (!strcmp(vu, "YES") || !strcmp(vu, "ON") ||
                        !strcmp(vu, "1") || !strcmp(vu, "TRUE") ||
                        ft8_cfg_contains(val, "是") ||
                        ft8_cfg_contains(val, "开"))
                        g_cq_after_fail = 1;
                    else if (!strcmp(vu, "NO") || !strcmp(vu, "OFF") ||
                             !strcmp(vu, "0") || !strcmp(vu, "FALSE") ||
                             ft8_cfg_contains(val, "否") ||
                             ft8_cfg_contains(val, "关"))
                        g_cq_after_fail = 0;
                }
            }
        }
        line = next;
    }
    if (mode_request >= 0 && mode_request != g_ft4)
        ft8_set_protocol(mode_request);
    recompute_distances();
}

/* 1.43 keeps the selected VFO's mode selector at state+8 and the DATA
 * modifier at state+9.  Probed in QEMU: LSB=01, USB=11, CW=21, RTTY=41,
 * AM=61, FM=70; the low bit of +9 is the DATA flag (USB -> USB-D etc.). */
static int fw_current_usb_data(void)
{
    const volatile uint8_t *s =
        (const volatile uint8_t *)(FW_VFO_STATE_BASE + 8u + fw_selected_vfo() * 8u);
    return (s[0] & 0xf0u) == 0x10u && (s[1] & 1u) != 0;
}

static int tx_radio_changed(void)
{
    return !fw_current_usb_data() ||
           fw_selected_vfo() != g_tx_vfo ||
           fw_current_frequency() != g_tx_freq;
}

static void voice_tx_set_mod_gain(int enabled)
{
    volatile uint32_t *slot =
        (volatile uint32_t *)(FW_DSP_PARAM_TABLE + FW_DSP_TX_MOD_SLOT * 4u);

    if (enabled) {
        if (g_voice_tx_mod)
            return;
        g_voice_tx_status_source_saved = *FW_TX_STATUS_SOURCE;
        g_voice_tx_status_saved = *FW_TX_STATUS_WORD;
        g_voice_tx_mod_saved = *slot;
        g_voice_tx_level_saved = *FW_VOICE_TX_MOD_LEVEL;
        g_voice_tx_source_saved = *FW_DSP_TX_SOURCE_MOD;
        *FW_VOICE_TX_MOD_LEVEL = FW_VOICE_TX_MOD_VALUE;
        *FW_DSP_TX_SOURCE_MOD = FW_VOICE_TX_MOD_VALUE;
        *FW_TX_STATUS_SOURCE =
            (uint16_t)(g_voice_tx_status_source_saved | FW_TX_STATUS_VOICE_TX);
        *FW_TX_STATUS_WORD =
            (uint16_t)(g_voice_tx_status_saved | FW_TX_STATUS_VOICE_TX);
        *slot = FW_DSP_TX_MOD_GAIN_CMD;
        g_voice_tx_mod = 1;
    } else {
        if (!g_voice_tx_mod)
            return;
        *FW_TX_STATUS_SOURCE = g_voice_tx_status_source_saved;
        *FW_TX_STATUS_WORD =
            g_voice_tx_status_saved;
        *FW_VOICE_TX_MOD_LEVEL = g_voice_tx_level_saved;
        *FW_DSP_TX_SOURCE_MOD = g_voice_tx_source_saved;
        *slot = g_voice_tx_mod_saved;
        g_voice_tx_mod = 0;
    }
    FW_FN(FW_DSP_PARAM_SYNC_FN, void, (void))();
}

static void voice_tx_clear_rings(void)
{
    __asm__ volatile("cpsid i" ::: "memory");
    *(volatile uint8_t *)(FW_DR_AF_MON_RING + 0x9cu) = 0;
    *(volatile uint8_t *)(FW_DR_AF_MON_RING + 0x9du) = 0;
    *(volatile uint8_t *)(FW_DR_AF_TX_RING + 0x60u) = 0;
    *(volatile uint8_t *)(FW_DR_AF_TX_RING + 0x61u) = 0;
    __asm__ volatile("cpsie i" ::: "memory");
}

/* One six-sample block is exactly 0.75 ms at 8 kHz.  Each ISR callback
 * tops both rings with the same block, recovering any missed callback
 * immediately instead of letting the lead drain away.  The stock DSP sends
 * the second ring to the transmitter; the first restores local monitoring. */
static void voice_tx_fill_available(void)
{
    int16_t block[6];
    while (!ftx_tx_done() &&
           FW_FN(FW_DR_AF_MON_FREE_FN, unsigned, (void))() != 0u &&
           FW_FN(FW_DR_AF_TX_FREE_FN, unsigned, (void))() != 0u) {
        ftx_tx_fill(block, 6u);
        FW_FN(FW_DR_AF_MON_PUSH_FN, void, (const int16_t *))(block);
        FW_FN(FW_DR_AF_TX_PUSH_FN, void, (const int16_t *))(block);
    }
}

static void voice_tx_audio_tick(void)
{
    if (g_voice_tx)
        voice_tx_fill_available();
}

static void voice_tx_begin(void)
{
    g_voice_tx = 0;
    voice_tx_clear_rings();
    voice_tx_set_mod_gain(1);
    /* Prime the stock ring while the ISR hook is still disabled.  The ring
     * holds eight entries and reserves one empty slot, so seven blocks are
     * the maximum safe lead (5.25 ms). */
    voice_tx_fill_available();
    __asm__ volatile("dmb" ::: "memory");
    g_voice_tx = 1;
}

static void voice_tx_abort(void)
{
    g_voice_tx = 0;
    voice_tx_clear_rings();
    voice_tx_set_mod_gain(0);
}

static void voice_tx_stop(void)
{
    g_voice_tx = 0;
}

static int tx_arm(void)
{
    if (g_tx_state != TX_IDLE)
        return 0;
    if (FW_TX || (fw_fp_regs[FW_FP_KEYS_FIRST] & 1u)) {
        g_tx_status = TX_MSG_BUSY;
        return 0;
    }
    if (!fw_current_usb_data()) {
        g_tx_status = TX_MSG_MODE;
        g_notice_until = hb_millis() + 2500u;
        return 0;
    }
    ftx_message_t msg;
    if (!tx_make_message(&msg, g_tx_msg, sizeof(g_tx_msg)))
        return 0;

    g_tx_vfo = fw_selected_vfo();
    g_tx_freq = fw_current_frequency();
    ftx_tx_prepare(msg.payload, g_ft4, g_tx_tone);
    uint32_t radio_now = radio_clock_ms();
    uint32_t period = slot_period_ms();
    uint32_t current_slot = radio_now / period;
    uint32_t current_boundary = current_slot * period;
    uint32_t boundary;
    if ((g_auto_active || g_manual_loop) &&
        (int)(current_slot & 1u) == g_tx_parity &&
        radio_now - current_boundary <= QSO_LATE_SLOT_MS) {
        /* A reply decoded just after the boundary can still be answered
         * in this slot with a short, FT8-tolerated late start. */
        boundary = current_boundary;
    } else {
        uint32_t slot = current_slot + 1u;
        if ((int)(slot & 1u) != g_tx_parity)
            slot++;
        boundary = slot * period;
    }
    uint32_t now = hb_millis();
    uint32_t delta = boundary > radio_now ? boundary - radio_now : 0u;
    g_tx_key_at = now + delta;
    g_tx_audio_at = g_tx_key_at + 500u;
    g_tx_state = TX_WAIT;
    g_tx_state_since = now;
    g_tx_stop_requested = 0;
    g_tx_status = TX_MSG_NONE;
    g_tx_sent_snapshot = 0;
    return 1;
}

static void tx_service(uint32_t now)
{
    if (g_tx_state == TX_IDLE) {
        g_tx_key_force = 0;
        if (g_tx_start_pending && !g_auto_enabled) {
            g_tx_start_pending = 0;
            (void)manual_send_start();
        }
        return;
    }

    if (tx_radio_changed())
        tx_request_stop(TX_MSG_CHANGED);

    if (g_tx_state == TX_WAIT) {
        if (FW_TX) {
            tx_finish(TX_MSG_BUSY);
            return;
        }
        if ((int32_t)(now - g_tx_key_at) < 0)
            return;
        uint32_t late = now - g_tx_key_at;
        if ((g_auto_active || g_manual_loop) && g_auto_tx_inflight &&
            late < QSO_DECODE_GRACE_MS)
            return;
        if (g_capture_active) {
            capture_finish_live();
            g_capture_active = 0;
        }
        ftx_tx_stop();
        g_tx_state = TX_KEY;
        g_tx_state_since = now;
        g_tx_key_try_at = now;
        g_tx_key_force = 1;
        return;
    }

    if (g_tx_state == TX_KEY) {
        if (FW_TX) {
            if (g_tx_stop_requested) {
                g_tx_state = TX_TAIL;
                g_tx_state_since = now;
                g_tx_tail_at = now + 60u;
                return;
            }
            if ((int32_t)(now - g_tx_audio_at) >= 0) {
                uint32_t audio_late = now - g_tx_audio_at;
                if (audio_late > 280u) {
                    /* The real front-panel scanner can take several input
                     * passes to reach byte 0.  Once PTT is actually up, give
                     * it a short settle and start the slot audio relative to
                     * that real key-up time instead of declaring the slot
                     * missed solely because audio_at was in the past. */
                    if ((uint32_t)(now - g_tx_key_at) <=
                        TX_KEY_AUDIO_LATE_MAX_MS) {
                        g_tx_audio_at = now + TX_KEY_AUDIO_SETTLE_MS;
                        return;
                    }
                    tx_request_stop(TX_MSG_MISSED);
                    return;
                }
                g_tx_sent_snapshot = 0;
                ftx_tx_start();
                voice_tx_begin();
                ftx_row_t logged = {0};
                strcpy(logged.text, g_tx_msg);
                logged.hz = (uint16_t)g_tx_tone;
                logged.db = (g_tx_kind == TX_KIND_REPORT ||
                             g_tx_kind == TX_KIND_RREPORT)
                                ? (int8_t)g_tx_report
                                : (int8_t)-128;
                logged.flag = callsign_flag_offset(g_tx_msg, g_my_call);
                logged.slot = (uint32_t)(g_tx_parity & 1);
                logged.km = row_distance(g_tx_msg);
                sent_add(&logged, SENT_OUTGOING);
                qso_meta_note_sent(g_tx_kind, g_tx_report);
                g_tx_state = TX_SOUND;
            }
            return;
        }
        uint32_t waited = now - g_tx_state_since;
        if (g_tx_key_force &&
            (uint32_t)(now - g_tx_key_try_at) >= TX_KEY_HOLD_MS) {
            g_tx_key_force = 0;
            g_tx_key_try_at = now;
            return;
        }
        if (!g_tx_key_force && !g_tx_key_release_wait &&
            (uint32_t)(now - g_tx_key_try_at) >= TX_KEY_RETRY_MS &&
            waited + TX_KEY_RETRY_MS < TX_KEY_GIVEUP_MS) {
            /* A real radio can miss one synthetic TRANSMIT scan if the
             * front-panel shadow was already high or another key byte was
             * pending.  Only retry while FW_TX is confirmed low, so this can
             * never toggle an already-keyed transmitter off. */
            g_tx_key_force = 1;
            g_tx_key_try_at = now;
            return;
        }
        if (waited >= TX_KEY_GIVEUP_MS && !g_tx_key_force) {
            g_tx_key_release_wait = 0;
            tx_finish(g_tx_stop_requested ? g_tx_status : TX_MSG_DENIED);
        }
        return;
    }

    if (g_tx_state == TX_SOUND) {
        if (!FW_TX) {
            tx_finish(g_tx_stop_requested ? g_tx_status : TX_MSG_CANCELED);
            return;
        }
        if (g_tx_stop_requested || ftx_tx_done()) {
            if (g_tx_stop_requested)
                voice_tx_abort();
            else
                voice_tx_stop();
            ftx_tx_stop();
            g_tx_sent_snapshot = ftx_tx_sent_samples();
            g_tx_state = TX_TAIL;
            g_tx_state_since = now;
            g_tx_tail_at = now + 90u;
            if (!g_tx_stop_requested)
                g_tx_status = TX_MSG_DONE;
        }
        return;
    }

    if (g_tx_state == TX_TAIL) {
        ftx_tx_stop();
        if (g_tx_key_release_wait &&
            (uint32_t)(now - g_tx_key_release_at) > 300u)
            g_tx_key_release_wait = 0;
        if ((int32_t)(now - g_tx_tail_at) < 0)
            return;
        if (!FW_TX) {
            /* The transmitter is already unkeyed; never keep the UI in
             * "releasing" just because a synthetic-key feedback flag lingered. */
            tx_finish(g_tx_status == TX_MSG_NONE ? TX_MSG_DONE : g_tx_status);
            return;
        }
        if (!g_tx_key_force && !g_tx_key_release_wait) {
            g_tx_key_force = 1;
            g_tx_key_try_at = now;
            g_tx_state = TX_RELEASE;
            g_tx_state_since = now;
        }
        return;
    }

    if (g_tx_state == TX_RELEASE) {
        ftx_tx_stop();
        if (g_tx_key_release_wait &&
            (uint32_t)(now - g_tx_key_release_at) > 300u)
            g_tx_key_release_wait = 0;
        if (!FW_TX) {
            tx_finish(g_tx_status == TX_MSG_NONE ? TX_MSG_DONE : g_tx_status);
            return;
        }
        if (now - g_tx_state_since > 700u) {
            if (!g_tx_key_force && !g_tx_key_release_wait) {
                g_tx_key_force = 1;
                g_tx_key_try_at = now;
                g_tx_state_since = now;
            }
        }
    }
}

/* ---- FT8/FT4 automatic station ------------------------------------------ */

static void cq_queue_clear(void)
{
    g_cq_queue_count = 0;
}

static int cq_queue_has(const char *call)
{
    for (unsigned i = 0; i < g_cq_queue_count; i++) {
        if (!strcmp(g_cq_queue[i], call))
            return 1;
    }
    return 0;
}

static void cq_queue_push(const char *call)
{
    if (!call || !call[0] || !strcmp(call, g_my_call))
        return;
    if (cq_queue_has(call) || g_cq_queue_count >= CQ_QUEUE_MAX)
        return;
    strcpy(g_cq_queue[g_cq_queue_count++], call);
}

static void cq_queue_remove(const char *call)
{
    if (!call || !call[0])
        return;
    for (unsigned i = 0; i < g_cq_queue_count; i++) {
        if (strcmp(g_cq_queue[i], call))
            continue;
        for (unsigned j = i + 1; j < g_cq_queue_count; j++)
            strcpy(g_cq_queue[j - 1], g_cq_queue[j]);
        g_cq_queue_count--;
        return;
    }
}

static void auto_clear_target(void)
{
    g_auto_active = 0;
    g_cq_force_next = 0;
    g_auto_user_selected = 0;
    g_auto_pending = 0;
    g_auto_tx_inflight = 0;
    g_auto_inflight_kind = 0;
    g_auto_attempts = 0;
    g_reply_waiting_fail = 0;
    g_reply_fail_at = 0;
    g_auto_target[0] = 0;
    g_auto_seen_selected = g_selected;
    qso_meta_reset();
}

static void auto_disable(int stop_tx)
{
    g_auto_enabled = 0;
    g_manual_loop = 0;
    g_tx_start_pending = 0;
    g_cq_session = 0;
    cq_queue_clear();
    auto_clear_target();
    if (stop_tx && g_tx_state != TX_IDLE)
        tx_request_stop(TX_MSG_CANCELED);
}

static void auto_on_rows_cleared(void)
{
    memset(g_auto_done, 0, sizeof(g_auto_done));
    g_auto_done_next = 0;
    if (g_cq_session) {
        cq_queue_clear();
        g_cq_session_serial = g_row_serial;
    }
    g_auto_seen_serial = g_row_serial;
    g_auto_seen_selected = -1;
}

static int manual_send_start(void)
{
    if (g_tx_state != TX_IDLE)
        return 0;
    g_tx_start_pending = 0;
    if (g_tx_kind == TX_KIND_CQ) {
        cq_queue_clear();
        g_cq_session = 1;
        g_cq_session_serial = g_row_serial;
    } else {
        g_cq_session = 0;
        cq_queue_clear();
    }
    if (!g_auto_enabled) {
        g_manual_loop = 1;
        g_auto_pending = 0;
        g_auto_tx_inflight = 0;
        g_auto_inflight_kind = 0;
        g_auto_attempts = 0;
        auto_clear_target();
    }
    if (g_tx_kind == TX_KIND_CQ)
        g_cq_force_next = 1;
    if (g_tx_kind != TX_KIND_CQ && call_valid(g_tx_partner)) {
        int fresh = !g_auto_active || !g_qso_meta_active ||
                    strcmp(g_auto_target, g_tx_partner);
        if (!g_auto_active || strcmp(g_auto_target, g_tx_partner)) {
            strcpy(g_auto_target, g_tx_partner);
            g_auto_active = 1;
            g_auto_user_selected = 0;
        }
        if (fresh)
            qso_meta_begin(g_auto_target, g_tx_source);
    }
    g_auto_seen_serial = g_row_serial;
    if (!tx_arm()) {
        if (!g_auto_enabled && g_tx_status != TX_MSG_BUSY)
            g_manual_loop = 0;
        return 0;
    }
    if (g_auto_enabled || g_manual_loop) {
        g_auto_tx_inflight = 1;
        g_auto_inflight_kind = g_tx_kind;
    }
    return 1;
}

static int auto_done_has(const char *call)
{
    for (unsigned i = 0; i < AUTO_MAX_DONE; i++) {
        if (g_auto_done[i][0] && !strcmp(g_auto_done[i], call))
            return 1;
    }
    return 0;
}

static void auto_mark_done(const char *call)
{
    if (!call || !call[0])
        return;
    strcpy(g_auto_done[g_auto_done_next++ % AUTO_MAX_DONE], call);
}

static int auto_parse_row(const ftx_row_t *row, char *who, size_t who_cap,
                          char *extra, size_t extra_cap,
                          int *to_me, int *is_cq)
{
    *to_me = 0;
    *is_cq = 0;
    who[0] = 0;
    extra[0] = 0;
    if (!row || !row->flag)
        return 0;
    const char *sender = row->text + row->flag - 1;
    const char *rest = 0;
    if (!token_take(sender, who, who_cap, &rest) ||
        !call_valid(who) || !strcmp(who, g_my_call))
        return 0;
    token_take(rest, extra, extra_cap, 0);
    size_t own = strlen(g_my_call);
    *to_me = own && !strncmp(row->text, g_my_call, own) &&
             row->text[own] == ' ';
    *is_cq = !strncmp(row->text, "CQ ", 3);
    return *to_me || *is_cq;
}

static int auto_next_kind(const char *extra, int to_me, int is_cq)
{
    if (is_cq && !to_me)
        return TX_KIND_GRID;
    if (!strncmp(extra, "RR73", 4) || !strcmp(extra, "RRR"))
        return TX_KIND_73;
    if (extra[0] == 'R' && report_valid(extra + 1))
        return TX_KIND_RR73;
    if (report_valid(extra))
        return TX_KIND_RREPORT;
    if (extra[0] && grid_valid(extra))
        return TX_KIND_REPORT;
    return -1;
}

static void auto_cancel_wait(void)
{
    if (g_tx_state == TX_WAIT && g_auto_tx_inflight) {
        g_auto_tx_inflight = 0;
        g_tx_status = TX_MSG_NONE;
        tx_request_stop(TX_MSG_CANCELED);
        g_tx_status = TX_MSG_NONE;
    }
}

/* Mark the reply already prepared in g_tx_* as the active automatic QSO
 * target. */
static void auto_begin_prepared_target(int user_selected)
{
    strcpy(g_auto_target, g_tx_partner);
    g_auto_active = 1;
    qso_meta_begin(g_auto_target, g_tx_source);
    g_auto_user_selected = user_selected;
    g_auto_pending = 1;
    g_auto_tx_inflight = 0;
    g_auto_attempts = 0;
    g_reply_waiting_fail = 0;
    g_reply_fail_at = 0;
    g_auto_seen_serial = g_row_serial;
    if (user_selected)
        g_auto_seen_selected = g_selected;
}

static int auto_start_from_row(int index, int user_selected)
{
    if (user_selected) {
        g_cq_session = 0;
        cq_queue_clear();
    }
    if (g_tx_state != TX_IDLE) {
        auto_cancel_wait();
        if (g_tx_state != TX_IDLE)
            tx_request_stop(TX_MSG_CANCELED);
        g_auto_tx_inflight = 0;
    }
    if (!tx_prepare_from_row_ex(index, 0))
        return 0;
    auto_begin_prepared_target(user_selected);
    return 1;
}

/* Pop the next station that answered our CQ and start its QSO.  The row
 * list still holds every decoded message of the current CQ session, so the
 * freshest usable message addressed to us from that call is used. */
static int auto_start_next_cq_target(void)
{
    while (g_cq_queue_count) {
        char who[12];
        strcpy(who, g_cq_queue[0]);
        for (unsigned j = 1; j < g_cq_queue_count; j++)
            strcpy(g_cq_queue[j - 1], g_cq_queue[j]);
        g_cq_queue_count--;
        if (auto_done_has(who) || !strcmp(who, g_my_call))
            continue;
        for (unsigned i = 0; i < g_row_count; i++) {
            if (g_row_stamp[i] <= g_cq_session_serial)
                continue;
            const ftx_row_t *row = &g_rows[i];
            char pwho[12], extra[20];
            int to_me, is_cq;
            if (!auto_parse_row(row, pwho, sizeof(pwho), extra,
                                sizeof(extra), &to_me, &is_cq))
                continue;
            if (!to_me || strcmp(pwho, who))
                continue;
            if (auto_next_kind(extra, to_me, is_cq) < 0)
                continue;
            if (!auto_start_from_row((int)i, 0))
                break;
            g_manual_loop = 1;
            return 1;
        }
    }
    return 0;
}

/* All queued callers have been worked (or none answered): go back to
 * sending our own CQ without disturbing the operator's current page. */
static void cq_session_resume_cq(void)
{
    int saved_page = g_page;
    auto_clear_target();
    tx_prepare_cq();
    if (g_tx_kind == TX_KIND_CQ && g_tx_msg[0])
        g_page = saved_page;
    g_manual_loop = 1;
    g_auto_pending = 1;
    g_auto_tx_inflight = 0;
    g_auto_seen_serial = g_row_serial;
    g_auto_seen_selected = -1;
}

static void auto_end_target(int mark_done)
{
    char target[12];
    strcpy(target, g_auto_target);
    if (mark_done) {
        qso_log_commit_current();
        auto_mark_done(target);
    }
    auto_clear_target();
    g_manual_loop = 0;
    g_tx_selected_row = -1;
    if (!mark_done) {
        if (g_cq_session) {
            g_cq_session = 0;
            cq_queue_clear();
        }
        return;
    }
    if (!g_cq_session)
        return;
    cq_queue_remove(target);
    if (auto_start_next_cq_target())
        return;
    cq_session_resume_cq();
}

static void auto_arm_pending(void)
{
    if ((!g_auto_enabled && !g_manual_loop) || !g_auto_pending ||
        g_tx_state != TX_IDLE)
        return;
    g_auto_pending = 0;
    int kind = g_tx_kind;
    g_tx_status = TX_MSG_NONE;
    if (tx_arm()) {
        g_auto_tx_inflight = 1;
        g_auto_inflight_kind = kind;
        return;
    }
    if (g_tx_status == TX_MSG_BUSY) {
        g_auto_pending = 1;
        return;
    }
    g_manual_loop = 0;
    auto_clear_target();
}

static void auto_advance_from_row(int index)
{
    auto_cancel_wait();
    if (g_tx_state != TX_IDLE)
        return;
    if (!tx_prepare_from_row_ex(index, 0))
        return;
    g_auto_attempts = 0;
    g_reply_waiting_fail = 0;
    g_reply_fail_at = 0;
    g_auto_pending = 1;
}

static void auto_process_new_rows(void)
{
    if ((!g_auto_enabled && !g_manual_loop) ||
        g_row_serial == g_auto_seen_serial)
        return;
    uint32_t seen = g_auto_seen_serial;
    int best = -1;
    int best_kind = -1;
    int best_prio = 0;
    int partner_done = 0;

    /* Newest inserts go to index 0.  Walk the new prefix oldest-to-newest
     * so a later directed reply can supersede an older CQ in one batch. */
    for (int i = (int)g_row_count - 1; i >= 0; i--) {
        if (g_row_stamp[i] <= seen)
            continue;
        const ftx_row_t *row = &g_rows[i];
        char who[12], extra[20];
        int to_me, is_cq;
        if (!auto_parse_row(row, who, sizeof(who), extra, sizeof(extra),
                            &to_me, &is_cq))
            continue;

        if (g_auto_active) {
            if (strcmp(who, g_auto_target)) {
                /* Another station answering our CQ while the current QSO
                 * is running: remember it for the next QSO. */
                if (g_cq_session && to_me && !auto_done_has(who) &&
                    auto_next_kind(extra, to_me, is_cq) >= 0)
                    cq_queue_push(who);
                continue;
            }
            if (partner_done)
                continue;
            qso_meta_note_incoming(extra);
            if (to_me && !strcmp(extra, "73")) {
                /* Defer ending until the rest of this decode batch has been
                 * scanned, so waiting callers are queued before the next
                 * target is picked. */
                partner_done = 1;
                continue;
            }
            int next = auto_next_kind(extra, to_me, is_cq);
            if (next > g_tx_kind && next > best_kind) {
                best = i;
                best_kind = next;
            }
        } else {
            /* While calling CQ (manual loop or START CQ pressed with AUTO
             * armed), keep calling until somebody actually answers us; do
             * not hijack the next slot to answer another station's public
             * CQ.  Rows directed at us still start the QSO as usual. */
            if (g_manual_loop && !to_me)
                continue;
            if (auto_done_has(who))
                continue;
            int next = auto_next_kind(extra, to_me, is_cq);
            if (next < 0)
                continue;
            if (g_cq_session && to_me) {
                cq_queue_push(who);
                /* START CQ / manual CQ send: let the armed CQ go out
                 * first; replies are queued and worked right after. */
                if (g_cq_force_next)
                    continue;
            }
            int prio = to_me ? 2 : 1;
            if (prio >= best_prio) {
                best = i;
                best_kind = next;
                best_prio = prio;
            }
        }
    }
    g_auto_seen_serial = g_row_serial;
    if (partner_done) {
        auto_cancel_wait();
        g_tx_status = TX_MSG_DONE;
        auto_end_target(1);
        return;
    }
    if (best < 0)
        return;
    if (g_auto_active) {
        auto_advance_from_row(best);
    } else if (auto_start_from_row(best, 0)) {
        if (g_cq_session && g_auto_target[0])
            cq_queue_remove(g_auto_target);
    }
}

static void auto_handle_selection(void)
{
    int sel = g_page == PAGE_LIST ? g_selected : -1;
    if (sel < 0) {
        g_auto_seen_selected = -1;
        return;
    }
    if (sel == g_auto_seen_selected)
        return;
    g_auto_seen_selected = sel;
    int index = selected_row_index();
    if (index < 0)
        return;
    const ftx_row_t *row = &g_rows[index];
    char who[12], extra[20];
    int to_me, is_cq;
    if (!auto_parse_row(row, who, sizeof(who), extra, sizeof(extra),
                        &to_me, &is_cq))
        return;
    if (g_auto_active && !strcmp(who, g_auto_target))
        return;
    if (auto_start_from_row(index, 1))
        g_auto_seen_serial = g_row_serial;
}

static void auto_service(uint32_t now)
{
    if (!g_auto_enabled && !g_manual_loop) {
        g_auto_seen_selected = g_page == PAGE_LIST ? g_selected : -1;
        return;
    }
    if (!call_valid(g_my_call) ||
        !grid_valid(g_home_grid) || !g_home_grid[0]) {
        auto_disable(g_tx_state != TX_IDLE);
        return;
    }
    /* The hard mode/frequency interlock lives in tx_service(), which runs
     * before this and cancels an active slot immediately on any change.
     * Only gate re-arming here, so a transient UI-overlay view of the VFO
     * block cannot tear down a continuous QSO mid-transmission. */
    if (g_tx_state == TX_IDLE && !fw_current_usb_data()) {
        auto_disable(0);
        g_tx_status = TX_MSG_MODE;
        return;
    }

    if (g_auto_tx_inflight && g_tx_state == TX_IDLE) {
        int kind = g_auto_inflight_kind;
        int status = g_tx_status;
        g_auto_tx_inflight = 0;
        if (status != TX_MSG_DONE) {
            auto_end_target(0);
            return;
        }
        if (kind == TX_KIND_CQ)
            g_cq_force_next = 0;
        g_auto_attempts++;
        if (kind == TX_KIND_73) {
            auto_end_target(1);
            return;
        }
        if (kind == TX_KIND_CQ && g_cq_session && g_cq_queue_count &&
            auto_start_next_cq_target())
            return;
        if (kind != TX_KIND_CQ && g_reply_fail_max > 0 &&
            g_auto_attempts >= (unsigned)g_reply_fail_max) {
            /* Give the partner one full opposite slot plus decode grace
             * after the final attempt before declaring no reply. */
            g_auto_pending = 0;
            g_reply_waiting_fail = 1;
            g_reply_fail_at = now + slot_period_ms() +
                              REPLY_FAIL_WAIT_GRACE_MS;
        } else {
            /* Keep repeating the same CQ / QSO message until the operator
             * stops it or the partner answers and advances the sequence. */
            g_auto_pending = 1;
        }
    }

    if (g_auto_enabled)
        auto_handle_selection();
    if (g_tx_state == TX_IDLE || g_tx_state == TX_WAIT)
        auto_process_new_rows();
    if (g_reply_waiting_fail && g_tx_state == TX_IDLE &&
        (int32_t)(now - g_reply_fail_at) >= 0) {
        g_reply_waiting_fail = 0;
        if (g_cq_session && auto_start_next_cq_target())
            return;
        if (g_cq_after_fail) {
            tx_start_cq_mode();
        } else {
            auto_disable(0);
            g_tx_status = TX_MSG_NO_REPLY;
        }
        return;
    }
    if (g_auto_pending && g_tx_state == TX_IDLE)
        auto_arm_pending();
}

static void auto_toggle(void)
{
    if (g_auto_enabled) {
        auto_disable(1);
        return;
    }
    if (g_tx_state != TX_IDLE) {
        g_tx_status = TX_MSG_BUSY;
        return;
    }
    if (!call_valid(g_my_call)) {
        strcpy(g_call_edit, g_my_call);
        g_edit_parent = PAGE_LIST;
        g_tx_status = TX_MSG_SET_CALL;
        g_page = PAGE_CALL;
        g_notice_until = hb_millis() + 2500u;
        return;
    }
    if (!grid_valid(g_home_grid) || !g_home_grid[0]) {
        strcpy(g_grid_edit, g_home_grid);
        g_edit_parent = PAGE_LIST;
        g_tx_status = TX_MSG_SET_GRID;
        g_page = PAGE_GRID;
        g_notice_until = hb_millis() + 2500u;
        return;
    }

    g_auto_enabled = 1;
    auto_clear_target();
    g_auto_seen_serial = g_row_serial;
    g_auto_seen_selected = g_page == PAGE_LIST ? g_selected : -1;
    int index = g_page == PAGE_LIST ? selected_row_index() :
                g_page == PAGE_TX ? g_tx_selected_row : -1;
    if (index >= 0) {
        (void)auto_start_from_row(index, 1);
        g_auto_seen_serial = g_row_serial;
    }
}

static void tx_start_cq_mode(void)
{
    if (!call_valid(g_my_call)) {
        tx_prepare_cq();
        return;
    }
    if (!grid_valid(g_home_grid) || !g_home_grid[0]) {
        tx_prepare_cq();
        return;
    }
    if (g_tx_state != TX_IDLE)
        tx_request_stop(TX_MSG_CANCELED);
    g_tx_start_pending = 0;
    auto_clear_target();
    cq_queue_clear();
    g_cq_session = 1;
    g_cq_force_next = 1;
    g_cq_session_serial = g_row_serial;
    g_selected = -1;
    g_tx_selected_row = -1;
    tx_prepare_cq();
    g_manual_loop = 1;
    g_auto_pending = 1;
    g_auto_seen_serial = g_row_serial;
    g_auto_seen_selected = -1;
}

/* REPLY button on the TX list: answer the selected incoming message. */
static void sent_reply_selected(void)
{
    if (!sent_reply_ready())
        return;
    unsigned first, show;
    sent_page_range(&first, &show);
    const ftx_sent_row_t *s =
        &g_sent_rows[first + (unsigned)g_sent_selected];
    /* Selecting one of our own logged CQ rows starts the CQ loop again. */
    if (s->kind == SENT_OUTGOING && !strncmp(s->text, "CQ ", 3)) {
        tx_start_cq_mode();
        return;
    }
    ftx_row_t row;
    memset(&row, 0, sizeof(row));
    strcpy(row.text, s->text);
    row.hz = s->hz;
    row.db = s->db;
    row.flag = s->flag;
    row.slot = s->slot;
    row.km = s->km;

    /* An explicit REPLY from the TX list overrides any CQ pileup or
     * current target and starts the reply immediately. */
    g_tx_start_pending = 0;
    g_auto_pending = 0;
    g_auto_tx_inflight = 0;
    g_manual_loop = 0;
    g_cq_session = 0;
    cq_queue_clear();
    auto_clear_target();
    if (g_tx_state != TX_IDLE)
        tx_request_stop(TX_MSG_CANCELED);

    if (!tx_prepare_from_ftx_row(&row, 0)) {
        g_page = PAGE_TX;
        return;
    }
    g_tx_selected_row = -1;
    g_page = PAGE_TX;
    if (g_auto_enabled)
        auto_begin_prepared_target(1);
    else if (g_tx_state == TX_IDLE)
        (void)manual_send_start();
    else
        g_tx_start_pending = 1;
}

static void format_uint(char *dst, unsigned v)
{
    char rev[12];
    int n = 0;
    do {
        rev[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v && n < (int)sizeof(rev));
    int p = 0;
    while (n)
        dst[p++] = rev[--n];
    dst[p] = 0;
}

static void draw_menu(hb_canvas *c)
{
    fill_rect(c, 0, PANEL_TOP, 480, c->h - PANEL_TOP,
              HB_RGB(9, 14, 17));
    fill_rect(c, 0, LIST_HEADER_TOP, COL_RIGHT, HEADER_H, HB_RGB(40, 40, 43));
    fill_rect(c, COL_RIGHT, PANEL_TOP, 73, c->h - PANEL_TOP, HB_RGB(8, 12, 16));

    uint16_t white = HB_RGB(247, 247, 247);
    uint16_t value_col = HB_RGB(247, 215, 148);
    const char *title = tr("MENU", "菜单");
    unsigned pages = (MENU_COUNT + MENU_VISIBLE_ROWS - 1u) /
                     MENU_VISIBLE_ROWS;
    if (g_menu_page >= pages)
        g_menu_page = pages - 1u;
    unsigned current_page = 1u + g_menu_page;
    draw_utf8_text(c, 6, LIST_HEADER_TOP + 2,
                   title, white, 80);
    char page_buf[8], pnum[8];
    format_uint(pnum, current_page);
    strcpy(page_buf, pnum);
    strcat(page_buf, "/");
    format_uint(pnum, pages);
    strcat(page_buf, pnum);
    int page_x = 6 + (int)utf8_text_width(title) + 5;
    draw_tile_text(c, page_x, LIST_HEADER_TOP + 1, page_buf, white, 160);
    if (g_notice_until && (int32_t)(g_notice_until - hb_millis()) > 0)
        draw_utf8_text(c, 100, LIST_HEADER_TOP + 2,
                       tr("CHECK INPUT", "输入错误"), value_col, 280);

    const char *titles[] = {
        tr("MY CALL", "本台呼号"),
        tr("MY GRID", "本台网格"),
        tr("TX SLOT", "发射时隙"),
        tr("TX TONE", "发射音调"),
        tr("LANGUAGE", "语言"),
        tr("CQ FILTER", "CQ过滤"),
        tr("FT MODE", "工作模式"),
        tr("DISTANCE", "距离显示"),
        tr("REPLY FAIL MAX", "回复他人失败次数"),
        tr("CQ AFTER FAIL", "失败后继续CQ")
    };
    char tone_buf[20], fail_buf[10], num[10];
    format_uint(num, g_tx_hz);
    strcpy(tone_buf, num);
    strcat(tone_buf, " HZ");
    format_uint(num, g_reply_fail_max);
    strcpy(fail_buf, num);
    const char *values[] = {
        g_my_call[0] ? g_my_call : tr("----", "未设置"),
        g_home_grid[0] ? g_home_grid : tr("----", "未设置"),
        g_tx_pref_parity ? "B" : "A",
        tone_buf,
        g_lang_zh ? "中文" : "ENGLISH",
        g_cq_only ? tr("CQ ONLY", "仅CQ") : tr("ALL", "全部"),
        g_ft4 ? tr("FT4 RX", "FT4接收") : tr("FT8 RX", "FT8接收"),
        g_show_distance ? tr("ON", "开") : tr("OFF", "关"),
        fail_buf,
        g_cq_after_fail ? tr("YES", "是") : tr("NO", "否")
    };
    unsigned first = g_menu_page * MENU_VISIBLE_ROWS;
    unsigned show = MENU_COUNT - first;
    if (show > MENU_VISIBLE_ROWS)
        show = MENU_VISIBLE_ROWS;
    for (unsigned r = 0; r < show; r++) {
        unsigned i = first + r;
        int y = MENU_Y0 + (int)r * MENU_STEP;
        fill_rect(c, 4, y, COL_RIGHT - 4, MENU_ROW_H,
                  (int)i == g_menu_selected ? HB_RGB(32, 78, 58)
                                            : HB_RGB(16, 31, 42));
        fill_rect(c, 4, y + MENU_STEP - 1, COL_RIGHT - 4, 1, HB_RGB(41, 56, 69));
        draw_utf8_text(c, 10, y + 7, titles[i], white, 235);
        if (i == 3 || i == 8) {
            /* Stepper rows: minus / value / plus, split at MENU_STEP_X. */
            draw_utf8_text(c, 254, y + 7, "-", white, 300);
            int vw = ascii_text_width(values[i]);
            draw_utf8_text(c, MENU_STEP_X - vw / 2, y + 7, values[i],
                           value_col, 374);
            draw_utf8_text(c, 384, y + 7, "+", white, COL_RIGHT - 2);
        } else {
            draw_utf8_text(c, 250, y + 7, values[i], value_col, COL_RIGHT - 2);
        }
    }

    int back_y = TOP + 151;
    draw_key(c, RAIL_X, back_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, back_y, RAIL_W, tr("BACK", "返回"), 0);
}

static void draw_keyboard(hb_canvas *c, const char *title, const char *value,
                          const char *empty_hint)
{
    fill_rect(c, 0, PANEL_TOP, 480, c->h - PANEL_TOP,
              HB_RGB(9, 14, 17));
    fill_rect(c, 0, LIST_HEADER_TOP, COL_RIGHT, HEADER_H, HB_RGB(40, 40, 43));
    fill_rect(c, COL_RIGHT, PANEL_TOP, 73, c->h - PANEL_TOP, HB_RGB(8, 12, 16));

    uint16_t white = HB_RGB(247, 247, 247);
    uint16_t yellow = HB_RGB(247, 215, 148);
    draw_utf8_text(c, 6, LIST_HEADER_TOP + 2,
                   title, white, 80);
    draw_utf8_text(c, 100, LIST_HEADER_TOP + 2,
                   value[0] ? value : empty_hint,
                   yellow, 300);
    if (g_notice_until && (int32_t)(g_notice_until - hb_millis()) > 0)
        draw_utf8_text(c, 300, LIST_HEADER_TOP + 2,
                       tr("INVALID", "错误"), yellow, COL_RIGHT - 2);

    for (int row = 0; row < 4; row++) {
        for (int col = 0; col < 9; col++) {
            int x = 3 + col * GRID_STEP_X;
            int y = GRID_Y0 + row * GRID_STEP_Y;
            char label[2] = { GRID_CHARS[row * 9 + col], 0 };
            draw_key(c, x, y, GRID_KEY_W, GRID_KEY_H, 0);
            key_label_h(c, x, y, GRID_KEY_W, GRID_KEY_H, label, 0);
        }
    }

    int del_y = TOP + 65, ok_y = TOP + 99, back_y = TOP + 151;
    draw_key(c, RAIL_X, del_y, RAIL_W, 29, 0);
    utf8_key_label_h(c, RAIL_X, del_y, RAIL_W, 29, tr("DEL", "退格"), 0);
    draw_key(c, RAIL_X, ok_y, RAIL_W, 32, 0);
    utf8_key_label_h(c, RAIL_X, ok_y, RAIL_W, 32, tr("OK", "确定"), 0);
    draw_key(c, RAIL_X, back_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, back_y, RAIL_W, tr("BACK", "返回"), 0);
}

static void draw_grid(hb_canvas *c)
{
    draw_keyboard(c, tr("GRID", "网格"), g_grid_edit,
                  tr("4 OR 6 CHARS", "4或6位"));
}

static void draw_call(hb_canvas *c)
{
    draw_keyboard(c, tr("MY CALL", "本台呼号"), g_call_edit,
                  tr("3-6 CALLSIGN", "3-6位呼号"));
}

static void draw_tx_partner_badge(hb_canvas *c)
{
    const char *call = g_tx_partner[0] ? g_tx_partner : g_auto_target;
    if (!call[0])
        return;
    uint16_t km = row_partner_km(g_tx_source, call);
    if (km == KM_UNKNOWN && !strcmp(call, g_tx_partner))
        km = g_tx_partner_km;
    int ci = country_by_prefix(call);
    unsigned fid = ci >= 0 ? ftx_country_flag[ci] : 0;
    const int fw = 64, fh = 48;
    int fx = COL_RIGHT - 4 - fw;
    int fy = 94;
    if (ci >= 0) {
        const char *name = g_lang_zh ? country_name_zh(ci) : country_name(ci);
        int tx = fx - 8;
        int avail = tx - 100;
        if (avail > 24) {
            if ((int)utf8_text_width(name) > avail)
                name = country_code(ci);
            int nw = (int)utf8_text_width(name);
            draw_utf8_text(c, tx - nw, fy + (fh - 14) / 2, name,
                           HB_RGB(247, 247, 247), tx + 2);
        }
    }
    if (fid)
        draw_flag_hi(c, fx, fy, fid);
    char dist[12], num[8];
    if (km != KM_UNKNOWN) {
        format_uint(num, km);
        strcpy(dist, num);
        strcat(dist, "Km");
    } else {
        strcpy(dist, "--");
    }
    int dw = ascii_text_width(dist);
    draw_tile_text(c, COL_RIGHT - 4 - dw, fy + fh + 4, dist,
                   HB_RGB(247, 215, 148), COL_RIGHT - 2);
}

static void draw_tx_page(hb_canvas *c)
{
    fill_rect(c, 0, PANEL_TOP, 480, c->h - PANEL_TOP, HB_RGB(9, 14, 17));
    fill_rect(c, 0, LIST_HEADER_TOP, COL_RIGHT, HEADER_H, HB_RGB(40, 40, 43));
    fill_rect(c, COL_RIGHT, PANEL_TOP, 73, c->h - PANEL_TOP, HB_RGB(8, 12, 16));

    uint16_t white = HB_RGB(247, 247, 247);
    uint16_t yellow = HB_RGB(247, 215, 148);
    uint16_t green = HB_RGB(123, 247, 148);
    uint32_t period = slot_period_ms();
    uint32_t clock_ms = radio_clock_ms();
    uint32_t phase = clock_ms % period;
    draw_slot_progress(c, period, phase);

    draw_utf8_text(c, 6, LIST_HEADER_TOP + 2,
                   tr("TX", "发射"), white, 52);
    draw_tile_text(c, 58, LIST_HEADER_TOP + 1,
                   g_tx_partner[0] ? g_tx_partner : "CQ", yellow, 250);
    draw_utf8_text(c, 258, LIST_HEADER_TOP + 2,
                   g_ft4 ? "FT4" : "FT8", white, COL_RIGHT - 2);

    const char *badge_call = g_tx_partner[0] ? g_tx_partner : g_auto_target;
    int msg_clip = badge_call[0] ? COL_RIGHT - 74 : COL_RIGHT - 4;
    if (g_tx_source[0]) {
        draw_utf8_text(c, 8, 105, tr("RX MESSAGE", "收到报文"), white, 380);
        draw_tile_text(c, 8, 123, g_tx_source, green, msg_clip);
    }
    draw_utf8_text(c, 8, 151, tr("OUTGOING", "发射报文"), white, 380);
    draw_tile_text(c, 8, 170, g_tx_msg, white, msg_clip);
    draw_tx_partner_badge(c);

    char info[40];
    char *p = info;
    const char *slot = g_tx_parity ? "TX B   " : "TX A   ";
    while (*slot)
        *p++ = *slot++;
    char num[12];
    format_uint(num, g_tx_tone);
    for (const char *q = num; *q; q++)
        *p++ = *q;
    for (const char *q = " HZ   USB-D"; *q; q++)
        *p++ = *q;
    *p = 0;
    draw_tile_text(c, 8, 223, info, yellow, COL_RIGHT - 4);

    draw_utf8_text(c, 8, 251, tx_status_text(), white, 300);
    unsigned tenths = (unsigned)((period - phase) / 100u);
    if (tenths > 999u)
        tenths = 999u;
    char timer[10] = "A 00.0S";
    timer[0] = ((clock_ms / period) & 1u) ? 'B' : 'A';
    timer[2] = (char)('0' + (tenths / 100u) % 10u);
    timer[3] = (char)('0' + (tenths / 10u) % 10u);
    timer[5] = (char)('0' + tenths % 10u);
    draw_tile_text(c, 332, 251, timer, white, COL_RIGHT - 2);

    int key_y = LIST_HEADER_TOP;
    if (g_tx_state == TX_WAIT) {
        draw_key_red(c, RAIL_X, key_y, RAIL_W, KEY_H);
        utf8_key_label(c, RAIL_X, key_y, RAIL_W, tr("STOP", "停止"), 0);
    } else if (g_tx_state == TX_KEY || g_tx_state == TX_SOUND) {
        draw_key_red(c, RAIL_X, key_y, RAIL_W, KEY_H);
        utf8_key_label(c, RAIL_X, key_y, RAIL_W, tr("CUT", "切断"), 0);
    } else if (g_tx_state == TX_TAIL || g_tx_state == TX_RELEASE) {
        draw_key(c, RAIL_X, key_y, RAIL_W, KEY_H, 1);
        utf8_key_label(c, RAIL_X, key_y, RAIL_W, tr("WAIT", "等待"), 1);
    } else {
        int send_disabled = g_auto_enabled || !g_tx_msg[0];
        draw_key(c, RAIL_X, key_y, RAIL_W, KEY_H, send_disabled);
        utf8_key_label(c, RAIL_X, key_y, RAIL_W, tr("SEND", "发送"),
                       send_disabled);
    }

    key_y += KEY_H + 3;
    draw_key(c, RAIL_X, key_y, RAIL_W, KEY_H, !g_auto_enabled);
    utf8_key_label(c, RAIL_X, key_y, RAIL_W,
                   tr("AUTO", "自动"), !g_auto_enabled);

    key_y += KEY_H + 3;
    draw_key(c, RAIL_X, key_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, key_y, RAIL_W,
                   tr("START CQ", "发起CQ"), 0);

    key_y += KEY_H + 3;
    draw_key(c, RAIL_X, key_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, key_y, RAIL_W,
                   tr("TX LIST", "发送列表"), 0);

    int back_y = TOP + 151;
    draw_key(c, RAIL_X, back_y, RAIL_W, KEY_H, 0);
    utf8_key_label(c, RAIL_X, back_y, RAIL_W, tr("BACK", "返回"), 0);
}

static void draw_qso_toast(hb_canvas *c)
{
    if (!g_qso_toast_until)
        return;
    if ((int32_t)(g_qso_toast_until - hb_millis()) <= 0) {
        g_qso_toast_until = 0;
        return;
    }
    const int w = 268, h = 64;
    int x = (COL_RIGHT - w) / 2;
    int y = 104;
    uint16_t white = HB_RGB(247, 247, 247);
    uint16_t yellow = HB_RGB(247, 215, 148);
    uint16_t green = HB_RGB(123, 247, 148);
    uint16_t dark = HB_RGB(16, 31, 42);
    fill_rect(c, x - 2, y - 2, w + 4, h + 4, green);
    fill_rect(c, x, y, w, h, dark);

    char hh[4], mm[4];
    hh[0] = (char)('0' + (g_qso_toast_hour / 10u) % 10u);
    hh[1] = (char)('0' + g_qso_toast_hour % 10u);
    hh[2] = 0;
    mm[0] = (char)('0' + (g_qso_toast_minute / 10u) % 10u);
    mm[1] = (char)('0' + g_qso_toast_minute % 10u);
    mm[2] = 0;
    int wh = ascii_text_width(hh);
    int wm = ascii_text_width(mm);
    int wc = ascii_text_width(g_qso_toast_call);
    int time_w = wh + 4 + wm;
    int line_w = time_w + 10 + wc;
    int tx = x + (w - line_w) / 2;
    int ty = y + 12;
    draw_tile_text(c, tx, ty, hh, yellow, x + w - 4);
    fill_rect(c, tx + wh + 1, ty + 4, 2, 2, yellow);
    fill_rect(c, tx + wh + 1, ty + 9, 2, 2, yellow);
    draw_tile_text(c, tx + wh + 4, ty, mm, yellow, x + w - 4);
    draw_tile_text(c, tx + time_w + 10, ty, g_qso_toast_call, white,
                   x + w - 4);

    const char *msg = tr("QSO COMPLETED", "完成了一次QSO");
    int mw = (int)utf8_text_width(msg);
    draw_utf8_text(c, x + (w - mw) / 2, y + 37, msg, green, x + w - 4);
}

static void draw_panel(hb_canvas *c)
{
    if (g_page == PAGE_MENU)
        draw_menu(c);
    else if (g_page == PAGE_GRID)
        draw_grid(c);
    else if (g_page == PAGE_CALL)
        draw_call(c);
    else if (g_page == PAGE_TX)
        draw_tx_page(c);
    else if (g_page == PAGE_SENT)
        draw_sent_list(c);
    else if (g_page == PAGE_QSO_LOG)
        draw_qso_log(c);
    else
        draw_list(c);
    draw_qso_toast(c);
}

/* Explicit REPLY on a selected listening row: load this target into the TX
 * page immediately, replacing any current transmission/target. */
static void reply_selected_row(int row)
{
    if (row < 0)
        return;
    if (!tx_prepare_from_row_ex(row, 1))
        return;
    g_tx_start_pending = 0;
    g_auto_pending = 0;
    g_auto_tx_inflight = 0;
    g_manual_loop = 0;
    g_cq_session = 0;
    cq_queue_clear();
    auto_clear_target();
    if (g_tx_state != TX_IDLE)
        tx_request_stop(TX_MSG_CANCELED);
    if (g_auto_enabled)
        auto_begin_prepared_target(1);
    else if (g_tx_state == TX_IDLE)
        (void)manual_send_start();
    else
        g_tx_start_pending = 1;
}

static void handle_list_touch(int x, int y)
{
    if (x >= RAIL_X && x < RAIL_X + RAIL_W) {
        if (y >= LIST_HEADER_TOP && y < LIST_HEADER_TOP + KEY_H) {
            int row = selected_row_index();
            if (row >= 0) {
                /* REPLY explicitly switches to the selected station. */
                reply_selected_row(row);
            } else if (g_tx_state != TX_IDLE) {
                /* Plain CALL opens the TX control page without cutting an
                 * active transmission when no row is selected. */
                g_page = PAGE_TX;
            } else {
                tx_prepare_cq();
            }
        } else if (y >= LIST_HEADER_TOP + KEY_H + 3 &&
                   y < LIST_HEADER_TOP + KEY_H + 3 + KEY_H) {
            qso_log_set_today_path();
            qso_log_ensure_loaded();
            g_qso_browse_page = 0;
            g_qso_selected = -1;
            g_page = PAGE_QSO_LOG;
        } else if (y >= LIST_HEADER_TOP + 2 * (KEY_H + 3) &&
                   y < LIST_HEADER_TOP + 2 * (KEY_H + 3) + KEY_H) {
            decode_job_cancel();
            list_clear_results();
        } else if (y >= TOP + 151 && y < TOP + 151 + KEY_H) {
            menu_open(PAGE_LIST);
        }
        return;
    }
    if (x < COL_RIGHT && y >= LIST_TOP) {
        int r = (y - LIST_TOP) / ROW_H;
        if (r >= 0 && r < PAGE_ROWS) {
            unsigned first, count;
            list_page_range(list_collect_visible(0), &first, &count);
            g_selected = (g_selected == r) ? -1 : (r < (int)count ? r : -1);
        }
    }
}

static void handle_sent_touch(int x, int y)
{
    if (x >= RAIL_X && x < RAIL_X + RAIL_W) {
        int reply_y = LIST_HEADER_TOP;
        if (y >= reply_y && y < reply_y + KEY_H) {
            if (sent_reply_ready())
                sent_reply_selected();
            return;
        }
        int back_y = reply_y + KEY_H + 3;
        if (y >= back_y && y < back_y + KEY_H) {
            g_page = PAGE_TX;
        } else {
            int clear_y = back_y + KEY_H + 3;
            if (y >= clear_y && y < clear_y + KEY_H) {
                sent_clear();
            } else if (y >= TOP + 151 && y < TOP + 151 + KEY_H) {
                menu_open(PAGE_SENT);
            }
        }
        return;
    }
    if (x < COL_RIGHT && y >= LIST_TOP) {
        int r = (y - LIST_TOP) / ROW_H;
        if (r >= 0 && r < PAGE_ROWS) {
            unsigned first, show;
            sent_page_range(&first, &show);
            g_sent_selected =
                (g_sent_selected == r) ? -1 : (r < (int)show ? r : -1);
        }
    }
}

static void handle_qso_log_touch(int x, int y)
{
    if (x >= RAIL_X && x < RAIL_X + RAIL_W) {
        if (y >= LIST_HEADER_TOP && y < LIST_HEADER_TOP + KEY_H)
            g_page = PAGE_LIST;
        else if (y >= TOP + 151 && y < TOP + 151 + KEY_H) {
            menu_open(PAGE_QSO_LOG);
        }
        return;
    }
    if (x < COL_RIGHT && y >= LIST_TOP) {
        int r = (y - LIST_TOP) / ROW_H;
        if (r >= 0 && r < PAGE_ROWS) {
            unsigned first, show;
            qso_page_range(&first, &show);
            g_qso_selected =
                (g_qso_selected == r) ? -1 : (r < (int)show ? r : -1);
        }
    }
}

static void handle_menu_touch(int x, int y)
{
    if (x >= RAIL_X && x < RAIL_X + RAIL_W &&
        y >= TOP + 151 && y < TOP + 151 + KEY_H) {
        g_page = g_menu_parent;
        return;
    }
    if (x < 4 || x >= COL_RIGHT || y < MENU_Y0 ||
        y >= MENU_Y0 + MENU_VISIBLE_ROWS * MENU_STEP)
        return;
    int local_row = (y - MENU_Y0) / MENU_STEP;
    if ((y - MENU_Y0) % MENU_STEP >= MENU_ROW_H)
        return;
    int row = (int)g_menu_page * MENU_VISIBLE_ROWS + local_row;
    if (row < 0 || row >= MENU_COUNT)
        return;
    g_menu_selected = row;
    switch (row) {
    case 0:
        strcpy(g_call_edit, g_my_call);
        g_edit_parent = PAGE_MENU;
        g_notice_until = 0;
        g_page = PAGE_CALL;
        break;
    case 1:
        strcpy(g_grid_edit, g_home_grid);
        g_edit_parent = PAGE_MENU;
        g_notice_until = 0;
        g_page = PAGE_GRID;
        break;
    case 2:
        if (g_tx_state == TX_IDLE)
            g_tx_pref_parity ^= 1;
        break;
    case 3:
        if (g_tx_state != TX_IDLE)
            break;
        if (x < MENU_STEP_X && g_tx_hz > 200)
            g_tx_hz -= 50;
        else if (x >= MENU_STEP_X && g_tx_hz < 2800)
            g_tx_hz += 50;
        break;
    case 4:
        g_lang_zh = !g_lang_zh;
        break;
    case 5:
        g_cq_only = !g_cq_only;
        break;
    case 6:
        ft8_set_protocol(!g_ft4);
        break;
    case 7:
        g_show_distance = !g_show_distance;
        recompute_distances();
        break;
    case 8:
        if (x < MENU_STEP_X && g_reply_fail_max > 1)
            g_reply_fail_max--;
        else if (x >= MENU_STEP_X && g_reply_fail_max < REPLY_FAIL_MAX_LIMIT)
            g_reply_fail_max++;
        break;
    case 9:
        g_cq_after_fail = !g_cq_after_fail;
        break;
    }
}

static int keyboard_append(char *dst, size_t max_len, int x, int y)
{
    if (x < 3 || x >= 3 + 9 * GRID_STEP_X || y < GRID_Y0 ||
        y >= GRID_Y0 + 4 * GRID_STEP_Y)
        return 0;
    int col = (x - 3) / GRID_STEP_X;
    int row = (y - GRID_Y0) / GRID_STEP_Y;
    int remx = (x - 3) % GRID_STEP_X;
    int remy = (y - GRID_Y0) % GRID_STEP_Y;
    if (col >= 9 || row >= 4 || remx >= GRID_KEY_W || remy >= GRID_KEY_H)
        return 0;
    size_t n = strlen(dst);
    if (n < max_len) {
        dst[n] = GRID_CHARS[row * 9 + col];
        dst[n + 1] = 0;
    }
    g_notice_until = 0;
    return 1;
}

static void handle_grid_touch(int x, int y)
{
    if (x >= RAIL_X && x < RAIL_X + RAIL_W) {
        int del_y = TOP + 65, ok_y = TOP + 99, back_y = TOP + 151;
        if (y >= del_y && y < del_y + 29) {
            size_t n = strlen(g_grid_edit);
            if (n)
                g_grid_edit[n - 1] = 0;
            g_notice_until = 0;
            return;
        }
        if (y >= ok_y && y < ok_y + 32) {
            if (grid_valid(g_grid_edit)) {
                strcpy(g_home_grid, g_grid_edit);
                recompute_distances();
                g_notice_until = 0;
                if (g_edit_parent == PAGE_LIST) {
                    int pending = g_tx_status == TX_MSG_SET_GRID;
                    g_tx_status = TX_MSG_NONE;
                    if (pending)
                        tx_prepare_cq();
                    else
                        g_page = PAGE_LIST;
                } else {
                    g_page = g_edit_parent;
                }
            } else {
                g_notice_until = hb_millis() + 2500u;
            }
            return;
        }
        if (y >= back_y && y < back_y + KEY_H) {
            g_notice_until = 0;
            g_page = g_edit_parent;
        }
        return;
    }
    keyboard_append(g_grid_edit, 6, x, y);
}

static void handle_call_touch(int x, int y)
{
    if (x >= RAIL_X && x < RAIL_X + RAIL_W) {
        int del_y = TOP + 65, ok_y = TOP + 99, back_y = TOP + 151;
        if (y >= del_y && y < del_y + 29) {
            size_t n = strlen(g_call_edit);
            if (n)
                g_call_edit[n - 1] = 0;
            g_notice_until = 0;
            return;
        }
        if (y >= ok_y && y < ok_y + 32) {
            if (call_valid(g_call_edit)) {
                strcpy(g_my_call, g_call_edit);
                g_notice_until = 0;
                if (g_edit_parent == PAGE_LIST) {
                    int pending = g_tx_status == TX_MSG_SET_CALL;
                    g_tx_status = TX_MSG_NONE;
                    if (pending)
                        tx_prepare_cq();
                    else
                        g_page = PAGE_LIST;
                } else {
                    g_page = g_edit_parent;
                }
            } else {
                g_notice_until = hb_millis() + 2500u;
            }
            return;
        }
        if (y >= back_y && y < back_y + KEY_H) {
            g_notice_until = 0;
            g_page = g_edit_parent;
        }
        return;
    }
    keyboard_append(g_call_edit, 6, x, y);
}

static void handle_tx_touch(int x, int y)
{
    if (x >= RAIL_X && x < RAIL_X + RAIL_W) {
        int key_y = LIST_HEADER_TOP;
        if (y >= key_y && y < key_y + KEY_H) {
            if (g_tx_state != TX_IDLE) {
                g_auto_pending = 0;
                g_auto_tx_inflight = 0;
                g_manual_loop = 0;
                g_tx_start_pending = 0;
                g_cq_session = 0;
                cq_queue_clear();
                auto_clear_target();
                tx_request_stop(TX_MSG_CANCELED);
            } else {
                if (g_auto_enabled)
                    return;
                if (!g_tx_msg[0])
                    tx_refresh_draft();
                if (g_tx_msg[0])
                    (void)manual_send_start();
            }
            return;
        }
        key_y += KEY_H + 3;
        if (y >= key_y && y < key_y + KEY_H) {
            auto_toggle();
            return;
        }
        key_y += KEY_H + 3;
        if (y >= key_y && y < key_y + KEY_H) {
            tx_start_cq_mode();
            return;
        }
        key_y += KEY_H + 3;
        if (y >= key_y && y < key_y + KEY_H) {
            g_sent_browse_page = 0;
            g_sent_selected = -1;
            g_page = PAGE_SENT;
            return;
        }
        if (y >= TOP + 151 && y < TOP + 151 + KEY_H) {
            g_page = PAGE_LIST;
            return;
        }
    }
}

static void handle_panel_touch(int x, int y)
{
    if (g_page == PAGE_GRID)
        handle_grid_touch(x, y);
    else if (g_page == PAGE_CALL)
        handle_call_touch(x, y);
    else if (g_page == PAGE_MENU)
        handle_menu_touch(x, y);
    else if (g_page == PAGE_TX)
        handle_tx_touch(x, y);
    else if (g_page == PAGE_SENT)
        handle_sent_touch(x, y);
    else if (g_page == PAGE_QSO_LOG)
        handle_qso_log_touch(x, y);
    else
        handle_list_touch(x, y);
}

static void sync_input_shadows(void)
{
    for (int k = FW_FP_KEYS_FIRST; k <= FW_FP_KEYS_LAST; k++) {
        g_key_shadow[k - FW_FP_KEYS_FIRST] = fw_fp_regs[k];
        fw_fp_latched[k] = fw_fp_regs[k];
    }
}

/* The flashed loader's partial-grab cutoff is fixed at y=149.  For the FT8
 * page (which starts at y=74), take full grab while visible and run the stock
 * input tick ourselves, masking only touches that belong to our panel.  The
 * key scanner is fed a private shadow so MENU/FUNCTION/EXIT still reach the
 * radio, while touches on LISTEN/list can never fall through to the scope. */
static void service_radio_input(void)
{
    volatile uint8_t *r = fw_fp_regs;
    for (int k = FW_FP_KEYS_FIRST; k <= FW_FP_KEYS_LAST; k++)
        fw_fp_latched[k] = g_key_shadow[k - FW_FP_KEYS_FIRST];

    uint8_t tx_key_orig = r[FW_FP_KEYS_FIRST];
    if (g_tx_key_force && (tx_key_orig & 1u))
        g_tx_key_force = 0;             /* physical key already provides it */

    int x = r[FW_FP_TOUCH_X] << 8 | r[FW_FP_TOUCH_X + 1];
    int y = r[FW_FP_TOUCH_Y] << 8 | r[FW_FP_TOUCH_Y + 1];
    uint8_t tag = r[FW_FP_TOUCH_TAG];
    bool app_touch = tag == 0 && x != 9999 && y != 9999 && (x | y) && y >= PANEL_TOP;
    if (app_touch)
        r[FW_FP_TOUCH_TAG] = 0xff;
    /* EXIT belongs to the app navigation / TX abort path.  Keep the stock
     * scanner from also consuming the same press while our panel is visible. */
    uint8_t exit_orig = r[FW_FP_KEYS_FIRST + 1];
    r[FW_FP_KEYS_FIRST + 1] = (uint8_t)(exit_orig & ~0x10u);

    bool tx_key_forced = false;
    if (g_tx_key_force) {
        /* Never count a pre-existing high shadow as our synthetic press.
         * Drain pending release scans until byte 0 reads low, then drive a
         * fresh 0->1 edge. */
        if (g_key_shadow[0] & 1u) {
            for (int pass = 0; pass < 6; pass++) {
                fw_ui_input_poll_tick();
                for (int k = FW_FP_KEYS_FIRST; k <= FW_FP_KEYS_LAST; k++)
                    g_key_shadow[k - FW_FP_KEYS_FIRST] = fw_fp_latched[k];
                if (!(g_key_shadow[0] & 1u))
                    break;
            }
        }
        if (!(g_key_shadow[0] & 1u) && !(tx_key_orig & 1u)) {
            tx_key_forced = true;
            r[FW_FP_KEYS_FIRST] = (uint8_t)(tx_key_orig | 1u);
            /* The stock scanner consumes one key byte per pass.  Keep byte 0
             * forced until it actually reaches and latches TRANSMIT rather
             * than waiting several full UI/decode loops on real hardware. */
            for (int pass = 0; pass < 6; pass++) {
                fw_ui_input_poll_tick();
                for (int k = FW_FP_KEYS_FIRST; k <= FW_FP_KEYS_LAST; k++)
                    g_key_shadow[k - FW_FP_KEYS_FIRST] = fw_fp_latched[k];
                if (g_key_shadow[0] & 1u)
                    break;
            }
            r[FW_FP_KEYS_FIRST] = tx_key_orig;
        } else {
            fw_ui_input_poll_tick();
            for (int k = FW_FP_KEYS_FIRST; k <= FW_FP_KEYS_LAST; k++)
                g_key_shadow[k - FW_FP_KEYS_FIRST] = fw_fp_latched[k];
        }
    } else {
        fw_ui_input_poll_tick();
        for (int k = FW_FP_KEYS_FIRST; k <= FW_FP_KEYS_LAST; k++)
            g_key_shadow[k - FW_FP_KEYS_FIRST] = fw_fp_latched[k];
    }

    r[FW_FP_KEYS_FIRST + 1] = exit_orig;
    if (app_touch)
        r[FW_FP_TOUCH_TAG] = tag;

    if (tx_key_forced && (g_key_shadow[0] & 1u)) {
        g_tx_key_force = 0;
        g_tx_key_release_wait = 1;
        g_tx_key_release_at = hb_millis();
    } else if (g_tx_key_release_wait && !(g_key_shadow[0] & 1u)) {
        g_tx_key_release_wait = 0;
    }
}

static void __attribute__((used, noinline)) ft8_multi_hook(void)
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
    while (delta > 0) {
        if (g_page == PAGE_MENU)
            menu_select_step(1);
        else if (g_page == PAGE_SENT)
            sent_select_step(1);
        else if (g_page == PAGE_QSO_LOG)
            qso_select_step(1);
        else
            list_select_step(1);
        delta--;
    }
    while (delta < 0) {
        if (g_page == PAGE_MENU)
            menu_select_step(-1);
        else if (g_page == PAGE_SENT)
            sent_select_step(-1);
        else if (g_page == PAGE_QSO_LOG)
            qso_select_step(-1);
        else
            list_select_step(-1);
        delta++;
    }
}

static void sync_instruction_line(uint32_t addr)
{
    uint32_t line = addr & ~31u;
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(line) : "memory");
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 1" :: "r"(line) : "memory");
    __asm__ volatile("dsb\n\tisb" ::: "memory");
}

/* Called through a temporary BL in place of the stock mirror store at
 * 0x2006594c (`strh r0, [r2]`, where r2 is 0x203903f6).  Preserve every
 * register the surrounding routine still uses.  While FT8 owns the Voice-TX
 * ring, keep the mirrored status at the stock Voice-TX value 0x9000 so the
 * modulation updater 0x2001fca8 selects P[0x4b] = 0x4b008000. */
static void __attribute__((naked, used, noinline)) ft8_tx_status_hook(void)
{
    __asm__ volatile(
        "push {r0-r3, r12, lr}\n\t"
        "ldr r1, =g_voice_tx_mod\n\t"
        "ldr r1, [r1]\n\t"
        "cmp r1, #0\n\t"
        "beq 1f\n\t"
        "movw r0, #0x9000\n\t"
        "1:\n\t"
        "strh r0, [r2]\n\t"
        "pop {r0-r3, r12, lr}\n\t"
        "bx lr\n\t"
        ::: "memory");
}

static void tx_status_hook_install(void)
{
    volatile uint32_t *site = (volatile uint32_t *)FW_TX_STATUS_MIRROR_SITE;
    g_tx_status_orig_insn = *site;
    if (g_tx_status_orig_insn != FW_TX_STATUS_MIRROR_ORIG)
        return;
    int32_t diff = (int32_t)((uint32_t)&ft8_tx_status_hook -
                             (FW_TX_STATUS_MIRROR_SITE + 8u));
    if (diff < -(1 << 25) || diff >= (1 << 25))
        return;
    *site = 0xeb000000u | (((uint32_t)(diff >> 2)) & 0x00ffffffu);
    sync_instruction_line(FW_TX_STATUS_MIRROR_SITE);
    g_tx_status_patched = 1;
}

static void tx_status_hook_restore(void)
{
    if (!g_tx_status_patched)
        return;
    *(volatile uint32_t *)FW_TX_STATUS_MIRROR_SITE = g_tx_status_orig_insn;
    sync_instruction_line(FW_TX_STATUS_MIRROR_SITE);
    g_tx_status_patched = 0;
}

static void multi_hook_install(void)
{
    volatile uint32_t *site = (volatile uint32_t *)FW_MULTI_CALL_SITE;
    g_multi_orig_insn = *site;
    if ((g_multi_orig_insn & 0xff000000u) != 0xeb000000u)
        return;
    int32_t diff = (int32_t)((uint32_t)&ft8_multi_hook -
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

static void load_radio_my_call(void)
{
    char tmp[12];
    int n = 0;
    int i = 0;
    while (i < 10 && (FW_MY_CALL_TEXT[i] == ' ' || FW_MY_CALL_TEXT[i] == 0))
        i++;
    while (i < 10 && FW_MY_CALL_TEXT[i] && FW_MY_CALL_TEXT[i] != ' ' && n < 11) {
        char ch = FW_MY_CALL_TEXT[i++];
        if (ch >= 'a' && ch <= 'z')
            ch = (char)(ch - 'a' + 'A');
        tmp[n++] = ch;
    }
    tmp[n] = 0;
    if (call_valid(tmp))
        strcpy(g_my_call, tmp);
}

static void tx_shutdown_now(void)
{
    auto_disable(0);
    if (g_tx_state == TX_IDLE)
        return;
    tx_request_stop(TX_MSG_CANCELED);
    uint32_t start = hb_millis();
    while (g_tx_state != TX_IDLE && (uint32_t)(hb_millis() - start) < 5000u) {
        service_radio_input();
        tx_service(hb_millis());
        hb_yield();
    }
    ftx_tx_stop();
    voice_tx_stop();
    voice_tx_set_mod_gain(0);
    g_tx_key_force = 0;
    g_tx_key_release_wait = 0;
    g_tx_state = TX_IDLE;
}

/* When a stock overlay owns the input scanner, our normal service_radio_input
 * pass is skipped so MENU / MULTI / frequency popups receive real input.  A
 * continuous FT8 QSO still needs a synthetic TRANSMIT edge at the next slot:
 * pulse only that key through the stock scanner, without masking anything. */
static void service_hidden_tx_key(void)
{
    volatile uint8_t *r = fw_fp_regs;
    /* Hidden-mode TX keying drives the raw register directly; the visible
     * scanner release handshake does not run here and must not wedge
     * TX_TAIL / TX_RELEASE. */
    g_tx_key_release_wait = 0;
    if (g_hidden_key_drive) {
        int done =
            (g_tx_state == TX_KEY && FW_TX) ||
            (g_tx_state == TX_RELEASE && !FW_TX) ||
            (g_tx_state != TX_KEY && g_tx_state != TX_RELEASE);
        if (done) {
            r[FW_FP_KEYS_FIRST] = g_hidden_key_orig;
            g_hidden_key_drive = 0;
            g_tx_key_force = 0;
        }
    }
    if (!g_tx_key_force || g_hidden_key_drive)
        return;
    if ((g_tx_state == TX_KEY && !FW_TX) ||
        (g_tx_state == TX_RELEASE && FW_TX)) {
        /* Hold the synthetic key across a whole firmware UI pass.  One
         * scanner-only pulse can be eaten by another pending key byte. */
        g_hidden_key_orig = r[FW_FP_KEYS_FIRST];
        r[FW_FP_KEYS_FIRST] = (uint8_t)(g_hidden_key_orig | 1u);
        g_hidden_key_drive = 1;
    } else if (g_tx_state != TX_KEY && g_tx_state != TX_RELEASE) {
        g_tx_key_force = 0;
    }
}

static void restore_hidden_tx_key(void)
{
    if (!g_hidden_key_drive)
        return;
    fw_fp_regs[FW_FP_KEYS_FIRST] = g_hidden_key_orig;
    g_hidden_key_drive = 0;
    g_tx_key_force = 0;
}

static int tx_slot_is_ours(unsigned live_slot)
{
    if (g_tx_state == TX_IDLE)
        return 0;
    if (g_tx_state == TX_WAIT)
        return (int)live_slot == g_tx_parity;
    return 1;
}

static void capture_start_live(unsigned live_slot)
{
    monitor_reset(&g_mon);
    search_prepare();
    g_fill = 0;
    g_capture_slot = live_slot;
    g_capture_active = 1;
    g_capture_start_tick = hb_millis();
}

static void slot_capture_tick(uint32_t now, uint32_t *last_draw)
{
    if ((uint32_t)(now - g_last_slot_check_ms) < 20u)
        return;
    g_last_slot_check_ms = now;
    uint32_t period = slot_period_ms();
    uint32_t clock_ms = radio_clock_ms();
    unsigned live_slot = (unsigned)((clock_ms / period) & 1u);
    if (!g_capture_active) {
        if (!tx_slot_is_ours(live_slot) &&
            (clock_ms % period < 180u) &&
            (!g_rtc_valid || g_rtc_ready)) {
            capture_start_live(live_slot);
        }
    } else if (live_slot != g_capture_slot) {
        capture_finish_live();
        g_capture_active = 0;
        if (!tx_slot_is_ours(live_slot))
            capture_start_live(live_slot);
        if (last_draw)
            *last_draw = now - 80u;
    }
}

int main(void)
{
    if (!hb_gfx_open())
        return 0;
    if (!hb_audio_open()) {
        hb_gfx_close();
        return 0;
    }
    hb_audio_set_tx_hook(voice_tx_audio_tick);
    /* Leave the loader's borrowed picker screen: show the radio's own main
     * screen above the FT panel, like the IC-705 FT page. */
    fw_operating_mode_change_dispatch(0);
    hb_gfx_set_top(PANEL_TOP);
    hb_input_set_grab(1);
    sync_input_shadows();
    multi_hook_install();
    tx_status_hook_install();
    load_radio_my_call();

    ft8_set_protocol(0);
    g_app_start_ms = hb_millis();
    ft8_config_load();

    bool exit_prev = false;
    enum { VIEW_APP, VIEW_CLIP, VIEW_HIDDEN };
    int view_mode = VIEW_APP;
    hb_touch prev_touch = {0};
    uint32_t last_draw = 0;

    for (;;) {
        int n = hb_audio_read(g_rx_buf, (int)(sizeof(g_rx_buf) / sizeof(g_rx_buf[0])));
        if (n > 0 && g_capture_active) {
            int finish_early = 0;
            for (int i = 0; i < n; i++) {
                g_in[g_fill++] = g_rx_buf[i];
                if (g_fill >= (unsigned)g_mon.block_size) {
                    for (int j = 0; j < g_mon.block_size; j++)
                        g_fbuf[j] = (float)g_in[j] / 32768.0f;
                    monitor_process(&g_mon, g_fbuf);
                    search_ready(0);
                    memmove(g_in, g_in + g_mon.block_size,
                            (g_fill - (unsigned)g_mon.block_size) * sizeof(g_in[0]));
                    g_fill -= (unsigned)g_mon.block_size;
                    /* Both enough waterfall blocks and enough wall time must
                     * have elapsed, so a drain burst can never finish the
                     * slot several seconds early. */
                    if (g_mon.wf.num_blocks >= (int)early_finish_blocks() &&
                        (uint32_t)(hb_millis() - g_capture_start_tick) >=
                            early_finish_ms())
                        finish_early = 1;
                }
            }
            if (finish_early) {
                /* All 79 FT8 / 105 FT4 symbols plus timing margin are now
                 * in the waterfall.  Start decoding in the slot's guard
                 * interval so results and auto-replies are ready before
                 * the next slot boundary. */
                capture_finish_live();
                g_capture_active = 0;
            }
        }

        uint32_t now = hb_millis();
        bool multi_down =
            (fw_fp_regs[FW_FP_KEYS_FIRST + 3] & 0x04u) != 0;
        if (multi_down && !g_multi_key_seen && !g_multi_popup_hold) {
            /* Let the stock MULTI-push handler open its RF-power/MIC-gain
             * side popup, crop GR3 to the left of it, and give the knob back
             * to the stock handler until that popup is dismissed with EXIT. */
            g_multi_open_pending = 1;
            g_multi_open_at = now + 140u;
            g_multi_capture = 0;
        }
        g_multi_key_seen = multi_down;

        if (g_multi_open_pending &&
            (int32_t)(now - g_multi_open_at) >= 0) {
            g_multi_open_pending = 0;
            g_multi_popup_hold = 1;
            g_multi_popup_seen = 0;
            g_multi_hold_since = now;
        }
        bool multi_popup_active =
            (*FW_MULTI_POPUP_ACTIVE || *FW_MULTI_POPUP_ACTIVE2);
        /* A short MULTI push can fall inside one decode step.  Latch the
         * stock popup state as well so the left-side crop still engages. */
        if (multi_popup_active && !g_multi_popup_hold &&
            !g_multi_release_at) {
            g_multi_open_pending = 0;
            g_multi_popup_hold = 1;
            g_multi_popup_seen = 1;
            g_multi_hold_since = now;
            g_multi_capture = 0;
        }

        bool exit_now = hb_key_down(HB_KEY_EXIT);
        bool exit_edge = exit_now && !exit_prev;
        exit_prev = exit_now;

        bool was_hidden = view_mode != VIEW_APP;
        if (g_multi_release_at &&
            (int32_t)(now - g_multi_release_at) >= 0) {
            g_multi_popup_hold = 0;
            g_multi_popup_seen = 0;
            g_multi_release_at = 0;
            g_multi_capture = 1;
        }
        if (g_multi_popup_hold && exit_edge && was_hidden &&
            !g_multi_release_at) {
            /* Give the stock scanner one UI pass to close the popup before
             * GR3 comes back on top. */
            g_multi_release_at = now + 180u;
        }
        /* The stock power popup also has an on-screen back arrow.  Detect
         * its own active flag dropping so that path restores full width too. */
        if (g_multi_popup_hold && !g_multi_release_at) {
            if (multi_popup_active) {
                g_multi_popup_seen = 1;
                g_multi_hold_since = now;
            } else if (g_multi_popup_seen ||
                       (uint32_t)(now - g_multi_hold_since) >= 500u) {
                g_multi_release_at = now + 120u;
            }
        }
        bool multi_clip = g_multi_popup_hold != 0;
        bool stock_overlay = !multi_clip && hb_radio_overlay_active() != 0;
        int want_view = multi_clip ? VIEW_CLIP :
                        stock_overlay ? VIEW_HIDDEN : VIEW_APP;
        if (want_view != view_mode) {
            if (view_mode == VIEW_APP) {
                g_overlay_exit_guard_until = now + 700u;
                g_multi_seen = fw_fp_regs[FW_MULTI_COUNTER];
                fw_fp_latched[FW_MULTI_COUNTER] = g_multi_seen;
                prev_touch = (hb_touch){0};
            }
            if (want_view == VIEW_HIDDEN) {
                g_multi_capture = 0;
                hb_gfx_set_clip_width(HB_SCREEN_W);
                if (view_mode != VIEW_HIDDEN)
                    hb_gfx_set_visible(false);
                hb_input_set_grab(0);
            } else if (want_view == VIEW_CLIP) {
                if (view_mode == VIEW_HIDDEN)
                    hb_gfx_set_visible(true);
                hb_gfx_set_clip_width(MULTI_VIEW_W);
                hb_input_set_grab(0);
                g_multi_capture = 0;
            } else {
                /* The same EXIT press that closed the stock overlay must
                 * never fall through and abort an active FT8 QSO. */
                g_overlay_exit_guard_until = now + 700u;
                if (view_mode == VIEW_HIDDEN)
                    hb_gfx_set_visible(true);
                hb_gfx_set_clip_width(HB_SCREEN_W);
                hb_input_set_grab(1);
                sync_input_shadows();
                g_multi_seen = fw_fp_regs[FW_MULTI_COUNTER];
                fw_fp_latched[FW_MULTI_COUNTER] = g_multi_seen;
                g_multi_capture = 1;
                prev_touch = (hb_touch){0};
            }
            view_mode = want_view;
        }
        bool app_visible = view_mode == VIEW_APP;

        if (app_visible) {
            restore_hidden_tx_key();
            service_radio_input();
        } else {
            service_hidden_tx_key();
        }

        if (exit_edge && was_hidden)
            g_overlay_exit_guard_until = now + 500u;
        if (exit_edge && !was_hidden &&
            (int32_t)(now - g_overlay_exit_guard_until) >= 0) {
            if (g_auto_enabled || g_tx_state != TX_IDLE)
                auto_disable(g_tx_state != TX_IDLE);
            if (g_tx_state == TX_IDLE) {
                if (g_page != PAGE_LIST)
                    g_page = PAGE_LIST;
                else
                    break;
            }
        }

        now = hb_millis();
        /* Finish the just-completed RX slot before tx_service can key the
         * next slot, then let the decoder run while the transmitter is on
         * the air.  This is what allows a continuous QSO to see its reply. */
        slot_capture_tick(now, &last_draw);
        tx_service(now);
        auto_service(now);

        if (app_visible) {
            hb_touch t;
            hb_touch_read(&t);
            if (t.down && t.y < PANEL_TOP)
                t.down = false;
            if (t.down && !prev_touch.down)
                handle_panel_touch(t.x, t.y);
            prev_touch = t;
        }

        if (view_mode != VIEW_HIDDEN && now - last_draw >= 80) {
            draw_panel(hb_gfx_canvas());
            hb_gfx_present();
            last_draw = now;
        }
        decode_job_step();
        hb_yield();
    }

    tx_shutdown_now();
    tx_status_hook_restore();
    multi_hook_restore();
    monitor_free(&g_mon);
    hb_audio_close();
    hb_gfx_close();
    return 0;
}

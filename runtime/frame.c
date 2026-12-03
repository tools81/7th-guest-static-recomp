/* Host side of each frame: presenting, input, run-ahead and quicksaves.

   video_field() leaves a finished field in video_fb and sets g_frame_pending;
   the dispatcher (cpu.c) calls host_frame() at the next point where the whole
   machine state is in memory, so it can be saved or restored (snapshot.h).

   Run-ahead (one frame, as popularised by RetroArch): after each real field
   the state is saved and one more field is run with the same input, audio
   muted. That speculative field is what gets shown, then the state is put
   back and the next real field runs with fresh input. A button press thus
   shows up one field (about 17 ms) sooner than the game itself reacts. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "snapshot.h"

int g_runahead = 1;         /* setting (F7) */
int g_motion_smooth = 1;    /* setting (F8): FMV interpolated to 60 fps (fmv.c) */
int g_runahead_cli = -1;    /* --runahead N */
int g_audio_mute;           /* host_audio_push drops samples (speculative field) */
int g_speculative;          /* a speculative field is running: no disk writes (os9.c) */
extern int g_skip_render;   /* video.c: do not draw the field (it will not be shown) */
int g_log_mute;             /* logf_ drops output (speculative field) */
int g_quick_slot;           /* 0..9, shown as 1..10 (F3) */
int g_req_save, g_req_load; /* set by the window (F2 / F4) */
void host_update_title(void);

#define NSLOTS 10
static Snapshot ra;                 /* run-ahead state */
static Snapshot slots[NSLOTS];      /* quicksaves, loaded from disk on first use */
static int phase;                   /* 1: a speculative field is running */

/* ---------------------------------------------------------------- on-screen messages */
static char osd_text[64];
static int osd_frames;

void host_osd(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(osd_text, sizeof osd_text, fmt, ap);
    va_end(ap);
    osd_frames = 150;
    LOG("%s", osd_text);
}

static const struct { char c; const char *rows[7]; } font[] = {
    {'A', {"01110","10001","10001","11111","10001","10001","10001"}},
    {'B', {"11110","10001","10001","11110","10001","10001","11110"}},
    {'C', {"01110","10001","10000","10000","10000","10001","01110"}},
    {'D', {"11110","10001","10001","10001","10001","10001","11110"}},
    {'E', {"11111","10000","10000","11110","10000","10000","11111"}},
    {'F', {"11111","10000","10000","11110","10000","10000","10000"}},
    {'G', {"01110","10001","10000","10111","10001","10001","01111"}},
    {'H', {"10001","10001","10001","11111","10001","10001","10001"}},
    {'I', {"01110","00100","00100","00100","00100","00100","01110"}},
    {'J', {"00111","00010","00010","00010","00010","10010","01100"}},
    {'K', {"10001","10010","10100","11000","10100","10010","10001"}},
    {'L', {"10000","10000","10000","10000","10000","10000","11111"}},
    {'M', {"10001","11011","10101","10101","10001","10001","10001"}},
    {'N', {"10001","10001","11001","10101","10011","10001","10001"}},
    {'O', {"01110","10001","10001","10001","10001","10001","01110"}},
    {'P', {"11110","10001","10001","11110","10000","10000","10000"}},
    {'Q', {"01110","10001","10001","10001","10101","10010","01101"}},
    {'R', {"11110","10001","10001","11110","10100","10010","10001"}},
    {'S', {"01111","10000","10000","01110","00001","00001","11110"}},
    {'T', {"11111","00100","00100","00100","00100","00100","00100"}},
    {'U', {"10001","10001","10001","10001","10001","10001","01110"}},
    {'V', {"10001","10001","10001","10001","10001","01010","00100"}},
    {'W', {"10001","10001","10001","10101","10101","10101","01010"}},
    {'X', {"10001","10001","01010","00100","01010","10001","10001"}},
    {'Y', {"10001","10001","01010","00100","00100","00100","00100"}},
    {'Z', {"11111","00001","00010","00100","01000","10000","11111"}},
    {'0', {"01110","10001","10011","10101","11001","10001","01110"}},
    {'1', {"00100","01100","00100","00100","00100","00100","01110"}},
    {'2', {"01110","10001","00001","00010","00100","01000","11111"}},
    {'3', {"11111","00010","00100","00010","00001","10001","01110"}},
    {'4', {"00010","00110","01010","10010","11111","00010","00010"}},
    {'5', {"11111","10000","11110","00001","00001","10001","01110"}},
    {'6', {"00110","01000","10000","11110","10001","10001","01110"}},
    {'7', {"11111","00001","00010","00100","01000","01000","01000"}},
    {'8', {"01110","10001","10001","01110","10001","10001","01110"}},
    {'9', {"01110","10001","10001","01111","00001","00010","01100"}},
    {'-', {"00000","00000","00000","11111","00000","00000","00000"}},
    {'+', {"00000","00100","00100","11111","00100","00100","00000"}},
    {':', {"00000","01100","01100","00000","01100","01100","00000"}},
    {'.', {"00000","00000","00000","00000","00000","01100","01100"}},
    {'/', {"00001","00010","00010","00100","01000","01000","10000"}},
};

static void osd_draw(uint32_t *fb, int w, int h) {
    if (osd_frames <= 0) return;
    osd_frames--;
    const int sx = 3, sy = 3, x0 = 24, y0 = 20;
    int x = x0;
    for (const char *p = osd_text; *p; p++, x += 6 * sx) {
        char c = *p >= 'a' && *p <= 'z' ? *p - 32 : *p;
        for (size_t k = 0; k < sizeof font / sizeof font[0]; k++) {
            if (font[k].c != c) continue;
            for (int pass = 0; pass < 2; pass++) {          /* shadow, then text */
                uint32_t col = pass ? 0xFFFFFF : 0x000000;
                int o = pass ? 0 : 2;
                for (int r = 0; r < 7; r++)
                    for (int b = 0; b < 5; b++) {
                        if (font[k].rows[r][b] != '1') continue;
                        for (int yy = 0; yy < sy; yy++)
                            for (int xx = 0; xx < sx; xx++) {
                                int px = x + b * sx + xx + o, py = y0 + r * sy + yy + o;
                                if (px >= 0 && px < w && py >= 0 && py < h) fb[py * w + px] = col;
                            }
                    }
            }
            break;
        }
    }
}

static void present(void) {
    static uint32_t *out;
    size_t n = (size_t)video_w * video_h;
    if (!out) out = (uint32_t *)malloc(n * 4);
    memcpy(out, video_fb, n * 4);
    osd_draw(out, video_w, video_h);
    host_present(out, video_w, video_h);
}

/* ---------------------------------------------------------------- quicksaves */
static void slot_path(int i, char *out, size_t n) {
    snprintf(out, n, "%s/quicksave_%02d.sav", g_data_dir, i + 1);
}

static void quick_save(void) {
    Snapshot *s = &slots[g_quick_slot];
    snapshot_save(s);
    char p[700];
    slot_path(g_quick_slot, p, sizeof p);
    if (snapshot_write_file(s, p) == 0) host_osd("Slot %d saved", g_quick_slot + 1);
    else host_osd("Slot %d saved for this session only", g_quick_slot + 1);
}

static void quick_load(void) {
    Snapshot *s = &slots[g_quick_slot];
    if (!s->valid) {
        char p[700];
        slot_path(g_quick_slot, p, sizeof p);
        int r = snapshot_read_file(s, p);
        if (r == -1) { host_osd("Slot %d is empty", g_quick_slot + 1); return; }
        if (r == -2) { host_osd("Slot %d is from another version", g_quick_slot + 1); return; }
    }
    snapshot_load(s);
    host_osd("Slot %d loaded", g_quick_slot + 1);
}

void host_quick_slot_next(void) {
    g_quick_slot = (g_quick_slot + 1) % NSLOTS;
    host_osd("Slot %d", g_quick_slot + 1);
    host_update_title();
}

/* ---------------------------------------------------------------- the frame */
void host_frame(int can_snapshot) {
    if (phase == 1) {
        /* the speculative field is done: show it and go back */
        present();
        snapshot_fast_load(&ra);
        g_audio_mute = g_log_mute = g_speculative = 0;
        phase = 0;
        /* the next real field is only shown if run-ahead gets switched off */
        g_skip_render = g_runahead;
        host_poll();
        return;
    }
    /* a real field is done */
    if (can_snapshot) {
        if (g_req_load) { g_req_load = 0; quick_load(); }
        if (g_req_save) { g_req_save = 0; quick_save(); }
        if (g_runahead) {
            snapshot_fast_save(&ra);
            g_audio_mute = g_log_mute = g_speculative = 1;
            g_skip_render = 0;
            phase = 1;
            return;
        }
    }
    g_skip_render = 0;
    present();
    host_poll();
}

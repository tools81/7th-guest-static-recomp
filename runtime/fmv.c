/* Digital Video cartridge HLE: the MPEG video (/mv) and MPEG audio (/ma)
   drivers.

   Data path (as on the real player): the program starts an ordinary CDFM
   SS_Play whose PCB has a video CIL and an audio CIL, each pointing at a
   circular list of one-sector PCLs, and hands the same PCL lists to MV_Play
   and MA_Play.  Every sector CDFM puts into one of those PCLs is consumed at
   once (the PCL is given back empty).  Each sector is one ISO 11172 system
   pack; the elementary streams are decoded with the vendored pl_mpeg.

   The SetStat/GetStat function codes are not in the Green Book.  They were
   inferred from the game's library wrappers; see docs/CDI_NOTES.md. */
#include "recomp.h"
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "snapshot.h"
EMU_STATE_BEGIN   /* everything below is machine state (snapshot.h) */
#define PL_MPEG_IMPLEMENTATION
#define PLM_MALLOC(sz) emu_malloc(sz)
#define PLM_FREE(p) emu_free(p)
#define PLM_REALLOC(p, sz) emu_realloc(p, sz)
#define PLM_NO_STDIO
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244 4267 4305 4018)
#endif
#include "third_party/pl_mpeg.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#define OUT_RATE 44100
#define SCREEN_W 768
#define SCREEN_LINES 240
#define E_UNKSVC 0xD0

/* Event bits.  A trigger value is "signal base | event mask": the low 10
   bits select events, the driver sends base | event.  The 7th Guest arms the
   video trigger with $143 (and later $151, $11) and the audio trigger with $9. */
#define MV_EV_ERROR    0x001
#define MV_EV_PICTURE  0x002    /* a picture was decoded and shown (the game counts two) */
#define MV_EV_END      0x010    /* last picture shown */
/* Audio end is reported in two steps: first "end of data" when the decoder
   has consumed all input, then, a field later and only if the program has
   not aborted the play in reaction, "play complete" once the samples have
   been played out.  The 7th Guest's music service aborts on end of data
   (and treats a later completion as an error), while its movie player
   ignores end of data and waits for completion. */
#define MA_EV_DONE     0x001    /* audio play complete */
#define MA_EV_END      0x008    /* end of data */
#define EV_MASK        0x3FF

typedef struct {
    int created;
    int playing;
    uint32_t pcl_head;          /* the PCL list given to xx_Play */
    uint32_t status;            /* optional status block (a4) */
    int pid;
    uint32_t trig;
    int input_ended;            /* CD play over, or ISO 11172 end code seen */
    int end_sent;               /* end-of-data event sent (audio) */
    int drained;                /* every input byte decoded (audio) */
    int started;                /* presentation clock running */
    int64_t t0;                 /* emulated cycle at presentation start */
    plm_buffer_t *es;           /* elementary stream */
    long sectors;
} Stream;

static struct {
    Stream s;
    plm_video_t *dec;
    double fps;
    long shown;
    int visible;
    int pos_x, pos_y;           /* screen position of the picture (768 x 480 units) */
    int win_x, win_y, win_w, win_h;     /* displayed part of the picture */
    uint32_t border;            /* studio-range RGB */
    uint32_t desc;              /* MV_Info descriptor */
    int pic_w, pic_h;
    uint32_t *pic;              /* last decoded picture, studio-range RGB */
    uint32_t *prev;             /* the picture before it (motion smoothing) */
    int has_prev;
    double shown_phase;         /* blend factor the plane was composed with */
    uint32_t *plane;            /* composed external video, SCREEN_W x SCREEN_LINES */
    int plane_dirty;
    int path;                   /* OS-9 path number of /mv (MA_Play syncs to it) */
} mv = { .path = -1 };

#define ARING (OUT_RATE * 8)
static struct {
    Stream s;
    plm_audio_t *dec;
    int sync_path;
    int atten[4];               /* L->L, L->R, R->R, R->L (dB; bit 7 = off) */
    int16_t ring[ARING * 2];
    int rd, wr;
    double rpos;                /* resampler phase */
    float last[2];
} ma;

/* ---------------------------------------------------------------- demux */
/* Copy elementary stream 'want' (0xE0 video, 0xC0 audio) out of one sector of
   MPEG-1 system packs.  Returns 1 if the ISO 11172 end code was seen. */
static int demux_sector(const uint8_t *p, int n, int want, plm_buffer_t *es) {
    int i = 0;
    while (i + 4 <= n) {
        if (p[i] || p[i + 1] || p[i + 2] != 1) return 0;   /* the rest is stuffing */
        int id = p[i + 3];
        if (id == 0xB9) return 1;                          /* end code */
        if (id == 0xBA) {                                  /* pack header */
            i += (p[i + 4] & 0xC0) == 0x40 ? 14 + (p[i + 13] & 7) : 12;
            continue;
        }
        if (i + 6 > n) return 0;
        int len = (p[i + 4] << 8) | p[i + 5];
        int body = i + 6, end = body + len;
        if (end > n) end = n;
        if (id == want) {
            int k = body;
            while (k < end && p[k] == 0xFF) k++;               /* stuffing */
            if (k < end && (p[k] & 0xC0) == 0x40) k += 2;      /* STD buffer */
            if (k < end) {
                if ((p[k] & 0xF0) == 0x20) k += 5;             /* PTS */
                else if ((p[k] & 0xF0) == 0x30) k += 10;       /* PTS + DTS */
                else if (p[k] == 0x0F) k += 1;
            }
            if (k < end) plm_buffer_write(es, (uint8_t *)p + k, (size_t)(end - k));
        }
        i = body + len;
    }
    return 0;
}

static void stream_event(Stream *s, uint32_t ev) {
    if (s->trig & ev & EV_MASK) {
        uint32_t sig = (s->trig & ~EV_MASK & 0xFFFF) | ev;
        TRACE("fmv: event %04x", sig);
        sig_send_pid(s->pid, sig);
    }
}

static void stream_reset(Stream *s) {
    s->playing = 0;
    s->started = 0;
    s->input_ended = 0;
    s->end_sent = 0;
    s->drained = 0;
    s->pcl_head = 0;
    s->sectors = 0;
    if (s->es) { plm_buffer_destroy(s->es); s->es = NULL; }
}

static int list_has_pcl(uint32_t head, uint32_t pcl) {
    uint32_t p = head;
    for (int i = 0; i < 256 && p; i++) {
        if (p == pcl) return 1;
        p = RL(p + 6);
        if (p == head) break;
    }
    return 0;
}

/* ---------------------------------------------------------------- video */
static void mv_stop(void) {
    stream_reset(&mv.s);
    if (mv.dec) { plm_video_destroy(mv.dec); mv.dec = NULL; }
    mv.plane_dirty = 1;
}

static void mv_store_frame(plm_frame_t *f) {
    if (f->width != (unsigned)mv.pic_w || f->height != (unsigned)mv.pic_h || !mv.pic) {
        emu_free(mv.pic);
        emu_free(mv.prev);
        mv.pic_w = (int)f->width;
        mv.pic_h = (int)f->height;
        mv.pic = (uint32_t *)emu_calloc((size_t)mv.pic_w * mv.pic_h, 4);
        mv.prev = (uint32_t *)emu_calloc((size_t)mv.pic_w * mv.pic_h, 4);
        mv.has_prev = 0;
    } else if (mv.shown > 0) {
        /* keep the outgoing picture for motion smoothing */
        uint32_t *t = mv.prev; mv.prev = mv.pic; mv.pic = t;
        mv.has_prev = 1;
    }
    /* YCbCr -> RGB (ITU-R BT.601), kept in studio range like the UCM planes */
    for (int y = 0; y < mv.pic_h; y++) {
        const uint8_t *Y = f->y.data + y * f->y.width;
        const uint8_t *Cb = f->cb.data + (y >> 1) * f->cb.width;
        const uint8_t *Cr = f->cr.data + (y >> 1) * f->cr.width;
        uint32_t *o = mv.pic + y * mv.pic_w;
        for (int x = 0; x < mv.pic_w; x++) {
            int yy = Y[x], cb = Cb[x >> 1] - 128, cr = Cr[x >> 1] - 128;
            int r = yy + ((cr * 351) >> 8);
            int g = yy - ((cb * 86 + cr * 179) >> 8);
            int b = yy + ((cb * 444) >> 8);
            r = r < 16 ? 16 : r > 235 ? 235 : r;
            g = g < 16 ? 16 : g > 235 ? 235 : g;
            b = b < 16 ? 16 : b > 235 ? 235 : b;
            o[x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
    mv.plane_dirty = 1;
}

/* Motion smoothing: the movies run at 25 pictures a second against 60
   fields. With smoothing on, each field shows the newest picture blended
   with the one before in proportion to where the field falls between them,
   so motion advances every field instead of in 2-3 field steps. It is
   display-only: decoding, events and timing are unchanged, and the picture
   reaches full strength one picture period after it was decoded. */
extern int g_motion_smooth;     /* host setting (frame.c) */

static double mv_phase(void) {
    if (!g_motion_smooth || !mv.has_prev || !mv.s.started || mv.fps <= 0) return 1.0;
    double t = (double)(m68k.cyc - mv.s.t0) * mv.fps / (double)CPU_HZ - (double)(mv.shown - 1);
    return t < 0 ? 0 : t > 1 ? 1 : t;
}

static FORCEINLINE uint32_t blend(uint32_t a, uint32_t b, int w) {   /* w: weight of b, 0..256 */
    uint32_t rb = (((a & 0xFF00FF) * (256 - w) + (b & 0xFF00FF) * w) >> 8) & 0xFF00FF;
    uint32_t g = (((a & 0x00FF00) * (256 - w) + (b & 0x00FF00) * w) >> 8) & 0x00FF00;
    return rb | g;
}

static void mv_compose_plane(void) {
    if (!mv.plane) mv.plane = (uint32_t *)emu_malloc(SCREEN_W * SCREEN_LINES * 4);
    double ph = mv_phase();
    int w = (int)(ph * 256 + 0.5);
    mv.shown_phase = ph;
    for (int i = 0; i < SCREEN_W * SCREEN_LINES; i++) mv.plane[i] = mv.border;
    if (mv.visible && mv.pic) {
        /* the picture is shown at double size in 768 x 480 units: each MPEG
           pixel covers two 768-wide pixels and one field line */
        int x0 = mv.pos_x, y0 = mv.pos_y / 2;
        int w = mv.win_w > 0 ? mv.win_w : mv.pic_w * 2;
        int h = mv.win_h > 0 ? mv.win_h / 2 : mv.pic_h;
        int sx0 = mv.win_x / 2, sy0 = mv.win_y / 2;
        for (int y = 0; y < h; y++) {
            int sy = sy0 + y, dy = y0 + y;
            if (sy < 0 || sy >= mv.pic_h || dy < 0 || dy >= SCREEN_LINES) continue;
            for (int x = 0; x < w; x++) {
                int sx = sx0 + x / 2, dx = x0 + x;
                if (sx < 0 || sx >= mv.pic_w || dx < 0 || dx >= SCREEN_W) continue;
                uint32_t c = mv.pic[sy * mv.pic_w + sx];
                if (w < 256) c = blend(mv.prev[sy * mv.pic_w + sx], c, w);
                mv.plane[dy * SCREEN_W + dx] = c;
            }
        }
    }
    mv.plane_dirty = 0;
}

/* External video line for the display mixer (NULL: no FMV picture). */
const uint32_t *fmv_video_line(int y) {
    if (!mv.s.created) return NULL;
    if (mv.plane_dirty || !mv.plane) mv_compose_plane();
    return mv.plane + y * SCREEN_W;
}

static void mv_service(void) {
    Stream *s = &mv.s;
    if (!s->playing || !s->es) return;
    if (!mv.dec) mv.dec = plm_video_create_with_buffer(s->es, FALSE);
    if (!s->started) {
        /* presentation starts once the decoder holds a VBV buffer's worth of
           data (or the whole clip) */
        if (plm_buffer_get_remaining(s->es) < 46 * 1024 && !s->input_ended) return;
        if (!plm_video_has_header(mv.dec)) {
            if (s->input_ended) goto end;
            return;
        }
        mv.fps = plm_video_get_framerate(mv.dec);
        if (mv.fps <= 0) mv.fps = 25;
        s->started = 1;
        s->t0 = m68k.cyc;
        mv.shown = 0;
        mv.has_prev = 0;
        LOG("fmv: video %dx%d %.2f fps", plm_video_get_width(mv.dec), plm_video_get_height(mv.dec), mv.fps);
    }
    long due = (long)((double)(m68k.cyc - s->t0) * mv.fps / CPU_HZ) + 1;
    while (mv.shown < due) {
        plm_frame_t *f = plm_video_decode(mv.dec);
        if (!f) {
            if (s->input_ended) goto end;
            return;     /* waiting for data */
        }
        mv_store_frame(f);
        mv.shown++;
        stream_event(s, MV_EV_PICTURE);
    }
    return;
end:
    TRACE("fmv: video ended after %ld pictures", mv.shown);
    s->playing = 0;
    stream_event(s, MV_EV_END);
}

/* ---------------------------------------------------------------- audio */
static void ma_stop(void) {
    stream_reset(&ma.s);
    if (ma.dec) { plm_audio_destroy(ma.dec); ma.dec = NULL; }
    ma.rd = ma.wr = 0;
    ma.rpos = 0;
    ma.last[0] = ma.last[1] = 0;
}

static int ring_count(void) { return (ma.wr - ma.rd + ARING) % ARING; }

static void ring_put(float l, float r) {
    int n = (ma.wr + 1) % ARING;
    if (n == ma.rd) return;
    int li = (int)(l * 32767.0f), ri = (int)(r * 32767.0f);
    ma.ring[ma.wr * 2] = (int16_t)(li < -32768 ? -32768 : li > 32767 ? 32767 : li);
    ma.ring[ma.wr * 2 + 1] = (int16_t)(ri < -32768 ? -32768 : ri > 32767 ? 32767 : ri);
    ma.wr = n;
}

static void ma_service(void) {
    Stream *s = &ma.s;
    if (!s->playing || !s->es) return;
    if (!ma.dec) ma.dec = plm_audio_create_with_buffer(s->es, FALSE);
    int drained = 0;
    for (;;) {
        if (ring_count() > ARING - 4096) break;
        plm_samples_t *sm = plm_audio_decode(ma.dec);
        if (!sm) { drained = s->input_ended; break; }
        if (log_level >= 2) {
            float pk = 0;
            for (unsigned i = 0; i < sm->count * 2; i++) { float v = sm->interleaved[i] < 0 ? -sm->interleaved[i] : sm->interleaved[i]; if (v > pk) pk = v; }
            static long nfr; nfr++;
            if (nfr % 50 == 0) TRACE("fmv: audio frame %ld rate %d peak %.3f", nfr, plm_audio_get_samplerate(ma.dec), pk);
        }
        int rate = plm_audio_get_samplerate(ma.dec);
        if (rate == OUT_RATE || rate <= 0) {
            for (unsigned i = 0; i < sm->count; i++) ring_put(sm->interleaved[i * 2], sm->interleaved[i * 2 + 1]);
        } else {
            /* linear resampling to the output rate */
            double step = (double)rate / OUT_RATE;
            while (ma.rpos < sm->count) {
                int i = (int)ma.rpos;
                double f = ma.rpos - i;
                float l0 = i ? sm->interleaved[(i - 1) * 2] : ma.last[0];
                float r0 = i ? sm->interleaved[(i - 1) * 2 + 1] : ma.last[1];
                ring_put((float)(l0 + (sm->interleaved[i * 2] - l0) * f),
                         (float)(r0 + (sm->interleaved[i * 2 + 1] - r0) * f));
                ma.rpos += step;
            }
            ma.rpos -= sm->count;
            ma.last[0] = sm->interleaved[(sm->count - 1) * 2];
            ma.last[1] = sm->interleaved[(sm->count - 1) * 2 + 1];
        }
    }
    if (!s->started) {
        /* audio synchronised to a video path starts with the pictures */
        int synced = ma.sync_path >= 0 && ma.sync_path == mv.path && mv.s.playing;
        if (synced ? mv.s.started : (ring_count() >= OUT_RATE / 5 || s->input_ended)) {
            s->started = 1;
            s->t0 = m68k.cyc;
            TRACE("fmv: audio started (%d samples buffered)", ring_count());
        }
    }
    if (s->end_sent) {
        /* second step: played out (the program did not abort on end of data) */
        if (!ring_count()) {
            TRACE("fmv: audio play complete");
            s->playing = 0;
            stream_event(s, MA_EV_DONE);
        }
    } else if ((s->drained |= drained) && ring_count() <= OUT_RATE / 20) {
        /* All input decoded and nearly played out.  The real decoder buffers
           only a fraction of a second, so end of data comes near the end of
           the sound; looping music restarts on it, and firing it while
           seconds are still buffered here would cut the loop short. */
        TRACE("fmv: audio end of data (%ld sectors, %.2f s decoded)", s->sectors, ma.dec ? plm_audio_get_time(ma.dec) : 0.0);
        s->end_sent = 1;
        stream_event(s, MA_EV_END);
    }
}

static double gain_of(int a) { return (a & 0x80) ? 0.0 : pow(10.0, -a / 20.0); }

/* One output sample of MPEG audio (the mixer calls this at OUT_RATE). */
void fmv_audio_sample(int *l, int *r) {
    *l = *r = 0;
    if (!ma.s.started || !ring_count()) return;
    int sl = ma.ring[ma.rd * 2], sr = ma.ring[ma.rd * 2 + 1];
    ma.rd = (ma.rd + 1) % ARING;
    *l = (int)(sl * gain_of(ma.atten[0]) + sr * gain_of(ma.atten[3]));
    *r = (int)(sr * gain_of(ma.atten[2]) + sl * gain_of(ma.atten[1]));
}

/* ---------------------------------------------------------------- CDFM hooks */
/* CDFM filled a PCL: if it belongs to an MPEG play, the decoder takes the
   data and hands the PCL back empty.  Returns 1 if it was consumed. */
int fmv_pcl_filled(uint32_t pcl) {
    Stream *s = NULL;
    int want = 0;
    if (mv.s.playing && list_has_pcl(mv.s.pcl_head, pcl)) { s = &mv.s; want = 0xE0; }
    else if (ma.s.playing && list_has_pcl(ma.s.pcl_head, pcl)) { s = &ma.s; want = 0xC0; }
    if (!s) return 0;
    uint32_t buf = RL(pcl + 10), cnt = RL(pcl + 24);
    if (buf && cnt && !s->input_ended) {
        if (log_level >= 3) TRACE("fmv: %s sector %ld, %u bytes", want == 0xE0 ? "video" : "audio", s->sectors, cnt);
        if (demux_sector(RAM + (buf & MEM_MASK), (int)cnt, want, s->es)) {
            TRACE("fmv: end code in the %s stream", want == 0xE0 ? "video" : "audio");
            s->input_ended = 1;
            plm_buffer_signal_end(s->es);
        }
        s->sectors++;
    }
    WB(pcl, RB(pcl) & ~1u);
    WL(pcl + 24, 0);
    return 1;
}

/* The CDFM play that feeds the decoders finished or was aborted. */
void fmv_cd_stopped(void) {
    Stream *ss[2] = {&mv.s, &ma.s};
    for (int i = 0; i < 2; i++) {
        if (ss[i]->playing && !ss[i]->input_ended) {
            TRACE("fmv: CD play stopped, %s input ended after %ld sectors", i ? "audio" : "video", ss[i]->sectors);
            ss[i]->input_ended = 1;
            plm_buffer_signal_end(ss[i]->es);
        }
    }
}

/* once per video field */
void fmv_field(void) {
    mv_service();
    ma_service();
    /* a smoothed picture changes every field until it is fully shown */
    if (mv.pic && (mv.shown_phase < 1.0 || mv_phase() < 1.0)) mv.plane_dirty = 1;
}

/* ---------------------------------------------------------------- driver calls */
static void stream_play(Stream *s) {
    stream_reset(s);
    s->playing = 1;
    s->pcl_head = A(1);
    s->status = A(4);
    s->pid = os9_cur_pid();
    s->es = plm_buffer_create_with_capacity(256 * 1024);
    if (s->status) WW(s->status, 0);
}

void fmv_open(int audio, int path) {
    if (!audio) mv.path = path;
}

int fmv_setstat(int audio, uint32_t code) {
    if (!audio) {
        switch (code) {
        case 0x100: /* MV_Abort */
            TRACE("MV_Abort");
            mv_stop();
            return 0;
        case 0x101: /* MV_BorCol d3 = R:G:B, studio range */
            mv.border = D(3) & 0xFFFFFF;
            mv.plane_dirty = 1;
            return 0;
        case 0x103: /* MV_Close (map) */
            mv_stop();
            mv.s.created = 0;
            return 0;
        case 0x107: /* MV_Hide */
            mv.visible = 0;
            mv.plane_dirty = 1;
            return 0;
        case 0x108: /* decoder setup before a play: d3 = x:y, d4 = w:h, d5 = frame rate */
        case 0x10C: /* decoder offset */
        case 0x111: /* decoder window: d3 = x:y, d4 = w:h, d5 = frame rate */
            TRACE("MV %x d3=%08x d4=%08x d5=%x (no effect)", code, D(3), D(4), D(5));
            return 0;
        case 0x10E: /* MV_Play d2 map, a1 PCL list, a4 status, d5 loops, d6 sync */
            TRACE("MV_Play pcl %06x status %06x d3 %x d5 %x d6 %x d7 %x", A(1), A(4), D(3), D(5), D(6), D(7));
            mv_stop();
            stream_play(&mv.s);
            return 0;
        case 0x10F: /* MV_Pos d3 = x:y */
            mv.pos_x = (int16_t)(D(3) >> 16);
            mv.pos_y = (int16_t)D(3);
            TRACE("MV_Pos %d,%d", mv.pos_x, mv.pos_y);
            mv.plane_dirty = 1;
            return 0;
        case 0x110: /* MV_Release */
            mv_stop();
            return 0;
        case 0x112: /* MV_Show */
            mv.visible = 1;
            mv.plane_dirty = 1;
            return 0;
        case 0x113: /* MV_Trigger d3 = signal base | event mask */
            mv.s.trig = D(3) & 0xFFFF;
            return 0;
        case 0x114: /* MV_Window d3 = x:y, d4 = w:h */
            mv.win_x = (int16_t)(D(3) >> 16);
            mv.win_y = (int16_t)D(3);
            mv.win_w = (int16_t)(D(4) >> 16);
            mv.win_h = (int16_t)D(4);
            TRACE("MV_Window %d,%d %dx%d", mv.win_x, mv.win_y, mv.win_w, mv.win_h);
            mv.plane_dirty = 1;
            return 0;
        }
    } else {
        switch (code) {
        case 0x11E: /* MA_Abort */
            TRACE("MA_Abort");
            ma_stop();
            return 0;
        case 0x11F: /* MA_Close (map) */
            ma_stop();
            ma.s.created = 0;
            return 0;
        case 0x120: /* MA_Cntrl d3 = attenuation L->L, L->R, R->R, R->L */
            ma.atten[0] = (D(3) >> 24) & 0xFF;
            ma.atten[1] = (D(3) >> 16) & 0xFF;
            ma.atten[2] = (D(3) >> 8) & 0xFF;
            ma.atten[3] = D(3) & 0xFF;
            return 0;
        case 0x124: /* MA_Play d2 map, a1 PCL list, a4 status, d6 = /mv path to sync with */
            TRACE("MA_Play pcl %06x status %06x d3 %x d6 %x d7 %x", A(1), A(4), D(3), D(6), D(7));
            ma_stop();
            stream_play(&ma.s);
            ma.sync_path = (int16_t)D(6);
            return 0;
        case 0x125: /* MA_Release */
            ma_stop();
            return 0;
        case 0x126: /* MA_Trigger d3 = signal base | event mask */
            ma.s.trig = D(3) & 0xFFFF;
            return 0;
        }
    }
    LOG("fmv: unknown %s setstat %x (d2 %x d3 %x d4 %x)", audio ? "MA" : "MV", code, D(2), D(3), D(4));
    return 0;
}

int fmv_getstat(int audio, uint32_t code) {
    if (!audio && code == 0x130) { /* MV_Create -> map id */
        mv.s.created = 1;
        mv.visible = 0;
        mv.border = 0x101010;
        mv.plane_dirty = 1;
        D(0) = 1;
        return 0;
    }
    if (!audio && code == 0x131) { /* MV_Info -> a0 = descriptor */
        if (!mv.desc) mv.desc = mem_alloc(64, NULL);
        int w = mv.pic_w ? mv.pic_w : (mv.dec ? plm_video_get_width(mv.dec) : 0);
        int h = mv.pic_h ? mv.pic_h : (mv.dec ? plm_video_get_height(mv.dec) : 0);
        WL(mv.desc + 18, ((uint32_t)(w * 2) << 16) | (uint32_t)(h * 2));
        A(0) = mv.desc;
        return 0;
    }
    if (audio && code == 0x138) { /* MA_Create -> map id */
        ma.s.created = 1;
        ma.atten[0] = ma.atten[2] = 0;
        ma.atten[1] = ma.atten[3] = 0x80;
        D(0) = 1;
        return 0;
    }
    LOG("fmv: unknown %s getstat %x (d2 %x)", audio ? "MA" : "MV", code, D(2));
    return E_UNKSVC;
}

void fmv_init(void) {
    memset(&ma, 0, sizeof ma);
    ma.sync_path = -1;
}

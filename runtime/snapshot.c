/* Save states: the emulation heap and whole-machine snapshots (see snapshot.h). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "snapshot.h"
#include "runtime.h"

/* ---------------------------------------------------------------- section bounds */
/* The linker sorts grouped sections by the text after '$', so $a comes before
   every module's $m and $z after it. */
#pragma data_seg(".emd$a")
#pragma bss_seg(".emb$a")
__declspec(align(16)) static char emd_begin = 1;
__declspec(align(16)) static char emb_begin;
#pragma data_seg(".emd$z")
#pragma bss_seg(".emb$z")
static char emd_end = 1;
static char emb_end;
#pragma data_seg()
#pragma bss_seg()

#define DATA_LO ((uint8_t *)&emd_begin)
#define DATA_SZ ((size_t)((uint8_t *)&emd_end - (uint8_t *)&emd_begin))
#define BSS_LO  ((uint8_t *)&emb_begin)
#define BSS_SZ  ((size_t)((uint8_t *)&emb_end - (uint8_t *)&emb_begin))

/* ---------------------------------------------------------------- heap */
#define ARENA_ADDR    ((uint8_t *)0x0000200000000000ull)
#define ARENA_RESERVE ((size_t)1 << 30)
#define COMMIT_STEP   ((size_t)16 << 20)
#define ALIGN         16

typedef struct Blk {
    size_t size;            /* whole block, header included; bit 0 = in use */
    size_t prev;            /* size of the block before (0: first) */
    struct Blk *next_free;  /* free blocks only (overlaps the payload) */
} Blk;
#define HDR 16

static uint8_t *arena;      /* host: base address (fixed when possible) */
static size_t committed;    /* host: bytes committed so far */
static int arena_fixed;     /* host: got ARENA_ADDR */
static int write_watch;     /* host: the arena reports written pages */

EMU_STATE_BEGIN
static struct {
    size_t brk;             /* bytes of the arena in use (top of the last block) */
    Blk *free;              /* free list, address order */
    Blk *last;              /* highest block */
} heap;
EMU_STATE_END

static void arena_init(void) {
    if (arena) return;
    /* write watching lets run-ahead copy only the pages a field changed */
    arena = (uint8_t *)VirtualAlloc(ARENA_ADDR, ARENA_RESERVE, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE);
    if (!arena) arena = (uint8_t *)VirtualAlloc(ARENA_ADDR, ARENA_RESERVE, MEM_RESERVE, PAGE_READWRITE);
    else write_watch = 1;
    arena_fixed = arena == ARENA_ADDR;
    if (!arena) arena = (uint8_t *)VirtualAlloc(NULL, ARENA_RESERVE, MEM_RESERVE, PAGE_READWRITE);
    if (!arena) fatal("could not reserve the emulation heap");
}

static void arena_commit(size_t upto) {
    arena_init();
    if (upto <= committed) return;
    size_t want = (upto + COMMIT_STEP - 1) / COMMIT_STEP * COMMIT_STEP;
    if (want > ARENA_RESERVE) fatal("emulation heap exhausted (%zu bytes)", upto);
    if (!VirtualAlloc(arena + committed, want - committed, MEM_COMMIT, PAGE_READWRITE))
        fatal("could not commit emulation heap memory");
    committed = want;
}

static void free_insert(Blk *b) {
    Blk **pp = &heap.free;
    while (*pp && *pp < b) pp = &(*pp)->next_free;
    b->next_free = *pp;
    *pp = b;
}

static void free_remove(Blk *b) {
    Blk **pp = &heap.free;
    while (*pp && *pp != b) pp = &(*pp)->next_free;
    if (*pp) *pp = b->next_free;
}

#define BSIZE(b) ((b)->size & ~(size_t)1)
#define NEXTB(b) ((Blk *)((uint8_t *)(b) + BSIZE(b)))

void *emu_malloc(size_t n) {
    arena_init();
    size_t need = (n + HDR + ALIGN - 1) / ALIGN * ALIGN;
    if (need < sizeof(Blk)) need = 32;
    for (Blk *b = heap.free; b; b = b->next_free) {
        size_t bs = BSIZE(b);
        if (bs < need) continue;
        free_remove(b);
        if (bs - need >= 64) {          /* split */
            Blk *r = (Blk *)((uint8_t *)b + need);
            r->size = bs - need;
            r->prev = need;
            if (b == heap.last) heap.last = r;
            else NEXTB(r)->prev = r->size;
            free_insert(r);
            b->size = need;
        }
        b->size |= 1;
        return (uint8_t *)b + HDR;
    }
    size_t at = heap.brk;
    arena_commit(at + need);
    Blk *b = (Blk *)(arena + at);
    b->size = need | 1;
    b->prev = heap.last ? BSIZE(heap.last) : 0;
    heap.last = b;
    heap.brk = at + need;
    return (uint8_t *)b + HDR;
}

void *emu_calloc(size_t n, size_t sz) {
    void *p = emu_malloc(n * sz);
    memset(p, 0, n * sz);
    return p;
}

void emu_free(void *p) {
    if (!p) return;
    Blk *b = (Blk *)((uint8_t *)p - HDR);
    b->size &= ~(size_t)1;
    /* merge with the following block */
    if (b != heap.last) {
        Blk *n = NEXTB(b);
        if (!(n->size & 1)) {
            free_remove(n);
            if (n == heap.last) heap.last = b;
            b->size += BSIZE(n);
            if (b != heap.last) NEXTB(b)->prev = b->size;
        }
    }
    /* merge with the preceding block */
    if (b->prev) {
        Blk *pv = (Blk *)((uint8_t *)b - b->prev);
        if (!(pv->size & 1)) {
            free_remove(pv);
            if (b == heap.last) heap.last = pv;
            pv->size += b->size;
            if (pv != heap.last) NEXTB(pv)->prev = pv->size;
            b = pv;
        }
    }
    if (b == heap.last) {               /* give the top back */
        heap.brk = (size_t)((uint8_t *)b - arena);
        heap.last = b->prev ? (Blk *)((uint8_t *)b - b->prev) : NULL;
        return;
    }
    free_insert(b);
}

void *emu_realloc(void *p, size_t n) {
    if (!p) return emu_malloc(n);
    Blk *b = (Blk *)((uint8_t *)p - HDR);
    size_t have = BSIZE(b) - HDR;
    if (n <= have) return p;
    void *q = emu_malloc(n);
    memcpy(q, p, have);
    emu_free(p);
    return q;
}

/* ---------------------------------------------------------------- snapshots */
typedef struct {
    char magic[8];
    uint64_t stamp;         /* identifies the build */
    uint64_t arena_addr;
    uint64_t data_sz, bss_sz, heap_sz;
} SnapHdr;

static uint64_t build_stamp(void) {
    const uint8_t *base = (const uint8_t *)GetModuleHandleA(NULL);
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    return ((uint64_t)nt->FileHeader.TimeDateStamp << 32) ^ nt->OptionalHeader.SizeOfImage ^
           ((uint64_t)DATA_SZ << 16) ^ BSS_SZ;
}

int snapshot_available(void) { arena_init(); return 1; }

void snapshot_save(Snapshot *s) {
    arena_init();
    SnapHdr h = {"T7GSNAP", build_stamp(), (uint64_t)(uintptr_t)arena, DATA_SZ, BSS_SZ, heap.brk};
    size_t need = sizeof h + DATA_SZ + BSS_SZ + heap.brk;
    if (s->cap < need) {
        free(s->buf);
        s->cap = need + ((size_t)4 << 20);
        s->buf = (uint8_t *)malloc(s->cap);
        if (!s->buf) fatal("out of memory for a snapshot");
    }
    uint8_t *o = s->buf;
    memcpy(o, &h, sizeof h); o += sizeof h;
    memcpy(o, DATA_LO, DATA_SZ); o += DATA_SZ;
    memcpy(o, BSS_LO, BSS_SZ); o += BSS_SZ;
    memcpy(o, arena, h.heap_sz);
    s->size = need;
    s->valid = 1;
}

void snapshot_load(const Snapshot *s) {
    if (!s->valid) return;
    SnapHdr h;
    memcpy(&h, s->buf, sizeof h);
    const uint8_t *i = s->buf + sizeof h;
    arena_commit(h.heap_sz);
    memcpy(DATA_LO, i, DATA_SZ); i += DATA_SZ;
    memcpy(BSS_LO, i, BSS_SZ); i += BSS_SZ;
    memcpy(arena, i, h.heap_sz);
}

/* On disk: the header, then the payload in 4 KB pages, each preceded by a
   flag byte (0: all zero and omitted, 1: stored). */
#define PAGE 4096
int snapshot_write_file(const Snapshot *s, const char *path) {
    if (!s->valid || !arena_fixed) return -1;
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    fwrite(s->buf, sizeof(SnapHdr), 1, f);
    static const uint8_t zero[PAGE];
    for (size_t o = sizeof(SnapHdr); o < s->size; o += PAGE) {
        size_t n = s->size - o < PAGE ? s->size - o : PAGE;
        uint8_t flag = memcmp(s->buf + o, zero, n) != 0;
        fputc(flag, f);
        if (flag) fwrite(s->buf + o, 1, n, f);
    }
    int ok = !ferror(f);
    fclose(f);
    if (!ok) { remove(tmp); return -1; }
    remove(path);
    return rename(tmp, path) == 0 ? 0 : -1;
}

int snapshot_read_file(Snapshot *s, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    SnapHdr h;
    if (fread(&h, sizeof h, 1, f) != 1 || memcmp(h.magic, "T7GSNAP", 8) ||
        h.stamp != build_stamp() || h.arena_addr != (uint64_t)(uintptr_t)arena ||
        h.data_sz != DATA_SZ || h.bss_sz != BSS_SZ || h.heap_sz > ARENA_RESERVE) {
        fclose(f);
        return -2;
    }
    size_t need = sizeof h + DATA_SZ + BSS_SZ + h.heap_sz;
    if (s->cap < need) {
        free(s->buf);
        s->cap = need + ((size_t)4 << 20);
        s->buf = (uint8_t *)malloc(s->cap);
        if (!s->buf) { fclose(f); s->cap = 0; s->valid = 0; return -2; }
    }
    memcpy(s->buf, &h, sizeof h);
    for (size_t o = sizeof h; o < need; o += PAGE) {
        size_t n = need - o < PAGE ? need - o : PAGE;
        int flag = fgetc(f);
        if (flag == 1) {
            if (fread(s->buf + o, 1, n, f) != n) { fclose(f); s->valid = 0; return -2; }
        } else if (flag == 0) memset(s->buf + o, 0, n);
        else { fclose(f); s->valid = 0; return -2; }
    }
    fclose(f);
    s->size = need;
    s->valid = 1;
    return 0;
}

/* ---------------------------------------------------------------- run-ahead snapshots */
/* The same contents as snapshot_save, but kept as a mirror of the whole
   committed arena: after the first full copy, a save copies only the pages
   written since the last save or load, and a load puts back only the pages
   written since the save. Only for run-ahead (it is not a file format). */
static void **ww_pages;
static size_t ww_cap;

static size_t dirty_pages(void) {
    size_t need = committed / 4096 + 1;
    if (ww_cap < need) {
        free(ww_pages);
        ww_cap = need;
        ww_pages = (void **)malloc(ww_cap * sizeof(void *));
    }
    ULONG_PTR count = ww_cap;
    ULONG gran = 0;
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, arena, committed, ww_pages, &count, &gran) != 0) return (size_t)-1;
    return (size_t)count;
}

void snapshot_fast_save(Snapshot *s) {
    arena_init();
    size_t need = DATA_SZ + BSS_SZ + committed;
    uint8_t *mirror;
    if (!write_watch || !s->valid || s->size != need) {
        if (s->cap < need) {
            free(s->buf);
            s->cap = need;
            s->buf = (uint8_t *)malloc(s->cap);
            if (!s->buf) fatal("out of memory for a snapshot");
        }
        memcpy(s->buf, DATA_LO, DATA_SZ);
        memcpy(s->buf + DATA_SZ, BSS_LO, BSS_SZ);
        memcpy(s->buf + DATA_SZ + BSS_SZ, arena, committed);
        if (write_watch) ResetWriteWatch(arena, committed);
        s->size = need;
        s->valid = 1;
        return;
    }
    memcpy(s->buf, DATA_LO, DATA_SZ);
    memcpy(s->buf + DATA_SZ, BSS_LO, BSS_SZ);
    mirror = s->buf + DATA_SZ + BSS_SZ;
    size_t n = dirty_pages();
    if (n == (size_t)-1) { memcpy(mirror, arena, committed); return; }
    for (size_t i = 0; i < n; i++) {
        size_t off = (size_t)((uint8_t *)ww_pages[i] - arena);
        memcpy(mirror + off, arena + off, 4096);
    }
}

void snapshot_fast_load(const Snapshot *s) {
    if (!s->valid) return;
    memcpy(DATA_LO, s->buf, DATA_SZ);
    memcpy(BSS_LO, s->buf + DATA_SZ, BSS_SZ);
    const uint8_t *mirror = s->buf + DATA_SZ + BSS_SZ;
    size_t mir = s->size - DATA_SZ - BSS_SZ;
    size_t n = write_watch ? dirty_pages() : (size_t)-1;
    if (n == (size_t)-1) {
        memcpy(arena, mirror, mir < committed ? mir : committed);
    } else {
        for (size_t i = 0; i < n; i++) {
            size_t off = (size_t)((uint8_t *)ww_pages[i] - arena);
            if (off + 4096 <= mir) memcpy(arena + off, mirror + off, 4096);
        }
    }
    if (write_watch) ResetWriteWatch(arena, committed);   /* the copy itself wrote them */
}

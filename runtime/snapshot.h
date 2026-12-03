/* Save states.

   Everything the emulated machine is made of lives in one of three places,
   so a snapshot is three memory copies:

   * the static variables of the emulation modules (cpu, interp, os9, cdfm,
     audio, fmv, video), which EMU_STATE_BEGIN places in the .emd/.emb linker
     sections;
   * the emulation heap: a fixed-address arena that holds the 68000 address
     space, the MPEG decoders, display tables, sound buffers and so on.
     Emulation code allocates with emu_malloc and friends, never malloc;
   * nothing else. Host state (window, GPU, audio device, input devices,
     settings, log) stays outside, so a restore never touches it.

   The executable is linked at a fixed base and the arena is reserved at a
   fixed address, so pointers inside a snapshot stay valid between runs of the
   same build. That is what lets quicksaves be kept on disk. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef _MSC_VER
#define EMU_STATE_BEGIN __pragma(data_seg(".emd$m")) __pragma(bss_seg(".emb$m"))
#define EMU_STATE_END   __pragma(data_seg()) __pragma(bss_seg())
#else
#define EMU_STATE_BEGIN
#define EMU_STATE_END
#endif

void *emu_malloc(size_t n);
void *emu_calloc(size_t n, size_t sz);
void *emu_realloc(void *p, size_t n);
void  emu_free(void *p);

typedef struct {
    uint8_t *buf;
    size_t size, cap;
    int valid;
} Snapshot;

int  snapshot_available(void);          /* the arena got its fixed address */
void snapshot_save(Snapshot *s);
void snapshot_load(const Snapshot *s);
int  snapshot_write_file(const Snapshot *s, const char *path);
int  snapshot_read_file(Snapshot *s, const char *path);   /* 0 ok, -1 missing, -2 other build/corrupt */
void snapshot_fast_save(Snapshot *s);    /* run-ahead: copies only pages written since the last call */
void snapshot_fast_load(const Snapshot *s);

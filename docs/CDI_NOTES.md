# CD-i / CD-RTOS notes for static recompilation

These are facts worked out while porting *Link: The Faces of Evil* and then
*The 7th Guest*. The Green Book (CD-i Full Functional Specification, May 1994)
describes the APIs but mostly omits numeric codes. The codes below were
inferred from the games' library wrappers and the parameter lists in the spec.
An entry marked *(seen)* was confirmed by actual use in a game. The sections
from "The 7th Guest" onward cover what that port added: the Digital Video
cartridge, the kernel details it relies on, and the timing model.

## Disc and boot

* Sectors are raw 2352 bytes, Mode 2: sync (12), header (4), subheader
  (file, channel, submode, coding, ×2), then data. Form 1 carries 2048 bytes
  and Form 2 carries 2324 (audio uses 2304).
* The disc label is at LSN 16 (`"CD-I "` at data offset 1). The application
  identifier at label offset 574 names the boot module, for example `cdi_link`.
* Real-time files (`.rtr`, `.rtf`) have file number ≥ 1. Their directory size
  counts only that file's sectors, and padding sectors use file number 0.
  Empty sectors (submode with no V/A/D bit) can still carry EOR, trigger or EOF
  and **must be processed** for play-control purposes.

## OS-9 process start (what the runtime emulates)

* The kernel copies idata into static storage and applies irefs. The first
  table is code-relative (+module base) and the second data-relative (+data
  base).
* On entry, **a6 = static storage + 0x8000**, a5 = a7 = parameter area,
  a3 = module, d5 = parameter size and d6 = total memory.
* MPW-built programs (Link): idata begins with a jump table header
  `[size, a5 offset]` followed by `dc.w seg; jmp abs.l` stubs copied to
  `a5+0x20`. `jsr N(a5)` jumps to a stub in RAM, which costs one extra
  instruction (the runtime charges 12 clocks for it). Function names are
  present as MacsBug symbols after each function.
* Microware C programs (the Philips "bumper"): a6-relative data and calls of
  the form `movea.l #off,aN / jsr d8(pc,aN.l)`.

## Kernel behaviour the games rely on

* **Signals** are delivered asynchronously. Games busy-wait on flags that
  their intercept handlers set, so translated code must yield at backward
  branches.
* **F$Sleep and F$Wait clear the signal mask.** The standard pattern is
  "mask, start an operation, sleep".
* While an intercept routine runs, signals are masked. F$RTE restores the
  context and unmasks.
* F$Alarm `A$Cycle` (d1=2) with time bit 31 set means the time is in 1/256 s.
  Link's 16 Hz game tick is `0x80000010`.
* F$Fork + F$Wait: a forked child (for example the bumper) runs to completion
  while the parent waits. Asynchronous signal sources must target the process
  that requested them.
* Common system call numbers: F$Link 00, F$Load 01, F$UnLink 02, F$Fork 03,
  F$Wait 04, F$Exit 06, F$Send 08, F$Icpt 09, F$Sleep 0A, F$ID 0C, F$Time 15,
  F$UnLoad 1D, F$RTE 1E, F$TLink 21, F$SetSys 27, F$SRqMem 28, F$SRtMem 29,
  F$Alarm 56, F$SigMask 57, F$SRqCMem 5C, I$Create 83, I$Open 84, I$Delete 87,
  I$Seek 88, I$Read 89, I$Write 8A, I$ReadLn 8B, I$WritLn 8C, I$GetStt 8D,
  I$SetStt 8E, I$Close 8F.
* Error codes: E$BMode CB, E$MemFul CF, E$UnkSvc D0, E$EOF D3, E$PNNF D8,
  E$MNF DD, E$DevBsy FA.

## Devices and the CSD

* Games read `/nvr/csd`. It holds text Device Status Descriptors of the form
  `type:name:params` ending in CR. Types:
  * 1 is the CD control unit (`/cd`);
  * 2 is the audio processor (`/ap`);
  * 3 is video (`/vid`, with `LI="525"` or `"625"`);
  * 4 is NVRAM (`/nvr`, `SZ#8`);
  * 5 is the pointer (`/ptr`, `CL="d"` for a manoeuvring device).
* GetStat 0x43 on `/nvr` returns free NVRAM bytes in d2 *(seen)*.

## CDFM (`/cd` files)

| SetStat | Code | Notes |
|---------|------|-------|
| SS_Play | 0x2D | a0 = PCB *(seen)* |
| SS_Abort | 0x31 | *(seen)* |
| SS_Seek | 0x30 | |
| SS_Enable / SS_Disable / SS_Cont / SS_Stop / SS_Pause | 0x39 / 0x38 / 0x37 / 0x36 / 0x33 | probable numbering |

* **PCB:** Stat.w, Sig.w, Rec.l, Chan.l, AChan.w, then CIL pointers for video,
  audio and data.
  * PCB_Sig is sent on EOR, trigger and finish.
  * Rec is decremented on each EOR, and the play ends when it reaches 0.
* **PCL:** Ctrl.b, res, SMode.b, Type.b, Sig.w, Nxt.l, Buf.l, BufSz.l (in
  sectors), Err.l, res.w, Cnt.l.
  * When the buffer fills, Ctrl bit 0 is set, the CIL entry advances to Nxt,
    and PCL_Sig is sent.
  * A full PCL that comes round again is an overrun. That ends the play with
    an error.
* Plays run at 75 sectors per second (1×). Audio sectors whose channel is in
  AChan go to the audio processor. Otherwise they go to the audio CIL.

## Audio (`/ap`)

* SS_SM = 0x3B. These are SetStat unless marked GetStat:
  * Creat 0 (coding, groups) returns the id and a0 = data;
  * Out 1 (id, a0 = asynchronous status block);
  * Off 2;
  * Close 3;
  * Info 0 is GetStat and returns a0 = descriptor.
* **SM_Out on a busy processor queues the new soundmap** to start when the
  current sector finishes. Games double-buffer music this way and pace
  themselves on the completion signal (ASY_Sig), so completions must be
  sample-exact.
* SS_SC = 0x3D, SC_Atten d3: bytes 2 and 0 are the direct paths (L→L, R→R),
  bytes 3 and 1 the cross paths. 0xFF is off.
* ADPCM coding byte:
  * bits 0-1 select stereo (01 = stereo);
  * bits 2-3 select the rate (00 = 37.8 kHz, 01 = 18.9 kHz);
  * bits 4-5 select the sample size (00 = 4-bit, 01 = 8-bit).

  A sound group is 128 bytes: 16 parameter bytes (copies at 4..11) followed by
  112 data bytes. The filter coefficients are the XA ones.

## Video (`/vid`)

* SS_DC = 0x56 (d2 = function):

  | Code | Function | Code | Function |
  |------|----------|------|----------|
  | 0 | CrFCT | 0xA | WrLI |
  | 1 | RdFCT | 0xB | DlLCT |
  | 2 | WrFCT | 0xC | FLnk |
  | 3 | RdFI | 0xD | LLnk |
  | 4 | WrFI | 0xE | Exec |
  | 5 | DlFCT | 0x11 | SSig |
  | 6 | CrLCT | 0x12 | Relea |
  | 7 | RdLCT | 0x1B | PRdLCT |
  | 8 | WrLCT | 0x1C | PWrLCT |
  | 9 | RdLI | | |

  Seen: 0, 2, 4, 6, 7, 0xA, 0xC, 0xD, 0xE, 0x11 and 0x1C. 0xF and 0x13 are
  probably Intl and SetCmp; they're ignored.
* LCT line numbers are in UCM coordinates: normal-resolution tables hold half
  the lines. "P" variants use physical lines.
* A high-resolution LCT (CrLCT d5 = 1) has one entry per *frame* line, so a
  field consumes two of its lines for each displayed line. The renderer
  outputs all 480 frame lines: it steps hi-res tables every line and normal
  ones every other line, repeating that decoded line. The 7th Guest uses
  474-line hi-res tables, with the FCT linking to line 40 and the image on
  lines 88–471 (384 lines, one VSR per line). That puts stills on frame
  lines 48–431, around the FMV window on lines 64–415.
* SS_GC = 0x52: Pos 0, Show 1, Hide 2, Ptn 3, Col 4, Org 5, Blnk 6.
  Coordinates are high resolution (768×480).
* SS_PT = 0x59: Coord 0 (GetStat) returns d0 = buttons (bit 15 = active) and
  d1 = H:V. SSig 1, Relea 2, **Pos 3, Org 4** (note this order).
* Video interrupts come only from DCP instruction `$60`. DC_SSig counts them.
* DCP opcodes:

  | Opcode | Meaning |
  |--------|---------|
  | 10 | NOP |
  | 20 | link (driver-internal) |
  | 40 | display line start |
  | 60 | interrupt |
  | 78 | display parameters (RMS bits 0-1, 10 = run-length) |
  | 80-BF | CLUT entry within the current bank |
  | C0 | coding: CM0 bits 0-3, CM1 bits 8-11, NM bit 19, CS bit 22 |
  | C1 | transparency: TA bits 0-3, TB bits 8-11, bit 23 = no mix |
  | C2 | plane order |
  | C3 | bank |
  | C4 / C6 | transparent colour |
  | C7 / C9 | mask colour |
  | CA / CB | DYUV start values |
  | D0-D7 | mattes |
  | D8 | backdrop |
  | D9 / DA | mosaic |
  | DB / DC | ICF (0-63) |

* RL7: a byte with bit 7 set starts a run of colour b&0x7F whose length is the
  next byte (0 = to the end of the line). Otherwise the byte is a single pixel.
* DYUV deltas: 0,1,4,9,16,27,44,79,128,177,212,229,240,247,252,255.
* Colours are in studio range (black 16, white 235).
* Link draws sprites with **compiled sprite routines loaded from disc into
  RAM**. They run in the interpreter.

## The 7th Guest

### Disc and modules

* The disc holds `cdi_loader` (2 KB boot module), `cdi_t7g` (the game),
  `cdi_nodv` (by its name, the program for players without a DV cartridge; not
  examined) and `green`
  (624 MB). `green` is a single real-time file that interleaves scripts,
  images, ADPCM sound, MPEG video and MPEG audio. Every file has file
  number 1, so a file number doesn't mark real-time files on this disc.
* `cdi_loader` reaches `cdi_t7g` with **F$Chain** (0x05): the caller's process
  is replaced by the new module, keeping its ID. Its handler, signals and
  alarms are cleared.
* cdi_t7g calls most of its own routines through `jsr d16(a6)` into a table
  of `jmp abs.l` stubs in idata. The stubs are relocated by code-relative
  irefs, with a6 = static storage + 0x8000.
* Room logic runs on two interpreters inside cdi_t7g, with programs loaded
  from `green`:
  * a bytecode expression VM (dispatch at $10cd76; opcodes 0x100 and up;
    0x114 = literal, 0x118 = task variable, 0x119 = global G[n] at -22914(a6),
    0x105 = equals, 0x113 = parenthesis);
  * a sequencer of cooperative tasks (dispatch at $10c0d8; command 0 = no-op,
    3 = stop, 4 = goto, 8 = set global, 0x10 = if-not-goto with yield,
    0x12 = sleep N ticks, 0x56 = fade the music out and stop it).

### Kernel details it depends on

* **System globals.** Address 0 holds a pointer to the kernel's system global
  data. The game busy-waits on **D_Ticks** at offset 0x54 (100 Hz ticks) and
  also reads it with F$SetSys.
* **Intercept registers.** The handler takes the signal code from d1 as
  documented, but for MPEG audio signals it masks event bits out of **d0**
  (`and.w #$1f,d0` at $10e31c). The music service needs them to stop a track
  that is fading out when its data ends, so the runtime puts the signal code
  in d0 as well. With a stale d0 the track loops again, and the Quit/credits
  path waits forever on a black screen.
* **E$Overrun (0xF4).** Streaming music fills a short PCL ring on purpose. When
  a full PCL comes round, the play stops with 0xF4. The game then reads
  SS_Pos (GetStat 5), which must name the refused sector, and restarts the
  play there.
* **PCB status on EOR.** The play callback acts on PCB_Stat bit 0 (EOR). The
  AV-movie loader (play started at $110718, record count 2) treats the first
  record as a header: it starts the room script on that EOR, and the script's
  data is still arriving in the second record (see the timing model below).

### Digital Video cartridge (`/mv`, `/ma`)

* The CSD lists the cartridge as `90:/mv:` and `91:/ma:`. Both are opened as
  ordinary paths and driven with SetStat/GetStat. The codes come from the
  game's wrappers:

  | Code | MPEG video | Code | MPEG audio |
  |------|------------|------|------------|
  | 0x100 | MV_Abort | 0x11E | MA_Abort |
  | 0x101 | MV_BorCol (d3 = R:G:B) | 0x11F | MA_Close |
  | 0x103 | MV_Close | 0x120 | MA_Cntrl (d3 = attenuation, like SC_Atten) |
  | 0x107 | MV_Hide | 0x124 | MA_Play (a1 = PCL list, a4 = status, d6 = /mv path to sync with, or -1) |
  | 0x108, 0x10C, 0x111 | decoder set-up (ignored) | 0x125 | MA_Release |
  | 0x10E | MV_Play (a1 = PCL list, a4 = status, d6 = sync) | 0x126 | MA_Trigger |
  | 0x10F | MV_Pos (d3 = x:y, 768×480 units) | GetStat 0x138 | MA_Create (returns map id) |
  | 0x110 | MV_Release | | |
  | 0x112 | MV_Show | | |
  | 0x113 | MV_Trigger | | |
  | 0x114 | MV_Window | | |
  | GetStat 0x130 | MV_Create (returns map id) | | |
  | GetStat 0x131 | MV_Info (a0 = descriptor, picture size at +18) | | |

* **Data path.** The game starts an ordinary SS_Play whose video and audio
  CILs point into a ring of one-sector PCLs (a 2324-byte buffer with the PCL
  at +2324). It hands the same lists to MV_Play and MA_Play. The decoder takes
  each sector as soon as its PCL fills and gives the PCL back empty (Ctrl
  bit 0 and Cnt cleared). Each sector is one ISO 11172 system pack: video has
  coding 0x0F and audio 0x7F, and MPEG audio sectors carry the full
  2324 bytes.
* **Streams.** Video is 368×176 at 25 fps, shown at 2× width and one field line
  per picture line. Audio is MPEG-1 Layer II at 44.1 kHz and 192 kbit/s,
  switching between stereo and joint stereo frame by frame. A decoder must
  tolerate that switch: pl_mpeg's header check was relaxed for it.
* **Events.** A trigger value is "signal base | event mask". The driver sends
  `base | event`. The game uses base 0x8000 for video and 0xC000 for audio.
  * Video: bit 0 = error, bit 1 = picture shown (the game counts two before
    showing the window), bit 4 = last picture shown.
  * Audio: bit 3 = end of data, bit 0 = play complete. Send them as **two
    separate events**: the music service aborts the play on bit 3, so a bit 0
    sent with it reaches a handler that has already cleaned up. End of data
    must come when the sound has nearly finished playing. The real decoder
    buffers only a fraction of a second, and looping music restarts on that
    event.
* **Display.** ICM bit 18 (external video) puts the MPEG picture in place of
  the backdrop, behind both planes.

## Timing model used by the runtime

* Emulated time counts approximate **MC68000 clocks**: `tools/m68k.py`
  `insn_clocks` gives each instruction a cost from the 68000 timing tables
  (memory operands, movem per register, mul/div). The generator emits block
  sums with `CYC()`, and the interpreter charges a flat average
  (`INTERP_CLOCKS`). An `--interp` run therefore keeps a slightly different
  time base from a translated run, and its frames are not expected to match
  one for one.
* `CPU_HZ` is the effective clock, 10 MHz by default (`--cpu-mhz`). The
  SCC68070 runs at 15.5 MHz but takes more clocks per instruction than a 68000
  and shares the memory bus with the video, so its throughput is lower.
* **Why the speed matters.** The 7th Guest starts a sequencer task on a
  script about 30k instructions after the EOR that ends the header record,
  while the sectors holding that script are still 40–90 ms away. On the real
  machine the data wins. On a CPU that is too fast, the task walks through
  zeroed memory (command 0 is a no-op) and then lands in the middle of the
  script when it arrives. Measured on one path: 8–16 MHz works, 25 MHz and
  above crashes. The earlier model, 4 million instructions per second, was
  equivalent to about 40 MHz.
* Video fields (60 Hz), CD sectors (75 Hz), alarms, D_Ticks and soundmap
  completions are scheduled on that clock. Pacing to the wall clock happens
  once per field.
* Translated code yields only at backward branches (`BUDGET`), and the
  interpreter yields by the same rule.

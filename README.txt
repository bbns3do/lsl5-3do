Leisure Suit Larry 5 for the 3DO - 1.0b (initial beta)
=====================================================

An SCI1 interpreter in portable C89 that runs LSL5's original compiled scripts
and VGA resources, with a 3DO (Portfolio) platform layer.  Music is the MT-32
score, pre-rendered and streamed from disc.

Controls
  D-pad          pointer (L / R shoulder: faster)
  A              click
  B              right click (cycle the action)
  C              Esc (icon bar)
  X              Tab (inventory)
  Start          Enter
The control panel's pointer-speed slider and volume are remembered in NVRAM.
Its ERASE button lists the saved files in the 3DO's memory (any game) and
deletes the one picked.

Layout
  src/      engine: res.c (resources, script patches), gfx.c (pictures, views,
            palette, fonts, windows), vm.c (bytecode VM), kernel.c (kernel
            calls), sound.c (sequencer timing and cues), savegame.c, lzrc.c
            (save packing), fileio.c (files kept in NVRAM), memmgr.c (ERASE
            screen), avoidpath.c (path finding)
  3do/      plat_3do.c (display, pad, disc and NVRAM), audio_3do.c (music
            streaming, sound effects), mem.s, Makefile, BannerScreen
  host/     Linux build for testing (scripted input, frame dumps)
  tools/    pack.py (game resources -> data/), mt32render.c + muspack.c
            (music -> data/MUSIC.PAK), mktitle.py + mkbbns.py (title card ->
            data/BBNS.555), lrrun.c + opera-seek.patch (headless emulator runs
            with CD seek-time emulation)
  data/     the files the game reads, ready to build
  assets/   title card source, Cinzel font (SIL OFL), banner image

Build
  3DO:   source <3do-devkit>/activate-env    (or put its bin/ folders on PATH)
         make -f 3do/Makefile                 -> build3do/lsl5.iso
  Linux: mkdir -p build && make -f Makefile.host

Rebuilding data/ from the game source (only needed if it changes)
  python3 tools/pack.py <leisure-suit-larry-5-main> data
  for each song with an MT-32 track and no digital sample:
      MONO=1 mt32render MT32_CONTROL.ROM MT32_PCM.ROM data/1.PAT data/<n>.SND m16/<n>.MUS
  muspack data/MUSIC.PAK m16/*.MUS
  python3 tools/mktitle.py && python3 tools/mkbbns.py
The MT-32 ROMs and the 3DO BIOS are not included.

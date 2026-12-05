# Call_Of_Duty_World_At_War_Recomp: notes

How the port of *Call of Duty: World at War* (PS2, NTSC-U, `SLUS-21746`) is made, stage by stage, and what each stage
found. Written as the work goes, so a session can pick up cold. Addresses are EE virtual addresses in `SLUS_217.46`.

## The disc

- `SYSTEM.CNF`: `BOOT2 = cdrom0:\SLUS_217.46;1`, `VER = 1.00`, `VMODE = NTSC`. Executable 4,121,756 bytes, SHA-1
  `37548378dbbbee40d0f2d38b592450de38f63bb9` (checked by `scripts/extract_iso.sh` and `tools/cod5_prepare.py`).
- The title: the title screen's logo reads "Call of Duty: World at War – Final Fronts" (the menu text,
  `MISC/MENU/MENU_AM.ASR`, says "Call of Duty: World at War"), developed by Rebellion Liverpool
  (thanks to Treyarch and Activision in the credits); the save data calls itself "Call Of Duty 5". The engine is
  Rebellion's **Asura** (C++ classes `Asura_PS2_*`, files starting with the `Asura   ` magic).
- 252 entries. `ENVS/SP/`: 14 single-player levels, each `Ln_NAME.PS2` (~20 MB, Asura chunks `RSFL`, `RSCF`, ...) and
  `.AM` / `.FR` (6-10 MB, chunks `DLLT` "Default"/"Speech": the American and French dialogue). No multiplayer folder.
- `FMV/NTSC/`: `L1..L9`, `L11..L14.PSS` (there is **no `L10.PSS`**), `REBEL.PSS` (Rebellion's logo), `ATTRACT.PSS`,
  `ACTIVISI.PSS`.
- `GUIMENU/*.GUI` (Asura chunks, `MAINMENU.GUI` 4.8 MB with its textures named `\graphics\frontend\bgs\bg_title.tga`...),
  `GRAPHICS/*.ASR`, `*.TM2`, `FONTS/NTSC_FON.ASR`, `TEXT/AMERICAN.ASR`, `FRENCH.ASR`, `MISC/*.ASR`, `SOUNDS/` (`.MIC`
  streams: a 0x40-byte header then audio), `MCICON/COD5.ICN`.
- `IRX/`: `IOPRP310.IMG`, `LIBSD`, `MCMAN`, `MCSERV`, `PADMAN`, `SIO2MAN`, `SDRDRV`, `CDVDSTM`, `STREAM`, `LGKBM`.

## The executable

- One LOAD segment 0x100000..0x4d9c98 (memsz to 0x59af4c). Sections kept, symbols stripped. `.text` 0x100000..0x46d320,
  `.vutext` 0x46d320..0x480310 (VU microcode, flagged ALLOC|EXECINSTR: `tools/cod5_prepare.py` clears EXECINSTR so
  bozo-recomp does not read it as MIPS), 54 `.DVP.overlay` sections (VU overlay tables), `.data`, `.sndata` 0x4a7d80,
  `.rodata`, `.sdata`, `.sbss`, `.bss`.
- SDK libraries 3.1.0 (`PsIIlib* 3100`: cdvd, dma, mc, pad, scf, sdr, vu0).
- **`.sndata` is an SN Systems DLL header** (`SNR2`): the main program exports 0x47 symbols (table at 0x4a84d4, 12-byte
  entries: name pointer, value, info) for the one DLL the game links at run time, and imports two from it
  (`sceMpegInit`, `PlayInternal__13Asura_PS2_FMVPCcf`, value 0 until the DLL is linked). The exported names and
  addresses are the game's own: they are in `recomp/cod5_symbols_reviewed.txt`. Note: the export `sceSifSetDma` is the
  SDK 3.1 wrapper at 0x439160 (DIntr, 0x439098, EIntr); the syscall 0x77 itself is at 0x436b20 (the matcher's name).
- Asura's allocator is the game's own: `malloc` 0x242a48, `free` 0x242a88, `memalign` 0x242ac8 (exports). Kept as game
  code (`recomp/cod5_guest_names.txt`).

## Code images: the main ELF and one DLL

Every non-stream file of the disc (93) was scanned for `SNR2` and `.rel` names: only `SLUS_217.46` and
`MISC/MPEG_DLL.ASR`. The level files are data.

`MISC/MPEG_DLL.ASR` = an Asura archive (`FNFO`, `RSCF` "ps2_ee_release/ps2_mpeg.rel") holding an **SN Systems
relocatable DLL** (`SNR2` at file offset 0x58; code from 0x158; ~70 KB): the movie player. It links the SDK's libmpeg
and libipu 3100 and Asura's `Asura_PS2_FMV::PlayInternal`, and imports ~70 names from the main program (`sceCdSt*`,
`sceGs*`, `sceSif*`, Asura GS/render/input statics). Loader: 0x245590 loads `Misc\mpeg_dll.asr` (0x130a78) unless the
module named `ps2_mpeg` (0x244338) is already there; 0x2455c8 unloads it (0x244570). SN's linker is at 0x424258
(prints `###DLL:Loaded %08x %08x %08x %08x %s`), 0x4243a0 unloads (`###DLL:Unloaded`). The DLL is relocated wherever
the heap put the file: its load address is not fixed.

The main program reaches the DLL through `Asura_PS2_FMV::Play` (0x245450): its `jal 0` at 0x245540 is the import the
SN linker patches to `PlayInternal`. The movie wrapper (0x41fd40..) loads the DLL (0x245590), plays, unloads.
The DLL is never loaded (0x245590 answers 0), and `Play` is replaced by a native player (`runtime/cod5_movie.cpp`):
- It reads the PSS from the disc image and demuxes it itself.
- Video goes to BozoEngine's MPEG-2 decoder (FFmpeg), and each picture is drawn as the whole frame for two game frames
  (`bozo::port::frameEnd` from inside the override).
- Sound: private stream 1 holds one sub-stream per language (`0xff 0xa0 0 n`). The logos carry three identical ones,
  the level movies two that differ; sub-stream 0 (English) goes to the port's audio stream (`bozo::port::audioStream`).
  Each track is Sony's PCM: SShd format 1, 48 kHz, stereo, left and right in 512-byte blocks.
- Start or Cross skips (a button already held when the movie starts does not count). `Play` then answers 1.
- Movies play when the run follows the host's clock (the window) or with `COD5_MOVIES=1`; `COD5_MOVIES=0` and headless
  runs skip them, so pad scripts that count frames from boot keep their timing.
- Save states are refused while one plays: its loop is native code with nothing to resume it from.

## Keyboard and mouse

- **Default layout**: the first time the window build runs it writes `input.ini` with a PC shooter's layout:
  - WASD on the left stick; the arrows on the D-pad, for the menus.
  - Left mouse: R1 (shoot). Right mouse: L1 (aim down the sights). Middle mouse or V: R3 (melee).
  - Space: Cross (jump, mantle; select in the menus). C or Left Ctrl: Circle (duck; hold for prone).
  - R or F: Square (reload, use). 1, 2, the wheel or Backspace: Triangle (change weapon; back in the menus).
  - G: R2 (frag grenade). Q: L2 (smoke grenade). Left Shift: L3 (run).
  - Enter or Escape: Start. Tab: Select.

  The buttons' meanings come from the game's own hints in `ENVS/SP/*.PS2`, whose button icons are characters
  0xe801..0xe814: 01 Cross, 02 Circle, 03 Square, 04 Triangle, then L1 L2 L3 R1 R2 R3 at 09..14. After the first run
  the file is the player's (F2's Controls tab).
- **Direct mouse aim**: the view's angles are in the object at [0x5980c0]: pitch at + 0x10, yaw at + 0x14, in radians.
  - Pitch runs from -1.3 (down) to 1.3 (up) under the stick; yaw grows to the right.
  - Found by RAM diffs (`--dump-ram`) of runs from the same state turning right, left, up, and not at all.
  - A yaw written there between frames turns the view at once and stays.
  - The window adds the mouse's motion there at each frame end: an SDL event watch, counting only while the window
    holds the mouse. 0.0022 rad a count, times `input.ini`'s sensitivity; invert_y flips it. `COD5_MOUSE_AIM=0`
    turns it off.
  - Off while the word at 0x4d8f38 is non-zero: 1 during the opening cutscene and while paused, 0 in play (0x4812ac
    is the pause alone). Motion in those moments is dropped, so the view does not jump when play resumes.

- **Hints with keys**: the hints draw a button as a character 0xe801..0xe814 followed by spaces that keep the icon's
  width ("Press    to jump"). The window build rewrites those texts in guest RAM (`KeyHints`, runtime/cod5_main.cpp):
  about once a second it searches RAM for the icons (a space or a text start before, spaces or the text's end after)
  and writes the first key or mouse button `input.ini` binds to that button over the icon and its spaces, then moves
  the rest of the text up (a text only gets shorter). "Press Spc to jump", "Press and hold RMB to use ADS", "Hold Shf
  to run". The texts live behind a pointer table whose place changes with each load, hence the search. An icon with no
  room for a whole name (the end of "Continue", Cross) stays. `COD5_KEY_HINTS=0` keeps the icons; `=1` also rewrites
  in `--hidden` runs.

## USB: LGKBM.IRX is not used

`IRX/LGKBM.IRX` is Logitech's USB keyboard/mouse driver (`LGTGlgkbm` 1.08.001, imports `usbd`). The executable never
names it: its IRX list (0x4b5670..) is `SIO2MAN, PADMAN, LIBSD, DBGSTREAM, STREAM, SDRDRV, MCMAN, MCSERV, CDVDSTM`, then
`cdrom0:\IRX\IOPRP310.IMG;1`; there is no `USBD.IRX` on the disc, and no keyboard/mouse string in the executable. A
leftover of Asura's IRX folder. Nothing USB is needed; PC keyboard and mouse will be native input mapped onto the
game's controls (a later step).

## IOP modules

- `LIBSD`, `SDRDRV` (Sony, 3100) and `STREAM.IRX` (Rebellion's `multi_streamer`: imports sysmem, intrman, ioman,
  sifcmd, sifman, stdio, sysclib, thbase, thsemap, timrman, libsd, cdvdman) are translated to C++ by
  `tools/cod5_bozo_audio.py` (BozoEngine's native IRX tools; STREAM: 262 functions, 0 rejected) and run by
  `runtime/cod5_audio.cpp`.
- `SIO2MAN`, `PADMAN`, `MCMAN`, `MCSERV`, `CDVDSTM`: answered at their EE libraries by BozoEngine.
- `DBGSTREAM.IRX` is named by the executable but not on the disc (a debug build's).

## Symbol map

`scripts/symbols.sh` with references EyeToy (`SCUS_973.19`), BoFDQ (`SLUS_204.99`), Dark Cloud, Onimusha, TMB (all SDK
2.x: our target is 3.1, so the close-code tiers are evidence to read). 313 functions named, 136 of the 278 the engine
answers. Not found yet: libmc (`sceMcInit`...), most of libpad (`scePadInit`, `scePadRead`), libdma's send/sync, a
few libcdvd (`sceCdSeek`, `sceCdStPause/Resume`), libgraph's load/store image.

## Drawing: Asura's deferred renderer talks to the DMA controller itself

No `sceDmaSend`: `Asura_PS2_DeferredRendering` (0x257ca8 `GetVifBuffer`, 0x257ef0 `SendDeferredRenderingBlock`,
0x258138 `WaitForDeferredRendering`, exported names) fills eight rotating blocks and writes the DMA registers:

- 0x257f98..: `D2_QWC = 0`, `D2_TADR = table[0x4f9078 + 4 * n] & 0x0fffffff`, `D2_CHCR = 0x105` (a GIF chain).
- 0x257fe8..: `D1_QWC = 0`, `D1_TADR = table[0x4f9058 + 4 * n]`, `D_STAT = 2`, `EnableDmac(1)`, `D1_CHCR = 0x1c5`
  (a VIF1 chain, TTE, its interrupt on).
- 0x258468..: a 5-qword GIF packet in the scratchpad (A+D: FBA_1, FBA_2, PABE, SCANMSK = 0) sent SPR -> GIF
  (`D2_MADR = 0xf0000000`, `D2_QWC = 5`, `D2_CHCR = 0x101`), then a `bc0f` loop until the DMA is done.
- GS privileged registers written at 0x258c94 (PMODE, DISPFB...).

Natively: those stores are native sites; the chains are walked in EE memory and drawn (runtime/cod5_gs.cpp, from
BoFDQ's), the VIF1 completion raised as the DMAC interrupt (`kernel().irq(true, 1)`).

- **The hints flickered (both display buffers drawn as one)**: Asura double-buffers (FBP 0 and 0x70) and its
  deferred renderer sends a frame's draws in DMA chunks while the next frame runs. How much of a frame's 2D (compass,
  hints, objective text) reached the GS by the end-of-frame publish depended on timing: the rest came at the start of
  the next publish, still drawing into the previous buffer, and was drawn under the next frame's 3D. Headless runs
  happened to get it all in one publish; the window, slower, mostly did not (no tutorial text in any capture). Now,
  while the game alternates buffers, a frame is held until the next publish, the draws still made into its buffer are
  added, and it is shown then (`completeFrame`, runtime/cod5_gs.cpp): one published frame later, as the console shows a
  buffer at the flip after it was drawn.

## Boot, stop by stop (headless, muted)

Each line: what stopped the run, and what answers it now.

1. `syscall 116` (SetSyscall) in the SDK's kernel patches: `InitSys` is 0x43cae0 (crt0 calls it at 0x1001e8), named in
   `recomp/cod5_symbols_reviewed.txt` so BozoEngine answers it.
2. `syscall 122` (sceSifGetReg) in `sceSifSyncIop` (0x43c710): named.
3. libcdvd's S-command bind loop: `sceCdGetDiskType` 0x427ee0 (S-command 3), `sceCdGetError` 0x427fa0 (4),
   `sceCdReadClock` 0x428110 (1), `sceCdSync` 0x427378 and `sceCdSyncS` 0x427418 (EyeToy's code) named.
4. SDK 3.1's libcdvd has an "OLD DiskReady" (0x4278c8, server 0x8000059a, the matcher's `sceCdDiskReady`) and a "NEW
   DiskReady" (0x427ae0, server 0x8000059c) that the game calls: answered by the port (2, ready).
5. The IRX: the game loads them by path (`sceSifLoadStartModule`, `cdrom0:\IRX\*.IRX;1`) after IOPRP310; LIBSD,
   SDRDRV and STREAM start as translated images, the rest are answered at the EE. (`sceSifLoadModuleBuffer` is also
   overridden to name a module from the bytes sent to IOP memory, should a buffer load come.)
6. STREAM.IRX reads the disc through cdvdman: `CompiledLibraries::useNativeDiscFiles()`.
7. STREAM.IRX binds the **EE** RPC service 0x12344321 in a loop that never blocks, and calls command 0 at once. The game
   registers it from thread 0x277b20 (handler 0x277c58, buffer 0x4ed500) and waits in `sceSifRpcLoop`.
   `runtime/cod5_sif.cpp` (from JC2's): the service is bindable from the start; each call runs the game's recompiled
   handler at once on a context of its own (the registering thread's gp and the bottom of its stack; before the
   registration, the main thread's).
8. `sceGsResetPath` (0x4244d8, EyeToy's code) named.
9. Native-graphics mode refuses every graphics register access that is not a native site: opt-in
   (`COD5_NATIVE_GRAPHICS=1`), as JC2. By default BozoEngine's I/O library completes the DMA registers and
   `Libraries::dmaStarted` gives `runtime/cod5_gs.cpp` each started chain.
10. libdev's VIF/VU helpers (`FBRST`, `VPU-STAT` through `cfc2`/`ctc2 $28/$29`): VIF0 reset 0x4258f8, VIF1 reset
    0x425930, VU0 reset 0x4256e8, VU1 reset 0x4257f8, FBRST bit setters 0x425760 / 0x425870, status reads 0x425790 /
    0x4258a0 (idle), breaks 0x425700 / 0x425810: answered by the port.
11. VU0 microprogram 0x210: Asura's VU0 image (VIF MPG at 0x46d3cc, 92 pairs, sent by the VU0 init 0x244820 through the
    pointer at 0x481530) translated by `tools/cod5_vu0_gen.py`; entries 0x0, 0xe0, 0x1c0, 0x210 (set in CMSAR0 by
    `ctc2 $27` before each `vcallmsr`). The VU1 init (0x264f20) uses the table at 0x4819d0 of the other 10 images.
12. "No game frame ended": the game ran 123 frames, but paces itself on COP0 Count (0x14b330: busy loop with
    `RotateThreadReadyQueue`, clock rate 294.912 MHz, 60 Hz target) and calls `sceGsSyncV` only when a vsync flag
    (gp - 0x77b8) is set. Asura's end of frame (0x259618: WaitForDeferredRendering, Flip 0x258ec8, the next block sent)
    is now the port's frame boundary: the draws are published and the engine frame ends there.

## Running it (bring-up)

- `--mute` must not be used: BozoEngine then never calls `Libraries::audioProvider`, which is also what advances the
  IOP modules, so STREAM.IRX never reads and Asura's streamer waits for ever (0x26a1f0, after the profile is chosen).
  The headless runner opens no audio device and `codwaw --hidden` (offscreen captures) opens none either: both stay
  silent without `--mute`.
- Sound: `--wav FILE` records the mixer's output (headless too, no device opened); the menus' music starts ~24 s from
  boot and level 1's sound from the save state on. Checked by numbers only so far (spectral flatness 0.05..0.15:
  tonal, not noise; no clipping in the sampled windows), then by ear: right.
- Pictures: `build/bozo/codwaw.exe --hidden --frames N --capture-dir DIR --capture-frame F ...` (offscreen).
- Traces: `COD5_GS_TRACE=1..3` (draws per frame, DMA starts, IMAGE packets), `COD5_DRAW_AT=<publish>` (one frame's
  draws), `COD5_DEBUG_QUAD=1`, `COD5_TEX_TRACE=1`, `COD5_TEX_DUMP=<dir>`, `COD5_TRACE_SIF=1` (the EE service the
  stream driver calls), `COD5_TRACE_RPC=1` (the game's calls to the IOP modules), `COD5_THREADS_AT=<frame>`.
- Front end to the main menu: `tests/route_main_menu.pad` (`--pad-script`; frames of the unmuted run): memory card
  check, the autosave notice (Continue), the logos (ACTIVISI.pss, Rebel.pss: not played yet), the title screen
  ("Press START button", ~frame 3700), START, "No save data" (Continue), Select Profile, Profile A, "No save data"
  again (Continue), the **main menu** (CAMPAIGN / OPTIONS, ~frame 6300), Campaign → New Game (~7600).
  The attract movie (Attract.pss) is asked for on the title screen after a while.

## Level 1 and the 3D (work in progress)

Route: `tests/route_main_menu.pad` to Campaign, then Cross on New Game and the screens after it (~frame 7700 on);
`FMV/NTSC/l1.pss` is asked for at ~8160 (skipped) and the level loads (L1_GCAN). Save states are the quickest way in
(`--save-state ... --save-state-at N`, `--load-state`); they are kept outside the repository.

Save states and the drawing: until 2026-12-04 a state held the sound alone (the port's section); the GS memory, the
CLUT buffer and the GS / VU1 registers were not saved (`cod5::tex::state` and `cod5::vu1::state` existed, unregistered),
so a load drew with whatever the new run had uploaded since. They now follow the sound inside the `cod5` section: the GS
registers (both drawing stages drained first; a load drops the frame being built), GS memory with its CLUT buffer,
CBP0 / CBP1, TEXCLUT and TEXA, and VU1. A state from before (the sound alone) still loads: the drawing starts empty, as
it did. A state grew from 37.8 to 42.0 MB. Checked: saved at frame 10900 of level 1, loaded, frame 11000 is the straight
run's (the HUD, the tutorial text, the 3D), and `level1.state` (the old layout) loads.

Level 1 played by pad script from `level1.state` (each step a short run saving a state for the next): forward from the
first view to the target range (the compass's star on its centre there), Square at the table picks up the M1 Garand
("Objective Complete", the ammo counter, the next objective: shoot the scarecrows' helmets), L1 aims down the sights,
R1 fires (8 rounds down to 4). The compass leaves the HUD once the tutorial's texts are done, as in PCSX2. The right
stick turns fast: 6 frames held turn ~90 degrees.

Memory card saves (2026-12-04, `--card-dir`): the route above never writes the card. The first "No save data" screens
are passed with Continue, so no save is created and autosave stays off. Saving is done from the pause menu: START,
**Save Progress**, Yes. That shows "Checking memory card..." and then "Save successful.", and writes
`mc0/BASLUS-21746COD501/` with the icon (79860 bytes), `icon.sys` (964) and the profiles `PRO_A_CP` / `PRO_B_CP` /
`PRO_C_CP` (175660 each). A new run from boot on that card shows the autosave notice in place of "No save data". After
START, the card is checked, the data loads ("Load successful.") and the main menu appears. Campaign then shows
**Resume Game**, and New Game asks before it overwrites the progress. Resume Game loads the card again, asks for the
difficulty and starts level 1 without the intro movie. Not checked yet: the autosave at checkpoints once a save exists.

Test cheats (`runtime/cod5_cheats.cpp`, off unless asked for). The retail executable still holds Asura's developer
console. Its command names and help texts are UTF-16 at 0x4c2400..0x4c6000: GodMode, InfAmmo, MissionSuccess, Map,
GiveWeapon, FlyCam and more. A retail PS2 has no way to reach it.
- `COD5_CHEATS=god,friends,ammo`: the console's toggles are bytes of the profile options at 0x52e200 (a static global).
  They are + 0xe88 god mode, + 0xe89 god mode for friendlies and + 0xe8a infinite ammo. The damage functions (0x340a..,
  0x342d..) return early while + 0xe88 is set. The port sets the bytes every frame. Checked: infinite ammo (two shots,
  the clip stays at 8; 6 without the cheat). God mode is not checked yet: the part of level 1 that was played has no
  damage.
- `COD5_CONSOLE=<frame>:<command>`: a console command, run at Asura's end of frame. Each command is a function that
  takes one argument (non-zero: print its help); the port calls it with 0, on a copy of the game thread's context
  (BozoEngine kernel.md section 3b). Commands: MissionSuccess (0x3171f8), MissionCutscene (0x317690), Checkpoint,
  Respawn, Restart. Checked: MissionSuccess in level 1 shows "Mission Successful", offers the save, then "Continue to
  next level". FlyCam (0x317ad0) changed nothing visible and is left out.
- `COD5_POKE=<frame>:<addr>=<value>`: a word written at a frame's end; the address can follow pointers
  (`5980c0>70>14`).

Found by RAM diffs, for later: the current weapon's clip and reserve are at [player + 0x75c] (+ 0, + 4), where the
player block is [[0x5980c0] + 0x68]. A copy of the player's position (x, height, z) is at [[0x5980c0] + 0x70] + 0x14.
The game rewrites that copy every frame from a source that RAM, the scratchpad and VU0 memory do not hold in the same
form, so a teleport is not possible yet.

Level 2 (Betio), reached with MissionSuccess in level 1 and "Continue to next level" (~frame 13900; `FMV/NTSC/L2.pss`
skipped):
- **The load stalled**. Asura's deferred renderer (0x257d40..) waits for VIF1 once its queue is empty: D_PCR = 2, then
  BC0F until CPCOND0. BozoEngine's model of CPCOND0 counts a completion only until a FlushCache or a D_STAT store
  clears it. Loading level 2 reached the wait with VIF1's completion forgotten, so BC0F spun until the watchdog
  ("no game frame ended for 600 fields", pc 0x257dc8). The I/O library completes every transfer as it starts, so the
  port now says so (`Registry::transfersAlwaysDone`, `runtime/cod5_port.cpp`). The level 1 and front-end captures
  are byte for byte the same with it.
- **Red stripes 8 pixels wide over the whole frame in explosions**: Asura's depth fade. It reads the Z buffer as
  PSMZ16, draws it into the display buffer as PSMCT16 (FBMSK 0x3fff, sprites in 8-pixel columns) to put depth bytes in
  the frame's alpha, then reads the frame as PSMT8H through a CLUT, at vertex alpha 0x20. The port drew the 16-bit
  pass as colour: black in G and B, only R left. This is a trick of the GS's memory layout, like the glow's trick
  pages, so both passes were left out. The lookup is now drawn by depth (the Bastogne sky, below); the 16-bit pass
  stays out.
- Checked: the level loads and plays from the landing craft. Pushing the stick takes the player on with the M1
  Garand (HUD, compass), the explosions and smoke draw, and a plane flies over. `level2.state` (frame 16490, the boat
  at the beach) is kept outside the repository with the others.
- **The rifle drawn as sky, the HUD and the explosions missing**: two faults, one look.
  - Asura double-buffers (FBP 0 and 0x70) and sends a frame's draws while the next frame runs. In level 2 the next
    frame's first draws (the sky, then part of the scene into the other buffer) reached the GS before the end of frame.
    The port held the frame with those draws at its end, and they painted over the frame's last draws: the rifle, the
    HUD and the effects. Now, while the game alternates, the draws are queued and a frame is shown once the next one
    has begun: up to its last draw into its buffer before the first into the other. The rest waits for the next end of
    frame; if no frame is complete, the last picture stays.
  - Before the first-person weapon, and again at the next frame's start, Asura clears the lower half of the Z buffer
    by drawing into FBP 0x118 as PSMZ24: the Z buffer (ZBP 0xe0) 0x38 pages, 224 lines, down. The port drew that into
    an image of its own, so the rifle's Z stayed and the next frame's scene failed the depth test in the rifle's shape,
    showing the sky. Such a draw is now a depth write: its colour is the Z, its rows moved down, no colour written.
  - The level 1, rifle range and front-end captures are byte for byte the same with both. Loading level 2 now shows the
    "Betio Assault" title card instead of a stale frame.
- God mode checked: R2 throws a frag grenade, and dropped at the player's feet in the boat (looking down) it ends the
  run with "Mission Failed: You were killed by a Grenade". With `COD5_CHEATS=god` the same grenade gives the red
  damage screen and "Find cover before taking more damage", and the player lives. (L2 is the smoke grenade, Circle
  crouches.)
- The way out of the landing craft: turned about 135 degrees from the start, pushing forward with jumps takes the
  player over its side onto the reef; turned back toward the objective, onto the beach ("Checkpoint reached!") and up
  to the barbed wire under fire.

The rest of the campaign, each level reached with MissionSuccess and Cross on "Continue to next level"
(`COD5_CHEATS=god`): Betio Airfield, Codename: Forager, Mount Tapochau, Ettelbruck, The Race to Bastogne (the tank),
The Relief of Bastogne, Battle of Bure, The Rhine, Braunau am Inn, Typhoon of Steel and Shuri Castle each load (title
card, memory card save, "You have unlocked the second Campaign!" after level 3) and play: cutscenes, HUD, objectives,
checkpoints. After Shuri Castle the game saves and returns to the title screen. Not played through, and not compared
with PCSX2 yet. The blocky orange sky over the race to Bastogne is the sky dome's own sampling: TEX1 0xfb100000200,
MMAG and MMIN nearest, K -4.9, a 256 x 256 texture stretched about six times.
- **Mount Tapochau drawn nearly white**: the end of frame's horizon haze. Asura clears FBP 0xe0's alpha (the Z
  buffer's top byte: FBMSK 0x00ffffff, an opaque sprite with alpha 0), writes a gradient there over the horizon where
  the depth test passes, copies it into 0x180's alpha, and adds blurred copies of a grey fill weighted by it. The
  renderer gives an opaque draw alpha 1.0 unless `Material::frameAlpha` asks for the draw's own, so the clear made every
  pixel far and the grey covered the frame. Opaque draws into render targets now write their own alpha, as the GS
  does. Level 1's farm moves closer to PCSX2 (mean difference 10.8 -> 9.1 over the 34 pictures matched with
  `tools/pcsx2/compare.py`); the menus are unchanged.
- **Ettelbruck hazed down to a line across the middle**: the same chain. The gradient band (z 16, ZTST GEQUAL) is
  drawn into FBP 0xe0, the Z buffer itself as a frame, over the top 224 lines, so the GS tests it against the scene's
  Z and only the far pixels (sky, distant houses) take its alpha. The port drew 0xe0 into a render target with a
  depth buffer of its own, where every pixel passed: near soldiers in the top half were hazed and the haze stopped
  dead at line 230, and the snow in play looked washed out. A draw into a target at the Z buffer's address now sets
  `Material::frameDepth` (the target tests the main frame's depth; it takes the frame's size). Level 1's farm draws
  as before; the haze in the snow levels now sits on the horizon. FBP 0xe0 is also a 128-wide alpha-only buffer
  (FBW 2), the blob shadows' mask. Both were one image, sized by whichever was drawn first (the haze in every level
  so far, so the mask was drawn into a 512 x 448 image and sampled from its corner). Each is an image of its own now
  (keyed by FBW 8 / other), the mask at its 128 x 128: the edges of the soldiers' shadows on level 1's farm change by
  a pixel, nothing else.
- **The Rhine darkened and green**: its end of frame grades colour with another trick of the GS's memory. In the
  chain's base (0x150, FBW 8) FIX passes build the frame's grey in the blue channel (R, G, B x 0x2b, 0x2a, 0x2b in
  128ths), then each of the base's 56 pages is read back as PSMT8 (TBP = FBP, sprites starting at u 8, v 0: the
  blue byte, as PCSX2's channel shuffle reads it) through the CLUT into its own red, green and alpha (FBMSK
  0x00ff0000). A pass makes the base's colour its alpha (Cs x Ad), and the frame is mixed 45% toward it (blend
  0121, FIX 0x3a) before the weapon is drawn. The CLUT is the identity ramp, so the effect is a 45% desaturation. The
  port read the PSMT8 pages from texture memory, where the base's colour never is: the alpha stayed near 0 and the
  frame was darkened 45% with its green kept. Drawn now as one full-frame palette lookup (the renderer's
  `ImageProcessing::paletteSource`, weights 43, 42, 43, as the glow's) at the first page, the others left out. Only
  The Rhine changes among levels 7 to 13; level 1's farm is identical.
- **Codename: Forager slowed to a crawl in the foliage** (about 30 of 60 vblanks a second at its start, 4 to 6 in
  the grass and bushes: `PS2X_PROFILE` samples the GS stage's thread too). 80 to 90% of that thread was VU1 image
  0x47e08c entered at 0x128, the triangle loop of the ground / foliage pass, and its calls ran into the
  4 000 000-cycle guard (`COD5_VU1_TRACE=1` prints each call's number for `COD5_VU1_TRACE_CALL`). The loop (0x2b8 ..
  0x1270, `vi5` triangles, `vi7` down 12 quadwords each) sends a triangle to the clipper (0x1a50) while the z of its
  record's second quadword is below I = 10.0 (SUBi.z, FSAND 2): that z is the clip plane reached, and the clipper
  writes its triangles back above `vi7` (+24, `vi5` + 2) with it one higher. Every triangle was split at every plane:
  1, 1, 1, 2, 6, 16, 45, 115, 298, 780 triangles at planes 0 to 9 in the call traced. The clipper judges each new
  vertex twice (CLIP at 0x1ba8 and 0x1bf8) and stores both judgments with FCGET at 0x1c18, four pairs after the
  second CLIP; but the MADD at 0x1c08 stalls on ACC, and the translation's flag pipes (a slot per cycle, read 4 cycles
  later) were written only at the cycles a pair issued. The stalled cycles kept their slots' values from 4 cycles
  earlier, FCGET read the flags without the second judgment, and the new vertex looked outside a plane it was inside.
  `tools/cod5_vu1_gen.py` now fills a stall's skipped slots with the flags as they stand (MAC, status and clip, in
  the pairs whose pipes are kept). Forager holds 30 frames a second through the foliage, and its pictures are the
  same.

Found and fixed on the way:
- **VU1 program recognition**: Asura uploads its images over one another (the 17-pair image at 0 over the start of the
  2043-pair one), so micro memory as a whole matches no image. A call's program is the image whose words match micro
  memory from the called pair to the pair after its E bit (cached per micro memory version and entry).
- **MSCAL targets** are computed at run time and land anywhere: every pair of every image is a translated entry.
- **Speed**: five images read flags (FSAND 0x2, FMAND) and were translated on the exact soft-float arithmetic
  throughout (the level ran at a fraction of a frame per second; profile: 57% in vu1_473f3c, 35% in the exact ops).
  Every pair is now on the fast path; each fast FMAC operation sets the MAC zero/sign bits and the status Z/S
  (`fastFlags`): what Asura's clip and facing tests read. Underflow/overflow read as clear.
- **VIF1 with TTE**: a tag's lower 64 bits are dropped and its upper two words stay in line with the data. The reader
  from BoFDQ put two zero words in their place, which an UNPACK spanning a tag took as data: everything after was
  misread (BASE 0xf72, MSCAL 0x2114...) and VU1 programs ran away. Each word keeps its lane so DIRECT starts at a qword.
- A runaway VU1 loop (4 million cycles in one call) stops the program and is reported, rather than holding the game.
- Other render targets: in a level Asura also draws into three 128-wide alpha-only buffers (FBP 0xe0, 0xe8, 0xf0:
  shadow/stencil) and FBP 0x118 as Z24 (a depth pass). Only FBP 0 (the display) is drawn for now.
- GIF: PRE sets PRIM in REGLIST too; an IMAGE packet's data may come in the next transfer; an XGKICK's packet is read
  at the next kick or the program's end.

- **Q timing / FMAC stalls**: the streaks were vertices multiplied by the previous vertex's Q (their X, Y scaled toward
  the screen's origin while their own Q was right: vu1_473f3c from 0x330 made 1,272 of 22,496 triangles bigger than the
  screen). The VU stalls on FMAC data hazards, so a DIV lands sooner in instructions than one pair a cycle says; the
  translator now models those stalls in programs that use Q (a read of a VF register or ACC written less than 4 cycles
  before waits). After: 14 such triangles, the scene coherent. (`COD5_BIG_TRIANGLES=1` counts them by program and entry.)

- **PATH3 order (palettes)**: Asura kicks one GIF chain a frame holding every texture of the frame (a palette and
  texels each, a DMA `call` each: 45 in a level frame), with PATH3 masked. VIF1 then opens PATH3 for an instant
  (`MSKPATH3 0`, `MSKPATH3 1`: 49 windows a frame) before a group of draws and waits for it (`FLUSHA`) after them; the
  GIF stops a masked PATH3 at a packet's end, so each window lets one texture through. 4-bit textures with CT32 and
  CT16 palettes share palette blocks (CBP 0x35fc, 0x3bfc, 0x3ffc), so taking the whole chain at its kick gave most
  draws the frame's last palette (noise-coloured planks and sky). The chain is now queued and given to the GS a packet
  (to EOP) per window, in order with the VU1 kicks (`COD5_PATH3_AT_KICK=1`: the old way; `COD5_VIF_SEQ=<publish>`
  prints one frame's VIF1 synchronisation codes and the GIF chain's tags).

- **Two display buffers**: Asura draws one frame into FBP 0 and the next into FBP 0x70 (512 x 448 x 32 bits further)
  and flips. FBP 0x70 was taken for an off-screen target, so every other frame went into an unseen image and the
  pictures were a stale frame. Both are now the frame.
- **ATST NEVER + FB_ONLY writes no Z**: the first draw of a frame (a sky backdrop) is opaque with a near Z and an alpha
  test that always fails with AFAIL FB_ONLY: colour written, Z kept. Writing its Z hid the scene behind it (the left
  half of the opening cutscene was a dark panel).
- **Other alpha tests with FB_ONLY write Z only where they pass**: foliage and ivy are alpha blended with ATST GEQUAL
  0x7c and AFAIL FB_ONLY. Every pixel gets colour; only texels at 0x7c and up get Z. Dropping the test let the clear
  texels write Z, which left a pale box of sky around ivy wherever it hid later draws. Now each such draw becomes two
  batches: the colour with no Z write, then a depth-only pass with the alpha test.
- **The glow chain moves**: in the opening cutscene its buffers are FBP 0x160..0x16a; they used up the 14 target
  images, so the shadow buffers (FBP 0xe8..0x110, 128 x 128, sampled with Cd x (1 - As)) got none and their draws were
  skipped. Every FBP from 0x150 to 0x19f is now treated as the glow chain (left out).

- **Clip flag latency**: a CLIP's judgement reaches the clip flag register 4 cycles later, like the MAC flags; the
  VU1 translator now delays what FCGET / FCAND / FCEQ / FCOR see (`clipPipe`). vu1_473f3c clips two vertices two
  pairs apart and reads the flags after each, which read at once took the second vertex's judgement for both. (No
  visible change in the frames checked.)

- **Status flag latency**: FSAND reads the status flags 4 cycles late too (`statusPipe`): the clipper sets Q's sign
  with ADDq.w vf0 and computes -Q the pair after, and its FSAND four pairs on wants Q's.
- **The glow chain's memory overlaps the textures**: its buffers (FBP 0x150..0x19f, blocks 0x2a00..0x33ff) share GS
  memory with the 4- and 8-bit textures uploaded at block 0x3000 on (used earlier in the frame). Skipping every texture
  read in that range dropped the sky (the blue sky at block 0x3000), grass and more: only 32/24/16-bit reads there
  are the glow's. Found with `COD5_VU1_TRACE_CALL=<n>` (a VU1 call traced pair by pair, its kicks and packets) and
  `COD5_GS_CALL=<n>` (that call's vertices, triangles and skipped batches); the draw dump gives each draw's call.
- **The glow chain is a GS memory trick, so it was left out** (now drawn: "The end of frame's blur and glow" below;
  `COD5_GLOW_KEEP` is gone): with `COD5_GLOW_KEEP=1` (its draws kept, for the dump)
  the chain at the frame's end:
  - draws FBP 0x150 at widths 8, 4 and 2, as 32- and 16-bit (a 16-bit copy 896 lines tall: the same memory
    reinterpreted);
  - copies the frame (TBP 0xe00) into FBP 0x188, then reads FBP 0x150 as PSMT8H (one channel as palette indices: the
    threshold);
  - adds the result (TBP 0x2d80, 256 x 256) over the whole frame with a fixed factor (blend 0,2,2,1).
  Doing this faithfully needs targets that follow GS memory's layout (page and block swizzles, formats); an
  approximation would be a native bloom.

State now: level 1 loads and runs (~30 frames/s offscreen on the shared machine). The opening cutscene (a daytime
training camp: soldiers, a jeep, buildings, trees, grass, sky, shadows) and the first in-game views draw whole; the
view turns with the right stick (pad script `RRIGHT`, `RUP`...). The end of frame's distance blur and glow are drawn
("The end of frame's blur and glow" below); the sky box's edges may show.

## Speed

Level 1's farm, from `level1.state` to frame 13500 (`--hidden`, the same pad script, one run at a time): 18.6 game
frames/s before, 21.7 after the two changes below. The game thread is the limit (busy ~98% of the time).
- **Texture uploads** (were ~19% of the game thread): the game streams its textures, sending ~40 256x256 4-bit images
  a frame into the same blocks. Uploads on the format's block grid are now built a 256-byte block at a time through
  the column tables, compared and copied whole; the others compute each block's address once per block row. An
  upload whose bytes and place match one made before, with none of its pages changed since, is left out.
  `COD5_TEX_CHECK=1` reads every uploaded pixel back through the per-pixel addressing (0 wrong over 4 billion).
- **VU1 flags** (tools/cod5_vu1_gen.py, `flag_needs`): the flag pipes (MAC, status, clip) are written only in the
  12 pairs before one of their readers along the program's paths, and a fast operation sets the flags only where a
  kept pipe write or a stop can see them. The hot programs went from three pipe writes a pair to about one in four,
  and 840 flag settings to 217. `COD5_VU1_HASH=1` prints a running hash of every packet VU1 sends: the same,
  packet for packet, as before the change over 13500 frames of `--headless` (deterministic).
- **Drawing on two threads of its own** (runtime/cod5_gs.cpp, `Worker`): the game never reads VU1 or the GS back
  (VU status reads answer idle), so a started DMA chain is copied at its kick and its work runs elsewhere, as VU1 and
  the GS run beside the EE on the console. One thread follows the VIF1 codes and runs the VU1 programs; what they send
  the GS goes on, copied and in order, to the second (GS registers, triangles, texture uploads). Asura kicks a frame's
  render list late in the next frame, so waiting for it at the frame's end overlapped almost nothing: a frame's end
  now draws the frame before (one frame of latency, as the console's deferred renderer has), and its drawing runs
  beside the game code. `COD5_GS_THREAD=0` all on the game's thread, `1` the threads without the frame's delay,
  `2` the default. `COD5_DRAW_HASH=1` prints a running hash of every published draw (vertices, TEX0, FRAME, texels):
  the same in all three modes. `COD5_GS_THREAD_STATS=1` prints, per 1000 frames, the game's wait and each thread's
  busy time. Level 1 side by side, headless: 1.70x to 1.75x faster than one thread; `--hidden` to frame 13500 as above:
  33.7 game frames/s (21.7 before).
  The run ends inside a frame's end with work still on the threads: `cod5::gs::shutdown` ends them before the statics
  go (without it, runs crashed at their end).
- **VU1 tight translations** (tools/cod5_vu1_gen.py, `FAST`): the four hot programs also get a translation entered
  only at the starts known (recomp/cod5_vu1_entries.txt) and jumping only to subroutine returns and those starts;
  anything else goes on in the full one (`io.slow`, reported once per address). About 2% less CPU.
- **GS input in blocks**: the VIF stage gathers what it gives the GS stage (XGKICK packets, DIRECT, PATH3's windows)
  into records and hands them over a block at a time (`runBatch`); a job per packet (~4500 a frame) cost an
  allocation, a lock and a wake-up each.
- **Per pair** (tools/cod5_vu1_gen.py): the stall model's `std::max` of a list (a call, ~9000 sites) nested instead;
  `vi[0]` read as 0 (nothing writes it); the tight translations hand a traced call to the full one at entry instead of
  checking at each pair. VU1 thread busy 31.5 s per 1000 frames before these, 20.2 after; `--hidden` 38 game
  frames/s.
- **Broadcast operands in registers** (runtime/cod5_vu1.h `Bc`, `fastBc<field>`, `fastBroadcast`): bozo::vu0's
  `bc` / `broadcast` build a Vec in memory a 64-bit half at a time and the SSE operation reads it whole, a
  store-forwarding stall at nearly every FMAC operation; the fast operations now take the broadcast as a shuffle.
  3% to 4% less time, side by side with the build before.
- **LQ, SQ and MOVE whole** (runtime/cod5_vu1.h `fieldBlend`): written a field at a time, the register (or VU memory)
  was read whole just after, the same stall; now one 128-bit blend. 7% to 11% less wall time side by side.
- **The frame limiter's wait** (runtime/cod5_wait.cpp): the game holds each frame to its least time on the EE clock,
  yielding (GetThreadId, ReferThreadStatus, RotateThreadReadyQueue) in a loop until COP0 Count says the time has
  passed; with VU1 and the GS on their own threads that loop was most of the game thread's time (96 cycles a pass,
  three kernel calls each, the dispatcher leaving and re-entering the thread after every rotation). RotateThreadReadyQueue
  is answered by the port; when the kernel picks the same thread again, the clock moves on by whole passes, stopping
  short of the next event, the host's next stall advance of the sound (FreeHost's watchdog, mirrored from the frame's
  end and the audio provider) and the least time. The same run (hashes identical); about 99.7% of the passes skipped.
  Side by side headless: 30% less wall time, 20% less CPU; `--hidden` to frame 13500: 56.8 game frames/s (34.3 for the
  build before, the same moment). `COD5_WAIT_LOOP=1` runs every pass; `COD5_TRACE_WAIT=1` counts them.
  In a window this first ran the game too fast in places (soldiers sped across the farm, the world warped while
  running): there the timers' alarms and DelayThread's wake-ups also wait for the host's clock (libs/timer.cpp
  hostDue), and the EE clock moved on at once got ahead of it, so those threads woke late, in a batch. Headless runs,
  with no host clock, showed nothing. In real time the skip now sleeps until the host's clock reaches where it moves
  the EE's (the two tied once, tied again when the host falls a tenth of a second behind): the farm at 57 to 60 game
  frames/s, after game frame ~10900 (one host frame per game frame) the console's 30, where the bad skip ran 60 and
  every pass by pass 14 to 17.
- **UNPACK without divides** (runtime/cod5_vu1.cpp `unpackStraightAs`): each vector's place was `k / WL`, `k % WL`
  (a 32-bit divide each, the most of the VIF's own time once VU1 was the bottleneck); now counted, and the common form
  a template per field size and count. 3% to 4% less wall time side by side.
- **DIV inline** (runtime/cod5_vu1.h `fastDiv`): ps2f::div rounds the exact quotient to nearest even, as the host's
  divide does; with both operands normal and the quotient well inside the normal range the host's divide is used,
  inline (no call, no 64-bit integer divide, no registers spilled around it); everything else takes the exact path.
  About 4% less wall time side by side.
- **XGKICK copied once** (runtime/cod5_vu1.cpp `sendPacket`, cod5_gs.cpp `vu1Packet`): a kick's packets were gathered a
  qword at a time into a vector, then copied into the GS stage's block; they are one run of VU memory (wrapping at its
  end), now counted and copied straight into the block. 3% to 4% less wall time side by side.
- Where it stands: in a window (`--hidden`) level 1 holds about the console's rate, 57 to 60 host frames/s on the farm
  (two host frames per game frame there), 30 after game frame ~10900 (one per game frame); `--hidden` is held to
  that rate, so it no longer measures speed-ups: compare headless runs side by side (bench/pair2.ps1). Headless, per
  1000 frames: VIF1/VU1 busy ~8.3 s, GS ~9.8 s.
- Tried and left: the VU registers copied into locals per call (5% slower). Two VU1s taking alternate frames: the
  frames are not independent (the VIF registers may be per VU1, but VU data memory carries over from frame to frame,
  through the programs' own writes too, not only UNPACK's).
- `COD5_CRASH_TRACE=1` (runtime/cod5_crash.cpp): an unhandled crash prints its place and calls to stderr (nm addresses)
  and ends the process, with no report window.

## PCSX2 compared

PCSX2 driven to level 1 by `tools/pcsx2/pcsx2_route.py` (the port's menu captures as its route; README there), its
game frames counted through PINE (`pcsx2_rate.py`), against the port's `--hidden` captures (2026-12-03):

- **Frame rate: the console's game runs at 30.** PCSX2 holds 30 game frames/s throughout: the menus, the farm's
  cutscene and the farm itself (29 - 31 each second, nothing lower over three minutes on the farm). The limiter's least
  time is 1/30 s (rate 30 at 0x583b50) and PCSX2 never falls short of it. The port in a window holds the same 30 (57 - 60
  host frames/s, two per game frame, on the farm): a 60 frames/s game would be the port's own change, not the
  console's.
- **Menus**: the same pictures, pair by pair, to a mean difference of 0.6 - 1.9 / 255.
- **The farm's cutscene**: the same scene, framing and lighting (mean difference 5.4 / 255: the port draws at 960 x 720,
  PCSX2 at 1x, softer).
- **The intro movie** (Pearl Harbor, the globe, the enlistment) plays in PCSX2 after Select Difficulty; the port's
  `--hidden` and headless runs skip movies by design (`COD5_MOVIES`), the window plays it.
- **The farm in play**: the same scene, the sky ~4% darker, the ground the same colour. The port's world was stretched
  upright (x1.3 against PCSX2's, the width the same), which first looked like a camera nearer the farmhouse: fixed,
  below.

### The world stretched upright: VU0's sine

The farm's 3D fitted to PCSX2's picture at x 1.0, y 1.31; the menus, HUD and cutscene matched. The view-projection
matrix (the table at 0x58ae90, written by the VU0 matrix multiply 0x426950 for 0x264c80, `proj (0x592d00) x view
(0x591c40)`) had PCSX2's cosine terms but its sine terms x0.776: sin -0.754 for -0.971, a view that is no rotation (its
rows 0.79 long), so the world's x and z shrank and the picture's y with them, upright.

The game's sine and cosine (0x2412d8, 0x241318) are VU0's microprogram at 0x210 (vf2.x = sin, vf2.y = cos). It takes
the angle in turns, t = a * -1/(2 pi), to an integer the float way: `msuba ACC = t - 1.5 * 2^23` (pair 0x248), then
`madda ACC + 1.5 * 2^23`, and keeps |n - t - 0.5| - 0.25 for a polynomial good on [-0.25, 0.25]. That needs n = t's
ceiling: the console's adder chops (rounds toward zero; PCSX2's VU0 default). BozoEngine's VU0 adder rounds to nearest
even (ops_vu0.h, from TMB's reference), which gives n = t rounded: half the angles land outside the polynomial's
range, up to 0.40 off (a simulation of the program over [-20, 20]: 0.40 at nearest, 7e-6 with that one msub chopped).
The level's camera yaw, -1.33 rad, is one of them.

`tools/cod5_vu0_gen.py` now emits that msub with the FPU's chopping adder (`ps2f::sub`, the only use of the 1.5 * 2^23
constant in the VU0 image or the EE code). The matrix is then PCSX2's to 4 - 5 digits (RAM at frame 11300 of
`route_l1_nopress`), and the farm fits PCSX2's picture at x 1.000, y 1.000 (`docs/pcsx2_stretch_fix.png`: PCSX2, the
port before, after). Whether VU0's adder chops everywhere is BozoEngine's question (TMB's reference says nearest for
the cases it met).

Tools for this: `COD5_DUMP_VU1=FILE` (VU1's data memory at the end of a run), `tools/pcsx2/pcsx2_dump.py` (PCSX2's EE
RAM through PINE after S seconds; PINE reads VU memory as zeros).

### The end of frame's blur and glow

The farm in play was ~12 levels darker than PCSX2's (mean 130 / 119 / 101 against 142 / 131 / 113). The difference was
the chain Asura draws after the scene (frame 5500 of `route_l1_nopress`, draws 981 - 1010, decoded with the GS's
registers and vertices of each draw and a simulation of the GS memory in Python):

- **Distance blur** (981 - 987): the frame copied to FBP 0x150 at FBW 8 (512 x 448), blurred there (Cd x 0x20 + a
  bilinear read a pixel and a third over x 0x60), then at half and quarter size the same way, and the quarter laid over
  the frame (Cs - Cd) x 0x26 + Cd where the Z test passes against z 8868: the far pixels only. Plain 32-bit draws:
  now drawn, FBP 0x150 (0x160 in the opening cutscene) at FBW 8 / PSMCT32 a render target, its reads bilinear as
  TEX1 says. The sky and the far trees soften as in PCSX2; the rest is unchanged.
- **Glow** (988 - 1009): the frame at half size x 0x8c into FBP 0x188 (256 x 224), blurred, then its luma through a
  palette: the same memory written as PSMCT16 with an 8-pixel shift and read as PSMT8 per page and PSMT8H, which works
  out (checked pixel for pixel against the simulation) to
  `L = min(255, min(255, R x 0x26 / 128 + B x 14 / 128) + G x 0x4c / 128)`, then `curve(L)` (the CLUT at block
  0x3c00: 0 up to 95, then rising to 255 like a power of 2.4). (The simulation also gave a fixed pattern of half each
  64 x 32 page's pixels at 0; PCSX2's per-draw dump shows none: see "The sky's vertical bands" below.) Then a pyramid down to 16 x 14 (FBP 0x16c, 0x188, 0x1a4 at FBW 4, 2, 1), each level blurred
  and added back up at half weight, and the result added over the frame x 0x17 (blend 0,2,2,1).

The GS memory trick cannot be drawn with images per FBP, but its result is a plain function of the pixels, and
BozoEngine has that function since 0.7.6 (`ImageProcessing::paletteSource`, made for Steambot Chronicles' colour
grading: a 256-entry palette looked up by an image's luminance, weights in 128ths, the GS's floors and clamp). The
port moved from 0.7.5 to 0.7.18 for it (menus, cutscene and farm the same pixel for pixel on the new engine) and draws
the glow (runtime/cod5_gs.cpp, `glowLookup`):
- the trick's draws (the base's 0x1c pages at another width or format) are left out; at its last one (the pages read
  as PSMT8H into FBP 0x188), the half frame is copied to image 7 (kept for it: a palette source is image 1..7, and the
  lookup reads it at the pixel it draws), the CLUT drawn as a 256 x 1 palette over FBP 0x188 by that copy's luminance
  (weights 38, 76, 14);
- every other draw of the chain is a plain 32-bit draw: render targets as usual. The chain's FBPs are keyed from its
  base, so the cutscene's (base 0x160) and play's share images; its blurs and resizes sample as TEX1 says (bilinear).
- The glow vanished after ~11300 frames in a window, never headless: while the game alternates display buffers, a
  frame is held until the next publish, which takes the draws still made into the held buffer. The publish can fall
  inside the chain, and the tail stopped at the first draw into a render target, so the glow's add (the frame's last
  draw into its buffer, after the pyramid's) went into the next frame and was drawn over. The tail now runs to the last
  draw into the held buffer before the first into the other one.

Against PCSX2 (`docs/pcsx2_glow.png`: PCSX2, the port before, after), the farm in play: mean 141 / 129 / 110 (130 /
119 / 101 before; PCSX2 142 / 131 / 113), the median difference per picture over the route's pictures 11.8 -> 8.0 / 255
(the cutscene's 8.6 -> 8.3). The window holds 30 game frames/s there as before.

### Three later levels (2026-12-05)

PCSX2 now runs beside other projects' PCSX2 instances: its pad is a cheat inside the game (`tools/pcsx2/pcsx2_pad_pnach.py`,
from VP2S_Recomp: World at War's `scePadRead` at 0x426058 hooked, the script's report written over what it returns,
indexed by the game's own reads, 30 a second), its data folder has no pad bindings and no SDL, so no virtual pad and no
device is shared. The port's save reached PCSX2 as a formatted card file (`ps2mc.py add`, Breath_Of_Fire_Dragon_Quarter_Recomp's
tool, onto a formatted 8 MB card): PCSX2 loaded it, Select Profile showed Shuri Castle, and Chapter Select reached
every level. The routes (`tools/pcsx2/routes/`) and the port's same presses from `chapter.state` gave each level's
first minutes of play with the player standing still; `compare.py` paired the pictures:

- **Ettelbruck** (`docs/pcsx2_ettelbruck.png`, median difference 17.9 / 255): the same view, but the port is washed
  out. The distant houses and trees sit deeper in a grey haze, the sky is lighter and flatter, the snow whiter; PCSX2's
  sky is darker with more contrast, its far trees clearer.
- **The Race to Bastogne** (`docs/pcsx2_bastogne.png`, 27.4): the port's sky is brown-orange from the horizon up; PCSX2's
  is pale grey, warm only in a band at the horizon. The orange sky was put down to the sky dome's own sampling
  above; PCSX2 shows it is not the console's look.
- **The Rhine** (`docs/pcsx2_rhine.png`, 15.4): the same view and lighting, the port cooler and flatter (a bluish sky,
  greyer foliage); PCSX2's is warmer and greener with more contrast, so the grade's 45% desaturation is likely too
  strong or reads the wrong channel.

All three point at the end of frame's post effects (haze, grade, fog) rather than the scene's draws.

**The Bastogne sky: the depth fade, drawn (2026-12-05).** The sky is one draw at the start of each frame (36
vertices, a 256 x 256 PSMT8 at block 0x3000, TEX0 2006ff8621313000: CBP 0x37fc, CT32, CLD 1; TEX1 nearest, x6), and
the console draws it exactly as the port does: brown-orange and blocky. PCSX2's per-draw dump (below) shows the same
texture, palette and UVs, and the same picture after that draw. What greys it is Asura's depth fade at the end of the
frame, which the port left out (the red stripes, above):

1. the Z buffer (ZBP 0xe0, PSMZ24) read as PSMZ16 and drawn into the display buffer as PSMCT16, FBMSK 0x3fff, in
   8-pixel sprite columns: the Z's bits 8..15 land in the frame's alpha (0 at the sky, about 210 near the camera);
2. the frame read as PSMT8H (its alpha) through a 256-entry CLUT at 0x3000 (uploaded just before), decal, blended
   (Cs - Cd) x As + Cd, ZTST GEQUAL at z 65535 (so nothing nearer than Z 0x10000, where the byte would wrap). In the
   race to Bastogne the CLUT is a flat grey 150 whose alpha is the fog's strength by depth.

The port now draws step 2 as the renderer's depth lookup (`ImageProcessing::depthLookup` + `depthColours`: 64 RGBA
entries by window depth, depthScale 2^24 / 1024, each entry the mean of 4 palette entries), keeping the frame's alpha
(AFAIL RGB_ONLY); step 1 stays out. The sky goes pale grey with the warm band at the horizon only, as in PCSX2
(median difference to PCSX2's picture 20.4 -> 16.0 on the matched pair at the checkpoint).

The same fade was missing from the other two levels (`docs/pcsx2_depth_fade.png`: PCSX2, the port before, after):
the Rhine's cooler, bluish look was the fade, not the grade (15.0 -> 10.9, now close); Ettelbruck 17.7 / 18.3 ->
15.6 / 16.3, its far tree still hazier than PCSX2's (the horizon haze: below).

- How it was found: PCSX2's GS dump of one frame in play. In an isolated PCSX2 data folder: `[EmuCore/GS]
  Renderer = 13` (software), `DumpGSData`, `SaveRT`, `SaveTexture`, `SaveInfo = true`, `SaveFrameStart` = the frame (it
  counts about 30 a second from boot: 5100 is in the tank, 4500 still the loading logo), `SaveFrameCount = 1`,
  `SaveDrawCount` large, `SWDumpDirectory`. Each draw gives its registers (`_context.txt`), vertices, uploads, the
  texture and palette as sampled, and the target before and after. The dump stops at the vsync, so the frame shown is
  the previous buffer's, whose end-of-frame passes are in the first part of the dump.
- Ruled out on the way: the GIF order (PATH3 against the sky's XGKICK), the palette's timing, closing batches at
  uploads. A PINE save state (MsgSaveState, 9) holds GS memory too (GS.bin, offset 509 in version 9; frame buffers
  only with the software renderer), but shows no order.

**The Ettelbruck haze: half a pixel (2026-12-05).** The same dump in Ettelbruck (frame 7200, read ~6510, in play) shows
the horizon haze chain at the end of the frame, after the bloom:

1. FBP 0x180 (256 wide, 448 lines) filled grey 128 with alpha 0x80; the Z buffer's alpha byte (FBP 0xe0 as a frame,
   FBMSK 0x00ffffff) cleared to 0;
2. the band: a gradient, alpha 0 at the top to 255 at line 223, at z 16 GEQUAL, so only the sky takes it (PCSX2's
   `SaveAlpha` image of the draw: sky only, the near conifer, the house and the far trees all left out);
3. that alpha copied into 0x180 at half size (u 1..65 per 32 pixels, v 1..449), then halved six times, each level
   to a corner of 0x180 (128 x 112 at line 224, 64 x 56 at the top, ... down to 2 x 2);
4. after each level is made, the one before it is added to the frame, modulated by the vertex colour and weighted by
   its alpha, (Cs - 0) x As + Cd: in Ettelbruck 18, 18, 19 on six levels and 54, 54, 57 on the last (the 2 x 2 level,
   sampled at one point: the frame's mean haze, over everything).

The port draws the same chain, draw for draw (the band's depth test, drawn visibly, marks the sky only, as PCSX2's),
but added far more: +18..23 on the conifer where PCSX2 adds +6, about +70 in the sky against +40. The GS samples a
sprite's pixel at its corner (u = U0 + x du, then -0.5 for bilinear), the GPU at its centre (x + 0.5): with du 2 the
port read one texel further on, so each level's last row and column came from outside it, the fill's alpha 0x80
around it. The small levels came out near full, and the 54 of the last one went over the whole frame. Sprites that
read a target bilinear (`fromFrame`, not nearest, UVs in texels) now have their UVs moved back half a pixel's step.
Ettelbruck 15.6 / 16.3 -> 7.0 / 8.1 (`docs/pcsx2_haze.png`), the conifer and the far trees as clear as PCSX2's; the
race to Bastogne 16.0 / 25.0 -> 15.4 / 24.9, the Rhine 10.9 -> 10.6; level 1 and the menus unchanged (mean
difference 0.01 / 0).

- Still different: faint vertical bands in the port's sky (Bastogne, Ettelbruck), there before this change (below).
- PCSX2's render target PNGs have no alpha: `SaveAlpha = true` writes it beside each (`_alpha.png`). A 0x1c00 target
  read as PSMCT32 shows the Z buffer in the colour layout's block order, scrambled: not usable as a depth mask.

**The sky's vertical bands: the glow's mask (2026-12-05).** The race to Bastogne's sky had faint light streaks, a
sawtooth of about +-2 repeating every 32 pixels; PCSX2's sky has none. Not the sky (its texture decodes as PCSX2's,
texel for texel, its UVs as the GS's), nor the depth fade (its index flat over the sky). Leaving the end-of-frame adds out
one by one: most of it went with the glow's add (TBP 0x2d80), the rest with the haze's. The glow's image itself, drawn
opaque over the frame instead of added, was streaks and zigzags; PCSX2's (the dump's 0x2d80 after its last blur) a
smooth blur. Its cause was upstream: the luma lookup's result (PCSX2's 0x3100 after the PSMT8H read, and the indices
it read) is smooth, every pixel read, where the port then zeroed half of each page's pixels in a 16 x 4 pattern
(from the Python simulation of the GS memory). That pattern is gone: the sky's streaks drop from 0.87 to 0.42 (PCSX2's
own picture: 0.91, its wires and chimneys) and look as PCSX2's (`docs/pcsx2_glow_mask.png`). The glow is brighter for
it, nearer the console's (the top of PCSX2's glow image 136 on average, the port's 84 with the pattern, 117 without):
the race to Bastogne's frame 8050 15.4 -> 17.2 from PCSX2's (the port's picture brighter overall: 112 against 104, 108
before), 9800 24.9 -> 25.2; Ettelbruck and the Rhine unchanged; level 1's farm 8.0 -> 8.1 (median over 353 pairs with
`compare.py`, the port's captures cropped to the picture first). Ettelbruck's sky keeps its fine horizontal streaks: they
are in the sky texture, PCSX2's has them too.

**The race to Bastogne's brightness: the glow's border lines (2026-12-05).** The port's race to Bastogne looked
brighter than PCSX2's (frame means 110.6 against 102.1 at 8050, 163.7 against 145.7 at 9800); Ettelbruck, the Rhine
and level 1 within 2. Part of that was the comparison: matched by picture, 9800 is PCSX2's t02160 (152.6), not t02250,
and over ten Bastogne pairs the gap goes both ways (-12 to +17) with the smoke, drawn in other places on each run. At
the frame that does match the dump (the port's 8300, PCSX2's dump frame 5100) the stages agree: the frame 122.7 in
both, the depth fade +21.4 against +22.3, the glow +17.6 / +15.2, the haze +2.4 / +1.3 (each add left out in turn in
the port). The glow's lookup is the console's: PCSX2's index (0x2a00's blue after the FIX passes) is R x 37.9 + G x
76.3 + B x 13.9 in 128ths of the half frame, the port's 38, 76, 14, its lookup within 0.4.

What was missing comes after it. The blur pyramid (0x3100 -> 0x3480 -> ... at half size each, x 2 each, two blurs
of 1.33 texels, then added into 0x2d80 at x 0.5) clears each level's border to black with a LINESTRIP before the next
level reads it (bilinear, REGION_CLAMP to the level: the blurs read 1.8 texels past the edge); the half frame gets its
left and top edges. The port did not draw lines at all, so the sky at the image's edges spread through every level:
the glow image's top rows 175 against PCSX2's 123, grey over the dark scene. Lines are drawn now, one pixel wide,
covering both end pixels. The glow image 119.6 -> 113.0 (PCSX2 105.7; the scenes differ: the pyramid's gain, the glow's
mean over its lookup's, 7.6 in the port, 8.3 in PCSX2); level 1's grey band down the right edge in its cutscenes is gone
(`docs/pcsx2_glow_lines.png`). The frames: Bastogne 8050 20.8 -> 20.4 from PCSX2, 9800 17.6 -> 16.4, Ettelbruck and
the Rhine unchanged, the menus identical. Still: the sky's smoke-free patches at 8050 are 7 to 10 above PCSX2's
(the snow and the tanks within 2), traced below.

**The race to Bastogne's sky: the fog's blend rounds (2026-12-05).** Up to the depth fade the sky is the console's:
the port's sky 75, 64, 54 before it, 126, 123, 120 after (PCSX2's 125, 122, 120), the fade's alpha 0.68 to 0.70 on
it (PCSX2's 89 / 128 = 0.697 at index 0, the CLUT's grey 150). The excess comes with the draws after it, before the
glow: smoke and a fog of many large triangles (697815 in the dump: T8 at 0x3000, vertex alpha 5, (Cs - Cd) x As + Cd),
dozens of thin layers over each pixel. The GS truncates each layer's result, floor((Cs - Cd) x As / 128) + Cd; the
GPU blender rounds to nearest, about half a level more on each, and a level less taken where the fog is darker than
the sky. Over the sky (pixels at 120..140 before them) they add +12 in PCSX2, +16 in the port; at the top, where the
fog darkens it, -7 a row in PCSX2, -0.2 in the port. The glow then adds to what it sees brighter.

Tried in the engine (the GPU's rounding made the GS's floor: the colour lowered by 0.49 / 255 / As for (Cs - Cd) x As
+ Cd draws, the blender left as it is): the fog's +13 over the sky, -5 at the top; Bastogne 8050 20.4 -> 18.8 from
PCSX2, 9800 16.4 -> 15.1, the smoke-free sky +8 / +10 -> +4 / +5 above PCSX2; Ettelbruck, the Rhine and level 1's
farm within 0.05 (Ettelbruck's sky 1.5 darker). Not kept: it is the engine's blend (its maintainers'), and an
approximation (the colour clamps at 0 where Cs < 0.49 / As levels; exact for the rest). The engine's shader blend
(`floor` in bytes against a copy of the target) does it exactly, but a copy a batch: the fog's overlapping triangles in
one batch would read the target before the batch, not each other.

The engine had it already: `Renderer::setGsAlphaArithmetic` (BozoEngine 0.7.22, made for Jade Cocoon 2's dust), the
source term premultiplied and less 0.499, the blender's one rounding the floor, no clamp, a GPU test. The pin goes to
0.7.25 (the menus, the cutscene and level 1's farm: 53 captures identical to 0.7.18's) and the port turns it on. The
race to Bastogne 8050: the sky's patches 173 / 194 against PCSX2's 174 / 193 (182 / 202 before); the mean difference
20.40 -> 18.77, 9800 16.37 -> 14.34; Ettelbruck and the Rhine within 0.12. Its ground comes out darker than PCSX2's
(the road 80 against 96, the snow 164 / 176): the engine also floors As, and this fog's As (texture alpha x vertex
alpha 5) is 3 to 5, so a quarter of a layer can go. With As left fractional (tried in the engine, not kept) the fog's
change matches PCSX2's row for row (-5.4 -2.6 6.7 21.8 23.4 21.7 against -7.1 -2.5 7.8 19.8 22.2 25.5; the floored
-8.3 -6.0 3.8 18.5 19.1 17.4), the whole frames about as close (18.81 / 15.06). The GS floors (At x Av) >> 7 as far
as known, so that is left as it is: an open lead, not a rule.

**The ground after it (2026-12-05, open).** The road at 8050 (80 against 96) was mostly that frame's particles: over 24
pairs from 7800 to 10300 (each port capture against its nearest PCSX2 picture), port - PCSX2 by thirds of the picture is
+0.5 / -2.2 / -4.3 with the GS alpha blend (+5.4 / +1.8 / -1.4 with the blender's rounding); the pair at 8100 has the
ground +1.5. The floor is the GS's: PCSX2's depth fade, floor((150 - Cd) x 90 / 128) + Cd, gives every one of the
sky's 83,258 pixels exactly (rounding: 77%). At the dump's frame the ground matches up to the fade (the road 57 / 60,
the snow 149 / 149) and parts after it: the particles (T8 at 0x3000, CLUT 0x37fc, no mipmaps: MXL 0) add +27 on the
road in PCSX2, +12 in the port, but those are other particles at another moment. Not found yet: what makes the
port's particles weaker over the ground and not over the sky (the sky is Z 0, so their GEQUAL test always passes
there: the depth test over the ground is the next suspect), and the palette 0x37fc at the dump's draw (the port's,
read at another moment, is a grey ramp with alpha 0x80 throughout; PCSX2's at 697815 is not).

**What it is not, and two GS rules added (2026-12-05).** With a new dump (`gsdump3`, its frame closest
to the port's 8300):
- **The particles' texture.** Block 0x3000 holds two 512 x 512 atlases in turn within a frame (CLUT 0x37fc each:
  PCSX2's draws 733299-302 read one, 733381-388 the other). The port decodes both. Its indices and palette at those
  draws are byte for byte PCSX2's. (The grey ramp above was the opening frames' palette.)
- **The depth fade.** PCSX2's index is exactly (Z >> 8) & 255, the palette's alpha 90 to index 12, then 87, 79, 73
  ... 5 at 63. The port's lookup (64 entries of Z / 1024, each the mean of 4) on PCSX2's own inputs: mean +0.015.
- **The fog's depth test.** The fog layers (T8 0x3000, GEQUAL, no Z write) pass over the ground in both. Rasterised
  from the logged vertices around 8300, the port's layers per band of the picture are 10.8 ... 4.3 ... 7.2 from top to
  bottom. PCSX2's at its dump: 11.7 ... 5.2 ... 8.3.
- **What is left.** The 24 pairs swing by up to 16 levels each way (the smoke elsewhere in each). The bottom third
  averages -4.1, -3.3 over the 11 best-matched pairs. Every stage checked agrees with PCSX2 at the moments compared.
  The next step is a pair at the same moment: a PCSX2 dump at a picture a port capture matches closely, then the
  frame's draws compared one by one.

Two of the GS's rules the port lacked, added on the way:
- **Mip levels.** TEX1 (MXL, MMIN, the LOD from Q: -log2 Q x 2^L + K) and the game's own levels from MIPTBP1/2.
  MTBA sets levels 1-3's bases at the TEX0 write, each right after the one before, half its buffer width (as PCSX2).
  `fromTex0(tex0, levels, miptbp1, miptbp2)` decodes each level as a texture of its own and gives them as
  `Texture::levels`, and `Renderer::mipmapOf` the material's mip settings. The race to Bastogne's ground is MXL 3,
  LINEAR_MIPMAP_NEAREST, K -4.94: levels 1-3 from the middle distance on. The levels are the game's downscales, so the
  brightness hardly moves (Bastogne +0.03 / +0.21, Ettelbruck +0.01, the Rhine +0.01, level 1 0.00). The far snow,
  roofs and road shimmer less (1-2 % of pixels). The menus are identical. Runs are 0-6 % longer.
- **XYZ2's Z clamped.** Its Z is 32 bits; past the Z buffer's format (Z24 0xffffff, Z16 0xffff) it is clamped to the
  format's largest, as PCSX2 does, where the engine kept 24 bits. Bastogne's nearest smoke quads come over 24 bits (a
  dozen vertices in 20,000); no measurable change.

**The same moment, and the average (2026-12-05, closed: no GS fault).** `gsdump4` (PCSX2 frames 6000-6001) against
the port's 9288, whose picture it matches. The scene and the depth fade agree on the ground (-3 ... +4 by band). Then
one draw differs: the fog's full-screen sprites (T8 0x3000, CLUT 0x37fc, (Cs - Cd) As + Cd, GEQUAL). PCSX2's brighten
the ground +18 ... +30, the port's +3 ... +6. (The top rows' figures in this paragraph were taken over a black sky. A
picture's sky (T8 0x3800, CLUT 0x3ffc, the first draw of its picture) is sent after the previous picture's fade, in
the GS frame before. A switch that drops every draw after a fade until the frame's end drops the next picture's sky
too. The sky's own check is below.)
- **The port draws what the game gives it.** The port's own vertices, put through the GS's rules (bilinear in
  sixteenths, As = texel alpha x vertex alpha >> 7, the blend truncated) on its frame before the draw, give the port's
  change (+7 / +9 / +7 / +4 / +3 / +5 / +6 / +6 against +9 / +9 / +7 / +4 / +3 / +5 / +6 / +5). The same rules give
  PCSX2's +23 from its own vertices (mean error 0.13). The texture the port binds is PCSX2's, every texel.
- **The game gives it other sprites.** The cards come from the EE as a GIF packet (a DMA chain from about 0x774500;
  Asura's draw path 0x252ae0 / 0x254750 writes it), not from a VU1 program. Their size is the same in both (texels per
  pixel x Z = 7320 both sides). Their placement is not. PCSX2 has five or six cards in a narrow band (Z 277k-442k),
  each showing the puff's dense middle (U 158-174, V 40-46) at the screen's centre. The port has three to ten, spread
  from Z 137k to 1.9M, showing more of the puff's edges (V 7-65). Over 9150-9425 the port's summed effective alpha at
  the centre is 1-19, PCSX2's 24.5 at its two frames. The port's own fog varies with time: none at 8150-8569 and
  9470-9529, up to 126 (alpha x coverage) at 9000.
- **On average it is the same.** PCSX2 captured every half second over the whole race (isolated PCSX2, 403 pictures
  past the start), paired with port captures every 10 frames by their edges (not brightness) within 80 frames of the
  expected one. In the fog: 134 pairs, port - PCSX2 top +2.3, middle +0.7, bottom -2.4 (sd 9.5). Without fog: 38
  pairs, +3.6 / -3.1 / -1.2 (sd 9.7). The ground's gap at any one moment swings from -23 to +25. These are where the
  fog sprites happen to be, and the average is within the pairing's own noise. The darker ground of single pairs
  (this one, and the 24 pairs above) is the sprites' placement at that moment, not a rule of the GS or a fault of the
  port that shows on average. Why the placement differs (the game's random draws, its timer, or the EE's floats) is
  not traced.
- **The sky through the fade is PCSX2's.** Dropping only the draws into the faded buffer from its fade on (the next
  picture's sky goes to the other one) gives the port's picture before and after the fade at 9288. Before: sky rows
  0-100 at (76.1, 69.7, 63.7) against PCSX2's (76.0, 69.9, 63.8); by band -0.2 / +0.3 / +1.7 at the top. After:
  (123.1, 121.1, 119.2) against (123.1, 121.2, 119.3); by band -0.0 / -0.2 / +0.6. The fade turns depth 0 (index 0,
  alpha 90) toward a grey of 143 on both sides. The finished picture's sky is 17 darker at this moment (157 against
  174) because of the fog sprites above and the glow over them. Over the whole race the top third averages +2.3 (fog)
  and +3.6 (no fog), port - PCSX2.
- **The sun glow is the same.** At 9288 the port's finished picture has a white blob in the upper sky where PCSX2's
  shows the warm glow at the horizon. It is one frame's sprite: the fog draw's grey card (colour 116, the atlas cell
  at u 64-128, v 0-64, Z 1.5M) crossing at about 100 pixels a frame. The upper sky's 99th percentile is 197 at 9288
  and 178-180 at every other even frame of 9280-9300. The horizon's warmth (R - B) stays 12.3-12.7 throughout. Over
  the 172 pairs of the whole race: warmth 12.8 port, 12.6 PCSX2; horizon brightness 167.1 / 163.9; upper sky 158.2 /
  156.4. In each stretch (no fog, fog, the end) the warmth differs by 0.4 or less, except 1.3 at the end.

**Ettelbruck's haze, stage by stage (2026-12-05, closed: no GS fault).** Over the pairs Ettelbruck was hazier than
PCSX2 (+2.7 overall, the sky up to +10). `gsdump_ett3` (PCSX2 frame 7200) against the port's frames 10880, 11930 and
12830 (the same view, the player still), each stage left out in turn. Grid regions, port against PCSX2:

| stage (adds) | sky | trees / house | bank | snow |
|---|---|---|---|---|
| before the fade | 107-133 / 103 | 109-128 / 109 | 139 / 138 | 181 / 179 |
| before the glow | 67-73 / 65 | 61-64 / 59 | 115-116 / 116 | 180 / 178 |
| the glow's add | +0 / +0 | +0..4 / +0 | +4..6 / +3 | +5.5 / +4.7 |
| the haze's add | +41.6 / +36.4 | +47.5 / +51.4 | +6.1 / +5.3 | +4.9 / +3.9 |
| finished | 109-115 / 101 | 111-114 / 111 | 126-128 / 125 | 190 / 187 |

- **The sky before the glow.** The scene's sky is the sky texture, near white (253), under a far fog layer (TBP 0x3000
  PSMT4, CLUT 0x35fc, colour 40, 41, 42, (Cs - Cd) x As + Cd, Z 843 GEQUAL, AREF 124 FB_ONLY, its UVs scrolling). In
  PCSX2 it takes the sky from 249 to 93; in the port from 224 to 107-133. Row by row its darkening moves between 83 and
  153 from one frame to the next, so the sky before the fade depends on the moment. Then the depth fade (CLUT 76, 82,
  102, alpha 90 at the sky's index, the port's the same) and the clouds (TBP 0x3800, -24 / -15..-24).
- **The haze's shape is PCSX2's.** Its add row by row (left, middle, right of the picture) follows PCSX2's within a
  few levels. It is +1 flat where only the last level reaches (5.0 against 4.0) and +3..6 over the top rows; on the left
  it ends a little sooner (rows 40-50 of 140: -7..-12). Over rows 0-100, left two thirds: 26.3 against 25.1.
- Tried, not kept: the engine's `Renderer::setGsArithmetic` (scene draws and image passes truncated to bytes as on the
  GS). The haze's top rows come to +2, the floor stays +1, and the finished picture is 1.5 to 4 darker everywhere:
  Ettelbruck 10900 / 13500 against PCSX2 8.21 -> 8.20 / 9.09 -> 9.75, the Rhine 15.20 -> 15.20 (already 9 darker than
  PCSX2's), Bastogne 8300 / 9800 26.45 -> 24.01 / 12.21 -> 11.51, level 1 1.3 darker, the menu unchanged.
- Caution for stage switches: block 0x3000 is both the haze's 32-bit target and the scene's 4- and 8-bit textures
  (Bastogne's fog sprites, Ettelbruck's far fog, the rifle). A switch that drops reads of TBP 0x3000 must keep to PSMCT32
  reads, or it takes those draws with it. The Bastogne figures above ("the haze +2.4 / +1.3") may include them.

## Stages

1. Extract the disc (`scripts/extract_iso.sh`), check the executable. Done.
2. Symbol map. First pass done.
3. Recompile with bozo-recomp; unresolved jumps and code inside data are listed and handled.
4. Runtime: answer each kernel and library call the game makes; first frame, then the title, menus, gameplay.
5. Native drawing and sound, movies, save states, memory cards.

## Linux build (2026-12-04, WSL Ubuntu 26.04, GCC 15)

- `build/linux`, configured with the window on and SDL3 / ImGui from `build/bozo/_deps`' source trees (no download),
  `TMPDIR` on D:, `-j 4` at low priority. No source change was needed for either runner: the engine's and the port's
  Windows code is all behind `_WIN32` / `MINGW`.
- **Checked against the Windows build**: with the same state and frames, the headless runs end with the whole 32 MB of
  RAM byte-identical. Level 6 (the tank), 600 frames; Codename: Forager walked through the foliage with `walk3.txt`
  (the VU1 clipper), 1,000 frames. The memory card folders are the same too.
- **The window**: WSLg's X server has no DRI3, so Mesa drew on the CPU (llvmpipe), and level 6's sky came out with
  black wedges. Mesa's Direct3D 12 driver (`GALLIUM_DRIVER=d3d12`, through `/dev/dxg`) draws on the GPU, and the
  first frames after the state load then match Windows' (mean difference 1.1, under 1 % of pixels over 8). The Linux
  window build sets that driver itself when `/dev/dxg` exists and `GALLIUM_DRIVER` is unset (only in WSL). Later
  frames of a hidden window run differ from Windows' in time, not in drawing: a window run follows the host's clock.

## In-game options (2026-12-04)

The port's options are in the game's own menus, drawn as the game draws its rows (`runtime/cod5_menu.cpp`): Cheats and
Quit Game under the main menu's OPTIONS (after Credits) and the pause menu (Cheats under Options, after Video Options;
Quit Game after Quit To Menu), and the window's video settings under Video Options' Display Mode.

- **No widgets added.** Asura's pages are data (GUIMENU/*.GUI), so the port reads the page from what the game draws.
  Each character is a quad of a 512 x 512 font texture; FONTS/NTSC_FON.ASR's FONT chunks give each glyph's u, v and
  width (Verdana_20 for rows, Times New Roman_20_Bold for titles), read from the disc at start. A quad's texture place
  and width give its character back. The title (Times, the largest at the top) names the page; the rows are the
  Verdana lines under it (the objectives' green ones left out); the highlight bar (an untextured strip 25 high) marks the
  game's selected row. On Video Options a value sits 2 above its label ("Normal" at 138, "Display Mode" at 140): lines
  within 4 of each other are one row, the leftmost its label.
- **Draws are read per quad.** The GS stage joins draws of one state, so a doubled letter ("ss") is one 24-vertex draw;
  the shadow is the black quad at +1.5, +1.5 (alpha 0x4d or 0x50). The titles' v is a texel or so below the table's,
  so a glyph is matched within 1 texel across and 1.5 down.
- **The port's rows** are copies of the game's draws: a row's glyph draw (shadow and face), its bullet and its bar
  moved down by the row pitch, the pulse of the selected row, the values centred on the game's value column. The main
  menu's dark panel (100 - 300) is stretched down to hold them.
- **Input**: the pad is wrapped. Down on the game's last row goes to the port's first; the game then reads an idle pad
  until Up from the first row, or Triangle, gives it back. One frame in OPTIONS draws no text at all: the port's page
  holds for 6 frames before the game gets the pad back.
- **Widescreen**: the game's own Display Mode (the profile byte 0x52e994). In levels Asura draws the 3D wider and the HUD
  and pause menu narrower for a 16:9 screen; the front end it leaves at 4:3 (stretched in a 16:9 picture). With no
  level's view (the word at 0x5980c0 is 0) the port narrows each front-end draw to 3/4 about the middle, except those
  that span the whole frame (backgrounds, bands, highlight bars, the dark panel), and draws the movies at 4:3 in the
  middle. The window's widescreen setting and the game's byte follow each other.
- Checked by pad script in hidden windows: OPTIONS -> Cheats -> god mode and friendlies on -> back -> Quit Game -> Yes
  ends the run; the pause menu's Cheats -> Complete Mission (MissionSuccess, then the end-of-mission save); Video Options'
  rows applied at once. `COD5_MENU_TRACE=1` prints each frame's page as read; `COD5_TEST_WIDE=1` forces the Display Mode
  for captures.
- **The pause menu's Video Options** draws its highlight bar as four quads in one 24-vertex draw (three black pieces of
  the page, then the strip): the bar is that draw's last quad, and only that quad moves to the port's row. The footer is
  at 346 there (378 in the front end): the port's rows are drawn closer when they would reach it.

## The mouse in the menus (2026-12-05)

Every screen from boot to play takes the mouse as well as the pad (`runtime/cod5_menu.cpp`, the end).

- **The cursor is free while a menu can have it**: the front end (no level's view, 0x5980c0 = 0) and a level's paused
  or cutscene frames (the player's control off, 0x4d8f38 != 0). The engine's `DevicePad::holdMouse` (BozoEngine 0.7.29)
  then stops capturing the cursor and keeps the mouse's buttons, motion and wheel from the game's bindings: a
  click in a menu is never R1. In play the window captures it again (input.ini's `capture`).
- **The window to the frame**: an SDL event watch on the window's thread maps the cursor from the window to the frame
  (512 x 448) through the letterbox (4:3, or 16:9 in widescreen), and in the front end in widescreen back through the
  3/4 narrowing. The settings window's clicks (F2) stay its own.
- **A screen's items are read from its text** each frame, on the GS stage: rows are Verdana lines in the game's greys
  (r = g = b, alpha 0x80; notices are drawn at alpha 0, objectives green); a white line (0x808080) on a row's line is its
  value, white alone is a page's text (Chapter Select's soldier fading in). The selected row: the highlight bar behind
  one row (the main menu's band holds both CAMPAIGN and OPTIONS, so it does not count), else the one row pulsing (the
  others are 0x383838; the pulse passes 0x38, so the last selection stands 8 frames). The footer's Back, Select and
  Continue are their buttons; a question's Yes / No in white (Quit To Menu's "Are you sure...") are Cross / Triangle and
  the page behind waits; "Press START button" takes any click as START. The port's rows count after the game's.
- **The cursor steers the game's own selection**: over another row, a D-pad press toward it (Left / Right for rows
  side by side), then the next once the selection moved (given up after two presses it does not follow, or 24). A click
  on the selected row is Cross (a row with a value: Right; the right button: Left, or Triangle); the wheel is Up / Down.
  Between the port's rows its cursor is set at once. The presses go through the wrapped pad, each held 3 frames and
  released 3.
- **A real mouse moves at every frame.** The first build restarted its way to the row at each motion and forgot the
  press on its way: a second press went before the first showed, the selection overshot and came back, Select
  Difficulty and the pause menu cycled while the cursor moved, and a click then read a stale selection (Right on a
  value row: Video Options' resolution, display, render scale and anti-aliasing stepped by themselves, render scale
  4 at 4 pictures a second). Now the last press is the menu's, not the way's: the next waits until the pad has
  released it and the selection moved (or 10 frames), and motion over the row already sought keeps the way. Checked
  with a cursor moved at every frame: Regular -> Veteran -> Easy -> Hardened clicked, one press a row and no overshoot;
  the pause menu's Video Options down to Frame Rate and a click: that row alone stepped, once.
- Checked by `COD5_MOUSE_SCRIPT=<game frame>:<x>,<y>[:L|R|U|D];...` (the cursor in frame coordinates as shown; L / R
  click, U / D wheel) in hidden windows, `COD5_MOUSE_TRACE=1` printing each step: boot by mouse alone (the autosave
  notice's Continue, Press START, Select Profile by hover and click, No save data, the main menu's OPTIONS hover and
  CAMPAIGN click, Campaign's Back, OPTIONS), OPTIONS -> Cheats (god mode on by left click, off by right click) -> Back
  -> Video Options (wheel, a value stepped), the same in widescreen; Ettelbruck's pause menu (Quit To Menu -> No, the
  port's Quit Game -> No, Options -> Cheats -> Complete Mission -> Back -> Resume), Mission Successful -> Continue to
  next level, the cursor held again in the next level's play. Not checked by script: the real window's cursor (the
  event watch and the capture's release), which a hidden run has no mouse for.

## Autosave, 60 frames/s and the post effects' texture checks (2026-12-04)

- **Autosave.** The game's texts speak of "Autosaving data" and of re-enabling autosaves in the front end's options;
  none speaks of saving at a checkpoint. Checked: The Race to Bastogne from its start state, on a card holding a save,
  through "Checkpoint reached!": the card is the same, byte for byte. MissionSuccess on the same card: the end of
  mission card writes the profile (`PRO_A_CP`) and the save's icon file. The save holds the campaign's progress
  (Resume Game starts a level at its start); a checkpoint lives in memory, for Restart from Checkpoint.
- **60 frames/s.** Asura's limiter (0x14b2f8) holds each frame to 1 / the float at 0x583b50 (30.0 in every level).
  The game moves by the time it measures: with 60.0 there, the objective texts type out at the same pace over twice
  the frames, and the player held forward for the same EE time walks the same ground (4.98 units at 30, 5.02 at 60,
  Codename: Forager). Video Options' Frame Rate row (30 (Console) / 60, saved in the user folder's `cod5.ini`) writes
  60.0 there at each frame end in a window; headless and recorded runs keep the console's 30. Cutscenes and the front
  end keep their own 30 pictures a second. Every level's state in play, in a hidden window: 60, but The Rhine's foliage
  at 40, held by the GS stage thread (23.6 ms a frame).
- **The GS stage's texture checks.** 60% of that thread's time was `cod5::tex::decode` without decoding: the post
  effects read the whole GS memory as 1024 x 1024 textures from block 0 (T8 through several palettes, and CT16), and
  each frame's uploads change a page of it somewhere, so the decoded texture's generation no longer matched and the
  content check hashed all of it again, 1 to 2 MB each, several times a frame (about 8 MB a frame). A texture of 256 KB
  or more is now told by its pages' hashes, each kept until its page changes. The GS stage: 23.6 -> 10.8 ms a frame
  there, 60 frames/s held; the pictures identical to the build before's (two captures, no pixel different).
- **Longer runs of every level.** Each level's state (Betio to Shuri Castle) ran 9,000 frames headless with god mode,
  infinite ammo and a blind script (forward 200 frames, two shots, Cross, a turn, every 300 frames): no fault, no
  unanswered call, no stall, each to the frame limit. That finds crashes and hangs, not a level that cannot be
  finished: nobody has played the campaign through by hand.

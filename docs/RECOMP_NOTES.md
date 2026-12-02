# Call_Of_Duty_World_At_War_Recomp: notes

How the port of *Call of Duty: World at War* (PS2, NTSC-U, `SLUS-21746`) is made, stage by stage, and what each stage
found. Written as the work goes, so a session can pick up cold. Addresses are EE virtual addresses in `SLUS_217.46`.

## The disc

- `SYSTEM.CNF`: `BOOT2 = cdrom0:\SLUS_217.46;1`, `VER = 1.00`, `VMODE = NTSC`. Executable 4,121,756 bytes, SHA-1
  `37548378dbbbee40d0f2d38b592450de38f63bb9` (checked by `scripts/extract_iso.sh` and `tools/cod5_prepare.py`).
- The title on the disc (`MISC/MENU/MENU_AM.ASR`): "Call of Duty: World at War", developed by Rebellion Liverpool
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

Plan: the movies natively (BozoEngine's FFmpeg path) at the boundary the main program calls (`PlayInternal`), so the
DLL's code is never needed; if the game needs more of the DLL than that, recompile it as an image of its own at a
pinned base (BozoEngine docs/explicit-entries.md: one map per image).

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

## Stages

1. Extract the disc (`scripts/extract_iso.sh`), check the executable. Done.
2. Symbol map. First pass done.
3. Recompile with bozo-recomp; unresolved jumps and code inside data are listed and handled.
4. Runtime: answer each kernel and library call the game makes; first frame, then the title, menus, gameplay.
5. Native drawing and sound, movies, save states, memory cards.

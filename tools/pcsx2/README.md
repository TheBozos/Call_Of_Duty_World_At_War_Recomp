# PCSX2 references

The port compared with the game in PCSX2 (`C:\Program Files\PCSX2`), as Breath_Of_Fire_Dragon_Quarter_Recomp and
Shinobido_WOTN_Recomp do it (these tools come from there):

- PCSX2 runs from its own data folder (`-datapath`, `COD5_PCSX2_DATA`): a copy of the BIOS, a `PCSX2.ini` with PINE on
  (slot 28012), slot 1 on an empty card, Pad 1's buttons and d-pad bound to `SDL-0` .. `SDL-3` (the virtual pad's
  index depends on the other pads plugged in) and both sticks to `SDL-1`. The shared Documents/PCSX2 settings are never
  changed. The disc image: `COD5_ISO`, or the one at the repository's root.
- Presses go through a virtual DualShock 4 (`vpad.py`: ViGEmBus, hidden by HidHide from every program but PCSX2;
  `VPAD_VIGEM_CLIENT` names ViGEmClient.dll). It is given 3 s to settle before PCSX2 starts: plugged just before,
  PCSX2 sometimes did not open it and no press reached the game.
- Every PCSX2 gets every virtual pad's presses: `pcsx2_route.py` refuses to start while another PCSX2 runs, and stops
  if one starts.

Tools:

- `pcsx2_route.py ROUTE OUTDIR [--seconds S] [--every E] [--then SCRIPT]`: boots the disc in PCSX2, captures its window
  every E seconds (PrintWindow: no focus taken) and follows a route of the port's own captures: each step waits until
  PCSX2's picture matches one, presses its button (again every 3 s while the screen stays: a menu ignores presses while
  it comes up), and the screen must change before the next step is looked for.
- `pcsx2_rate.py OUT.txt`: the game's frames each second in PCSX2 (PINE: the frame limiter's frame start, 0x4e8740,
  changes once a game frame). Run beside `pcsx2_route.py`.
- `compare.py PCSX2_DIR NATIVE_DIR OUT.png`: pairs each PCSX2 capture with the port's nearest by picture, PCSX2 | port |
  difference, with the mean difference (0..255).
- `pcsx2_dump.py OUT.bin --after S`: PCSX2's EE RAM (32 MB) through PINE after S seconds, to compare with the port's
  `--dump-ram` (run beside `pcsx2_route.py`). PINE reads VU memory as zeros; the port's VU1 memory: `COD5_DUMP_VU1`.
- `pcsx2_capture.py`, `pad_script.py`: plain captures and pad scripts (the port's `--pad-script` form). Both tools refuse to start beside another PCSX2 and stop if one starts.

The route to level 1 (the port's `--capture-dir` pictures, one step a line):

```
native/frame_001250.png CROSS   # the autosave notice
native/frame_004150.png START   # the title
native/frame_004650.png CROSS   # no save data
native/frame_005450.png CROSS   # select profile
native/frame_005950.png CROSS   # no save data
native/frame_006550.png CROSS   # main menu: campaign
native/frame_007650.png CROSS   # new game
native/frame_008050.png CROSS   # difficulty
native/frame_008450.png CROSS   # Basic Training
```

What it showed (2026-12-03) is in docs/RECOMP_NOTES.md, "PCSX2 compared".

## Beside other PCSX2 instances: the pad as a cheat (2026-12-05)

- `pcsx2_pad_pnach.py SCRIPT > OUT.pnach` (from VP2S_Recomp): hooks the game's `scePadRead` (0x426058) and writes the
  script's pad report over what it returns, by the game's own read count (30 a second; the first about 8 s after
  launch). Exact and repeatable, no device: nothing reaches other PCSX2 instances, and theirs don't reach this one.
- `pcsx2_cheat_run.py SCRIPT OUTDIR [--seconds S] [--every E]`: writes the cheat into an instance folder of its own
  (`COD5_PCSX2_CHEAT_DATA`), boots, captures the window every E seconds as `pcsx2_tNNNNN_rNNNN.png` (time in tenths,
  reads so far through PINE slot 28013).
- The instance folder: `PCSX2/inis/PCSX2.ini` with every pad and hotkey binding removed, `[InputSources]` SDL and
  Keyboard false, an absolute `Bios`, `PINESlot = 28013`, slot 1 on a card file; `PCSX2/gamesettings/SLUS-21746_BFF3DBCB.ini`
  with `[EmuCore] EnableCheats = true`. The pnach has no `[group]` header: PCSX2 applies ungrouped lines whenever cheats
  are on (a group only once enabled).
- The card: a formatted 8 MB card file with the port's save added (`ps2mc.py add CARD OUT DIR`, from
  Breath_Of_Fire_Dragon_Quarter_Recomp's tools, DIR the port's `mc0/BASLUS-21746COD501` after the last level). PCSX2
  loads it, and Chapter Select reaches every level.
- `routes/`: read-counted routes to Ettelbruck, The Race to Bastogne and The Rhine. What they showed:
  docs/RECOMP_NOTES.md, "Three later levels".

The older tools (`pcsx2_route.py`, `pcsx2_capture.py`) use the virtual pad and still refuse to run beside another PCSX2.

Reaching a later level with the virtual pad and a folder card (2026-12-04, superseded by the card file above): PCSX2's slot 1 is a folder card,
so a copy of the port's card after the last level (`--card-dir`'s `mc0/BASLUS-21746COD501`) in a new folder under the
data folder's `memcards`, named in `PCSX2.ini`'s `Slot1_Filename`, has every level unlocked. With a save the boot is:
the autosave notice (Cross), the title (Start), the card checked and loaded, Select Profile (Cross), the card loaded
again, the main menu (Cross: Campaign), then Campaign's third row **Chapter Select** (Down, Down, Cross), the campaign
(Winter Offensive: Ettelbruck, The Race to Bastogne, The Relief of Bastogne, Battle of Bure; Victory in Europe: The
Rhine, ...), the mission, Select Difficulty, the level's title card. The port's own pictures match PCSX2's autosave
notice (distance 4.4) but not its title (15 - 18, the blinking "Press START"), and a looser `--match` took the wrong
screens: route the notice only and press the rest by time (`--then`), measured from PCSX2's captures.

Tried since (2026-12-04): PCSX2 takes a card folder without `_pcsx2_superblock` as a blank card and ignores the save
folders in it. With page 0 of a formatted 8 MB card as the superblock (512 bytes; PCSX2's own are 8192) the game still
found no save (Select Profile, then "No Call of Duty save data present"). Next: an 8192-byte superblock, or the save
made in PCSX2 itself. The autosave notice waits for Cross; `--tap CROSS` with PCSX2's own title picture as
`--start-after` (`--match 6`) gets to the title reliably.

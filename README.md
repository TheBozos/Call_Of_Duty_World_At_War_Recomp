<img src="docs/branding/cod5_banner.png" alt="Call of Duty: World at War - Final Fronts, native PC port by The Bozos" width="100%">

<div align="center">

# Call_Of_Duty_World_At_War_Recomp

**A native PC port of the PlayStation 2 *Call of Duty: World at War – Final Fronts* (Rebellion, 2008; NTSC-U, `SLUS-21746`), made by statically recompiling the game's PlayStation 2 code to C++, for Windows and Linux.**<br>
Built on [BozoEngine](https://github.com/TheBozos/BozoEngine), The Bozos' own toolchain: the game's EE code recompiled to C++, every library and kernel call it makes answered by native code. No PS2 hardware model at any level: no GS, VU, VIF/GIF, DMA, IOP or SPU2.

![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux-1b8cff)
![Compiler](https://img.shields.io/badge/compiler-GCC%20%7C%20Clang-1b8cff)
![Based on](https://img.shields.io/badge/based%20on-BozoEngine-17a35b)
![Status](https://img.shields.io/badge/status-campaign%20loads-e0a100)

</div>

> [!IMPORTANT]
> No game files are included: no ELF, IRX modules, archives, audio streams, or code generated from them.
> You need **your own copy** of the North American release, PS2 ID **`SLUS-21746`**. The port is built against that
> disc's executable:
>
> | File | SHA-1 |
> |---|---|
> | `SLUS_217.46` | `37548378dbbbee40d0f2d38b592450de38f63bb9` |

## Status

| Milestone | |
|---|:---:|
| Disc layout, executable sections and IOP modules mapped | ✅ |
| Code images found: the main executable and one SN Systems DLL (the movie player, `MISC/MPEG_DLL.ASR`) | ✅ |
| Library symbol map for the stripped executable (matcher + the game's own DLL export table + reading) | ✅ for what the boot and the front end reach |
| IOP sound/stream modules (LIBSD, SDRDRV, Rebellion's STREAM) translated to C++ | ✅ |
| VU1 (11 images) and VU0 (1 image) microprograms translated to C++ | ✅ running in level 1 (~4,500 VU1 calls a frame) |
| Boot, memory card check, notices, title screen | ✅ (offscreen captures) |
| Title screen and main menu (CAMPAIGN / OPTIONS, Campaign → New Game) | ✅ |
| Movies (logos, attract, level intros) | ✅ played natively (FFmpeg) with their sound in the window; Start or Cross skips; headless runs skip them |
| Sound and music | ✅ menu music, level 1 sound and the movies' soundtracks (recorded with `--wav` and checked by ear) |
| Memory card saves | ✅ Save Progress writes the card; a new run loads it and offers Resume Game; the autosave at each mission's end writes it (checkpoints are kept in memory, for Restart from Checkpoint: the save holds the campaign's progress) |
| Level 1 loads and runs, HUD and tutorial text | ✅ (about full speed on the farm on the test machine, in a window: VU1 and the GS drawing on threads of their own) |
| 3D in levels | 🟡 level 1 draws whole: buildings, soldiers, foliage, grass, sky and shadows, with the end-of-frame distance blur and glow |
| Gameplay | 🟡 level 1's first objectives played by pad script: walk to the target range, pick up the rifle (objective complete, checkpoint), aim down the sights and shoot |
| Keyboard and mouse controls (native PC input; the disc's USB keyboard driver is never used) | 🟡 a shooter's layout by default, direct mouse aim (not in menus or cutscenes), the hints name the keys ("Press Spc to jump"); first hand test: playable |
| Save states | 🟡 save and load in level 1 (`--save-state-at`, `--load-state`), the GS memory, CLUT buffer, GS registers and VU1 included; older states still load |
| Level 2 (Betio) | 🟡 loads after level 1 ("Continue to next level", the title card) and plays: the landing craft under fire with the M1 Garand, the HUD and compass, explosions and smoke; not compared with PCSX2 yet |
| Levels 3 - 13 (Betio Airfield to Shuri Castle) | 🟡 each loads, with its title card and memory card save, and plays (cutscenes, HUD, the tank level), reached in turn with the mission skip: the whole campaign runs to the title screen again; each level's state then ran 9,000 frames (about 5 minutes) of scripted walking, firing and turning with god mode, without a fault or a hang. Not played through by hand; Codename: Forager's foliage at full speed (a VU1 clipper no longer splitting every triangle), the horizon haze tested against the scene's depth (Ettelbruck no longer washed out) and The Rhine's colour grade drawn (a desaturation, no longer a dark green); not compared with PCSX2 yet |
| Test cheats (`COD5_CHEATS=god,friends,ammo`, `COD5_CONSOLE=<frame>:MissionSuccess`) | 🟡 the game's own developer console toggles and commands: infinite ammo, god mode (a frag grenade at the player's feet: killed without it, alive with it) and the mission skip checked |
| In-game options, in the game's own menus and style (no overlay): Cheats and Quit Game in the main menu's OPTIONS and the pause menu, the window's video settings on the Video Options page (resolution, windowed / fullscreen / borderless, render scale, anti-aliasing, texture filtering, texture upscale, the game's frame rate, sync to monitor) | ✅ checked by pad script in hidden windows: each page drawn, the toggles, Complete Mission and Quit Game |
| Widescreen (the game's own Display Mode: 16:9 with more of the scene at the sides) | 🟡 levels: the game's own wide 3D and narrowed HUD; the front end, which the game leaves at 4:3, narrowed by the port to keep its shapes; movies at 4:3 in the middle. Not checked by hand in a visible window yet |
| 60 frames/s (Video Options: Frame Rate 30 (Console) / 60) | ✅ the game moves by the time it measures, so at 60 it keeps its speed (walking covers the same ground in the same time); every level's play holds 60 in a window on the test machine; cutscenes and menus keep their own 30 |
| Linux build (checked in WSL: headless runs end with the same RAM as Windows, byte for byte) | ✅ |

## Screenshots

Native frames captured offscreen from the running port (512 x 448 game frame, scaled):

| Memory card check | Title screen |
|---|---|
| <img src="docs/screenshots/memory_card_check.png" width="420"> | <img src="docs/screenshots/title.png" width="420"> |

| Main menu | Campaign |
|---|---|
| <img src="docs/screenshots/main_menu.png" width="420"> | <img src="docs/screenshots/campaign.png" width="420"> |

| Level 1 intro movie | Level 1, opening cutscene |
|---|---|
| <img src="docs/screenshots/level1_intro_movie.png" width="420"> | <img src="docs/screenshots/level1_cutscene.png" width="420"> |

| Level 1, the farm (distance blur and glow) | Level 1, the M1 Garand picked up at the target range |
|---|---|
| <img src="docs/screenshots/level1_farm.png" width="420"> | <img src="docs/screenshots/level1_rifle.png" width="420"> |

| Level 2, the landing craft under fire | Level 2, on the beach |
|---|---|
| <img src="docs/screenshots/level2_landing.png" width="420"> | <img src="docs/screenshots/level2_beach.png" width="420"> |

| Level 5, Mount Tapochau | Level 7, the race to Bastogne in a Sherman |
|---|---|
| <img src="docs/screenshots/level5_tapochau.png" width="420"> | <img src="docs/screenshots/level7_bastogne_tank.png" width="420"> |

| In-game options: the port's rows under the game's | Video Options: the window's settings |
|---|---|
| <img src="docs/screenshots/options_port_rows.png" width="420"> | <img src="docs/screenshots/video_options.png" width="420"> |

| Pause menu: Cheats | Widescreen: the front end at its own shape in a 16:9 picture |
|---|---|
| <img src="docs/screenshots/pause_cheats.png" width="420"> | <img src="docs/screenshots/options_widescreen.png" width="420"> |

## Building

You need your own disc image. On Windows, from an MSYS2 UCRT64 shell with GCC, CMake and Ninja:

```bash
git clone https://github.com/TheBozos/Call_Of_Duty_World_At_War_Recomp.git
cd Call_Of_Duty_World_At_War_Recomp
scripts/extract_iso.sh "/path/to/your/disc.iso"   # the disc's files into game/ (checks the executable's SHA-1)
scripts/build_runtime.sh                           # fetches the pinned BozoEngine release, builds cod5-headless and codwaw
scripts/run.sh --frames 600                        # the headless runner (no window, no audio device)
```

### Linux

Checked on Ubuntu 26.04 (GCC 15, in WSL). The packages, then the same commands as above:

```bash
sudo apt install cmake ninja-build pkg-config g++ python3 libarchive-tools libavcodec-dev libavutil-dev libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev libxfixes-dev libxkbcommon-dev libwayland-dev wayland-protocols libegl-dev libgl-dev libdrm-dev libgbm-dev libdecor-0-dev libpulse-dev libasound2-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libibus-1.0-dev
```

The X11, Wayland, OpenGL and audio headers are SDL3's, built from source with the window. `cod5-headless` needs none of
them. With the same save state and frames, the Linux and Windows builds end with the same game RAM, byte for byte. In
WSL the game draws on the GPU through Mesa's Direct3D 12 driver, which it picks itself there.

See [docs/RECOMP_NOTES.md](docs/RECOMP_NOTES.md) for how the port is made and what each stage found.

## Credits

Made by The Bozos (boubou666, Arzaroth) on [BozoEngine](https://github.com/TheBozos/BozoEngine). *Call of Duty: World at War – Final Fronts* belongs to its
publisher (Activision) and developer (Rebellion); this project contains none of their files.

## License

MIT, for the files in this repository (see [LICENSE](LICENSE)). The game is not included.

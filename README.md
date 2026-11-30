# Zonai Native

[![License: GPL-3.0-or-later](https://img.shields.io/badge/license-GPL--3.0--or--later-blue)](LICENSE)
[![Content guard](https://github.com/fgabe/zonai-native/actions/workflows/content-guard.yml/badge.svg)](https://github.com/fgabe/zonai-native/actions/workflows/content-guard.yml)

**Zonai Native** is a native PC port of *Hyrule Warriors: Age of Imprisonment* (Nintendo Switch 2) for
**Windows and Linux**, built by static recompilation. The game's ARM64 code is translated to C ahead of time and compiled together with a
C/C++ runtime; an NVN 2 implementation runs the graphics on Vulkan and translates the game's shaders to SPIR-V.

It continues [Alano6678/hwaoi-recomp](https://github.com/Alano6678/hwaoi-recomp) and
[LibertyPrime27's optimized fork](https://github.com/LibertyPrime27/Hyrule-Warriors-AOI-Recomp-Optimized), with a
focus on Linux, memory use on 8 GiB graphics cards and everyday polish.

> [!IMPORTANT]
> **No game content is distributed here.** You need your own copy of the game. The installer compiles the game on
> your PC from your own files; the result is for your own use and must not be shared.

> [!WARNING]
> **Alpha.** Exploration, combat and co-op work in the tested scope, but a full playthrough has not been verified.
> Expect bugs, and back up your saves.

## Download and install

Get the latest build from the [Releases](https://github.com/fgabe/zonai-native/releases) page.

### Windows

1. Download and run **`Zonai-Native-Setup-<version>.exe`**. It installs for your user only, without administrator
   rights. A portable `Zonai-Native-<version>-Windows-x64.zip` is attached too.
2. Start **Zonai Native Compiler** from the Start menu.
3. Choose your game **NUP** (optionally a separate update or DLC NUP) and an output folder, then click
   **Compile / update**. The first build takes a while.
4. Click **Open compiled game**.

### Linux

1. Download **`Zonai-Native-<version>-x86_64.AppImage`** and make it executable:
   `chmod +x Zonai-Native-*.AppImage`
2. Run it, choose your game NUP and an output folder, then click **Compile / update**.
3. Click **Open compiled game**. The output folder also holds `zonai-native.sh`, which starts the game without the
   compiler; add it to Steam as a non-Steam game to play from Steam or Game Mode.

The AppImage needs glibc 2.34 or newer (SteamOS 3, Ubuntu 22.04, Debian 12, Fedora 35 and later).

To update, run the new release against the same output folder: saves, settings and finished work are kept.

### Requirements

| | |
| --- | --- |
| Game | *Hyrule Warriors: Age of Imprisonment* version **1.0.3** as a NUP (title `04003F40232DE000`, NCM 196608). Merged update/DLC NUPs work. Other versions and encrypted XCI/NSP files are refused. |
| CPU | x86-64 with AVX2 |
| GPU | Vulkan 1.3 with `VK_EXT_external_memory_host` (current NVIDIA, AMD and Intel drivers; RADV on Linux). 8 GiB VRAM plays at 1440p. |
| RAM | 16 GiB minimum, 32 GiB recommended |
| Disk | 20 GiB free for the output folder; keep the NUP where it is after compiling |
| OS | Windows 10/11 x64, or Linux x86-64 with kernel 6.7 or newer and glibc 2.34 or newer |

## Playing

| Key | |
| --- | --- |
| **Esc** | Settings menu (graphics, sound, controls, players) |
| **F10** / L3 + R3 | Performance overlay |
| **F11** | Fullscreen (borderless) |

Settings are saved in `hwaoi.ini` in the game folder. Resolution changes need a restart.

**Frame rate.** The game's logic runs one fixed step per frame, so 90 and 120 FPS make the whole game run faster.
Play at **60 FPS**. For smoother motion use a frame generation tool such as Lossless Scaling; built-in frame
generation is in development.

## Features

**Performance and loading**
- Crowded fights run about 3–4× faster than the first ports (13–18 → ~57 FPS on an RTX 3080).
- Shader pipelines build in the background; first scene loads and first-time moves no longer freeze the game.
- Game data is verified once instead of on every launch.

**Memory**
- Runs on 16 GiB PCs and 8 GiB graphics cards: compressed idle command copies, unused shaders dropped, a lazy heap
  when memory is short, and a sparse VRAM mirror that backs only the buffers the game actually binds
  (1440p on an 8 GiB card: ~3.5–3.8 GiB VRAM).
- Linux: guest memory is shared with the GPU directly instead of through a 5.7 GiB shadow copy.

**Graphics**
- Correct lighting in caves and other torch- or crystal-lit areas.
- 720p to 4K presets with the menus and HUD scaled to match; SMAA, HDR10 output and AMD FSR 3.1/4 upscaling.

**Game and input**
- Two-player co-op with a separate controller or keyboard per player, per-player bindings and hot-plugging.
- Update 1.0.3 and DLC support; docked/handheld switch at runtime.
- Mute and pause while the window is in the background.
- The game's icon is taken from your own NUP.

**Linux**
- Native build with SDL3, PipeWire-friendly audio, and fixes for modern libopus.

## Status

| | Area | |
| --- | --- | --- |
| ✅ | Boot, movies, audio | Opening movies, music and voices |
| ✅ | Exploration and combat | Opening areas and early missions |
| ✅ | Co-op | Two players on separate devices; split-screen in every mission not verified |
| ✅ | Update and DLC | Merged or separate NUPs |
| 🔧 | Rendering | Outdoor areas, caves and combat render; some reported crash scenes await retesting |
| 🔧 | Full playthrough | Later missions unverified |
| 🧪 | 90 / 120 FPS | Selectable, but speeds up gameplay |
| 🧪 | Built-in frame generation | FSR 3 frame interpolation, not yet presented (developer option) |

✅ works in the tested scope · 🔧 in progress · 🧪 experimental

## Building from source

The installer runs these steps for you. To do it by hand you need Python 3.12+, Clang/LLD, Ninja and the .NET 10
SDK, plus the game's extracted ExeFS and RomFS.

```sh
python tools/hwaoi.py --help
python tools/hwaoi.py verify
```

Resource preparation, C generation, compiling/linking and launching are separate steps (`prepare-romfs`,
`generate`, `build`, `launch`). The Linux build is described in [docs/hwaoi/linux.md](docs/hwaoi/linux.md);
`tools/linux/build.sh` and `tools/linux/play.sh` wrap it. More documentation is in [docs/hwaoi](docs/hwaoi).

## Reporting bugs

Open an [issue](https://github.com/fgabe/zonai-native/issues) with your OS, CPU, GPU and driver, the resolution and
frame-rate setting, where it happened, and the relevant part of the runtime log. Never attach game files, keys or
screenshots of the game. See [CONTRIBUTING.md](CONTRIBUTING.md).

## Credits

- **[Alano6678](https://github.com/Alano6678)** — the original [HWAoI Recomp](https://github.com/Alano6678/hwaoi-recomp):
  game profile, recompiler adaptation, NVN 2 work, the compiler, memory updates and Simplified Chinese.
- **[LibertyPrime27](https://github.com/LibertyPrime27)** — combat performance and quad batching, lighting fix,
  loading stutter, memory work for 16 GiB PCs, update/DLC support, two-player co-op.
- **[ripps818](https://github.com/ripps818)** — resolution and UI canvas, SMAA, HDR10, FSR and Linux improvements.
- **[PrimeWalkerVN](https://github.com/PrimeWalkerVN)** — recorder compatibility on affected AMD GPUs.
- **[fgabe](https://github.com/fgabe)** — Zonai Native: Linux port and AppImage, audio, VRAM and memory work.
- **[DKB Recomp](https://github.com/Lucas-blip-png/dkb-pc-recomp)** by Lucas-blip-png — the recompiler, runtime,
  Vulkan/NVN layer and shader translator this project is built on (pinned in [config/upstream.json](config/upstream.json)).
- **[Savage Wind Recomp](https://github.com/Revivedx/SavageWindRecomp)** — menu adaptations and frame generation driver.
- TotK Recomp, MacNativeGames, Ryujinx, Eglantine, deko3d and the other projects listed in
  [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## License

GPL-3.0-or-later overall, with inherited MIT and third-party terms preserved. See [LICENSE](LICENSE),
[LICENSE-MIT](LICENSE-MIT) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

*Hyrule Warriors* and *The Legend of Zelda* are trademarks of Nintendo. This project is not affiliated with or
endorsed by Nintendo or Koei Tecmo.

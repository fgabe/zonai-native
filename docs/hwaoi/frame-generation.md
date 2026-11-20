# Frame generation (AMD FSR 3 frame interpolation) — handoff

Status 2026-11-21: **step 1 of 3 done** (commit 886cb63). The SDK and the driver compile and link into the game;
nothing calls them yet, so the game behaves as before.

Goal: 60 fps game logic with one interpolated frame per pair, presented at 120 Hz. One frame at the midpoint is the
SDK's design point and the best quality it gives. 240 Hz (three frames per pair) would need the SDK's shaders changed:
the midpoint is hard-coded (motion halved, `fMotionVector * 0.5f`, in the motion-vector field, previous-depth
reconstruction and disocclusion passes); not planned.

Why not real 120 fps: HWAoI's gameplay is frame-counted. About 315 sites in `main` read a 60 Hz tick count
(`[[main+0x284e610]]`, the u32 at `main+0x2896720`, copied each frame at `main+0x1af5b18` from `[[main+0x284e650]]`).
Patching the float frame step (`main+0x1af60d4`, kept as the opt-in `hwaoi_step` set) left the game at 2x; feeding
the count as 1,0,1,0 broke movement, physics and spawning. Age of Calamity (same Koei Tecmo engine family) reached the
same conclusion in its recomp. Details: `recomp/patches-hwaoi196608-rate.txt` and git history of 2026-11-20.

## What is in the tree

| Path | What |
|---|---|
| `runtime/third_party/FidelityFX/` | AMD FidelityFX SDK 1.1.4 subset (MIT, `LICENSE.txt`), as vendored by Savage Wind Recomp: frame interpolation, optical flow, Vulkan backend, `ffx_compat.h`, prebuilt SPIR-V in `spirv/` |
| `runtime/vk_framegen.cpp`, `runtime/vk_framegen.h` | Savage Wind's driver (MIT): `fg_dispatch(cb, FgConfig *, FgFrame *)` records frame interpolation's prepare, optical flow and the interpolation into `cb`, writing `FgFrame.out` |
| `tools/ffx_shaders.py` | rebuilds the SPIR-V headers with glslangValidator (Savage Wind, MIT) |
| `tools/build_game.py` | `FFX_SOURCES` / `ffx_flags()`: the SDK's sources and the driver's include paths |
| `THIRD_PARTY_NOTICES.md` | Savage Wind's and AMD's notices |

`g_fg_vk` (physical device, device, a wait-idle callback) must be filled before the first `fg_dispatch`.

## Step 2: inputs (`FgConfig`, `FgFrame`)

Frame structure from `docs/hwaoi/temporal-recon.md` (measured on the battle replay):

- **Depth**: the scene's d32fs8 target at scene size (G-buffer pass). Ordinary depth (not reversed) is to be
  confirmed; set `FgConfig.depth_inverted` accordingly.
- **Motion vectors**: the game draws its own velocity target, rg16f at scene size (vs 0e09, fs 675fd1beeaa4390d,
  stencil-tested). Upstream's FSR temporal path (`runtime/vk_temporal.c`, `temporal_mv_spv.h`) already finds and
  uses it; reuse that detection. Work out the scale/sign for `FgFrame.motion_scale` from its encoding.
- **HUD-less image**: copy the output right after the tonemap draw (vs d67d, fs 047b6309d5f91a1c; at native scene it
  writes the output image), before world UI and the HUD. The SDK compares it with the final image to keep the HUD
  sharp. Savage Wind's lesson: the copy must encode exactly as the presented image (it used a blit into an sRGB image),
  otherwise everything is treated as HUD.
- **Camera** (`near_`, `far_`, `fovy`, position and axes): the recon notes say the 1x1 probe pass's vertex `c3[0..3]`
  holds this frame's view-projection; find near/far/fov in the scene's constant buffers the way Savage Wind did for
  BotW (`docs/SAVAGE-WIND.md` "Inputs").
- **Reset** on camera cuts, menus, loading and movies (no history); the SDK's scene change detection catches the
  rest. Movies are 29.97 fps VP9 (`ov_movie.c`): leave frame generation off while one plays.

Reference: Savage Wind `runtime/nvn/vulkan/exec.c` (search "frame generation") and `docs/SAVAGE-WIND.md`
"Frame generation (AMD FSR 3)", in `~/Projects/SavageWindRecomp-src/repo`.

## Step 3: presenting (`runtime/gfx_present.c`)

The interpolated image goes through the same present path as a real frame (crop, scaling, SMAA, HDR10, overlay).
Savage Wind (`device.c` `present_locked`, `present_wait_turn`): the present thread waits until each frame of a pair is
drawn (its submission's timeline value), presents the generated frame at once and the real one half a frame interval
later, as AMD's frame interpolation swapchain does; the swapchain gets one more image for the queued pair, and
acquire/present share a lock. Their first two attempts paced by the CPU clock and ghosted on G-SYNC; pace by GPU
completion.

## Settings to add

An Off/On row (default Off) and an environment override, following the naming of `runtime/cfg.c`
(`TOTK_*` keys, `HWAOI_*` environment aliases). Off must leave the present path exactly as today.

## Test plan

- Off: bit-identical presents to the current build (existing present fixtures).
- On, at 1080p and 1440p on an 8 GiB card: presented rate about 2x drawn, no extra VRAM pressure (check the
  per-minute `mem: vram frame` lines), HUD sharp while the camera turns, no smear around the player, menus and movies
  unaffected.

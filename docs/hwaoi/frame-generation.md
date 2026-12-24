# Frame generation (AMD FSR 3 frame interpolation)

Status 2026-12-24: **step 2 done for the camera; the characters' own motion (step 2b) works in a battle; step 3 is open.**
Step 1 (886cb63): the SDK and the driver build into the game. Step 2: with `HWAOI_FRAME_GEN=1` the inputs are gathered
and the interpolated frame is made at every present (it is not yet presented at twice the rate: the frame counter
stays at 60). Without the variable none of it runs.

## Step 2 as built (runtime/vk_fg.c, vk_temporal.c, gfx_present.c)

- **Depth, motion vectors, camera**: vk_temporal.c's classification, lighting-draw camera and motion pass
  (`shaders/temporal_mv.comp`) now run for frame generation too, without FSR (no jitter, no FSR context). The R32F
  depth copy (reversed Z, near 64, far 210000) and the camera-only vectors (render pixels, previous minus current)
  go to the SDK with `motion_scale` 1 and `meters_per_unit` 0.01 (units likely cm). `vk_temporal_scene` hands them
  over at the present. **The game's rg16f velocity target is not usable** (sky-only motion-blur term, recon section 4).
- **HUD-less image**: after the game's RCAS (cs `503c621cb3352326`), its copy back into the output image (fs `207c...`)
  is the last draw before the HUD. The output image is copied (vkCmdCopyImage: same bytes, no sRGB conversion) before
  the next op that writes (vk_exec.c walk, `writes_image`) or at the end of the submission. The HUD, minimap and
  objective list stay sharp in the generated frames.
- **Colour, output**: the present's sRGB -> UNORM crop copy (`encoded_source`) is the colour input; `vk_fg_record`
  records the SDK's prepare, optical flow and interpolation on the present's command buffer, which is ordered before
  the next frame's replay by `vk_present_drain`.
- **Reset**: no history after a frame without a scene, camera or HUD-less image, on a cut (10 m jump, ~35 degree turn)
  or when the motion pass had no previous camera.
- Measured 2026-11-22, 2560x1440, RTX 3070 Ti: ~10,000 frames generated in a 3.5-minute scripted battle run, 0 missed
  for HUD-less image or size, the game still at 60 drawn fps with the interpolation recorded every frame. 877 frames
  in one stretch had **no camera** (another lighting shader or block layout: to be found).

Test knobs: `HWAOI_FG_VIEW=generated` (only generated frames, in place of the game's: the hardest view for ghosting),
`debug` (the SDK's debug view), `hudless`, `stencil` (the scene's stencil as colours); `HWAOI_FG_LOG=1`.

### Characters: the open problem

Camera turns, animations in place, menus and cutscenes interpolate cleanly. **Movement the player controls ghosts**:
characters move on their own, and the follow camera trails the player, so camera-derived vectors are wrong on them
(double image of the player and of running enemies). The SDK blends its game-vector result with its optical-flow
result by a lenient colour-similarity test (`ffx_frameinterpolation.h`, `fGameMvBias`), so wrong game vectors win.

- **Character mask (works)**: the G-buffer's stencil marks characters (player, allies, enemies, animals, held items)
  with 1 in bits 0-1, the world with 2, the sky 0 (`HWAOI_FG_VIEW=stencil`; values read from the view's colours,
  `HWAOI_TEMPORAL_CHARS=<bits>`, 0 for off). The motion pass writes it as a mask (view = 2).
- Now (merged from Age of Decomp): a character pixel takes the screen-still or the
  camera's motion, whichever last frame's depth confirms (temporal_mv.comp). Limbs still get no motion of their own.
- Tried before it: characters keep only the camera's rotation (`follow`, removed): still ghosts, the camera does not
  follow rigidly. Tried: 8x8 block matching of character pixels between the two HUD-less images
  (`shaders/fg_charmv.comp`, `HWAOI_FG_CHAR_MOTION=1`, off by default): tears crowds into blocks and smears limbs and
  capes. Image matching is a dead end here.

## Step 2b: the characters' own motion (runtime/vk_charmv.c)

Judged in a battle with the merged motion above: the player is clean when running, turning and attacking; nearby
enemies still smear when they and the camera move fast, because their limbs have no motion of their own.

- Every G-buffer draw the stencil marks as a character is drawn a second time with the rasterizer off and its
  `gl_Position` captured by transform feedback (`vk_pipeline_capture` patches the game's vertex shader), so bones,
  world and camera are already applied.
- At the scene's end each draw is matched with one of last frame's: same shader, index data and counts, then the nearest
  by the first values of its constant blocks. Its triangles are drawn into the motion vectors from both sets of
  positions (`shaders/fg_objmv*`), only where the scene's depth holds that surface. A draw without a match keeps the
  motion pass's vector.
- Not covered: geometry shaders, restarted strips, indirect draws, more than 96 MiB of positions a frame.
- Runs only with `HWAOI_FRAME_GEN=1`; `HWAOI_FG_OBJECT_MOTION=0` turns it off. The log's `fg: characters:` line counts
  the captured and matched draws every 600 frames.

Judged 2026-12-24 at 2560x1440 on an RTX 3070 Ti, only generated frames shown, the same scripted route into a battle
with and without it: without it nearby enemies get double heads, ghost horns and see-through bodies while the camera
turns; with it they are solid, limbs and weapons included. 180-193 character draws a frame, 97-99% matched, up to
26 MiB of positions. Blurred patches remain here and there in dense crowds (not traced: wrong matches between identical
enemies, or surfaces hidden in the frame before). Names and health bars over the characters still double. The cost was
not measured on its own.

Savage Wind's `mvec.c` (PR #194) gave the idea of matching draws; it was dropped there because foliage matched the wrong
draw. Here only characters are matched; the world keeps the camera's vectors.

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

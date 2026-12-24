# Frame generation (AMD FSR 3 frame interpolation)

Status 2026-12-24: **step 2 done for the camera; the characters' own motion (step 2b) works in a battle; step 3 (shown between the
game's frames) runs in a battle; its look on a 120 Hz screen is not judged yet.**
Step 1 (886cb63): the SDK and the driver build into the game. Step 2: with `HWAOI_FRAME_GEN=1` the inputs are gathered
and the interpolated frame is made at every present. Without the variable none of it runs.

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
- **Reset**: no history after a frame without a scene, camera or HUD-less image, on a cut (10 m jump, ~5 degree turn in one frame)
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

### Trails, sparks, explosions: `HWAOI_FG_REAL=1` (off by default)

Effects are blended into the scene without depth, so they get the motion of what is behind them and are shown twice or
torn. With `HWAOI_FG_REAL=1` (`shaders/fg_real.comp`, `show_real`) the generated picture shows the game's newest picture
where its last two differ by more than 25 of 255 along the vectors, over about 40 pixels.

- Seen 2026-12-24 in ten captured frames of a battle with the camera turning, the same frame with and without: slashes,
  glows, flames and torn enemies are whole. It changed 2-29% of the picture; those places move at the game's 60 fps, not
  120. The game ran at the same rate. Left at the edges: a doubled club tip, a missing foot, a letter mixed in a name.
- **Not judged in motion yet**, which is why it is off.
- Tried before it, dropped: the effects' quads drawn into the vectors at their own depth (whole quads; only where they
  changed the picture; only where the two pictures agree better). The last scored better in every frame measured and
  still broke explosions and weapons into pieces: judge the generated pictures, not that score.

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
enemies, or surfaces hidden in the frame before). Names and health bars: next section. The cost was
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

### Names and health bars over the characters

The game draws them with the HUD's vertex shaders into the scene's picture, after the scene's end and before its own
sharpening (RCAS). So they are in the HUD-less image and had the motion of whatever is behind them.

- Their draws (vertex shaders `e5853e950e0f9379` for names, `6914f8cefd4bced2` for bars; depth test on, no depth write,
  between the scene's end and the HUD-less copy) are captured like the characters', into buffers of their own.
- A label is matched by its place: its matrix gives the position on the 1920x1080 canvas and the scene depth, the
  camera's reprojection says where that was last frame, and the nearest one of the same shape within 60 canvas units is
  taken. Without a match it keeps the motion of what is behind it.
- Its motion is drawn into the vectors when the HUD-less image is taken, where it is in front of the scene, and its
  depth into the depth copy: the SDK gives a pixel the motion of the nearest surface that lands on it.
- Bars are drawn after names: a name's rectangle (about 402x87) is mostly empty, and gave the bars inside it its own
  motion (52 pixels off in a captured turn). Still open: characters behind the empty part take the name's motion.
- Above 1080p `ui_edges` draws the bars from a copy of their vertices at another base. The capture has to use that base
  (it did not at first, and an earlier version of this page concluded that motion does not help the bars).

Characters: a match that puts a vertex more than about 1.5 m from where the camera's motion alone would is another enemy
of the same kind, and is dropped per pixel (`REACH`).

Measured 2026-12-24 (1440p, RTX 3070 Ti, a battle with the camera turning about 90 pixels a frame, one run of 10 raw
captures each, bars found in both real frames):

| | bars with their own motion throughout | bars whole in the generated frame |
|---|---|---|
| before (wrong vertices) | 12% | 34% |
| motion | 94% | 63% |
| motion and depth | 98% | 64% |
| and without wrong enemy matches | 89% | 71% |

The runs differ in what is on screen, and bars that the HUD covers count as not whole. Of the 24 bars that were not whole
in the last run, most of the nine looked at were under the mission banner.

Left: a bar next to a name takes the name's motion, whose quad (402x87 pixels) is far larger than its text; an enemy that
just came into view has no last frame. Judge by raw images or the window (`HWAOI_SHOTS` saves the game's own frames).

## Step 3: presenting (`runtime/gfx_present.c`, `runtime/vk_backend.c`)

- One present makes both pictures: two swapchain images are acquired and drawn in one submission (`record_picture`:
  SMAA, colour or HDR10, scaling, overlay), the generated one first. Drawn separately, the game's own picture would
  wait in the queue behind the next frame's rendering.
- The present thread waits until the pair is drawn, presents the generated picture, and the game's own half a frame
  interval later (`pair_wait`; the interval is smoothed over the game's presents). A thread waiting in
  `vk_present_drain` for the next queued present ends that wait early. The swapchain gets one image more.
- Only on a screen of 100 Hz or more, and not while our menu is open; `HWAOI_FG_PAIR=1` or `0` overrides the screen.
  At 60 Hz with vertical sync the second picture would halve the game's speed.
- The game's own picture is shown half a frame later than without frame generation.
- The overlay shows the pictures on screen and the game's frames apart (`vk_fg_rate`). `HWAOI_TRACE=present` logs each
  pair's gap.

- Measured 2026-12-24 (1440p, RTX 3070 Ti, immediate mode, no screen of 100 Hz attached): the same build and route,
  the last 48 s mostly battle: 59.2 fps without pairs, 59.4 with. Every battle frame had its pair; generated to real
  8.3 ms (5th percentile about 5), real to next generated 8.4 ms (95th about 13, it follows when the GPU is done).

## Settings to add

An Off/On row (default Off) and an environment override, following the naming of `runtime/cfg.c`
(`TOTK_*` keys, `HWAOI_*` environment aliases). Off must leave the present path exactly as today.

## Test plan

- Off: bit-identical presents to the current build (existing present fixtures).
- On, at 1080p and 1440p on an 8 GiB card: presented rate about 2x drawn, no extra VRAM pressure (check the
  per-minute `mem: vram frame` lines), HUD sharp while the camera turns, no smear around the player, menus and movies
  unaffected.

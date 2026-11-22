// Frame generation (vk_fg.c, HWAOI_FRAME_GEN=1): AMD FSR 3 frame interpolation (vk_framegen.cpp) between each two
// frames the game draws. Step 2 of docs/hwaoi/frame-generation.md: the inputs are gathered and the interpolated frame
// is made at the present; presenting it at twice the rate (the pacing) is step 3. Off: none of this runs.
#pragma once
#include "vk_exec.h"
#include "vk_temporal.h"

int vk_fg_wanted(void);   // HWAOI_FRAME_GEN=1 (fixed for the run)
int vk_fg_stencil_view(void);   // HWAOI_FG_VIEW=stencil (with frame generation): the motion pass paints the stencil
// The stencil bits that mark characters in the scene depth (mask, value); 0: characters get the camera's motion
int vk_fg_char_stencil(uint32_t *mask, uint32_t *value);

// ---- the replaying thread
// prepare_draw, with the draw's fragment shader: after the game's RCAS (cs 503c...), its copy back into the output
// image (fs 207c...) is the last draw before the HUD; its target is copied (the HUD-less image) before the next op
// that writes.
void vk_fg_draw(VkExec *ex, const GfxShader *fs);
void vk_fg_dispatch(const GfxShader *cs);   // op_dispatch: the game's RCAS arms the HUD-less copy
extern int vk_fg_hudless_pending;           // walk: before a draw, dispatch, copy or clear, and at the record's end
void vk_fg_hudless_flush(VkExec *ex);

// What the present of one frame needs (vk_backend.c PresentJob carries it to the present thread)
typedef struct {
    int ok;                     // this frame has every input: generate
    VkTemporalScene scene;      // depth, motion vectors, camera
    VkImage hudless;            // the HUD-less image: UNORM bytes as the presented image holds them, crop size
    VkFormat hudless_format;
    uint32_t w, h;
    int reset;                  // a cut, or the first frame after one without generation: no history
    uint64_t frame_id;          // +1 per generated frame
    float frame_ms;             // since the previous frame
    float right[3], up[3], fwd[3], fovy;
} VkFgJob;
// present_image (vk_backend.c): the inputs for the present of image (w x h, crop {x, y, w, h} or NULL); job->ok = 0
// when this frame is not generated (logged now and then with the reason)
void vk_fg_present(VkImage image, int w, int h, const int crop[4], VkFgJob *job);

// ---- the present thread
void vk_fg_job(const VkFgJob *job);   // before vk_present_blit: the job of the frame it presents
// gfx_present.c present_image, on the present's command buffer: color is the presented crop as UNORM bytes (w x h,
// GENERAL, written by commands before this point). Records the interpolation between the previous frame and this one
// and returns its image (same format and size, GENERAL), or VK_NULL_HANDLE (no job for this present, or it failed).
// *show: what HWAOI_FG_VIEW asks the present to show instead of color (VK_NULL_HANDLE: the game's frame, the default).
VkImage vk_fg_record(VkCommandBuffer cb, VkImage color, VkFormat fmt, int w, int h, VkImage *show);

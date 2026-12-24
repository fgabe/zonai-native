// Frame generation (vk_fg.h): the inputs of AMD FSR 3 frame interpolation (vk_framegen.cpp, from Savage Wind Recomp)
// in HWAoI's frame, and the interpolated frame made on the present's command buffer.
//
// - Depth, motion vectors and camera: vk_temporal.c's (its classification, camera capture and motion pass run for
//   frame generation too): the scene depth as R32F (reversed Z: near 64, far 210000 world units), camera-only motion
//   vectors in render pixels (last frame's window position minus this one's), the view-projection of the lighting
//   draw. Characters moving on their own get only the camera's motion; the SDK's optical flow has to find the rest.
// - The HUD-less image: the game sharpens its output with FSR 1 RCAS (cs 503c621cb3352326, every frame), into an
//   image of its own, and copies that back into the output image (fs 207c...); the HUD is drawn into the output image
//   after that. The output image is copied right after that copy-back draw, before the next op that writes anything:
//   world UI (markers, damage numbers) is in it, the HUD is not. It is the presented image's own bytes (a copy, not a
//   blit: no sRGB conversion), so where there is no HUD it matches the presented image bit for bit, which is how the
//   SDK tells the HUD apart (Savage Wind: a copy that encoded differently made everything look like HUD).
// - Reset (no history): a cut (the camera jumped over 10 m or turned over ~35 degrees in a frame), a frame without a
//   camera or the previous frame's, or the first frame after one that was not generated (menus without a 3D scene,
//   loading, movies). The SDK's own scene change detection catches the rest.
// - At the present: vk_backend.c takes this frame's inputs (vk_fg_present) with the present job; the present thread
//   records the interpolation (vk_fg_record) after the present's sRGB -> UNORM crop copy (gfx_present.c
//   encoded_source), which is the colour input. The next frame's replay waits for that present's submission
//   (vk_present_drain) before it submits anything, so the inputs are not overwritten before the interpolation reads
//   them.
//
// The frame made here is shown between the game's (gfx_present.c, pair_wanted); HWAOI_FG_VIEW=generated shows it in
// place of the game's frame (a frame behind), =debug the SDK's debug view, =hudless the HUD-less copy (to check it),
// =stencil the scene's stencil bits as colours (bits 0-1 red, 2-3 green, 4-7 blue: which bits mark characters).
// HWAOI_FG_LOG=1 logs the inputs every 2 s.
#include "vk_fg.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include "vk.h"
#include "vk_framegen.h"
#include "fg_charmv_spv.h"
#include "fg_real_spv.h"

#define RCAS_CS 0x503c621cb3352326ull   // the game's FSR 1 RCAS (docs/hwaoi/temporal-recon.md)
#define COPY_FS_PREFIX 0x207cu          // its copy back into the output image (top 16 bits of the SPIR-V hash)
#define METERS_PER_UNIT 0.01f           // world units are likely centimetres (near plane 64, far 210000)
#define CUT_UNITS 1000.0                // 10 m
#define CUT_DOT 0.996                   // ~5 degrees: a full-stick turn is 3.3 a game step; skipped steps (6.5, 9.8) only blend into ghosts

typedef struct {
    VkImage img;
    VmaAllocation mem;
    VkFormat fmt;
    uint32_t w, h;
} FgImg;

int vk_fg_hudless_pending;

// The replaying thread's
static struct {
    int rcas;                  // the game's RCAS ran this frame
    VkImage src;               // the copy-back draw's target, its format and render area
    VkFormat src_fmt;
    uint32_t src_level, src_layer, src_w, src_h;
    FgImg hud;
    int hud_ok;                // hud holds this frame's HUD-less image, of src
    VkImage hud_of;
    uint64_t last_serial, frame_id, last_ns;
    int have_prev;             // the previous frame was generated
    double prev_pos[3], prev_fwd[3];
    uint64_t presents, generated, missed[6];
} R;

typedef struct { VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkPipeline pipe; int state; } FgPass;   // state: 0 not made, 1 made, -1 failed

// The present thread's
static struct {
    VkFgJob job;
    int pending, broken;
    FgImg out;
    FgImg prev;                // the previous generated frame's HUD-less image (character motion)
    int prev_ok;
    FgPass chars, real;        // fg_charmv.comp, fg_real.comp
    FgImg mask;                // fg_real.comp's tiles
    VkSampler samp;
    VkImageView views[8][10];  // made per frame, destroyed 8 presents later (the present's fences are done by then)
    unsigned vring;
} P;

static int log_on(void) {
    static int on = -1;
    if (on < 0) on = rt_knob("FG_LOG", "0");
    return on;
}

int vk_fg_fsr_wanted(void) {
    static int on = -1;
    if (on < 0) {
        on = cfg_int("TOTK_FRAME_GEN") == 1;   // 2..6 are NVIDIA's (vk_fg_wanted); "off" reads as 0
        if (on)
            rt_log("fg: frame generation on (HWAOI_FRAME_GEN=1): AMD FSR 3 frame interpolation, HWAOI_FG_VIEW %s",
                   cfg_get("TOTK_FG_VIEW") && *cfg_get("TOTK_FG_VIEW") ? cfg_get("TOTK_FG_VIEW") : "unset");
    }
    return on;
}

static VkFormat unorm_of(VkFormat f) {
    return f == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : f == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : f;
}

static void full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

static void wait_idle(void) {
    vk_queue_lock();
    vkDeviceWaitIdle(vk_ctx()->device);
    vk_queue_unlock();
}

// im for w x h of fmt (a new size or format: the old one goes once the GPU is idle), in GENERAL. 0: not made (logged).
static int fg_image(VkCommandBuffer cb, FgImg *im, VkFormat fmt, uint32_t w, uint32_t h, VkImageUsageFlags usage,
                    const char *what) {
    const VkCtx *c = vk_ctx();
    if (im->img && im->fmt == fmt && im->w == w && im->h == h) return 1;
    if (im->img) {
        wait_idle();
        vmaDestroyImage(c->vma, im->img, im->mem);
        memset(im, 0, sizeof *im);
    }
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT |
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkResult r = vmaCreateImage(c->vma, &ii, &ai, &im->img, &im->mem, NULL);
    if (r != VK_SUCCESS) {
        rt_log("fg: the %s image %ux%u format %d could not be made (%d)", what, w, h, (int)fmt, (int)r);
        memset(im, 0, sizeof *im);
        return 0;
    }
    im->fmt = fmt, im->w = w, im->h = h;
    VkImageMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = im->img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                           .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &di);
    rt_log("fg: %s image %ux%u format %d", what, w, h, (int)fmt);
    return 1;
}

// ---------------------------------------------------------------- the replaying thread
void vk_fg_dispatch(const GfxShader *cs) {
    if (vk_fg_fsr_wanted() && cs && vk_temporal_spirv_hash(cs) == RCAS_CS) R.rcas = 1;
}

void vk_fg_draw(VkExec *ex, const GfxShader *fs) {
    if (!vk_fg_fsr_wanted() || !R.rcas || !fs || vk_temporal_spirv_hash(fs) >> 48 != COPY_FS_PREFIX) return;
    const VkExecTarget *t = &ex->color[0];
    VkFormat f = unorm_of(t->format);
    if (ex->pass_ncolor != 1 || !t->image || t->is3d || t->samples > 1 || t->blocks ||
        (f != VK_FORMAT_R8G8B8A8_UNORM && f != VK_FORMAT_B8G8R8A8_UNORM))
        return;
    R.src = t->image, R.src_fmt = t->format, R.src_level = t->level, R.src_layer = t->base_layer;
    R.src_w = ex->pass_w < t->width ? ex->pass_w : t->width;
    R.src_h = ex->pass_h < t->height ? ex->pass_h : t->height;
    R.rcas = 0;
    vk_fg_hudless_pending = 1;   // after this draw (the next op that writes, or the record's end)
}

void vk_fg_hudless_flush(VkExec *ex) {
    vk_fg_hudless_pending = 0;
    vk_exec_barrier(ex);   // ends the pass: the copy-back draw is done
    vk_temporal_labels(ex);
    VkCommandBuffer cb = ex->cb;
    if (!fg_image(cb, &R.hud, unorm_of(R.src_fmt), R.src_w, R.src_h, VK_IMAGE_USAGE_TRANSFER_DST_BIT, "HUD-less"))
        return;
    VkImageCopy rg = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, R.src_level, R.src_layer, 1},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .extent = {R.src_w, R.src_h, 1}};
    vkCmdCopyImage(cb, R.src, VK_IMAGE_LAYOUT_GENERAL, R.hud.img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    ex->recorded++;
    vk_exec_barrier(ex);   // the HUD draws after it
    R.hud_ok = 1, R.hud_of = R.src;
}

enum { M_SCENE, M_HUDLESS, M_CAMERA, M_SIZE, M_NONE };
static const char *const miss_name[] = {"no new 3D scene", "no HUD-less image of the presented one",
                                        "no camera", "HUD-less image of another size than the crop"};

static void normalize(double v[3]) {
    double n = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (n > 0) v[0] /= n, v[1] /= n, v[2] /= n;
}

void vk_fg_present(VkImage image, int w, int h, const int crop[4], VkFgJob *job) {
    memset(job, 0, sizeof *job);
    if (!vk_fg_fsr_wanted()) return;
    R.presents++;
    int cx = 0, cy = 0, cw = w, ch = h;
    if (crop && crop[2] > 0 && crop[3] > 0) cx = crop[0], cy = crop[1], cw = crop[2], ch = crop[3];
    VkTemporalScene s;
    int have = vk_temporal_scene(&s), fresh = have && s.serial != R.last_serial;
    if (have) R.last_serial = s.serial;
    int miss = !fresh ? M_SCENE : !R.hud_ok || R.hud_of != image ? M_HUDLESS : !s.camera ? M_CAMERA
             : cx || cy || (uint32_t)cw != R.hud.w || (uint32_t)ch != R.hud.h ? M_SIZE : M_NONE;
    R.hud_ok = 0, R.rcas = 0;   // per frame
    uint64_t now = plat_now_ns();
    float ms = R.last_ns ? (float)((now - R.last_ns) / 1e6) : 16.67f;
    R.last_ns = now;
    if (miss != M_NONE) {
        // (the first time each, then every 600 in play or with HWAOI_FG_LOG: menus and loading screens are not news)
        if (!R.missed[miss]++ || (R.missed[miss] % 600 == 0 && (R.generated || log_on())))
            rt_log("fg: frame %llu not generated: %s (%llu so far)", (unsigned long long)R.presents, miss_name[miss],
                   (unsigned long long)R.missed[miss]);
        R.have_prev = 0;
        return;
    }
    // The camera's axes from the row-vector view-projection: column j of M gives clip coordinate j, so columns 0, 1 and
    // 3 are P00 * right, P11 * up and forward (clip w = view depth)
    double right[3], up[3], fwd[3];
    for (int k = 0; k < 3; k++) right[k] = s.vp[k * 4 + 0], up[k] = s.vp[k * 4 + 1], fwd[k] = s.vp[k * 4 + 3];
    double p11 = sqrt(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
    normalize(right), normalize(up), normalize(fwd);
    double dp = 0, dot = 0;
    for (int k = 0; k < 3; k++) {
        double d = s.cam_pos[k] - R.prev_pos[k];
        dp += d * d, dot += fwd[k] * R.prev_fwd[k];
    }
    int cut = dp > CUT_UNITS * CUT_UNITS || dot < CUT_DOT;
    job->ok = 1;
    job->scene = s;
    job->hudless = R.hud.img, job->hudless_format = R.hud.fmt, job->w = R.hud.w, job->h = R.hud.h;
    job->reset = !R.have_prev || !s.moving || cut;
    job->frame_id = ++R.frame_id;
    job->frame_ms = ms > 0 && ms < 100 ? ms : 16.67f;
    for (int k = 0; k < 3; k++)
        job->right[k] = (float)right[k], job->up[k] = (float)up[k], job->fwd[k] = (float)fwd[k];
    job->fovy = p11 > 0 ? (float)(2 * atan(1 / p11)) : 0.7156f;
    for (int k = 0; k < 3; k++) R.prev_pos[k] = s.cam_pos[k], R.prev_fwd[k] = fwd[k];
    R.have_prev = 1;
    if (++R.generated == 1 || (log_on() && R.generated % 120 == 0))
        rt_log("fg: frame %llu: scene %ux%u, output %dx%d, camera at %.0f %.0f %.0f, fovy %.1f, moved %.1f, turn dot "
               "%.4f%s, %.2f ms (%llu generated, missed: scene %llu, HUD-less %llu, camera %llu, size %llu)",
               (unsigned long long)R.presents, s.w, s.h, cw, ch, (double)s.cam_pos[0], (double)s.cam_pos[1],
               (double)s.cam_pos[2], job->fovy * 57.29578, sqrt(dp), dot, job->reset ? ", reset" : "", (double)ms,
               (unsigned long long)R.generated, (unsigned long long)R.missed[M_SCENE],
               (unsigned long long)R.missed[M_HUDLESS], (unsigned long long)R.missed[M_CAMERA],
               (unsigned long long)R.missed[M_SIZE]);
}

// ---------------------------------------------------------------- the present thread
void vk_fg_job(const VkFgJob *job) {
    P.job = *job;
    P.pending = job->ok;
}

static void fg_wait_idle(void) {
    // (the present thread, inside present_image: no other submission is recorded while it runs, the queue lock keeps
    // the present thread's own submissions out)
    wait_idle();
}

typedef enum { V_REAL, V_GENERATED, V_DEBUG, V_HUDLESS, V_STENCIL } View;

static View view(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = cfg_get("TOTK_FG_VIEW");
        v = !e || !*e ? V_REAL : !strcmp(e, "generated") ? V_GENERATED : !strcmp(e, "debug") ? V_DEBUG
          : !strcmp(e, "hudless") ? V_HUDLESS : !strcmp(e, "stencil") ? V_STENCIL : V_REAL;
        if (e && *e && v == V_REAL && strcmp(e, "real"))
            rt_log("fg: HWAOI_FG_VIEW=%s is not one of real, generated, debug, hudless, stencil: the game's frames are "
                   "shown", e);
    }
    return (View)v;
}

int vk_fg_stencil_view(void) { return vk_fg_fsr_wanted() && view() == V_STENCIL; }

// ---- character motion (fg_charmv.comp): what the stencil marks as characters gets motion measured from the images
// p's pipeline: samplers sampled images from binding 0 on, then storage images; 20 bytes of push constants
static int pass_init(FgPass *p, const uint32_t *spv, size_t bytes, uint32_t samplers, uint32_t bindings) {
    if (p->state) return p->state > 0;
    p->state = -1;
    const VkCtx *c = vk_ctx();
    VkDescriptorSetLayoutBinding b[6];
    for (uint32_t i = 0; i < bindings; i++)
        b[i] = (VkDescriptorSetLayoutBinding){i, i < samplers ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                              1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
                                           .bindingCount = bindings, .pBindings = b};
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 20};
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST,
                              .minFilter = VK_FILTER_NEAREST, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                              .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = spv};
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(c->device, &dci, NULL, &p->dsl) != VK_SUCCESS) return 0;
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &p->dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(c->device, &li, NULL, &p->layout) != VK_SUCCESS ||
        (!P.samp && vkCreateSampler(c->device, &si, NULL, &P.samp) != VK_SUCCESS) ||
        vkCreateShaderModule(c->device, &mi, NULL, &m) != VK_SUCCESS)
        return 0;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"},
                                      .layout = p->layout};
    VkResult r = vkCreateComputePipelines(c->device, VK_NULL_HANDLE, 1, &ci, NULL, &p->pipe);
    vkDestroyShaderModule(c->device, m, NULL);
    if (r != VK_SUCCESS) return 0;
    p->state = 1;
    return 1;
}

static VkImageView frame_view(int i, VkImage img, VkFormat fmt) {
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView *v = &P.views[P.vring % 8][i];
    if (vkCreateImageView(vk_ctx()->device, &vi, NULL, v) != VK_SUCCESS) *v = VK_NULL_HANDLE;
    return *v;
}

// The character pixels' vectors in the motion vector image, measured between the previous HUD-less image and this
// one. 0: not run (the first frame, another size, without HWAOI_FG_CHAR_MOTION=1).
static int char_motion(VkCommandBuffer cb, const VkFgJob *j) {
    static int on = -1;
    // Off by default: 8x8 tiles matched one by one tore crowds into blocks and smeared animated limbs and capes in
    // play (2026-11-22); per-object motion vectors are the planned replacement. HWAOI_FG_CHAR_MOTION=1 for tests.
    if (on < 0) on = rt_knob("FG_CHAR_MOTION", "0") == 1;
    const VkTemporalScene *s = &j->scene;
    if (!on || !P.prev_ok || j->reset || !s->char_mask || s->w != j->w || s->h != j->h || P.prev.w != j->w ||
        P.prev.h != j->h || !pass_init(&P.chars, fg_charmv_spv, sizeof fg_charmv_spv, 3, 4))
        return 0;
    VkImageView cv = frame_view(0, j->hudless, j->hudless_format), pv = frame_view(1, P.prev.img, P.prev.fmt);
    VkImageView mv = frame_view(2, s->char_mask, VK_FORMAT_R8G8B8A8_UNORM), vv = frame_view(3, s->mv, VK_FORMAT_R16G16_SFLOAT);
    if (!cv || !pv || !mv || !vv) return 0;
    VkDescriptorImageInfo ii[4] = {{P.samp, cv, VK_IMAGE_LAYOUT_GENERAL}, {P.samp, pv, VK_IMAGE_LAYOUT_GENERAL},
                                   {P.samp, mv, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, vv, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet wr[4];
    for (int i = 0; i < 4; i++)
        wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = (uint32_t)i,
                                       .descriptorCount = 1, .pImageInfo = &ii[i],
                                       .descriptorType = i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                               : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    struct { int32_t size[2]; float lambda; int32_t min_px; } pc = {{(int32_t)s->w, (int32_t)s->h}, 0.002f, 8};
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, P.chars.pipe);
    rec_push(vk_pipeline_push_fn(), cb, VK_PIPELINE_BIND_POINT_COMPUTE, P.chars.layout, 0, 4, wr);
    vkCmdPushConstants(cb, P.chars.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cb, (s->w + 7) / 8, (s->h + 7) / 8, 1);
    full_barrier(cb);
    return 1;
}

// The game's own picture in the generated one, where its two pictures do not agree (fg_real.comp)
static void show_real(VkCommandBuffer cb, const VkFgJob *j, VkImage color) {
    static int on = -1;
    // Off by default: whole in still pictures (2026-12-24), but these places move at the game's rate; not yet judged in motion
    if (on < 0) on = rt_knob("FG_REAL", "0") == 1;
    const VkTemporalScene *s = &j->scene;
    if (!on || !P.prev_ok || j->reset || P.prev.w != j->w || P.prev.h != j->h || P.real.state < 0) return;
    if (!pass_init(&P.real, fg_real_spv, sizeof fg_real_spv, 4, 6) ||
        !fg_image(cb, &P.mask, VK_FORMAT_R32_SFLOAT, (j->w + 7) / 8 * 2, (j->h + 7) / 8, VK_IMAGE_USAGE_STORAGE_BIT, "difference")) {
        rt_log("fg: the pass that shows the game's own effects could not be made: they stay blended");
        P.real.state = -1;
        return;
    }
    const struct { VkImage img; VkFormat fmt; } im[6] = {{j->hudless, j->hudless_format}, {P.prev.img, P.prev.fmt},
        {s->mv, VK_FORMAT_R16G16_SFLOAT}, {color, j->hudless_format}, {P.mask.img, P.mask.fmt}, {P.out.img, P.out.fmt}};
    VkDescriptorImageInfo ii[6];
    VkWriteDescriptorSet wr[6];
    for (int i = 0; i < 6; i++) {
        VkImageView v = frame_view(4 + i, im[i].img, im[i].fmt);
        if (!v) return;
        ii[i] = (VkDescriptorImageInfo){i < 4 ? P.samp : VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
        wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = (uint32_t)i,
                                       .descriptorCount = 1, .pImageInfo = &ii[i],
                                       .descriptorType = i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                               : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    }
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, P.real.pipe);
    rec_push(vk_pipeline_push_fn(), cb, VK_PIPELINE_BIND_POINT_COMPUTE, P.real.layout, 0, 6, wr);
    for (int pass = 0; pass < 3; pass++) {
        int32_t pc[5] = {(int32_t)j->w, (int32_t)j->h, (int32_t)s->w, (int32_t)s->h, pass};
        uint32_t px = pass == 2 ? 8 : 64;
        vkCmdPushConstants(cb, P.real.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        vkCmdDispatch(cb, (j->w + px - 1) / px, (j->h + px - 1) / px, 1);
        full_barrier(cb);
    }
}

// This frame's HUD-less image becomes the previous one for the next frame's character motion and show_real
static void keep_prev(VkCommandBuffer cb, const VkFgJob *j) {
    if (!fg_image(cb, &P.prev, j->hudless_format, j->w, j->h, VK_IMAGE_USAGE_TRANSFER_DST_BIT, "previous HUD-less")) {
        P.prev_ok = 0;
        return;
    }
    VkImageCopy rg = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .extent = {j->w, j->h, 1}};
    vkCmdCopyImage(cb, j->hudless, VK_IMAGE_LAYOUT_GENERAL, P.prev.img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    full_barrier(cb);
    P.prev_ok = 1;
}

VkImage vk_fg_record(VkCommandBuffer cb, VkImage color, VkFormat fmt, int w, int h, VkImage *show) {
    *show = VK_NULL_HANDLE;
    if (!P.pending || P.broken) return VK_NULL_HANDLE;
    P.pending = 0;
    const VkFgJob *j = &P.job;
    if (fmt != j->hudless_format || (uint32_t)w != j->w || (uint32_t)h != j->h) {
        static int told;
        if (told++ < 4)
            rt_log("fg: the presented crop %dx%d format %d is not the HUD-less image's %ux%u format %d: not generated",
                   w, h, (int)fmt, j->w, j->h, (int)j->hudless_format);
        return VK_NULL_HANDLE;
    }
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(vk_ctx()->phys, fmt, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
        rt_log("fg: format %d has no storage image support here: frame generation off for this run", (int)fmt);
        P.broken = 1;
        return VK_NULL_HANDLE;
    }
    if (!fg_image(cb, &P.out, fmt, (uint32_t)w, (uint32_t)h, VK_IMAGE_USAGE_STORAGE_BIT, "interpolated")) {
        P.broken = 1;
        return VK_NULL_HANDLE;
    }
    if (!g_fg_vk.dev) g_fg_vk = (FgVk){vk_ctx()->phys, vk_ctx()->device, fg_wait_idle};
    const VkTemporalScene *s = &j->scene;
    View v = view();
    FgConfig cfg = {(uint32_t)w, (uint32_t)h, s->w, s->h, fmt, fmt, true};
    FgFrame f = {.color = {color, fmt, (uint32_t)w, (uint32_t)h},
                 .hudless = {j->hudless, fmt, j->w, j->h},
                 .depth = {s->depth, VK_FORMAT_R32_SFLOAT, s->w, s->h},
                 .motion = {s->mv, VK_FORMAT_R16G16_SFLOAT, s->w, s->h},
                 .motion_scale = {1.0f, 1.0f},   // render pixels
                 .out = {P.out.img, fmt, (uint32_t)w, (uint32_t)h},
                 .near_ = s->near_, .far_ = s->far_, .fovy = j->fovy, .meters_per_unit = METERS_PER_UNIT,
                 .frame_ms = j->frame_ms, .frame_id = j->frame_id, .reset = j->reset != 0, .debug_view = v == V_DEBUG};
    memcpy(f.cam_pos, s->cam_pos, sizeof f.cam_pos);
    memcpy(f.cam_up, j->up, sizeof f.cam_up), memcpy(f.cam_right, j->right, sizeof f.cam_right);
    memcpy(f.cam_fwd, j->fwd, sizeof f.cam_fwd);
    full_barrier(cb);   // the replay's writes (earlier submissions) and the present's crop copy
    VkImageView *views = P.views[++P.vring % 8];
    for (size_t i = 0; i < sizeof P.views[0] / sizeof *views; i++)
        if (views[i]) vkDestroyImageView(vk_ctx()->device, views[i], NULL), views[i] = VK_NULL_HANDLE;
    int chars = char_motion(cb, j);
    if (!fg_dispatch(cb, &cfg, &f)) {
        rt_log("fg: the FSR 3 frame interpolation failed (see the [fg] line above): frame generation off for this run");
        P.broken = 1;
        return VK_NULL_HANDLE;
    }
    full_barrier(cb);
    show_real(cb, j, color);
    keep_prev(cb, j);
    static int first, first_chars;
    if (chars && !first_chars++) rt_log("fg: character motion measured from the images (fg_charmv)");
    if (!first++)
        rt_log("fg: first interpolated frame %dx%d format %d (scene %ux%u, near %g far %g, fovy %.1f deg)", w, h,
               (int)fmt, s->w, s->h, (double)s->near_, (double)s->far_, j->fovy * 57.29578);
    *show = v == V_GENERATED || v == V_DEBUG ? P.out.img : v == V_HUDLESS ? j->hudless : VK_NULL_HANDLE;
    if (v == V_STENCIL && s->stencil_view && s->w == (uint32_t)w && s->h == (uint32_t)h) *show = s->stencil_view;
    return P.out.img;
}

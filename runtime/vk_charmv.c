// Motion vectors of the characters for frame generation. The game has none: its velocity target holds the sky only, and
// the camera's motion (temporal_mv.comp) is wrong for whatever moves by itself, which then ghosts in the made frames.
//
// Every G-buffer draw the stencil marks as a character (value 1 in bits 0-1) is drawn a second time with the rasterizer
// off and its clip positions captured by transform feedback: the game's own vertex shader has then applied bones, world
// and camera. At the scene's end each draw is matched with one of last frame's, and its triangles are drawn into the
// motion vectors from both sets of positions (fg_objmv), where the scene's depth holds that surface. Exact per vertex,
// limbs and capes included. A draw without a match keeps what temporal_mv.comp gave it.
//
// Matching: the same shader, index data and counts, and of those the nearest by the first values of its constant blocks
// (the object's first bone or world matrix: absolute differences, so the position in world units outweighs rotation).
//
// The names and health bars over the characters are drawn into the scene's picture too, by the HUD's shaders after the
// scene's end (frame dump of 2026-12-24, passes 0362 and 0365), and would get the motion of what is behind them. They
// are captured the same way, into frames of their own, and resolved when the HUD-less image is taken. Each is looked for
// where the camera's motion says it was last frame.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "fg_objmv_pos_spv.h"
#include "fg_objmv_spv.h"
#include "host.h"
#include "platform/platform.h"
#include "vk_charmv.h"
#include "vk_fg.h"
#include "vk_rec.h"
#include "vk_temporal.h"

enum { MAX_DRAWS = 2048, MAX_PIPES = 1024, FEAT_BLOCKS = 4, FEAT = 12 * FEAT_BLOCKS };
#define START_BYTES (16ull << 20)
#define LABEL_BYTES (1ull << 20)   // a name is a quad or a few
// The vertex shader of the names, its SPIR-V hash as passes.txt names it. Its first block: the projection (rows 2-5 by
// column) and at row 6 the element's matrix, whose last column is its place on the 1920x1080 canvas and its depth.
// The bars' has the same block; most of the HUD uses it too, without the depth test.
#define NAME_VS 0xe5853e950e0f9379ull
#define BAR_VS 0x6914f8cefd4bced2ull
#define MAX_BYTES (96ull << 20)   // shortcut: a fuller frame leaves its last draws without motion; raise it if the log says so

typedef struct { uint64_t key; VkDeviceSize off; uint32_t verts; int taken; const void *match; int bar; float feat[FEAT]; } Draw;   // match: last frame's Draw; bar: a label that is a health bar, not a name

typedef struct { VkBuffer buf; VmaAllocation mem; VkDeviceSize cap, used; Draw *d; int n; uint64_t serial; } Frame;
typedef struct { const GfxShader *vs; VkPipelineLayout layout; uint64_t state; VkPipeState s; VkPipeline pipe; int ready; } Pipe;

static struct {
    int init;                  // 0 not yet, 1 ready, -1 off
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind;
    PFN_vkCmdBeginTransformFeedbackEXT begin;
    PFN_vkCmdEndTransformFeedbackEXT end;
    Frame f[2];
    int cur;
    Frame label[2];            // serial: the scene the labels belong to
    int label_cur;
    uint64_t labels_done;      // the scene whose labels are resolved: what follows is the HUD
    uint32_t minus_w;
    VkDeviceSize want;         // what the fullest frame asked for
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkPipeline pipe, zpipe;    // zpipe: the labels' depth, NULL without blending of R32F
    // the capture pipelines: added by the replaying thread, built by a thread of their own
    Pipe p[MAX_PIPES];
    volatile int np, stop;
    PlatMutex lock;
    PlatCond work;
    PlatThread *thread;
    struct { uint64_t frames, draws, matched, waiting, full, skipped, labels, labels_matched; } st;
} C;

int vk_charmv_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_FG_OBJECT_MOTION");
        on = vk_fg_fsr_wanted() && vk_ctx() && vk_ctx()->has_transform_feedback && !(e && !strcmp(e, "0"));
        if (vk_fg_fsr_wanted()) rt_log("fg: the characters' own motion is %s", on ? "on" : "off");
    }
    return on && C.init >= 0;
}

static int frame_buffer(Frame *f, VkDeviceSize cap) {
    const VkCtx *c = vk_ctx();
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = cap,
                             .usage = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateBuffer(c->vma, &bi, &ai, &f->buf, &f->mem, NULL) != VK_SUCCESS) return f->buf = VK_NULL_HANDLE, 0;
    f->cap = cap;
    return 1;
}

typedef struct { float size[2], tolerance, limit; uint32_t minus_w, label; float reach, pad, reproject[16]; } Push;   // fg_objmv.frag

typedef struct { VkBuffer buf; VmaAllocation mem; } Old;
static void old_free(void *arg) {   // completion thread
    Old *o = arg;
    vmaDestroyBuffer(vk_ctx()->vma, o->buf, o->mem);
    free(o);
}

// f's buffer goes once the GPU is done with this submission, which reads it; its captures are gone with it
static void retire(VkExec *ex, Frame *f) {
    Old *o = malloc(sizeof *o);
    if (!o) rt_fatal("vk: out of memory");
    *o = (Old){f->buf, f->mem};
    vk_completion_add(ex->fence, old_free, o);
    f->buf = VK_NULL_HANDLE, f->cap = 0, f->n = 0;
}

static void builder(void *arg) {
    (void)arg;
    for (int i = 0;;) {
        plat_mutex_lock(&C.lock);
        while (!C.stop && i >= C.np) plat_cond_wait(&C.work, &C.lock);
        plat_mutex_unlock(&C.lock);
        if (C.stop) return;
        C.p[i].pipe = vk_pipeline_capture(&C.p[i].s, C.p[i].layout);
        __atomic_store_n(&C.p[i].ready, 1, __ATOMIC_RELEASE);
        i++;
    }
}

static int init(void) {
    if (C.init) return C.init > 0;
    C.init = -1;
    const VkCtx *c = vk_ctx();
    C.bind = (void *)vkGetDeviceProcAddr(c->device, "vkCmdBindTransformFeedbackBuffersEXT");
    C.begin = (void *)vkGetDeviceProcAddr(c->device, "vkCmdBeginTransformFeedbackEXT");
    C.end = (void *)vkGetDeviceProcAddr(c->device, "vkCmdEndTransformFeedbackEXT");
    if (!C.bind || !C.begin || !C.end) return 0;
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
                                           .bindingCount = 1, .pBindings = &b};
    VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &C.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    VkShaderModuleCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof fg_objmv_pos_spv,
                                   .pCode = fg_objmv_pos_spv};
    VkShaderModuleCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof fg_objmv_spv,
                                   .pCode = fg_objmv_spv};
    VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(c->device, &dci, NULL, &C.dsl) != VK_SUCCESS ||
        vkCreatePipelineLayout(c->device, &li, NULL, &C.layout) != VK_SUCCESS ||
        vkCreateShaderModule(c->device, &vi, NULL, &vm) != VK_SUCCESS ||
        vkCreateShaderModule(c->device, &fi, NULL, &fm) != VK_SUCCESS)
        return 0;
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vm, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fm, .pName = "main"}};
    VkVertexInputBindingDescription vb[2] = {{0, 16, VK_VERTEX_INPUT_RATE_VERTEX}, {1, 16, VK_VERTEX_INPUT_RATE_VERTEX}};
    VkVertexInputAttributeDescription va[2] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}, {1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0}};
    VkPipelineVertexInputStateCreateInfo in = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 2, .pVertexBindingDescriptions = vb, .vertexAttributeDescriptionCount = 2, .pVertexAttributeDescriptions = va};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState at = {.colorWriteMask = 3};
    VkPipelineColorBlendStateCreateInfo bl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1, .pAttachments = &at};
    VkDynamicState dn[2] = {VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 2, .pDynamicStates = dn};
    VkFormat fmt = VK_FORMAT_R16G16_SFLOAT;
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
        .stageCount = 2, .pStages = st, .pVertexInputState = &in, .pInputAssemblyState = &ia, .pViewportState = &vp,
        .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &bl, .pDynamicState = &dy, .layout = C.layout};
    VkResult r = vkCreateGraphicsPipelines(c->device, VK_NULL_HANDLE, 1, &pi, NULL, &C.pipe);
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(c->phys, VK_FORMAT_R32_SFLOAT, &fp);
    if (r == VK_SUCCESS && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) {
        fmt = VK_FORMAT_R32_SFLOAT;
        at = (VkPipelineColorBlendAttachmentState){.blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
            .dstColorBlendFactor = VK_BLEND_FACTOR_ONE, .colorBlendOp = VK_BLEND_OP_MAX, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
            .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .alphaBlendOp = VK_BLEND_OP_MAX, .colorWriteMask = 1};   // (reversed: nearer is larger)
        if (vkCreateGraphicsPipelines(c->device, VK_NULL_HANDLE, 1, &pi, NULL, &C.zpipe) != VK_SUCCESS) C.zpipe = VK_NULL_HANDLE;
    }
    if (!C.zpipe) rt_log("fg: no blending of R32F here: the names and bars stay out of the depth");
    vkDestroyShaderModule(c->device, vm, NULL), vkDestroyShaderModule(c->device, fm, NULL);
    for (int i = 0; i < 2; i++)
        if (!(C.f[i].d = malloc(sizeof(Draw) * MAX_DRAWS)) || !frame_buffer(&C.f[i], START_BYTES) ||
            !(C.label[i].d = malloc(sizeof(Draw) * MAX_DRAWS)) || !frame_buffer(&C.label[i], LABEL_BYTES)) return 0;
    if (r != VK_SUCCESS) return 0;
    plat_mutex_init(&C.lock), plat_cond_init(&C.work);
    if (!(C.thread = plat_thread_new(builder, NULL, "fg-capture"))) return 0;
    return C.init = 1;
}

static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x9E3779B97F4A7C15ull ^ (h >> 29); }

// The capture pipeline of the draw, or VK_NULL_HANDLE while it is built (or when it cannot be).
static VkPipeline capture_pipe(const VkPipeState *s, const VkPipeInfo *info) {
    // What the pipeline holds besides the shader: the targets, the vertex attributes and the topology's class
    uint64_t h = mix(mix(1, s->prim), s->depth_minus_w | s->depth_clamp << 1 | s->samples << 2 | (uint32_t)s->poly.mode << 8);
    for (int i = 0; i < 8; i++) h = mix(h, (uint32_t)s->color_fmt[i]);
    for (int i = 0; i < 16; i++) h = mix(h, s->vattr[i]);
    uint64_t w[sizeof s->vstream / 8 + 1] = {0};
    memcpy(w, s->vstream, sizeof s->vstream);
    for (size_t i = 0; i < sizeof w / sizeof *w; i++) h = mix(h, w[i]);
    h = mix(h, (uint32_t)s->depth_fmt);
    int n = C.np;
    for (int i = 0; i < n; i++)
        if (C.p[i].vs == s->vs && C.p[i].layout == info->layout && C.p[i].state == h)
            return __atomic_load_n(&C.p[i].ready, __ATOMIC_ACQUIRE) ? C.p[i].pipe : VK_NULL_HANDLE;
    if (n == MAX_PIPES) return VK_NULL_HANDLE;
    C.p[n].vs = s->vs, C.p[n].layout = info->layout, C.p[n].state = h, C.p[n].s = *s;
    plat_mutex_lock(&C.lock);
    C.np = n + 1;
    plat_cond_signal(&C.work);
    plat_mutex_unlock(&C.lock);
    return VK_NULL_HANDLE;
}

// The draw once more into f, its vertices captured. NULL: not possible (counted).
static Draw *capture(VkExec *ex, Frame *f, const VkPipeState *s, VkPipeline pipe, const VkPipeInfo *info, const VkCharDraw *d) {
    VkPrimitiveTopology t = vk_pipeline_topology(s->prim);
    uint32_t tris = t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ? d->count / 3
                  : t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP && !s->prim_restart && d->count > 2 ? d->count - 2 : 0;
    // (a restarted strip writes fewer triangles than its count says)
    if (!tris || s->gs || f->n == MAX_DRAWS) { C.st.skipped++; return NULL; }
    VkPipeline cap = capture_pipe(s, info);
    if (!cap) { C.st.waiting++; return NULL; }
    uint32_t verts = tris * 3 * d->instances;
    VkDeviceSize bytes = (VkDeviceSize)verts * 16;
    if (f->used + bytes > f->cap) {
        C.st.full++;
        if (f == &C.f[C.cur] && f->used + bytes > C.want) C.want = f->used + bytes;
        return NULL;
    }
    Draw *r = &f->d[f->n++];
    memset(r, 0, sizeof *r);
    r->off = f->used, r->verts = verts;
    f->used += bytes;
    C.minus_w = s->depth_minus_w;
    vkCmdBindPipeline(ex->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, cap);
    vkCmdSetRasterizerDiscardEnable(ex->cb, VK_TRUE);
    rec_capture(C.bind, C.begin, ex->cb, f->buf, r->off, bytes);
    if (d->indexed) vkCmdDrawIndexed(ex->cb, d->count, d->instances, d->first, d->base_vertex, d->base_instance);
    else vkCmdDraw(ex->cb, d->count, d->instances, d->first, d->base_instance);
    rec_capture_end(C.end, ex->cb);
    vkCmdBindPipeline(ex->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdSetRasterizerDiscardEnable(ex->cb, s->raster_discard != 0);
    ex->recorded += 8;
    return r;
}

// Where the block's element is, in clip space with w = 1. 0: the block is not laid out as expected.
static int label_place(const float c[36], float at[3]) {   // rows 0-8 of the block
    const float *px = &c[8], *py = &c[12], *pz = &c[16], *pw = &c[20];
    if (px[1] != 0 || px[2] != 0 || py[0] != 0 || py[2] != 0 || pw[3] != 1) return 0;
    at[0] = c[27] * px[0] + pw[0], at[1] = c[31] * py[1] + pw[1], at[2] = c[35] * pz[2] + pw[2];
    return isfinite(at[0]) && isfinite(at[1]) && at[2] > 0 && at[2] <= 1;
}

void vk_charmv_draw(VkExec *ex, const VkPipeState *s, VkPipeline pipe, const VkPipeInfo *info, const VkCharDraw *d) {
    if (s->ds.st && (ex->st_ref[0] & ex->st_wmask[0] & 3) == 1 && vk_temporal_gbuffer(ex)) {
        Draw *r = init() ? capture(ex, &C.f[C.cur], s, pipe, info, d) : NULL;
        if (!r) return;
        r->key = mix(mix(mix(mix(mix((uintptr_t)s->vs, d->index_addr), d->count), d->instances), d->first), (uint32_t)d->base_vertex);
        for (int slot = 0, k = 0; slot < 18 && k < FEAT_BLOCKS; slot++)
            if (ex->ubo[0][slot].addr && vk_exec_ubo_read(ex, 0, slot, 0, &r->feat[12 * k], 48)) k++;
        C.st.draws++;
        return;
    }
    if (!s->ds.dt || s->ds.dw || !ex->depth.image) return;
    uint64_t scene = vk_temporal_ended();
    if (!scene || scene == C.labels_done) return;
    uint64_t vs = vk_temporal_spirv_hash(s->vs);
    if ((vs != NAME_VS && vs != BAR_VS) || !init()) return;
    float block[36], at[3];
    if (!vk_exec_ubo_read(ex, 0, 0, 0, block, sizeof block) || !label_place(block, at)) return;
    Frame *f = &C.label[C.label_cur];
    if (f->serial != scene) f->serial = scene, f->n = 0, f->used = 0;
    Draw *r = capture(ex, f, s, pipe, info, d);
    if (!r) return;
    r->key = mix(mix((uintptr_t)s->vs, d->count), d->instances);   // (its vertices are written anew every frame)
    memcpy(r->feat, at, sizeof at);
    r->bar = vs == BAR_VS;
    C.st.labels++;
}

static double distance(const Draw *a, const Draw *b, double best) {
    double sum = 0;
    for (int i = 0; i < FEAT && sum < best; i++) {
        double e = fabs((double)a->feat[i] - (double)b->feat[i]);
        sum += e < 1e6 ? e : 1e6;   // (integers and flags read as floats; a NaN too)
    }
    return sum;
}

// How far (canvas units: 1920 across) label b of last frame is from where the camera's motion m (row vectors, this
// frame's clip space to last frame's) puts label a. INFINITY: another label.
#define LABEL_REACH 60.0f
static double label_distance(const float a[3], const float b[3], const float m[16]) {
    float p[4];
    for (int k = 0; k < 4; k++) p[k] = a[0] * m[k] + a[1] * m[4 + k] + a[2] * m[8 + k] + m[12 + k];
    if (!(p[3] > 1e-6f)) return INFINITY;
    float dx = fabsf(p[0] / p[3] - b[0]) * 960, dy = fabsf(p[1] / p[3] - b[1]) * 540, z = p[2] / p[3];
    float e = dx + dy + 500 * fabsf(z - b[2]) / b[2];   // (1% of its distance counts as 5 units)
    return e < LABEL_REACH ? e : INFINITY;
}

static void barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

// How far a character's vertex can move in a frame by itself, in clip units across: about 1.5 m, times the
// projection's 1.5. Farther is another enemy of the same kind.
#define REACH 225.0f

// f's matched draws into view (w x h) with pipe, the depth test's image or whatever else is bound as tex
static void draw_matched(VkExec *ex, const Frame *f, const Frame *q, VkPipeline pipe, uint32_t label, const float *reproject,
                         VkImageView view, VkImageView tex, VkSampler samp, uint32_t w, uint32_t h) {
    VkCommandBuffer cb = ex->cb;
    VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view,
                                    .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &at};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkViewport vp = {0, (float)h, (float)w, -(float)h, 0, 1};   // as the game's: window y grows downwards
    VkRect2D sc = {{0, 0}, {w, h}};
    vkCmdSetViewportWithCount(cb, 1, &vp);
    vkCmdSetScissorWithCount(cb, 1, &sc);
    Push pc = {{(float)w, (float)h}, 0.002f, (float)w * 0.25f, C.minus_w, label, reproject ? REACH : INFINITY};
    if (reproject) memcpy(pc.reproject, reproject, sizeof pc.reproject);
    vkCmdPushConstants(cb, C.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    VkDescriptorImageInfo zi = {samp, tex, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &zi};
    rec_push(vk_pipeline_push_fn(), cb, VK_PIPELINE_BIND_POINT_GRAPHICS, C.layout, 0, 1, &wr);
    // The bars last: they are solid, a name's rectangle is mostly empty and would give a bar inside it the name's motion.
    for (int i = 0; i < 2 * f->n; i++) {
        const Draw *a = &f->d[i % f->n], *m = a->match;
        if (!m || a->bar != (i >= f->n)) continue;
        VkBuffer bufs[2] = {f->buf, q->buf};
        VkDeviceSize offs[2] = {a->off, m->off};
        vkCmdBindVertexBuffers2(cb, 0, 2, bufs, offs, NULL, NULL);
        vkCmdDraw(cb, a->verts, 1, 0, 0);
    }
    vkCmdEndRendering(cb);
    barrier(cb);   // what was drawn; and last frame's buffer is written next
    ex->recorded += 10;
}

// The motion of f's draws since q, drawn into mv. labels: they are matched by place, and their depth goes
// into depth too: frame interpolation gives a pixel the motion of the nearest surface that lands on it, so a label
// with the depth of what is behind it loses to every character in between. Returns the number matched.
static int resolve(VkExec *ex, Frame *f, Frame *q, int labels, const float *reproject, VkImageView mv, VkImageView depth,
                   VkSampler samp, uint32_t w, uint32_t h) {
    int matched = 0;
    for (int i = 0; i < f->n; i++) {
        Draw *a = &f->d[i], *m = NULL;
        double best = INFINITY;
        for (int j = 0; j < q->n; j++) {
            Draw *b = &q->d[j];
            if (b->key != a->key || b->taken) continue;
            double e = labels ? label_distance(a->feat, b->feat, reproject) : distance(a, b, best);
            if (e < best) best = e, m = b;
        }
        a->match = m;
        if (m) m->taken = 1, matched++;
    }
    barrier(ex->cb);
    draw_matched(ex, f, q, C.pipe, labels != 0, reproject, mv, depth, samp, w, h);
    if (labels && C.zpipe) draw_matched(ex, f, q, C.zpipe, 2, reproject, depth, mv, samp, w, h);
    return matched;
}

void vk_charmv_labels(VkExec *ex, uint64_t scene, const float *reproject, VkImageView mv, VkImageView depth, VkSampler samp,
                      uint32_t w, uint32_t h) {
    if (!vk_charmv_on() || C.init != 1 || scene == C.labels_done) return;
    C.labels_done = scene;
    Frame *f = &C.label[C.label_cur], *q = &C.label[!C.label_cur];
    if (f->serial != scene) return;
    if (reproject && f->n && q->n && q->serial + 1 == scene)
        C.st.labels_matched += (uint64_t)resolve(ex, f, q, 1, reproject, mv, depth, samp, w, h);
    C.label_cur = !C.label_cur;
}

void vk_charmv_resolve(VkExec *ex, const float *reproject, VkImageView mv, VkImageView depth, VkSampler samp, uint32_t w, uint32_t h) {
    if (!vk_charmv_on() || C.init != 1) return;
    Frame *f = &C.f[C.cur], *q = &C.f[!C.cur];
    if (f->n && q->n) C.st.matched += (uint64_t)resolve(ex, f, q, 0, reproject, mv, depth, samp, w, h);
    if (++C.st.frames % 600 == 0) {
        rt_log("fg: characters: per frame %.1f draws captured, %.1f matched, %.1f waiting for a pipeline, %.1f not lists or "
               "strips, %.1f without room (%.1f MiB of %.0f); %d pipelines; labels: %.1f captured, %.1f matched", C.st.draws / 600.0, C.st.matched / 600.0,
               C.st.waiting / 600.0, C.st.skipped / 600.0, C.st.full / 600.0, (double)f->used / 1048576,
               (double)f->cap / 1048576, C.np, C.st.labels / 600.0, C.st.labels_matched / 600.0);
        memset(&C.st, 0, sizeof C.st);
    }
    if (C.want > f->cap && f->cap < MAX_BYTES) {
        VkDeviceSize cap = C.want + C.want / 2 < MAX_BYTES ? C.want + C.want / 2 : MAX_BYTES;
        retire(ex, f), retire(ex, q);
        if (!frame_buffer(f, cap) || !frame_buffer(q, cap)) C.init = -1, rt_log("fg: no memory for the characters' motion: off");
    }
    C.cur = !C.cur;
    C.f[C.cur].n = 0, C.f[C.cur].used = 0;
}

void vk_charmv_drop(void) { C.f[0].n = C.f[1].n = 0, C.f[C.cur].used = 0; }

void vk_charmv_shutdown(void) {
    if (!C.thread) return;   // (started, even if turned off since)
    plat_mutex_lock(&C.lock);
    C.stop = 1;
    plat_cond_signal(&C.work);
    plat_mutex_unlock(&C.lock);
    plat_thread_join(C.thread);
    C.init = -1;
}

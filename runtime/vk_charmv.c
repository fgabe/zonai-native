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
#define MAX_BYTES (96ull << 20)   // shortcut: a fuller frame leaves its last draws without motion; raise it if the log says so

typedef struct { uint64_t key; VkDeviceSize off; uint32_t verts; int taken; float feat[FEAT]; } Draw;
typedef struct { VkBuffer buf; VmaAllocation mem; VkDeviceSize cap, used; Draw *d; int n; } Frame;
typedef struct { const GfxShader *vs; VkPipelineLayout layout; uint64_t state; VkPipeState s; VkPipeline pipe; int ready; } Pipe;

static struct {
    int init;                  // 0 not yet, 1 ready, -1 off
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind;
    PFN_vkCmdBeginTransformFeedbackEXT begin;
    PFN_vkCmdEndTransformFeedbackEXT end;
    Frame f[2];
    int cur;
    uint32_t minus_w;
    VkDeviceSize want;         // what the fullest frame asked for
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkPipeline pipe;
    // the capture pipelines: added by the replaying thread, built by a thread of their own
    Pipe p[MAX_PIPES];
    volatile int np, stop;
    PlatMutex lock;
    PlatCond work;
    PlatThread *thread;
    struct { uint64_t frames, draws, matched, waiting, full, skipped; } st;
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
    VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20};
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
    vkDestroyShaderModule(c->device, vm, NULL), vkDestroyShaderModule(c->device, fm, NULL);
    for (int i = 0; i < 2; i++)
        if (!(C.f[i].d = malloc(sizeof(Draw) * MAX_DRAWS)) || !frame_buffer(&C.f[i], START_BYTES)) return 0;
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

void vk_charmv_draw(VkExec *ex, const VkPipeState *s, VkPipeline pipe, const VkPipeInfo *info, const VkCharDraw *d) {
    if (!s->ds.st || (ex->st_ref[0] & ex->st_wmask[0] & 3) != 1 || !vk_temporal_gbuffer(ex) || !init()) return;
    Frame *f = &C.f[C.cur];
    VkPrimitiveTopology t = vk_pipeline_topology(s->prim);
    uint32_t tris = t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ? d->count / 3
                  : t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP && !s->prim_restart && d->count > 2 ? d->count - 2 : 0;
    // (a restarted strip writes fewer triangles than its count says)
    if (!tris || s->gs || f->n == MAX_DRAWS) { C.st.skipped++; return; }
    VkPipeline cap = capture_pipe(s, info);
    if (!cap) { C.st.waiting++; return; }
    uint32_t verts = tris * 3 * d->instances;
    VkDeviceSize bytes = (VkDeviceSize)verts * 16;
    if (f->used + bytes > f->cap) {
        C.st.full++;
        if (f->used + bytes > C.want) C.want = f->used + bytes;
        return;
    }
    Draw *r = &f->d[f->n++];
    memset(r, 0, sizeof *r);
    r->key = mix(mix(mix(mix(mix((uintptr_t)s->vs, d->index_addr), d->count), d->instances), d->first), (uint32_t)d->base_vertex);
    r->off = f->used, r->verts = verts;
    for (int slot = 0, k = 0; slot < 18 && k < FEAT_BLOCKS; slot++)
        if (ex->ubo[0][slot].addr && vk_exec_ubo_read(ex, 0, slot, 0, &r->feat[12 * k], 48)) k++;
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
    C.st.draws++;
}

static double distance(const Draw *a, const Draw *b, double best) {
    double sum = 0;
    for (int i = 0; i < FEAT && sum < best; i++) {
        double e = fabs((double)a->feat[i] - (double)b->feat[i]);
        sum += e < 1e6 ? e : 1e6;   // (integers and flags read as floats; a NaN too)
    }
    return sum;
}

static void barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

void vk_charmv_resolve(VkExec *ex, VkImageView mv, VkImageView depth, VkSampler samp, uint32_t w, uint32_t h) {
    if (!vk_charmv_on() || C.init != 1) return;
    Frame *f = &C.f[C.cur], *q = &C.f[!C.cur];
    VkCommandBuffer cb = ex->cb;
    if (f->n && q->n) {
        barrier(cb);
        VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = mv,
                                        .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                              .colorAttachmentCount = 1, .pColorAttachments = &at};
        vkCmdBeginRendering(cb, &ri);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, C.pipe);
        VkViewport vp = {0, (float)h, (float)w, -(float)h, 0, 1};   // as the game's: window y grows downwards
        VkRect2D sc = {{0, 0}, {w, h}};
        vkCmdSetViewportWithCount(cb, 1, &vp);
        vkCmdSetScissorWithCount(cb, 1, &sc);
        struct { float size[2], tolerance, limit; uint32_t minus_w; } pc = {{(float)w, (float)h}, 0.002f, (float)w * 0.25f, C.minus_w};
        vkCmdPushConstants(cb, C.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        VkDescriptorImageInfo zi = {samp, depth, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &zi};
        rec_push(vk_pipeline_push_fn(), cb, VK_PIPELINE_BIND_POINT_GRAPHICS, C.layout, 0, 1, &wr);
        for (int i = 0; i < f->n; i++) {
            const Draw *a = &f->d[i];
            Draw *m = NULL;
            double best = INFINITY;
            for (int j = 0; j < q->n; j++) {
                Draw *b = &q->d[j];
                if (b->key != a->key || b->taken) continue;
                double e = distance(a, b, best);
                if (e < best) best = e, m = b;
            }
            if (!m) continue;
            m->taken = 1;
            VkBuffer bufs[2] = {f->buf, q->buf};
            VkDeviceSize offs[2] = {a->off, m->off};
            vkCmdBindVertexBuffers2(cb, 0, 2, bufs, offs, NULL, NULL);
            vkCmdDraw(cb, a->verts, 1, 0, 0);
            C.st.matched++;
        }
        vkCmdEndRendering(cb);
        barrier(cb);   // the motion vectors; and last frame's buffer is written next
        ex->recorded += 10;
    }
    if (++C.st.frames % 600 == 0) {
        rt_log("fg: characters: per frame %.1f draws captured, %.1f matched, %.1f waiting for a pipeline, %.1f not lists or "
               "strips, %.1f without room (%.1f MiB of %.0f); %d pipelines", C.st.draws / 600.0, C.st.matched / 600.0,
               C.st.waiting / 600.0, C.st.skipped / 600.0, C.st.full / 600.0, (double)f->used / 1048576,
               (double)f->cap / 1048576, C.np);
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

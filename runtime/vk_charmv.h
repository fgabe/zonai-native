// Motion vectors of the characters for frame generation (vk_charmv.c; HWAOI_FRAME_GEN=1, HWAOI_FG_OBJECT_MOTION=0 off).
#pragma once
#include "vk_exec.h"

int vk_charmv_on(void);
// After a draw of a G-buffer pass into the command buffer: when the stencil marks it as a character, it is drawn again
// with nothing rasterized and its clip positions captured. pipe/info: the draw's pipeline, bound again afterwards.
typedef struct { uint32_t count, instances, first, base_instance; int32_t base_vertex; int indexed; uint64_t index_addr; } VkCharDraw;
void vk_charmv_draw(VkExec *ex, const VkPipeState *s, VkPipeline pipe, const VkPipeInfo *info, const VkCharDraw *d);
// The scene is drawn (outside a pass): the characters' motion since last frame into mv (R16G16F, GENERAL, w x h).
// reproject: this frame's clip space to last frame's, row vectors (NULL: no camera). depth: the scene's depth as R32F
// (GENERAL). Ends the frame's captures.
void vk_charmv_resolve(VkExec *ex, const float *reproject, VkImageView mv, VkImageView depth, VkSampler samp, uint32_t w, uint32_t h);
// The labels drawn over the scene since its end (the characters' names) are complete: their motion into mv, as above.
// scene: vk_temporal_ended's.
void vk_charmv_labels(VkExec *ex, uint64_t scene, const float *reproject, VkImageView mv, VkImageView depth, VkSampler samp,
                      uint32_t w, uint32_t h);
void vk_charmv_drop(void);   // a frame without a scene's end: nothing to match the next one with
void vk_charmv_shutdown(void);

// vk_pipeline.c: a pipeline of s's vertex shader alone that writes gl_Position into transform feedback buffer 0
// (16 bytes a vertex); layout: the draw's. Any thread. VK_NULL_HANDLE: not possible.
VkPipeline vk_pipeline_capture(const VkPipeState *s, VkPipelineLayout layout);

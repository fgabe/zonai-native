#version 450
// Per-character motion (vk_charmv.c): last frame's window position minus this frame's, in render pixels, as
// temporal_mv.comp writes it, for the pixels where this surface is the one the scene's depth holds.
layout(binding = 0) uniform sampler2D depth_tex;
layout(push_constant) uniform P {
    vec2 size;         // render size in pixels
    float tolerance;   // relative depth difference up to which it is the same surface
    float limit;       // a longer motion (pixels) is a wrong match: the pixel keeps the camera's or the screen's
    uint minus_w;      // clip-space depth is -w..w
    uint label;        // 1: a name or bar over a character, not in the scene's depth: drawn where it is in front of it
                       // 2: the same one's depth into the depth image (blended: the nearer stays), depth_tex unread
    float reach;       // farther (clip units) from where the camera's motion alone puts it: a wrong match too
    mat4 reproject;    // this frame's clip space to last frame's (row vectors, stored by row)
} pc;
layout(location = 0) in vec4 cur_clip;
layout(location = 1) in vec4 prev_clip;
layout(location = 0) out vec2 mv;
void main() {
    if (cur_clip.w <= 1e-6 || prev_clip.w <= 1e-6) discard;
    float z = cur_clip.z / cur_clip.w;
    if (pc.minus_w != 0u) z = z * 0.5 + 0.5;
    if (pc.label < 2u) {
        float d = texelFetch(depth_tex, ivec2(gl_FragCoord.xy), 0).r;
        if (pc.label != 0u ? z < d : abs(d - z) > pc.tolerance * max(d, 1e-7)) discard;
    }
    vec2 prev = prev_clip.xy / prev_clip.w;
    vec2 delta = prev - cur_clip.xy / cur_clip.w;
    mv = vec2(delta.x, -delta.y) * 0.5 * pc.size;
    if (dot(mv, mv) > pc.limit * pc.limit) discard;
    if (pc.label == 0u) {
        vec4 still = pc.reproject * vec4(cur_clip.xy, z * cur_clip.w, cur_clip.w);
        if (still.w > 1e-6 && length(prev - still.xy / still.w) * prev_clip.w > pc.reach) discard;
    }
    if (pc.label == 2u) mv = vec2(z, 0.0);
}

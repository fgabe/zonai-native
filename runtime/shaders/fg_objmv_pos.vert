#version 450
// Per-character motion (vk_charmv.c): the clip positions the game's vertex shaders gave a draw in this frame and in the
// last one, both captured by transform feedback. Depth is compared in the fragment shader, not clipped here.
layout(location = 0) in vec4 cur;
layout(location = 1) in vec4 prev;
layout(location = 0) out vec4 cur_clip;
layout(location = 1) out vec4 prev_clip;
void main() {
    cur_clip = cur;
    prev_clip = prev;
    gl_Position = vec4(cur.xy, 0.5 * cur.w, cur.w);
}

#version 450
// FSR 3's motion of a thing that moves on its own (renderer.cpp,
// draw_object_motion): drawn again over the camera's motion with its
// program run on this frame's constants and the last frame's
// (nv2a::motion_vertex_program), which pass both clip positions. The
// motion is last frame's place less this one's, in render pixels.
// Compiled to SPIR-V by tools/gen/fsr3_motion_spirv.sh.
layout(push_constant) uniform Object {
    vec2 half_size;  // half the scene's viewport, render pixels
} pc;
layout(location = 0) in vec4 now;
layout(location = 1) in vec4 before;
layout(location = 0) out vec2 motion;
void main() {
    motion = before.w > 1e-6 && now.w > 1e-6 ? (before.xy / before.w - now.xy / now.w) * pc.half_size : vec2(0.0);
}

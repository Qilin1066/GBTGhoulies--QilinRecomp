#version 450
// FSR 3's reactive mask for the projected shadows (renderer.cpp,
// mark_moved_shadows). A shadow slides over a floor whose motion is the
// camera's, so FSR 3 carries last frame's shadow along with the floor: a
// ghost behind a walking character, and a faint edge before it. Where what
// was projected on a pixel isn't what was on that point of the floor last
// frame, the pixel is to be taken from this frame. A shadow at rest marks
// nothing (its edge moves under a pixel with the jitter: a change no more
// than its surroundings had last frame doesn't count), so the floor in it
// keeps its history. Compiled to SPIR-V by tools/gen/fsr3_motion_spirv.sh.
layout(push_constant) uniform Shadows {
    vec2 texel;   // 1 / the scene's render size
    vec2 jitter;  // last frame's less this one's, render pixels
} pc;
layout(set = 0, binding = 0) uniform sampler2D now;     // this frame's projections
layout(set = 0, binding = 1) uniform sampler2D before;  // last frame's
layout(set = 0, binding = 2) uniform sampler2D motion;  // last frame's place less this one's, render pixels
layout(location = 0) out float reactive;

void main() {
    const vec2 at = gl_FragCoord.xy;
    const vec4 here = textureLod(now, at * pc.texel, 0.0);
    const vec2 was = at + textureLod(motion, at * pc.texel, 0.0).xy + pc.jitter;
    const vec2 around[5] = vec2[5](vec2(0.0), vec2(-0.75, -0.75), vec2(0.75, -0.75), vec2(-0.75, 0.75), vec2(0.75, 0.75));
    vec4 least = vec4(1.0), most = vec4(0.0);
    for (int i = 0; i < 5; ++i) {
        const vec4 there = textureLod(before, (was + around[i]) * pc.texel, 0.0);
        least = min(least, there), most = max(most, there);
    }
    const vec4 change = max(here - most, least - here);
    // (0.9: AMD's advice for the most a mask should ask for.)
    reactive = clamp((max(max(change.r, change.g), max(change.b, change.a)) - 0.02) * 2.5, 0.0, 0.9);
}

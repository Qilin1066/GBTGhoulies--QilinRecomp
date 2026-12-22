#version 450
// One triangle over the target (fsr3_shadows.frag). Compiled to SPIR-V by
// tools/gen/fsr3_motion_spirv.sh.
void main() {
    gl_Position = vec4(vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0, 0.0, 1.0);
}

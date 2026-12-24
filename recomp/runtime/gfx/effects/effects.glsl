#version 450
// The optional effects on the 3D scene (docs/graphics.md, "Effects on the
// scene"): ambient occlusion and the glow of lights. Full-screen triangles
// into colour attachments; which pass is chosen by a macro (tools/gen/effects_spirv.sh compiles each once).
//
// Every pass has the same three textures and push constants:
//   area    the scene's rectangle in the frame's pixels (x, y, width, height)
//   lens    the frame's pixels a view unit covers at depth 1 (x, y), and the lens' middle (x, y)
//   depths  A, B: the view's depth is B / (depth - A); z: how many of the frame's
//           pixels a pixel of the occlusion's is across
//   own     the pass's own four
layout(push_constant) uniform Push {
    vec4 area;
    vec4 lens;
    vec4 depths;
    vec4 own;
} k;

#ifdef VERTEX
void main() {
    const vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
#else
layout(set = 0, binding = 0) uniform sampler2D first;
layout(set = 0, binding = 1) uniform sampler2D second;
layout(set = 0, binding = 2) uniform sampler2D third;
layout(location = 0) out vec4 result;

// The occlusion's pixels the area has: the first and the last.
ivec2 low() { return ivec2(k.area.xy / k.depths.z); }
ivec2 high() { return max(ivec2((k.area.xy + k.area.zw) / k.depths.z) - 1, low()); }

const float kNothing = 1e6;  // the depth of where nothing was drawn
const float kFarthest = 6e4;  // the farthest a half float holds, beside the occlusion
float view_depth(float d) {
    const float under = d - k.depths.x;
    return d >= 1.0 || abs(under) < 1e-12 ? kNothing : clamp(k.depths.y / under, 0.0, kNothing);
}

#if defined(PASS_DEPTH)
// The frame's depth as the view's. At a part of the size, the first pixel of
// each square: always the same one, or the surfaces' normals would be guesses.
void main() {
    const ivec2 from = clamp(ivec2(gl_FragCoord.xy) * int(k.depths.z), ivec2(k.area.xy), ivec2(k.area.xy + k.area.zw) - 1);
    result = vec4(view_depth(texelFetch(first, from, 0).r), 0, 0, 1);
}

#elif defined(PASS_OCCLUSION)
// Ground-truth ambient occlusion (Jimenez and others, 2016): in a few
// directions the highest things to each side within own.x of the view's
// units, and how much of the sky they leave. first: the view's depth, which
// goes out beside the occlusion, for the passes after to read both at once.
const float kPi = 3.14159265;
const int kDirections = 2, kSteps = 4;
vec3 place(vec2 at) {
    const ivec2 p = clamp(ivec2(at), low(), high());
    const float z = texelFetch(first, p, 0).r;
    return vec3((vec2(p) * k.depths.z + 0.5 - k.lens.zw) / k.lens.xy * z, z);
}
void main() {
    const vec2 at = gl_FragCoord.xy;
    const vec3 p = place(at);
    if (p.z >= kNothing) {
        result = vec4(1, kFarthest, 0, 1);
        return;
    }
    // The surface's normal from its neighbours, each way from the nearer in
    // depth (the other may lie across an edge). At the picture's own edges
    // there is one: the other is this pixel again, no way at all, and a normal of
    // it is no number (a shaded frame around the picture).
    const vec3 l = p - place(at - vec2(1, 0)), r = place(at + vec2(1, 0)) - p;
    const vec3 u = p - place(at - vec2(0, 1)), d = place(at + vec2(0, 1)) - p;
    const ivec2 here = ivec2(at);
    const bool left = here.x > low().x && (here.x >= high().x || abs(l.z) < abs(r.z));
    const bool above = here.y > low().y && (here.y >= high().y || abs(u.z) < abs(d.z));
    vec3 n = normalize(cross(left ? l : r, above ? u : d));
    const vec3 eye = normalize(-p);
    if (dot(n, eye) < 0.0) n = -n;
    const float reach = k.own.x, across = 0.5 * (k.lens.x + k.lens.y) / (p.z * k.depths.z) * reach;  // in this pass's pixels
    if (across < 1.5) {  // too far away to see any
        result = vec4(1, min(p.z, kFarthest), 0, 1);
        return;
    }
    const float walk = min(across, k.own.y);
    // A pattern of 4x4 pixels, which the blur after averages.
    const ivec2 cell = ivec2(at) & 3;
    const float turn = float((((cell.x + cell.y) & 3) << 2) + (cell.x & 3)) / 16.0;
    const float start = float((cell.y - cell.x) & 3) * 0.25;
    float seen = 0.0;
    for (int i = 0; i < kDirections; ++i) {
        const float angle = (float(i) + turn) * kPi / float(kDirections);
        const vec2 way = vec2(cos(angle), sin(angle));
        const vec3 along = vec3(way, 0.0);
        const vec3 plane = normalize(cross(along, eye));
        const vec3 flat_n = n - plane * dot(n, plane);
        const float size = length(flat_n);
        const vec3 tangent = along - eye * dot(along, eye);
        const float lean = sign(dot(tangent, flat_n)) * acos(clamp(dot(flat_n, eye) / max(size, 1e-4), 0.0, 1.0));
        float part = 0.0;
        for (int side = 0; side < 2; ++side) {
            const float to = side == 0 ? -1.0 : 1.0;
            const float floor_cos = cos(lean + to * 0.5 * kPi);
            float horizon = floor_cos;
            for (int s = 0; s < kSteps; ++s) {
                float t = (float(s) + start) / float(kSteps);
                t = t * t * walk + 1.3;  // closer together near the pixel
                const vec2 there = at + way * to * t;
                // Past the picture's edge nothing is known: the edge's own pixel in
                // its place stood out of any leaning surface, a shaded frame.
                if (any(lessThan(there, vec2(low()))) || any(greaterThanEqual(there, vec2(high() + 1)))) break;
                const vec3 to_it = place(there) - p;
                const float far = length(to_it);
                // Fading out toward the reach: what is farther doesn't count.
                const float weight = clamp(2.0 - 2.0 * far / reach, 0.0, 1.0);
                horizon = max(horizon, mix(floor_cos, dot(to_it, eye) / max(far, 1e-4), weight));
            }
            float h = to * acos(clamp(horizon, -1.0, 1.0));
            h = lean + clamp(h - lean, -0.5 * kPi, 0.5 * kPi);
            part += 0.25 * (cos(lean) + 2.0 * h * sin(lean) - cos(2.0 * h - lean));
        }
        seen += size * part;
    }
    result = vec4(clamp(seen / float(kDirections), 0.0, 1.0), min(p.z, kFarthest), 0, 1);
}

#elif defined(PASS_BLUR)
// The occlusion's pattern averaged away along own.xy, not over edges.
// first: the occlusion and the view's depth.
void main() {
    const ivec2 at = ivec2(gl_FragCoord.xy), way = ivec2(k.own.xy);
    vec2 near[9];
    for (int i = 0; i < 9; ++i) near[i] = texelFetch(first, clamp(at + way * (i - 4), low(), high()), 0).rg;
    const float z = near[4].y, before = near[3].y, after = near[5].y;
    const float slope = abs(z - before) < abs(after - z) ? z - before : after - z;  // the surface's own
    const float loose = 0.004 * z + 0.5 * abs(slope);
    float sum = 0.0, weights = 0.0;
    for (int i = -4; i <= 4; ++i) {
        const float off = abs(near[i + 4].y - z - slope * float(i));
        // 1 2 3 4 4 4 3 2 1: each of the pattern's four columns weighs the same, so on a plain surface none of it is left.
        const float w = float(min(5 - abs(i), 4)) * max(1.0 - 0.33 * off / loose, 0.0);
        sum += w * near[i + 4].x, weights += w;
    }
    result = vec4(weights > 0.0 ? sum / weights : near[4].x, z, 0, 1);
}

#elif defined(PASS_SHADE)
// The occlusion over the frame, multiplied in: each pixel from the four
// of the occlusion's around it, those that lie as deep as it does.
// first: the frame's depth; second: the occlusion and the view's depth.
void main() {
    const vec2 at = gl_FragCoord.xy;
    float z = view_depth(texelFetch(first, ivec2(at), 0).r);
    if (z >= kNothing) {  // (no discard: newer compilers make it an instruction that must be switched on in the device)
        result = vec4(1);
        return;
    }
    z = min(z, kFarthest);
    const vec2 where = (at - 0.5) / k.depths.z;
    const ivec2 base = ivec2(floor(where));
    const vec2 f = where - vec2(base);
    // The four at once, in textureGather's order: (0, 1), (1, 1), (1, 0), (0, 0).
    const vec2 corner = (vec2(clamp(base, low(), max(high() - 1, low()))) + 1.0) / vec2(textureSize(second, 0));
    const vec4 lit = textureGather(second, corner, 0), deep = textureGather(second, corner, 1);
    const vec4 b = vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));
    const vec4 w = (b + 0.02) / (0.002 * z + abs(deep - z));
    const float open_ = pow(clamp(dot(w, lit) / dot(w, vec4(1)), 0.0, 1.0), k.own.y);
    result = vec4(vec3(mix(1.0, open_, k.own.x)), 1.0);
}

#elif defined(PASS_BRIGHT)
// What of the scene glows: its bright parts, at half size or less (own.xy: a
// pixel of this pass in the frame's), from own.z of full brightness up.
vec3 bright(vec2 at) {
    const vec2 size = vec2(textureSize(first, 0));
    const vec3 c = textureLod(first, clamp(at, k.area.xy + 0.5, k.area.xy + k.area.zw - 0.5) / size, 0.0).rgb;
    return c * clamp((dot(c, vec3(0.3, 0.59, 0.11)) - k.own.z) / (1.0 - k.own.z), 0.0, 1.0);
}
void main() {
    const vec2 at = k.area.xy + gl_FragCoord.xy * k.own.xy, q = k.own.xy * 0.25;
    vec3 sum = vec3(0);
    float weights = 0.0;
    for (int i = 0; i < 4; ++i) {
        const vec3 c = bright(at + q * vec2((i & 1) * 2 - 1, (i >> 1) * 2 - 1));
        const float w = 1.0 / (1.0 + max(c.r, max(c.g, c.b)));  // a lone bright pixel mustn't flash
        sum += c * w, weights += w;
    }
    result = vec4(sum / weights, 1);
}

#elif defined(PASS_DOWN)
// Half the size again, 13 samples of it (Jimenez 2014). first: the larger.
void main() {
    const vec2 texel = 1.0 / vec2(textureSize(first, 0)), at = gl_FragCoord.xy * k.own.xy;
    vec3 sum = 0.125 * textureLod(first, at, 0.0).rgb;
    for (int i = 0; i < 4; ++i) {
        const vec2 corner = vec2((i & 1) * 2 - 1, (i >> 1) * 2 - 1);
        const vec2 edge = i < 2 ? vec2(corner.x, 0) : vec2(0, (i & 1) * 2 - 1);
        sum += 0.125 * textureLod(first, at + corner * texel, 0.0).rgb;
        sum += 0.03125 * textureLod(first, at + 2.0 * corner * texel, 0.0).rgb;
        sum += 0.0625 * textureLod(first, at + 2.0 * edge * texel, 0.0).rgb;
    }
    result = vec4(sum, 1);
}

#elif defined(PASS_UP) || defined(PASS_GLOW)
// A smaller one spread over the next larger, added to it, or (PASS_GLOW) all
// of them over the frame, own.z their strength: a tent of nine samples.
// first: the smaller; second, for the glow: the smallest of all.
void main() {
#ifdef PASS_GLOW
    const vec2 at = (gl_FragCoord.xy - k.area.xy) * k.own.xy;
#else
    const vec2 at = gl_FragCoord.xy * k.own.xy;
#endif
    const vec2 texel = 1.0 / vec2(textureSize(first, 0));
    vec3 sum = vec3(0);
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            sum += float((2 - abs(x)) * (2 - abs(y))) / 16.0 * textureLod(first, at + vec2(x, y) * texel, 0.0).rgb;
#ifdef PASS_GLOW
    // Little of it where much is bright around: a lamp in the dark glows, a
    // sunlit floor isn't washed out. Then less and less toward white.
    const vec3 wide = textureLod(second, at, 0.0).rgb;
    sum *= k.own.z / (1.0 + 12.0 * max(wide.r, max(wide.g, wide.b)));
    sum /= 1.0 + max(sum.r, max(sum.g, sum.b));
#endif
    result = vec4(sum, 1);
}
#endif
#endif

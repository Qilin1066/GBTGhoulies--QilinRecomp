// NV2A vertex programs to SPIR-V. Each instruction reads its operands, then
// the MAC and ILU results are written (temporaries, outputs) under their
// masks, as the hardware does. The program runs straight through, so
// registers are SSA values held here, not variables.
//
// The semantics follow the NV2A as documented by xemu's vertex shader
// translator (nv2a/vsh.c), which was checked against hardware.
#include <bit>
#include <limits>
#include <stdexcept>

#include "nv2a_shaders.hpp"
#include "spirv.hpp"

namespace qilin::gfx::nv2a {

namespace {

using spv::Builder;
using spv::Id;
namespace op = spv::op;
namespace glsl = spv::glsl;

constexpr float kRccMost = 1.884467e+19f;  // RCC's largest result

struct Vs {
    Builder b{spv::Stage::Vertex};
    Id f = b.t_float(), v4 = b.t_vec(4), i32 = b.t_int(), boolean = b.t_bool();
    Id consts = b.uniform_vec4_array(kVsUniformVec4s, 0, 0);
    Id block = consts;    // the constants the program reads (motion_vertex_program runs it on two)
    Id inputs[16] = {};
    Id temps[13] = {};    // r0-r11, r12 = oPos
    Id outputs[13] = {};  // o-registers by address (oPos is temps[12])
    bool writes_point_size = false;
    Id a0 = 0;            // int
    std::vector<Id> interface;

    Id zero4 = b.c_vec({0, 0, 0, 0}), w1 = b.c_vec({0, 0, 0, 1});

    Id constant(uint32_t index, bool relative) {
        if (!relative && index >= kVsConstants) throw std::runtime_error("vertex program: invalid constant register");
        Id i = b.c_int(int32_t(index));
        if (relative) {
            i = b.op(op::IAdd, i32, {a0 ? a0 : b.c_int(0), i});
            i = b.ext(glsl::SClamp, i32, {i, b.c_int(0), b.c_int(kVsConstants - 1)});
        }
        return b.uniform_vec4(block, i);
    }

    Id read(const vsh::Operand& o, const vsh::Instruction& in) {
        Id v = 0;
        switch (o.kind) {
            case vsh::Src::Temp:
                if (o.index >= std::size(temps)) throw std::runtime_error("vertex program: invalid temporary source");
                v = temps[o.index];
                break;
            case vsh::Src::Input:
                if (o.index >= std::size(inputs)) throw std::runtime_error("vertex program: invalid input register");
                v = inputs[o.index];
                break;
            case vsh::Src::Const: v = constant(in.constant, in.relative); break;
            default: throw std::runtime_error("vertex program: invalid operand source");
        }
        if (o.swizzle[0] != 0 || o.swizzle[1] != 1 || o.swizzle[2] != 2 || o.swizzle[3] != 3)
            v = b.shuffle(v4, v, v, {o.swizzle[0], o.swizzle[1], o.swizzle[2], o.swizzle[3]});
        if (o.negate) v = b.op(op::FNegate, v4, {v});
        return v;
    }

    // Writes `value` into `old` where mask (bit 3 = x … bit 0 = w) is set.
    Id masked(Id old, Id value, uint8_t mask) {
        if (mask == 0xF) return value;
        auto pick = [&](uint32_t k) { return (mask >> (3 - k)) & 1 ? 4 + k : k; };
        return b.shuffle(v4, old, value, {pick(0), pick(1), pick(2), pick(3)});
    }

    void write_temp(uint8_t index, Id value, uint8_t mask) {
        if (index >= std::size(temps)) throw std::runtime_error("vertex program: invalid temporary destination");
        temps[index] = masked(temps[index], value, mask);
    }

    Id x(Id v) { return b.extract(f, v, 0); }
    Id y(Id v) { return b.extract(f, v, 1); }
    Id z(Id v) { return b.extract(f, v, 2); }
    Id w(Id v) { return b.extract(f, v, 3); }
    // Dot products as products and sums in a fixed order, each rounded as
    // IEEE has it: OpDot's order and fusing are each GPU's own, and the
    // depths of a surface drawn twice by two programs (a floor and its
    // projected shadow) must round alike on every GPU.
    Id dot(Id a, Id c, uint32_t n) {
        const Id p = b.op(op::FMul, v4, {a, c});
        Id sum = b.extract(f, p, 0);
        for (uint32_t k = 1; k < n; ++k) sum = b.op(op::FAdd, f, {sum, b.extract(f, p, k)});
        return sum;
    }
    Id dot3(Id a, Id c) { return dot(a, c, 3); }
    // 1/s, refined by a Newton step: Vulkan's division may be 2.5 ULP out,
    // a GPU's own amount; the step brings it to within about one (left
    // alone for zeros, infinities and the extremes, where it can't help).
    Id reciprocal(Id s) {
        const Id r = b.op(op::FDiv, f, {b.c_float(1), s});
        const Id e = b.op(op::FSub, f, {b.c_float(1), b.op(op::FMul, f, {s, r})});
        const Id refined = b.op(op::FAdd, f, {r, b.op(op::FMul, f, {r, e})});
        const Id m = b.ext(glsl::FAbs, f, {s});
        const Id ok = b.op(op::LogicalAnd, boolean, {b.op(op::FOrdGreaterThan, boolean, {m, b.c_float(1e-30f)}),
                                                     b.op(op::FOrdLessThan, boolean, {m, b.c_float(1e30f)})});
        return b.op(op::Select, f, {ok, refined, r});
    }
    // ±∞ as ±the largest float (see Ilu::Rcp).
    Id finite(Id v) { return b.ext(glsl::FClamp, f, {v, b.c_float(-std::numeric_limits<float>::max()), b.c_float(std::numeric_limits<float>::max())}); }
    Id cmp(uint16_t compare, Id a, Id c) {  // 1.0 per component where it holds, else 0.0
        const Id bv = b.t_bvec(4);
        return b.op(op::Select, v4, {b.op(compare, bv, {a, c}), b.splat(b.c_float(1)), zero4});
    }

    // The program from its start, on `block`'s constants: the registers as
    // it leaves them (oPos in temps[12]).
    void run(const vsh::Program& program) {
        a0 = 0;
        writes_point_size = false;
        for (Id& t : temps) t = w1;
        temps[12] = zero4;
        for (Id& o : outputs) o = w1;

        for (const vsh::Instruction& in : program.code) {
            // Read only operands used by either slot. Both slots see the old
            // address and temporary registers, even when the MAC is ARL.
            const Id a = in.uses_a() ? read(in.a, in) : 0;
            const Id bb = in.uses_b() ? read(in.b, in) : 0;
            const Id c = in.uses_c() ? read(in.c, in) : 0;
            Id m = 0, l = 0;
            if (in.mac == vsh::Mac::Arl) {
                a0 = b.op(op::ConvertFToS, i32, {b.ext(glsl::Floor, f, {x(a)})});
            } else if (in.mac != vsh::Mac::Nop) {
                m = mac(in, a, bb, c);
            }
            if (in.ilu != vsh::Ilu::Nop) l = ilu(in, c);
            if (m && in.mac_temp_mask) write_temp(in.temp, m, in.mac_temp_mask);
            if (l && in.ilu_temp_mask) write_temp(in.ilu_temp(), l, in.ilu_temp_mask);
            if (in.out_mask) {
                const Id v = in.out_from_ilu ? l : m;
                if (!v) throw std::runtime_error("vertex program: an output write with no operation");
                if (in.out_is_const) throw std::runtime_error("vertex program: writes to constants aren't supported yet");
                if (in.out_address == vsh::kPos) temps[12] = masked(temps[12], v, in.out_mask);
                else if (in.out_address == vsh::kFog) {
                    // Fog consumes the first component selected by the output mask.
                    const uint32_t mask = in.out_mask & 0xf;
                    if (mask) outputs[vsh::kFog] = b.splat(b.extract(f, v, 4u - std::bit_width(mask)));
                } else if (in.out_address == vsh::kPts) {
                    if (in.out_mask & 8) {
                        outputs[vsh::kPts] = v;
                        writes_point_size = true;
                    }
                } else if (in.out_address < std::size(outputs)) {
                    outputs[in.out_address] = masked(outputs[in.out_address], v, in.out_mask);
                }
            }
            if (in.final) break;
        }
    }

    // oPos as the rasteriser takes it, from `block`'s screen uniforms.
    Id clip() {
        // Screen space (what the program computes, D3D's viewport transform
        // included) to clip space: x and y over the target, z over the depth
        // scale, all times w, so the rasteriser divides them back.
        const Id pos = temps[12];
        const Id screen = b.uniform_vec4(block, b.c_int(kVsScreen));
        // Where w is 0 (a corner exactly level with the camera) the program's
        // RCC has multiplied by its largest number, not by 1 / w: w is the
        // number that undoes that, or x, y and z were lost with it (0 0 0 0,
        // which a GPU draws at the middle of the screen: for a frame, a spike
        // from there to the rest of the thing).
        const Id least = b.c_float(1 / kRccMost), over = reciprocal(w(pos));
        const Id level = b.op(op::FOrdLessThan, boolean, {b.ext(glsl::FAbs, f, {w(pos)}), least});
        const Id side = b.op(op::Select, f, {b.op(op::FOrdGreaterThan, boolean, {over, b.c_float(0)}), least, b.c_float(-1 / kRccMost)});
        const Id pw = b.op(op::Select, f, {level, side, w(pos)});
        auto axis = [&](Id v, uint32_t k, bool centred) {
            Id t = b.op(op::FMul, f, {v, b.extract(f, screen, k)});
            if (centred) t = b.op(op::FSub, f, {t, b.c_float(1)});
            return b.op(op::FMul, f, {t, pw});
        };
        // Squeezed across about a point first (the HUD at wide shapes): z + (x - z) * y,
        // exactly x where y is 1 and z 0.
        const Id pixel = b.uniform_vec4(block, b.c_int(kVsPixels));
        const Id about = b.extract(f, pixel, 2);
        const Id across = b.op(op::FAdd, f, {about, b.op(op::FMul, f, {b.op(op::FSub, f, {x(pos), about}), b.extract(f, pixel, 1)})});
        return b.vec4(axis(across, 0, true), axis(y(pos), 1, true), axis(z(pos), 2, false), pw);
    }

    Id mac(const vsh::Instruction& in, Id a, Id bb, Id c) {
        switch (in.mac) {
            case vsh::Mac::Mov: return a;
            case vsh::Mac::Mul: return b.op(op::FMul, v4, {a, bb});
            case vsh::Mac::Add: return b.op(op::FAdd, v4, {a, c});
            case vsh::Mac::Mad: return b.op(op::FAdd, v4, {b.op(op::FMul, v4, {a, bb}), c});
            case vsh::Mac::Dp3: return b.splat(dot3(a, bb));
            case vsh::Mac::Dph: return b.splat(b.op(op::FAdd, f, {dot3(a, bb), w(bb)}));
            case vsh::Mac::Dp4: return b.splat(dot(a, bb, 4));
            case vsh::Mac::Dst: return b.vec4(b.c_float(1), b.op(op::FMul, f, {y(a), y(bb)}), z(a), w(bb));
            case vsh::Mac::Min: return b.ext(glsl::FMin, v4, {a, bb});
            case vsh::Mac::Max: return b.ext(glsl::FMax, v4, {a, bb});
            case vsh::Mac::Slt: return cmp(op::FOrdLessThan, a, bb);
            case vsh::Mac::Sge: return cmp(op::FOrdGreaterThanEqual, a, bb);
            default: throw std::logic_error("vertex program: MAC operation");
        }
    }

    Id ilu(const vsh::Instruction& in, Id c) {
        const Id s = x(c);
        switch (in.ilu) {
            case vsh::Ilu::Mov: return c;
            // RCP and RSQ of 0 are infinite, and the vertex unit's 0 × ∞ is 0
            // (NV_vertex_program: 0.0 times anything is 0.0), where IEEE's is
            // NaN: a zero normal normalised (dp3, rsq, mul) is (0, 0, 0) there.
            // Their results are kept finite, the largest float in place of
            // infinity, so that a product with 0 is 0 and others stay as large.
            case vsh::Ilu::Rcp: return b.splat(finite(reciprocal(s)));
            case vsh::Ilu::Rcc: {
                // The reciprocal, its magnitude clamped to [5.42101e-20, 1.884467e+19].
                const Id r = reciprocal(s);
                const Id pos = b.ext(glsl::FClamp, f, {r, b.c_float(5.42101e-20f), b.c_float(kRccMost)});
                const Id neg = b.ext(glsl::FClamp, f, {r, b.c_float(-kRccMost), b.c_float(-5.42101e-20f)});
                return b.splat(b.op(op::Select, f, {b.op(op::FOrdGreaterThan, boolean, {r, b.c_float(0)}), pos, neg}));
            }
            case vsh::Ilu::Rsq: return b.splat(finite(b.ext(glsl::InverseSqrt, f, {b.ext(glsl::FAbs, f, {s})})));
            case vsh::Ilu::Exp: {
                const Id fl = b.ext(glsl::Floor, f, {s});
                return b.vec4(b.ext(glsl::Exp2, f, {fl}), b.op(op::FSub, f, {s, fl}), b.ext(glsl::Exp2, f, {s}), b.c_float(1));
            }
            case vsh::Ilu::Log: {
                const Id t = b.ext(glsl::FAbs, f, {s});
                const Id l = b.ext(glsl::Log2, f, {t});
                const Id e = b.ext(glsl::Floor, f, {l});
                // The mantissa is 1 for 0 and infinity, as the hardware's (0/0 and inf/inf here otherwise).
                const Id finite = b.op(op::LogicalAnd, boolean,
                                       {b.op(op::FOrdGreaterThan, boolean, {t, b.c_float(0)}),
                                        b.op(op::FOrdLessThan, boolean, {t, b.c_float(std::numeric_limits<float>::infinity())})});
                const Id m = b.op(op::Select, f, {finite, b.op(op::FDiv, f, {t, b.ext(glsl::Exp2, f, {e})}), b.c_float(1)});
                return b.vec4(e, m, l, b.c_float(1));
            }
            case vsh::Ilu::Lit: {
                const float eps = 1.0f / 256.0f;
                const Id diffuse = b.ext(glsl::FMax, f, {x(c), b.c_float(0)});
                const Id power = b.ext(glsl::FClamp, f, {w(c), b.c_float(-(128 - eps)), b.c_float(128 - eps)});
                // pow(0, p) is undefined in SPIR-V (NaN on GPUs that take exp2(p × log2 0)):
                // no specular unless y > 0, as xemu.
                const Id spec = b.ext(glsl::Pow, f, {b.ext(glsl::FMax, f, {y(c), b.c_float(1e-30f)}), power});
                const Id lit = b.op(op::LogicalAnd, boolean, {b.op(op::FOrdGreaterThan, boolean, {diffuse, b.c_float(0)}),
                                                              b.op(op::FOrdGreaterThan, boolean, {y(c), b.c_float(0)})});
                return b.vec4(b.c_float(1), diffuse, b.op(op::Select, f, {lit, spec, b.c_float(0)}), b.c_float(1));
            }
            default: throw std::logic_error("vertex program: ILU operation");
        }
    }
};

}  // namespace

std::vector<uint32_t> vertex_program(const vsh::Program& program, uint32_t inputs) {
    Vs s;
    Builder& b = s.b;
    // The position exactly as the program computes it, in every program: a
    // game draws the same surface again with another program (a floor's
    // projected shadow, at a ZBias of a few units of depth, or an EQUAL
    // depth test) and relies on the two depths agreeing, as they do on the
    // NV2A. A GPU's compiler may otherwise fuse and reorder each program's
    // arithmetic its own way, and the second pass falls behind the first in
    // patches (shadows flickering and missing on real GPUs).
    b.exact_arithmetic(true);
    for (uint32_t n = 0; n < 16; ++n) {
        if (inputs & (1u << n)) {
            const Id v = b.input(s.v4, n);
            s.interface.push_back(v);
            s.inputs[n] = b.load(s.v4, v);
        } else {
            s.inputs[n] = s.w1;
        }
    }
    s.run(program);
    const Id clip = s.clip();
    const Id position = b.builtin_var(spv::Storage::Output, s.v4, spv::builtin::Position);
    b.decorate(position, spv::deco::Invariant);
    b.store(position, clip);
    s.interface.push_back(position);

    // The point size, in pixels: the program's oPts.x where it writes it,
    // else D3DRS_POINTSIZE (the screen uniform's w); at least a pixel and
    // at most the hardware's 63.875 (the 6.3 size field D3D clamps to 0x1FF).
    const Id screen = b.uniform_vec4(s.consts, b.c_int(kVsScreen));
    const Id size_in = s.writes_point_size ? s.x(s.outputs[vsh::kPts]) : b.extract(s.f, screen, 3);
    const Id point_size = b.builtin_var(spv::Storage::Output, s.f, spv::builtin::PointSize);
    const Id pixels = b.extract(s.f, b.uniform_vec4(s.consts, b.c_int(kVsPixels)), 0);  // the render resolution's scale
    b.store(point_size, b.op(spv::op::FMul, s.f, {b.ext(glsl::FClamp, s.f, {size_in, b.c_float(1), b.c_float(63.875f)}), pixels}));
    s.interface.push_back(point_size);

    // Colours are clamped to [0, 1], as the hardware does.
    const Id zero = b.c_vec({0, 0, 0, 0}), one = b.c_vec({1, 1, 1, 1});
    auto out = [&](uint32_t location, Id value) {
        const Id v = b.output(s.v4, location);
        b.store(v, value);
        s.interface.push_back(v);
    };
    auto sat = [&](Id v) { return b.ext(glsl::FClamp, s.v4, {v, zero, one}); };
    out(kVaryD0, sat(s.outputs[vsh::kD0]));
    out(kVaryD1, sat(s.outputs[vsh::kD1]));
    out(kVaryFog, s.outputs[vsh::kFog]);
    for (uint32_t t = 0; t < 4; ++t) out(kVaryT0 + t, s.outputs[vsh::kT0 + t]);
    out(kVaryB0, sat(s.outputs[vsh::kB0]));
    out(kVaryB1, sat(s.outputs[vsh::kB1]));
    return b.finish(s.interface);
}

// FSR 3's motion of a thing that moves on its own: the program run twice,
// on this frame's constants (binding 0) and on the last frame's (binding 1),
// placed by this frame's (the same position, rounded alike, as the draw's,
// for its depth test against the scene's) with both positions passed on.
std::vector<uint32_t> motion_vertex_program(const vsh::Program& program, uint32_t inputs) {
    Vs s;
    Builder& b = s.b;
    b.exact_arithmetic(true);
    for (uint32_t n = 0; n < 16; ++n) {
        if (inputs & (1u << n)) {
            const Id v = b.input(s.v4, n);
            s.interface.push_back(v);
            s.inputs[n] = b.load(s.v4, v);
        } else {
            s.inputs[n] = s.w1;
        }
    }
    s.run(program);
    const Id now = s.clip();
    s.block = b.uniform_vec4_array(kVsUniformVec4s, 0, 1);
    s.run(program);
    const Id before = s.clip();
    const Id position = b.builtin_var(spv::Storage::Output, s.v4, spv::builtin::Position);
    b.decorate(position, spv::deco::Invariant);
    b.store(position, now);
    s.interface.push_back(position);
    for (const auto& [location, value] : {std::pair{0u, now}, std::pair{1u, before}}) {
        const Id v = b.output(s.v4, location);
        b.store(v, value);
        s.interface.push_back(v);
    }
    return b.finish(s.interface);
}

}  // namespace qilin::gfx::nv2a

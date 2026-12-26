// The NV2A's register combiners to SPIR-V: the texture stages (by texture
// mode), up to eight general combiner stages, the final combiner and the
// alpha test. The register file and the input and output mappings are
// the hardware's, as D3D's D3DPIXELSHADERDEF encodes them (PS_* in the
// XDK's d3d8types.h). Values are floats, not the hardware's 9-bit signed
// fixed point: results agree to within its precision.
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>

#include "nv2a_shaders.hpp"
#include "spirv.hpp"

namespace qilin::gfx::nv2a {

namespace {

using spv::Builder;
using spv::Id;
namespace op = spv::op;
namespace glsl = spv::glsl;

enum Reg : uint32_t { kZero = 0, kC0 = 1, kC1 = 2, kFog = 3, kV0 = 4, kV1 = 5, kT0 = 8, kR0 = 12, kR1 = 13, kV1R0Sum = 14, kEfProd = 15 };

// Texture modes (PS_TEXTUREMODES_*).
enum Mode : uint32_t {
    kNone = 0, kProject2d = 1, kProject3d = 2, kCubemap = 3, kPassthru = 4, kClipPlane = 5, kBumpEnvMap = 6, kBumpEnvMapLum = 7,
    kBrdf = 8, kDotSt = 9, kDotZw = 10, kDotRflctDiff = 11, kDotRflctSpec = 12, kDotStr3d = 13, kDotStrCube = 14,
    kDependentAr = 15, kDependentGb = 16, kDotProduct = 17, kDotRflctSpecConst = 18,
};

// The sampler kind a mode reads its stage's texture as: 2, 3 or 6 (cube),
// or 0 for none (the projected modes take the bound texture's own).
uint32_t mode_dims(uint32_t m) {
    switch (m) {
        case kBumpEnvMap: case kBumpEnvMapLum: case kDotSt: case kDependentAr: case kDependentGb: return 2;
        case kDotStr3d: return 3;
        case kDotRflctDiff: case kDotRflctSpec: case kDotStrCube: return 6;
        default: return 0;
    }
}
// Modes whose stage takes a dot product of its coordinates with an earlier
// stage's colour (DOTPRODUCT, and the dot-product modes that sample).
bool dot_mode(uint32_t m) { return m == kDotProduct || m == kDotSt || m == kDotZw || m == kDotRflctDiff || m == kDotRflctSpec || m == kDotStr3d || m == kDotStrCube; }

uint32_t mode_of(const CombinerSetup& s, uint32_t stage) { return (s.texture_modes >> (5 * stage)) & 0x1F; }
// The dot-product stages' source (PS_INPUTTEXTURE: stage 1 reads t0, stage 2
// bits 16-19, stage 3 bits 20-23) and how its colour reads as a vector
// (PS_DOTMAPPING: stage n's at bits 4(n-1) on).
uint32_t input_of(const CombinerSetup& s, uint32_t stage) { return stage < 2 ? 0 : (s.input_texture >> (16 + 4 * (stage - 2))) & 0xF; }
uint32_t dot_map_of(const CombinerSetup& s, uint32_t stage) { return stage ? (s.dot_mapping >> (4 * (stage - 1))) & 0x7 : 0; }

struct Ps {
    Builder b{spv::Stage::Fragment};
    Id f = b.t_float(), v3 = b.t_vec(3), v4 = b.t_vec(4), boolean = b.t_bool();
    Id uniforms = b.uniform_vec4_array(kFsUniformVec4s, 0, 1);
    Id regs[16] = {};  // vec4 each
    std::vector<Id> interface;
    Id zero4 = b.c_vec({0, 0, 0, 0}), one4 = b.c_vec({1, 1, 1, 1});

    Id uniform(uint32_t i) { return b.uniform_vec4(uniforms, b.c_int(int32_t(i))); }
    Id varying(uint32_t location, bool flat = false) {
        const Id v = b.input(v4, location);
        if (flat) b.decorate(v, spv::deco::Flat);
        interface.push_back(v);
        return b.load(v4, v);
    }
    Id comp(Id v, uint32_t k) { return b.extract(f, v, k); }
    // A texel of stage i's texture, with its LOD bias where the sampler can't have it.
    template <class Op> Id sample(Op how, Id sampler, Id at, uint32_t i) {
        if constexpr (!kShaderLodBias) return b.op(how, v4, {sampler, at});
        constexpr uint32_t kBias = 1;  // the image operand
        return b.op(how, v4, {sampler, at, kBias, comp(uniform(kFsLodBias), i)});
    }
    Id clamp01(Id v) { return b.ext(glsl::FClamp, v4, {v, zero4, one4}); }

    // An input: register, channel (rgb, or alpha replicated; for the alpha
    // portion, blue or alpha), mapping. Returns a vec4 (alpha portion: the
    // value replicated).
    Id input(uint32_t code, bool alpha_portion) {
        const uint32_t reg = code & 0xF, channel_alpha = code & 0x10, mapping = (code >> 5) & 7;
        Id v = regs[reg] ? regs[reg] : zero4;
        if (alpha_portion) v = b.splat(comp(v, channel_alpha ? 3 : 2));
        else if (channel_alpha) v = b.splat(comp(v, 3));
        const Id pos = b.ext(glsl::FMax, v4, {v, zero4});
        const Id half = b.c_vec({0.5f, 0.5f, 0.5f, 0.5f}), two = b.c_vec({2, 2, 2, 2});
        switch (mapping) {
            case 0: return pos;                                                                   // UNSIGNED_IDENTITY
            case 1: return b.op(op::FSub, v4, {one4, clamp01(v)});                                // UNSIGNED_INVERT
            case 2: return b.op(op::FSub, v4, {b.op(op::FMul, v4, {pos, two}), one4});            // EXPAND_NORMAL
            case 3: return b.op(op::FSub, v4, {one4, b.op(op::FMul, v4, {pos, two})});            // EXPAND_NEGATE
            case 4: return b.op(op::FSub, v4, {pos, half});                                       // HALFBIAS_NORMAL
            case 5: return b.op(op::FSub, v4, {half, pos});                                       // HALFBIAS_NEGATE
            case 6: return v;                                                                     // SIGNED_IDENTITY
            default: return b.op(op::FNegate, v4, {v});                                           // SIGNED_NEGATE
        }
    }

    // The output mapping (bits 15-17 of a combiner output), then the
    // registers' range, [-1, 1].
    Id output_map(Id v, uint32_t outputs) {
        const uint32_t m = (outputs >> 15) & 7;
        const Id half = b.c_vec({0.5f, 0.5f, 0.5f, 0.5f});
        switch (m) {
            case 0: break;
            case 1: v = b.op(op::FSub, v4, {v, half}); break;                                                  // BIAS
            case 2: v = b.op(op::FMul, v4, {v, b.c_vec({2, 2, 2, 2})}); break;                                 // SHIFTLEFT_1
            case 3: v = b.op(op::FMul, v4, {b.op(op::FSub, v4, {v, half}), b.c_vec({2, 2, 2, 2})}); break;   // SHIFTLEFT_1_BIAS
            case 4: v = b.op(op::FMul, v4, {v, b.c_vec({4, 4, 4, 4})}); break;                                 // SHIFTLEFT_2
            case 6: v = b.op(op::FMul, v4, {v, half}); break;                                                  // SHIFTRIGHT_1
            default: throw std::runtime_error("combiner output mapping");
        }
        return b.ext(glsl::FClamp, v4, {v, b.c_vec({-1, -1, -1, -1}), one4});
    }

    // A colour as a vector for the dot-product stages, from its 8-bit
    // channels (as the renderer holds every texture): as is (ZERO_TO_ONE), or signed three ways: D3D's
    // (b - 128) / 127, OpenGL's ((2b + 1) / 255 - 1, two's complement), and
    // two's complement / 127.
    // HILO_1: the texel's 32 bits as two 16-bit halves, (hi, lo, 1): for an
    // A8R8G8B8 texel, hi is A and R, lo G and B.
    Id dot_map(Id col, uint32_t map) {
        if (map == 0) return col;
        auto byte = [&](uint32_t k) {
            return b.ext(glsl::RoundEven, f, {b.op(op::FMul, f, {b.ext(glsl::FClamp, f, {comp(col, k), b.c_float(0), b.c_float(1)}), b.c_float(255)})});
        };
        if (map >= 4) {
            // HILO: two 16-bit values, as the colour's bytes hold them;
            // HILO_1 unsigned with 1 for the third, the hemisphere mappings
            // signed (D3D's /32767, GL's (2v + 1)/65535, or /32768) with the
            // third the rest of a unit vector, sqrt(1 − x² − y²).
            auto raw = [&](uint32_t high, uint32_t low) { return b.op(op::FAdd, f, {b.op(op::FMul, f, {byte(high), b.c_float(256)}), byte(low)}); };
            const Id hi = raw(3, 0), lo = raw(1, 2);
            if (map == 4) return b.vec4(b.op(op::FDiv, f, {hi, b.c_float(65535)}), b.op(op::FDiv, f, {lo, b.c_float(65535)}), b.c_float(1), b.c_float(0));
            auto sgn = [&](Id v) {
                const Id neg = b.op(op::FOrdGreaterThanEqual, boolean, {v, b.c_float(32768)});
                const Id x = b.op(op::Select, f, {neg, b.op(op::FSub, f, {v, b.c_float(65536)}), v});
                if (map == 5) return b.ext(glsl::FMax, f, {b.op(op::FDiv, f, {x, b.c_float(32767)}), b.c_float(-1)});
                if (map == 6) return b.op(op::FDiv, f, {b.op(op::FAdd, f, {b.op(op::FMul, f, {x, b.c_float(2)}), b.c_float(1)}), b.c_float(65535)});
                return b.op(op::FDiv, f, {x, b.c_float(32768)});
            };
            const Id x = sgn(hi), y = sgn(lo);
            const Id rest = b.op(op::FSub, f, {b.op(op::FSub, f, {b.c_float(1), b.op(op::FMul, f, {x, x})}), b.op(op::FMul, f, {y, y})});
            return b.vec4(x, y, b.ext(glsl::Sqrt, f, {b.ext(glsl::FMax, f, {rest, b.c_float(0)})}), b.c_float(0));
        }
        auto ch = [&](uint32_t k) {
            const Id x = byte(k);
            if (map == 1) return b.op(op::FDiv, f, {b.op(op::FSub, f, {x, b.c_float(128)}), b.c_float(127)});
            const Id high = b.op(op::FOrdGreaterThanEqual, boolean, {x, b.c_float(128)});
            if (map == 2)
                return b.op(op::Select, f, {high, b.op(op::FDiv, f, {b.op(op::FSub, f, {x, b.c_float(255.5f)}), b.c_float(127.5f)}),
                                            b.op(op::FDiv, f, {b.op(op::FAdd, f, {x, b.c_float(0.5f)}), b.c_float(127.5f)})});
            return b.op(op::Select, f, {high, b.op(op::FDiv, f, {b.op(op::FSub, f, {x, b.c_float(256)}), b.c_float(127)}),
                                        b.op(op::FDiv, f, {x, b.c_float(127)})});
        };
        return b.vec4(ch(0), ch(1), ch(2), b.c_float(0));
    }

    Id dot3(Id a, Id c) {
        return b.splat(b.op(op::Dot, f, {b.shuffle(v3, a, a, {0, 1, 2}), b.shuffle(v3, c, c, {0, 1, 2})}));
    }

    // r0.a's selector for a mux: its MSB (>= 0.5) or LSB (of the 8-bit value).
    Id mux_select(bool msb) {
        const Id a = comp(regs[kR0], 3);
        if (msb) return b.op(op::FOrdGreaterThanEqual, boolean, {a, b.c_float(0.5f)});
        const Id u = b.op(op::ConvertFToU, b.t_uint(), {b.ext(glsl::RoundEven, f, {b.op(op::FMul, f, {b.ext(glsl::FClamp, f, {a, b.c_float(0), b.c_float(1)}), b.c_float(255)})})});
        return b.op(op::INotEqual, boolean, {b.op(op::BitwiseAnd, b.t_uint(), {u, b.c_uint(1)}), b.c_uint(0)});
    }
};

// A soft shadow's silhouette: the picture projected (t = s, t, r, q; `scale`
// the stage's), averaged over a disk of radius `radius` in the picture's own
// coordinates, so the blur is as wide on the floor whatever the target's
// size, the render resolution or the distance. The taps are also spread over
// the pixel's own footprint on the picture: a shadow far off, or a
// silhouette drawn larger than it's shown, has fewer pixels than texels, and
// one tap each made its edges crawl as anything moved. Pixels that can't get
// any of it (behind the light, facing away from it, outside the picture and
// its blur) are dropped before the taps: the floor's meshes drawn for a
// shadow reach far past it.
Id soft_shadow(Ps& p, Id sampler, Id t, Id scale, Id radius, Id diffuse) {
    Builder& b = p.b;
    constexpr int kTaps = 32;  // a tap's step is 1/32 of the game's 80/255: under 3 levels
    const Id v2 = b.t_vec(2), q = p.comp(t, 3), zero = b.c_float(0);
    const Id st = b.op(op::FMul, v2, {b.shuffle(v2, t, t, {0, 1}), b.shuffle(v2, scale, scale, {0, 1})});
    const Id uv = b.op(op::FDiv, v2, {st, b.splat(q, 2)});
    // The footprint, before anything is dropped. Bounded: across the light's
    // plane (q through 0) it has no end.
    const Id most = b.c_vec({0.1f, 0.1f}), least = b.c_vec({-0.1f, -0.1f});
    const Id dx = b.ext(glsl::FClamp, v2, {b.op(op::DPdx, v2, {uv}), least, most});
    const Id dy = b.ext(glsl::FClamp, v2, {b.op(op::DPdy, v2, {uv}), least, most});
    const Id footprint = b.op(op::FAdd, v2, {b.ext(glsl::FAbs, v2, {dx}), b.ext(glsl::FAbs, v2, {dy})});
    const Id reach = b.op(op::FAdd, v2, {b.op(op::FMul, v2, {footprint, b.c_vec({0.5f, 0.5f})}), b.splat(radius, 2)});
    const Id before = b.op(op::FOrdLessThan, b.t_bvec(2), {uv, b.op(op::FNegate, v2, {reach})});
    const Id after = b.op(op::FOrdGreaterThan, b.t_bvec(2), {uv, b.op(op::FAdd, v2, {b.c_vec({1, 1}), reach})});
    const Id outside = b.op(op::LogicalOr, p.boolean, {b.op(op::Any, p.boolean, {before}), b.op(op::Any, p.boolean, {after})});
    const Id seen = b.op(op::LogicalAnd, p.boolean, {b.op(op::FOrdGreaterThan, p.boolean, {q, zero}),
                                                     b.op(op::FOrdGreaterThan, p.boolean, {p.comp(diffuse, 3), zero})});
    b.kill_if(b.op(op::LogicalOr, p.boolean, {outside, b.op(op::LogicalNot, p.boolean, {seen})}));
    // The colour is the texels' that have some, by their alpha: the empty
    // picture around a coloured silhouette (a dying imp's) is black, and
    // would darken its blurred edge.
    Id color = p.zero4, alpha = zero;
    for (int i = 0; i < kTaps; ++i) {
        // The disk by the golden angle, the pixel by the R2 sequence.
        const double turn = 2.399963229728653 * i, out = std::sqrt((i + 0.5) / kTaps);
        auto part = [&](double step) { const double x = 0.5 + step * (i + 1); return float(x - std::floor(x) - 0.5); };
        const Id disk = b.c_vec({float(out * std::cos(turn)), float(out * std::sin(turn))});
        Id at = b.op(op::FAdd, v2, {uv, b.op(op::VectorTimesScalar, v2, {disk, radius})});
        at = b.op(op::FAdd, v2, {at, b.op(op::VectorTimesScalar, v2, {dx, b.c_float(part(0.7548776662466927))})});
        at = b.op(op::FAdd, v2, {at, b.op(op::VectorTimesScalar, v2, {dy, b.c_float(part(0.5698402909980532))})});
        constexpr uint32_t kLod = 2;  // the image operand: at this level
        const Id texel = b.op(op::ImageSampleExplicitLod, p.v4, {sampler, at, kLod, zero});
        const Id a = p.comp(texel, 3);
        color = b.op(op::FAdd, p.v4, {color, b.op(op::VectorTimesScalar, p.v4, {texel, a})});
        alpha = b.op(op::FAdd, p.f, {alpha, a});
    }
    color = b.op(op::FDiv, p.v4, {color, b.splat(b.ext(glsl::FMax, p.f, {alpha, b.c_float(1e-4f)}))});
    return b.vec4(p.comp(color, 0), p.comp(color, 1), p.comp(color, 2), b.op(op::FMul, p.f, {alpha, b.c_float(1.0f / kTaps)}));
}

// A flat picture enlarged (kFlatSmooth): sixteen texels by cubic weights in
// place of bilinear's four, whose outlines show each texel as a step. The
// colours by the one halfway between the sharp cubic and the smooth, the
// alpha by the smooth (a B-spline), its edge then drawn in by a quarter. Where
// the picture isn't enlarged, `plain`; between one and two pixels a texel, a
// mixture. `uv`: 0 to 1 over the texture.
Id smooth_picture(Ps& p, Id sampler, Id uv, Id plain) {
    Builder& b = p.b;
    const Id v2 = b.t_vec(2);
    b.image_query();
    const Id size = b.op(op::ConvertSToF, v2, {b.op(op::ImageQuerySizeLod, b.t_ivec2(), {b.image2d(sampler), b.c_int(0)})});
    const Id at = b.op(op::FMul, v2, {uv, size});
    const Id step = b.op(op::FAdd, v2, {b.ext(glsl::FAbs, v2, {b.op(op::DPdx, v2, {at})}), b.ext(glsl::FAbs, v2, {b.op(op::DPdy, v2, {at})})});
    const Id most = b.ext(glsl::FMax, p.f, {p.comp(step, 0), p.comp(step, 1)});
    const Id enlarged = b.ext(glsl::FClamp, p.f, {b.op(op::FSub, p.f, {b.c_float(2), b.op(op::FMul, p.f, {most, b.c_float(2)})}), b.c_float(0), b.c_float(1)});
    const Id from = b.op(op::FSub, v2, {at, b.c_vec({0.5f, 0.5f})}), whole = b.ext(glsl::Floor, v2, {from}), part = b.op(op::FSub, v2, {from, whole});
    // The weight of a texel x away, (the colours', the alpha's).
    const auto weight = [&](Id x, bool inner) {
        const Id cubic[4] = {inner ? b.c_vec({5, 4}) : b.c_vec({10, 8}), inner ? b.c_vec({0, 0}) : b.c_vec({-18, -12}),
                             inner ? b.c_vec({-10.5f, -6}) : b.c_vec({10.5f, 6}), inner ? b.c_vec({6, 3}) : b.c_vec({-2, -1})};
        Id w = cubic[3];
        for (int k = 2; k >= 0; --k) w = b.op(op::FAdd, v2, {b.op(op::VectorTimesScalar, v2, {w, x}), cubic[k]});
        return b.op(op::VectorTimesScalar, v2, {w, b.c_float(1.0f / 6)});
    };
    Id weights[2][4];
    for (uint32_t axis = 0; axis < 2; ++axis) {
        const Id f = p.comp(part, axis);
        const Id away[4] = {b.op(op::FAdd, p.f, {f, b.c_float(1)}), f, b.op(op::FSub, p.f, {b.c_float(1), f}), b.op(op::FSub, p.f, {b.c_float(2), f})};
        for (int k = 0; k < 4; ++k) weights[axis][k] = weight(away[k], k == 1 || k == 2);
    }
    Id sum = p.zero4;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            const Id texel_at = b.op(op::FDiv, v2, {b.op(op::FAdd, v2, {whole, b.c_vec({float(x) - 0.5f, float(y) - 0.5f})}), size});
            constexpr uint32_t kLod = 2;  // the image operand: at this level
            const Id texel = b.op(op::ImageSampleExplicitLod, p.v4, {sampler, texel_at, kLod, b.c_float(0)});
            const Id w = b.op(op::FMul, v2, {weights[0][x], weights[1][y]});
            sum = b.op(op::FAdd, p.v4, {sum, b.op(op::FMul, p.v4, {texel, b.shuffle(p.v4, w, w, {0, 0, 0, 1})})});
        }
    const Id alpha = b.op(op::FSub, p.f, {b.op(op::FMul, p.f, {p.comp(sum, 3), b.c_float(1.25f)}), b.c_float(0.125f)});
    const Id drawn = p.clamp01(b.vec4(p.comp(sum, 0), p.comp(sum, 1), p.comp(sum, 2), alpha));
    return b.ext(glsl::FMix, p.v4, {plain, drawn, b.splat(enlarged)});
}

}  // namespace

uint64_t CombinerSetup::hash() const {
    uint64_t h = 1469598103934665603ull;
    const auto* p = reinterpret_cast<const unsigned char*>(this);
    for (size_t i = 0; i < sizeof(*this); ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

const char* combiners_unsupported(const CombinerSetup& s) {
    static thread_local std::string why;
    for (uint32_t t = 0; t < 4; ++t) {
        const uint32_t m = mode_of(s, t);
        auto fail = [&](const char* what) {
            why = std::string(what) + " (stage " + std::to_string(t) + ", modes " + std::to_string(s.texture_modes) + ", dot mapping " +
                  std::to_string(s.dot_mapping) + ", input texture " + std::to_string(s.input_texture) + ")";
            return why.c_str();
        };
        if (m == kBrdf || m == kDotRflctSpecConst || m > kDotRflctSpecConst)
            return fail("texture mode BRDF or DOT_RFLCT_SPEC_CONST (no title of these uses them)");
        const bool reads_earlier = m == kBumpEnvMap || m == kBumpEnvMapLum || m == kDependentAr || m == kDependentGb || dot_mode(m);
        if (reads_earlier && (t == 0 || input_of(s, t) >= t)) return fail("a stage reading its own or a later stage's colour");
        const uint32_t m1 = mode_of(s, 1), m2 = mode_of(s, 2), m3 = mode_of(s, 3);
        if (m == kDotProduct && t == 3) return fail("DOTPRODUCT at stage 3");
        if (m == kDotSt && !(t == 2 && m1 == kDotProduct)) return fail("DOT_ST other than at stage 2 after DOTPRODUCT");
        if (m == kDotZw && !((t == 2 && m1 == kDotProduct) || (t == 3 && m2 == kDotProduct))) return fail("DOT_ZW other than after DOTPRODUCT");
        if (m == kDotRflctDiff && !(t == 2 && m1 == kDotProduct && m3 == kDotRflctSpec && input_of(s, 3) < 2))
            return fail("DOT_RFLCT_DIFF other than at stage 2 between DOTPRODUCT and DOT_RFLCT_SPEC");
        if ((m == kDotRflctSpec || m == kDotStr3d || m == kDotStrCube) &&
            !(t == 3 && m1 == kDotProduct && (m2 == kDotProduct || (m == kDotRflctSpec && m2 == kDotRflctDiff))))
            return fail("DOT_RFLCT_SPEC, DOT_STR_3D or DOT_STR_CUBE other than at stage 3 after two dot products");
        const uint32_t dims = mode_dims(m);
        if ((m == kProject2d || m == kProject3d || m == kCubemap) && s.texture_dims[t] && !((m == kCubemap) == (s.texture_dims[t] == 6)))
            return fail("a texture whose kind doesn't match its stage's texture mode");
        if (dims && s.texture_dims[t] && s.texture_dims[t] != dims)
            return fail("a texture whose kind doesn't match its stage's texture mode");
    }
    if ((s.combiner_count & 0xFF) > 8) return "more than 8 combiner stages";
    // What combiners() can't build, said here so the caller stops naming it
    // (d3d.cpp's unmodelled) instead of an exception escaping the game's code.
    for (uint32_t i = 0; i < (s.combiner_count & 0xFF); ++i)
        for (const uint32_t outs : {s.rgb_outputs[i], s.alpha_outputs[i]}) {
            const uint32_t mapping = outs >> 15 & 7;
            if ((outs & 0xFFF) && (mapping == 5 || mapping == 7)) {
                why = "combiner output mapping " + std::to_string(mapping) + " (stage " + std::to_string(i) + ")";
                return why.c_str();
            }
        }
    if (s.alpha_func && (s.alpha_func < 0x200 || s.alpha_func > 0x207)) {
        why = "alpha test function " + std::to_string(s.alpha_func);
        return why.c_str();
    }
    return nullptr;
}

std::vector<uint32_t> combiners(const CombinerSetup& s) {
    if (const char* why = combiners_unsupported(s)) throw std::runtime_error(why);
    Ps p;
    Builder& b = p.b;

    Id d0 = p.varying(kVaryD0), d1 = p.varying(kVaryD1);
    if (s.two_sided) {
        const Id back0 = p.varying(kVaryB0), back1 = p.varying(kVaryB1);
        const Id face = b.builtin_var(spv::Storage::Input, p.boolean, spv::builtin::FrontFacing);
        p.interface.push_back(face);
        const Id front = b.load(p.boolean, face);
        const Id select = b.op(op::CompositeConstruct, b.t_bvec(4), {front, front, front, front});
        d0 = b.op(op::Select, p.v4, {select, d0, back0});
        d1 = b.op(op::Select, p.v4, {select, d1, back1});
    }
    Id t[4];
    for (uint32_t i = 0; i < 4; ++i) t[i] = p.varying(kVaryT0 + i);
    if (s.point_sprite) {
        const Id v2 = b.t_vec(2);
        const Id pc_var = b.builtin_var(spv::Storage::Input, v2, spv::builtin::PointCoord);
        p.interface.push_back(pc_var);
        const Id pc = b.load(v2, pc_var);
        const Id sprite = b.vec4(b.extract(p.f, pc, 0), b.extract(p.f, pc, 1), b.c_float(0), b.c_float(1));
        for (uint32_t i = 0; i < 3; ++i) t[i] = sprite;
    }

    // Texture stages, in order: each may read an earlier stage's colour.
    Id dots[4] = {};
    auto sample = [&](uint32_t i, uint32_t dims, Id coords) {  // coords: vec2, vec3 or (cube) vec3; 0 with no texture
        if (!s.texture_dims[i]) return p.zero4;
        const Id sampler_type = dims == 6 ? b.t_sampler_cube() : dims == 3 ? b.t_sampler3d() : b.t_sampler2d();
        const Id smp = b.load(sampler_type, b.sampler(sampler_type, 1, i));
        if (dims == 2) {
            const Id scale = p.uniform(kFsTexScale + i);
            coords = b.op(op::FMul, b.t_vec(2), {coords, b.shuffle(b.t_vec(2), scale, scale, {0, 1})});
        } else if (dims == 3) {
            const Id scale = p.uniform(kFsTexScale + i);
            coords = b.op(op::FMul, p.v3, {coords, b.shuffle(p.v3, scale, scale, {0, 1, 2})});
        }
        return p.sample(op::ImageSampleImplicitLod, smp, coords, i);
    };
    auto earlier = [&](uint32_t i) { const Id r = p.regs[kT0 + input_of(s, i)]; return r ? r : p.zero4; };
    auto dot_of = [&](uint32_t i) {
        if (!dots[i]) dots[i] = p.comp(p.dot3(t[i], p.dot_map(earlier(i), dot_map_of(s, i))), 0);
        return dots[i];
    };
    // An 8-bit two's-complement channel as -1..1 (the bump maps' du, dv).
    auto signed8 = [&](Id v) {
        const Id x = b.ext(glsl::RoundEven, p.f, {b.op(op::FMul, p.f, {b.ext(glsl::FClamp, p.f, {v, b.c_float(0), b.c_float(1)}), b.c_float(255)})});
        const Id high = b.op(op::FOrdGreaterThanEqual, p.boolean, {x, b.c_float(128)});
        return b.op(op::FDiv, p.f, {b.op(op::Select, p.f, {high, b.op(op::FSub, p.f, {x, b.c_float(256)}), x}), b.c_float(127)});
    };
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t m = mode_of(s, i);
        // A stage with no texture (NONE) reads (0, 0, 0, 1), not zero as
        // NV_texture_shader has it: the game's depth-sprite shader (the
        // death effect: t1 a depth surface, DOTPRODUCT and DOT_ZW at stages
        // 2 and 3, stage 0 NONE) outputs t0 under an alpha test of > 5, and
        // writes the stencil that shapes the effect only if it passes; with
        // zero, nothing passes and the effect fills its whole rectangle.
        // Alpha 1 is inferred from that, not measured on the hardware (xemu
        // reads zero); every other shader the game runs overwrites what it
        // would read of it.
        Id result = m == kNone ? b.c_vec({0, 0, 0, 1}) : p.zero4;
        const Id scale = p.uniform(kFsTexScale + i);
        if (m == kDotProduct || m == kDotZw) {
            dot_of(i);  // the register reads 0
        } else if (m == kDotSt) {
            result = sample(i, 2, b.op(op::CompositeConstruct, b.t_vec(2), {dot_of(1), dot_of(2)}));
        } else if (m == kDotRflctDiff) {
            // The normal (stage 1's, 2's and 3's dot products) into a cube map.
            result = sample(i, 6, b.op(op::CompositeConstruct, p.v3, {dot_of(1), dot_of(2), dot_of(3)}));
        } else if (m == kDotStr3d || m == kDotStrCube || m == kDotRflctSpec) {
            const Id n = b.op(op::CompositeConstruct, p.v3, {dot_of(1), dot_of(2), dot_of(3)});
            Id coords = n;
            if (m == kDotRflctSpec) {
                // The eye vector from the three stages' q: r = 2·n·(n·e)/(n·n) − e.
                const Id e = b.op(op::CompositeConstruct, p.v3, {p.comp(t[1], 3), p.comp(t[2], 3), p.comp(t[3], 3)});
                const Id ne = b.op(op::Dot, p.f, {n, e}), nn = b.op(op::Dot, p.f, {n, n});
                const Id k = b.op(op::FDiv, p.f, {b.op(op::FMul, p.f, {b.c_float(2), ne}), nn});
                coords = b.op(op::FSub, p.v3, {b.op(op::VectorTimesScalar, p.v3, {n, k}), e});
            }
            result = sample(i, m == kDotStr3d ? 3 : 6, coords);
        } else if (m == kDependentAr || m == kDependentGb) {
            // An earlier stage's colour as coordinates: (alpha, red) or (green, blue).
            const Id src = earlier(i);
            const Id st = m == kDependentAr ? b.op(op::CompositeConstruct, b.t_vec(2), {p.comp(src, 3), p.comp(src, 0)})
                                            : b.op(op::CompositeConstruct, b.t_vec(2), {p.comp(src, 1), p.comp(src, 2)});
            result = sample(i, 2, st);
        } else if (m == kBumpEnvMap || m == kBumpEnvMapLum) {
            // The earlier stage's (blue, green) as signed (du, dv) through the
            // stage's matrix, (m0 m2; m1 m3), added to (s, t); _LUM scales the
            // colour by its red times the luminance scale plus the offset.
            const Id src = earlier(i);
            const Id du = signed8(p.comp(src, 2)), dv = signed8(p.comp(src, 1));
            const Id mat = p.uniform(kFsBumpMat + i);
            const Id ds = b.op(op::FAdd, p.f, {b.op(op::FMul, p.f, {p.comp(mat, 0), du}), b.op(op::FMul, p.f, {p.comp(mat, 2), dv})});
            const Id dt = b.op(op::FAdd, p.f, {b.op(op::FMul, p.f, {p.comp(mat, 1), du}), b.op(op::FMul, p.f, {p.comp(mat, 3), dv})});
            const Id st = b.op(op::CompositeConstruct, b.t_vec(2), {b.op(op::FAdd, p.f, {p.comp(t[i], 0), ds}), b.op(op::FAdd, p.f, {p.comp(t[i], 1), dt})});
            result = sample(i, 2, st);
            if (m == kBumpEnvMapLum) {
                const Id lum_k = p.uniform(kFsBumpLum + i);
                const Id lum = b.ext(glsl::FClamp, p.f, {b.ext(glsl::Fma, p.f, {p.comp(src, 0), p.comp(lum_k, 0), p.comp(lum_k, 1)}), b.c_float(0), b.c_float(1)});
                result = b.op(op::FMul, p.v4, {result, b.vec4(lum, lum, lum, b.c_float(1))});
            }
        } else if (m == kPassthru) {
            result = p.clamp01(t[i]);
        } else if (m == kClipPlane) {
            // Each of s, t, r, q: discard below 0 (compare bit clear) or at 0 and above.
            Id any = 0;
            for (uint32_t k = 0; k < 4; ++k) {
                const bool ge = (s.compare_mode >> (4 * i + k)) & 1;
                const Id c = b.op(ge ? op::FOrdGreaterThanEqual : op::FOrdLessThan, p.boolean, {p.comp(t[i], k), b.c_float(0)});
                any = any ? b.op(op::LogicalOr, p.boolean, {any, c}) : c;
            }
            b.kill_if(any);
        } else if ((m == kProject2d || m == kProject3d || m == kCubemap) && s.texture_dims[i]) {
            const uint32_t dims = s.texture_dims[i];
            const Id sampler_type = dims == 6 ? b.t_sampler_cube() : dims == 3 ? b.t_sampler3d() : b.t_sampler2d();
            const Id sampler = b.sampler(sampler_type, 1, i);
            const Id smp = b.load(sampler_type, sampler);
            if (m == kCubemap) {
                result = p.sample(op::ImageSampleImplicitLod, smp, b.shuffle(p.v3, t[i], t[i], {0, 1, 2}), i);
            } else {
                // Projected: (s, t[, r]) / q, times the stage's scale (texels for linear textures).
                const Id q = p.comp(t[i], 3);
                const Id scaled = b.op(op::FMul, p.v4, {t[i], b.vec4(p.comp(scale, 0), p.comp(scale, 1), p.comp(scale, 2), b.c_float(1))});
                const Id coords = b.vec4(p.comp(scaled, 0), p.comp(scaled, 1), dims == 3 ? p.comp(scaled, 2) : q, q);
                if (dims == 3) {
                    const Id div = b.op(op::FDiv, p.v3, {b.shuffle(p.v3, coords, coords, {0, 1, 2}), b.splat(q, 3)});
                    result = p.sample(op::ImageSampleImplicitLod, smp, div, i);
                } else if (i == 0 && s.shadow == kShadowSoft) {
                    result = soft_shadow(p, smp, t[i], scale, p.comp(p.uniform(kFsAlphaRef), 2), d0);
                } else {
                    result = p.sample(op::ImageSampleProjImplicitLod, smp, b.shuffle(p.v3, coords, coords, {0, 1, 3}), i);
                    if (i == 0 && s.shadow == kFlatSmooth)
                        result = smooth_picture(p, smp, b.op(op::FDiv, b.t_vec(2), {b.shuffle(b.t_vec(2), coords, coords, {0, 1}), b.splat(q, 2)}), result);
                }
            }
        }
        p.regs[kT0 + i] = result;
    }
    // D3DTSS_ALPHAKILL: a pixel whose texel in such a stage has alpha 0 isn't
    // drawn (decided after every stage has sampled, so none samples in a
    // quad with a lane already gone).
    {
        Id killed = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            if (!(s.alpha_kill >> i & 1) || mode_of(s, i) == kNone) continue;
            const Id zero_alpha = b.op(op::FOrdEqual, p.boolean, {p.comp(p.regs[kT0 + i], 3), b.c_float(0)});
            killed = killed ? b.op(op::LogicalOr, p.boolean, {killed, zero_alpha}) : zero_alpha;
        }
        if (killed) b.kill_if(killed);
    }

    // The register file.
    p.regs[kZero] = p.zero4;
    p.regs[kV0] = d0;
    p.regs[kV1] = d1;
    const Id fog_color = p.uniform(kFsFogColor);
    // The fog factor, as the fog unit makes it from the coordinate c with its
    // parameters P0, P1: linear P0 + P1·c − 1; exp P0 + 2^(16·P1·c) − 1.5;
    // exp2 P0 + 2^(−32·(P1·c)²) − 1.5 (D3D's (end − c)/(end − start),
    // e^(−d·c) and e^(−(d·c)²) with the parameters it sets), clamped. With
    // the fog unit off the factor is 1, as on the NV2A (xemu's oFog = 1): a
    // shader's own final combiner reading FOG.a keeps its colour.
    Id factor = b.c_float(1);
    if (s.fog_mode) {
        factor = p.comp(p.varying(kVaryFog), 0);
        const Id prm = p.uniform(kFsFogParams);
        const Id p0 = p.comp(prm, 0), p1c = b.op(op::FMul, p.f, {p.comp(prm, 1), factor});
        if (s.fog_mode == 0x800)
            factor = b.op(op::FSub, p.f, {b.op(op::FAdd, p.f, {p0, b.ext(glsl::Exp2, p.f, {b.op(op::FMul, p.f, {p1c, b.c_float(16)})})}), b.c_float(1.5f)});
        else if (s.fog_mode == 0x801)
            factor = b.op(op::FSub, p.f, {b.op(op::FAdd, p.f, {p0, b.ext(glsl::Exp2, p.f, {b.op(op::FMul, p.f, {b.op(op::FMul, p.f, {p1c, p1c}), b.c_float(-32)})})}), b.c_float(1.5f)});
        else
            factor = b.op(op::FSub, p.f, {b.op(op::FAdd, p.f, {p0, p1c}), b.c_float(1)});
    }
    p.regs[kFog] = b.vec4(p.comp(fog_color, 0), p.comp(fog_color, 1), p.comp(fog_color, 2),
                          b.ext(glsl::FClamp, p.f, {factor, b.c_float(0), b.c_float(1)}));
    // r0's alpha starts as t0's; everything else in r0 and r1 as 0.
    p.regs[kR0] = b.vec4(b.c_float(0), b.c_float(0), b.c_float(0), p.comp(p.regs[kT0], 3));
    p.regs[kR1] = p.zero4;

    const uint32_t count = s.combiner_count & 0xFF;
    const bool msb = s.combiner_count & 0x100, unique_c0 = s.combiner_count & 0x1000, unique_c1 = s.combiner_count & 0x10000;
    for (uint32_t i = 0; i < count; ++i) {
        p.regs[kC0] = p.uniform(kFsC0 + (unique_c0 ? i : 0));
        p.regs[kC1] = p.uniform(kFsC1 + (unique_c1 ? i : 0));
        // Both portions read the registers as they were before the stage.
        struct Out { uint32_t reg; Id value; bool alpha; };
        std::vector<Out> writes;
        for (int portion = 0; portion < 2; ++portion) {
            const bool alpha = portion == 1;
            const uint32_t in = alpha ? s.alpha_inputs[i] : s.rgb_inputs[i];
            const uint32_t outs = alpha ? s.alpha_outputs[i] : s.rgb_outputs[i];
            const Id A = p.input(in >> 24 & 0xFF, alpha), B = p.input(in >> 16 & 0xFF, alpha), C = p.input(in >> 8 & 0xFF, alpha),
                     D = p.input(in & 0xFF, alpha);
            const bool ab_dot = !alpha && (outs & 0x2000), cd_dot = !alpha && (outs & 0x1000);
            const Id ab = ab_dot ? p.dot3(A, B) : b.op(op::FMul, p.v4, {A, B});
            const Id cd = cd_dot ? p.dot3(C, D) : b.op(op::FMul, p.v4, {C, D});
            Id sum = 0;
            if (outs & 0x4000) {  // mux: CD where r0.a selects, else AB
                const Id sel = p.mux_select(msb);
                const Id sel4 = b.op(op::CompositeConstruct, b.t_bvec(4), {sel, sel, sel, sel});
                sum = b.op(op::Select, p.v4, {sel4, cd, ab});
            } else {
                sum = b.op(op::FAdd, p.v4, {ab, cd});
            }
            const uint32_t cd_reg = outs & 0xF, ab_reg = outs >> 4 & 0xF, sum_reg = outs >> 8 & 0xF;
            if (ab_reg) writes.push_back({ab_reg, p.output_map(ab, outs), alpha});
            if (cd_reg) writes.push_back({cd_reg, p.output_map(cd, outs), alpha});
            if (sum_reg) writes.push_back({sum_reg, p.output_map(sum, outs), alpha});
            if (!alpha) {  // blue to alpha: the AB or CD result's blue also into its register's alpha
                if ((outs & 0x80000) && ab_reg) writes.push_back({ab_reg | 0x100, p.output_map(ab, outs), true});
                if ((outs & 0x40000) && cd_reg) writes.push_back({cd_reg | 0x100, p.output_map(cd, outs), true});
            }
        }
        for (const Out& w : writes) {
            const uint32_t reg = w.reg & 0xF;
            const Id old = p.regs[reg] ? p.regs[reg] : p.zero4;
            if (w.reg & 0x100)  // blue into alpha
                p.regs[reg] = b.vec4(p.comp(old, 0), p.comp(old, 1), p.comp(old, 2), p.comp(w.value, 2));
            else if (w.alpha)
                p.regs[reg] = b.vec4(p.comp(old, 0), p.comp(old, 1), p.comp(old, 2), p.comp(w.value, 0));
            else
                p.regs[reg] = b.vec4(p.comp(w.value, 0), p.comp(w.value, 1), p.comp(w.value, 2), p.comp(old, 3));
        }
    }

    // The final combiner: rgb = A*B + (1-A)*C + D, alpha = G, with
    // V1R0_SUM (V1 + R0, either complemented, optionally clamped) and
    // EF_PROD (E * F) as extra inputs.
    p.regs[kC0] = p.uniform(kFsFinalC0);
    p.regs[kC1] = p.uniform(kFsFinalC1);
    const uint32_t efgh = s.final_efgh;
    {
        Id v1 = p.regs[kV1], r0 = p.regs[kR0];
        if (efgh & 0x40) v1 = b.op(op::FSub, p.v4, {p.one4, v1});
        if (efgh & 0x20) r0 = b.op(op::FSub, p.v4, {p.one4, r0});
        // Signed values must cancel before the input mapping is applied.
        Id sum = b.op(op::FAdd, p.v4, {v1, r0});
        if (efgh & 0x80) sum = p.clamp01(sum);
        p.regs[kV1R0Sum] = b.vec4(p.comp(sum, 0), p.comp(sum, 1), p.comp(sum, 2), b.c_float(0));
        p.regs[kEfProd] = p.zero4;
        const Id E = p.input(efgh >> 24 & 0xFF, false), F = p.input(efgh >> 16 & 0xFF, false);
        const Id prod = b.op(op::FMul, p.v4, {E, F});
        p.regs[kEfProd] = b.vec4(p.comp(prod, 0), p.comp(prod, 1), p.comp(prod, 2), b.c_float(0));
    }
    const uint32_t abcd = s.final_abcd;
    // Unclamped V1R0_SUM may exceed one until the final arithmetic.
    auto fin = [&](uint32_t code, bool alpha) { return p.input(code & 0xFF, alpha); };
    const Id A = fin(abcd >> 24, false), B = fin(abcd >> 16, false), C = fin(abcd >> 8, false), D = fin(abcd, false);
    const Id G = fin(efgh >> 8, true);
    const Id rgb = b.op(op::FAdd, p.v4, {b.op(op::FAdd, p.v4, {b.op(op::FMul, p.v4, {A, B}),
                                                               b.op(op::FMul, p.v4, {b.op(op::FSub, p.v4, {p.one4, A}), C})}),
                                         D});
    Id color = p.clamp01(b.vec4(p.comp(rgb, 0), p.comp(rgb, 1), p.comp(rgb, 2), p.comp(G, 0)));
    // With no final combiner set up (both input words 0), the output is r0.
    if (!s.final_abcd && !s.final_efgh) color = p.clamp01(p.regs[kR0]);

    // The alpha test, on the 8-bit alpha against the reference. Not for a
    // soft shadow: the game's (above 5 of the 80 its shadows have) would cut
    // the blurred edge off in a line; blending leaves alpha 0 undrawn.
    if (s.alpha_func && s.alpha_func != 0x207 && s.shadow != kShadowSoft) {
        const Id a8 = b.ext(glsl::RoundEven, p.f, {b.op(op::FMul, p.f, {p.comp(color, 3), b.c_float(255)})});
        const Id ref = p.comp(p.uniform(kFsAlphaRef), 0);
        uint16_t pass_op = 0;
        bool never = false;
        switch (s.alpha_func) {
            case 0x200: never = true; break;
            case 0x201: pass_op = op::FOrdLessThan; break;
            case 0x202: pass_op = op::FOrdEqual; break;
            case 0x203: pass_op = op::FOrdLessThanEqual; break;
            case 0x204: pass_op = op::FOrdGreaterThan; break;
            case 0x205: pass_op = op::FOrdNotEqual; break;
            case 0x206: pass_op = op::FOrdGreaterThanEqual; break;
            default: throw std::runtime_error("alpha function");
        }
        const Id pass = never ? b.c_bool(false) : b.op(pass_op, p.boolean, {a8, ref});
        b.kill_if(b.op(op::LogicalNot, p.boolean, {pass}));
    }

    // A shadow's strength, after the test, so its outline stays the same. The
    // game blends SRCALPHA, INVSRCALPHA: the alpha alone is how much of the
    // floor it takes.
    if (s.shadow == kShadowStrength || s.shadow == kShadowSoft) {
        const Id strength = p.comp(p.uniform(kFsAlphaRef), 1);
        color = b.vec4(p.comp(color, 0), p.comp(color, 1), p.comp(color, 2), b.op(op::FMul, p.f, {p.comp(color, 3), strength}));
    }

    const Id out = b.output(p.v4, 0);
    b.store(out, color);
    p.interface.push_back(out);
    // DOT_ZW: the pixel's depth is the previous stage's dot product over its own (z / w).
    if (const uint32_t zs = mode_of(s, 3) == kDotZw ? 3 : mode_of(s, 2) == kDotZw ? 2 : 0) {
        b.depth_replacing();
        const Id depth = b.builtin_var(spv::Storage::Output, p.f, spv::builtin::FragDepth);
        const Id zw = b.op(op::FDiv, p.f, {dots[zs - 1], dots[zs]});
        b.store(depth, b.ext(glsl::FClamp, p.f, {zw, b.c_float(0), b.c_float(1)}));
        p.interface.push_back(depth);
    }
    return b.finish(p.interface);
}

}  // namespace qilin::gfx::nv2a

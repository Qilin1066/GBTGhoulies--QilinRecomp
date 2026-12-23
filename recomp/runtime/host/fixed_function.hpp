// The fixed-function vertex pipeline as a vertex program (d3d.cpp,
// fixed_function_program): made from its key alone, so that the pipelines
// made before the game draws with them (ready_pipelines.hpp) have the same.
#pragma once

#include <cstdint>

#include "vsh.hpp"

namespace qilin::host {

// The key: the vertex format (an FVF) in the low 32 bits, the fog
// coordinate's source above (0 the specular alpha, 1 the distance to the
// eye, 2 eye-space z, 3 none), then whether points are drawn and scaled.
inline constexpr uint64_t kFixedFunctionKey = 0xF1F0000000000000ull;
inline constexpr uint64_t fixed_function_key(uint32_t fvf, uint32_t fog_gen, bool points, bool point_scale) {
    return kFixedFunctionKey | uint64_t(fvf) | uint64_t(fog_gen) << 32 | uint64_t(points) << 36 | uint64_t(point_scale) << 37;
}

inline gfx::vsh::Program fixed_function_code(uint64_t key) {
    using namespace gfx::vsh;
    const uint32_t texcount = uint32_t(key >> 8) & 0xF, fog_gen = uint32_t(key >> 32) & 3;
    const bool points = key >> 36 & 1, point_scale = key >> 37 & 1;
    Program program;
    auto input = [](uint8_t i) { Operand o; o.kind = Src::Input; o.index = i; return o; };
    auto temp = [](uint8_t i) { Operand o; o.kind = Src::Temp; o.index = i; return o; };
    auto konst = [] { Operand o; o.kind = Src::Const; return o; };
    auto out = [](Instruction& in, uint8_t address, uint8_t mask) { in.out_address = address, in.out_mask = mask; };
    for (uint8_t row = 0; row < 4; ++row) {  // dp4 oPos.<row>, v0, c<row>
        Instruction in;
        in.mac = Mac::Dp4, in.a = input(0), in.b = konst(), in.constant = row;
        out(in, kPos, uint8_t(8 >> row));
        program.code.push_back(in);
    }
    {  // mul oPos.xyz, r12, c-38 + rcc r1.x, r12.w
        Instruction in;
        in.mac = Mac::Mul, in.a = temp(12), in.b = konst(), in.constant = 58;
        in.ilu = Ilu::Rcc, in.c = temp(12);
        for (auto& s : in.c.swizzle) s = 3;
        in.ilu_temp_mask = 8;
        out(in, kPos, 0xE);
        program.code.push_back(in);
    }
    {  // mad oPos.xyz, r12, r1.x, c-37
        Instruction in;
        in.mac = Mac::Mad, in.a = temp(12), in.b = temp(1), in.c = konst(), in.constant = 59;
        for (auto& s : in.b.swizzle) s = 0;
        out(in, kPos, 0xE);
        program.code.push_back(in);
    }
    auto mov = [&](uint8_t address, uint8_t from) {
        Instruction in;
        in.mac = Mac::Mov, in.a = input(from);
        out(in, address, 0xF);
        program.code.push_back(in);
    };
    mov(kD0, 3);  // the vertices' colours, or the registers' (absent_colour_registers)
    mov(kD1, 4);
    if (fog_gen == 0) {  // mov oFog.x, v4.w
        Instruction in;
        in.mac = Mac::Mov, in.a = input(4);
        for (auto& s : in.a.swizzle) s = 3;
        out(in, kFog, 8);
        program.code.push_back(in);
    } else if (fog_gen != 3) {
        for (uint8_t row = 0; row < 3; ++row) {  // dp4 r2.<row>, v0, c<4 + row>: the eye-space position
            Instruction in;
            in.mac = Mac::Dp4, in.a = input(0), in.b = konst(), in.constant = uint8_t(4 + row);
            in.temp = 2, in.mac_temp_mask = uint8_t(8 >> row);
            program.code.push_back(in);
        }
        Instruction in;
        if (fog_gen == 2) {  // mov oFog.x, r2.z
            in.mac = Mac::Mov, in.a = temp(2);
            for (auto& s : in.a.swizzle) s = 2;
        } else {  // dp3 r3.x, r2, r2 + rsq r1.x, r3.x, then mul oFog.x, r3.x, r1.x
            Instruction d;
            d.mac = Mac::Dp3, d.a = temp(2), d.b = temp(2);
            d.temp = 3, d.mac_temp_mask = 8;
            program.code.push_back(d);
            Instruction r;
            r.ilu = Ilu::Rsq, r.c = temp(3), r.temp = 1;  // the ILU alone: writes the instruction's temporary
            for (auto& s : r.c.swizzle) s = 0;
            r.ilu_temp_mask = 8;
            program.code.push_back(r);
            in.mac = Mac::Mul, in.a = temp(3), in.b = temp(1);
            for (auto& s : in.a.swizzle) s = 0;
            for (auto& s : in.b.swizzle) s = 0;
        }
        out(in, kFog, 8);
        program.code.push_back(in);
    }
    if (points) {
        // The point size (point_constants): D3DRS_POINTSIZE in pixels, or
        // with D3DRS_POINTSCALEENABLE the viewport height × the size ×
        // 1/sqrt(A + B·d + C·d²), d the distance to the eye; either way
        // clamped to D3DRS_POINTSIZE_MIN and _MAX, as the NV2A's point
        // parameters (LazySetPointParams, 0x1783E0) have it.
        Operand size = konst();
        for (auto& s : size.swizzle) s = 0;
        if (point_scale) {
            for (uint8_t row = 0; row < 3; ++row) {  // dp4 r2.<row>, v0, c<4 + row>
                Instruction in;
                in.mac = Mac::Dp4, in.a = input(0), in.b = konst(), in.constant = uint8_t(4 + row);
                in.temp = 2, in.mac_temp_mask = uint8_t(8 >> row);
                program.code.push_back(in);
            }
            Instruction d2;  // dp3 r3.x, r2, r2
            d2.mac = Mac::Dp3, d2.a = temp(2), d2.b = temp(2), d2.temp = 3, d2.mac_temp_mask = 8;
            program.code.push_back(d2);
            Instruction inv;  // rsq r1.x, r3.x
            inv.ilu = Ilu::Rsq, inv.c = temp(3), inv.temp = 1, inv.ilu_temp_mask = 8;
            for (auto& s : inv.c.swizzle) s = 0;
            program.code.push_back(inv);
            Instruction dist;  // mul r3.y, r3.x, r1.x: d
            dist.mac = Mac::Mul, dist.a = temp(3), dist.b = temp(1), dist.temp = 3, dist.mac_temp_mask = 4;
            for (auto& s : dist.a.swizzle) s = 0;
            for (auto& s : dist.b.swizzle) s = 0;
            program.code.push_back(dist);
            Instruction mov0;  // mov r3.z, c9.w (0)
            mov0.mac = Mac::Mov, mov0.a = konst(), mov0.constant = 9, mov0.temp = 3, mov0.mac_temp_mask = 2;
            for (auto& s : mov0.a.swizzle) s = 3;
            program.code.push_back(mov0);
            Instruction att;  // dph r4.x, r3.xyz, c8: C·d² + B·d + A
            att.mac = Mac::Dph, att.a = temp(3), att.b = konst(), att.constant = 8, att.temp = 4, att.mac_temp_mask = 8;
            program.code.push_back(att);
            Instruction root;  // rsq r1.y, r4.x
            root.ilu = Ilu::Rsq, root.c = temp(4), root.temp = 1, root.ilu_temp_mask = 4;
            for (auto& s : root.c.swizzle) s = 0;
            program.code.push_back(root);
            Instruction scaled;  // mul r4.y, r1.y, c9.x
            scaled.mac = Mac::Mul, scaled.a = temp(1), scaled.b = konst(), scaled.constant = 9, scaled.temp = 4, scaled.mac_temp_mask = 4;
            for (auto& s : scaled.a.swizzle) s = 1;
            for (auto& s : scaled.b.swizzle) s = 0;
            program.code.push_back(scaled);
            size = temp(4);
            for (auto& s : size.swizzle) s = 1;
        }
        Instruction lo;  // max r4.z, size, c9.y
        lo.mac = Mac::Max, lo.a = size, lo.b = konst(), lo.constant = 9, lo.temp = 4, lo.mac_temp_mask = 2;
        for (auto& s : lo.b.swizzle) s = 1;
        if (!point_scale) lo.a = lo.b, lo.a.swizzle[0] = lo.a.swizzle[1] = lo.a.swizzle[2] = lo.a.swizzle[3] = 0;
        program.code.push_back(lo);
        Instruction hi;  // min oPts.x, r4.z, c9.z
        hi.mac = Mac::Min, hi.a = temp(4), hi.b = konst(), hi.constant = 9;
        for (auto& s : hi.a.swizzle) s = 2;
        for (auto& s : hi.b.swizzle) s = 2;
        out(hi, kPts, 8);
        program.code.push_back(hi);
    }
    for (uint8_t n = 0; n < texcount; ++n) mov(uint8_t(kT0 + n), uint8_t(9 + n));
    program.code.back().final = true;
    program.header = 0x2078u | uint32_t(program.code.size()) << 16;
    return program;
}

}  // namespace qilin::host

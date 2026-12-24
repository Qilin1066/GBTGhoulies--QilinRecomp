#include "lifter.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <format>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace qilin {

std::string LiftFailure::message() const {
    if (insn.empty()) return std::format("{:08X}: {}", addr, detail);
    return std::format("{:08X} {}: {}", addr, insn, detail);
}

std::string LiftFailure::category() const {
    switch (kind) {
        case Kind::Fragment: return "not a whole function: " + detail;
        case Kind::Unsupported: return std::format("instruction not supported yet [{}]", mnemonic);
        case Kind::X87: return std::format("x87 not supported yet (slice 3) [{}]", mnemonic);
        case Kind::UndefinedFlag: return "reads a flag left undefined";
        case Kind::Implausible: return "implausible instruction: " + detail;
        case Kind::BadControlFlow: return "bad control flow: " + detail;
    }
    std::unreachable();
}

namespace {

// ------------------------------------------------------------------ flags
enum : uint8_t { CF = 1, PF = 2, AF = 4, ZF = 8, SF = 16, OF = 32, ALLF = 63 };

// Thrown inside the emitter, turned into std::unexpected by Lifter::lift.
struct Abort {
    LiftFailure f;
};

// Condition codes shared by jcc / setcc / cmovcc.
struct Cond {
    uint8_t use;
    const char* expr;
};

std::optional<Cond> cond_of(ZydisMnemonic m) {
    switch (m) {
        case ZYDIS_MNEMONIC_JO: case ZYDIS_MNEMONIC_SETO: case ZYDIS_MNEMONIC_CMOVO: return Cond{OF, "of"};
        case ZYDIS_MNEMONIC_JNO: case ZYDIS_MNEMONIC_SETNO: case ZYDIS_MNEMONIC_CMOVNO: return Cond{OF, "!of"};
        case ZYDIS_MNEMONIC_JB: case ZYDIS_MNEMONIC_SETB: case ZYDIS_MNEMONIC_CMOVB: return Cond{CF, "cf"};
        case ZYDIS_MNEMONIC_JNB: case ZYDIS_MNEMONIC_SETNB: case ZYDIS_MNEMONIC_CMOVNB: return Cond{CF, "!cf"};
        case ZYDIS_MNEMONIC_JZ: case ZYDIS_MNEMONIC_SETZ: case ZYDIS_MNEMONIC_CMOVZ: return Cond{ZF, "zf"};
        case ZYDIS_MNEMONIC_JNZ: case ZYDIS_MNEMONIC_SETNZ: case ZYDIS_MNEMONIC_CMOVNZ: return Cond{ZF, "!zf"};
        case ZYDIS_MNEMONIC_JBE: case ZYDIS_MNEMONIC_SETBE: case ZYDIS_MNEMONIC_CMOVBE: return Cond{CF | ZF, "(cf || zf)"};
        case ZYDIS_MNEMONIC_JNBE: case ZYDIS_MNEMONIC_SETNBE: case ZYDIS_MNEMONIC_CMOVNBE: return Cond{CF | ZF, "(!cf && !zf)"};
        case ZYDIS_MNEMONIC_JS: case ZYDIS_MNEMONIC_SETS: case ZYDIS_MNEMONIC_CMOVS: return Cond{SF, "sf"};
        case ZYDIS_MNEMONIC_JNS: case ZYDIS_MNEMONIC_SETNS: case ZYDIS_MNEMONIC_CMOVNS: return Cond{SF, "!sf"};
        case ZYDIS_MNEMONIC_JP: case ZYDIS_MNEMONIC_SETP: case ZYDIS_MNEMONIC_CMOVP: return Cond{PF, "pf"};
        case ZYDIS_MNEMONIC_JNP: case ZYDIS_MNEMONIC_SETNP: case ZYDIS_MNEMONIC_CMOVNP: return Cond{PF, "!pf"};
        case ZYDIS_MNEMONIC_JL: case ZYDIS_MNEMONIC_SETL: case ZYDIS_MNEMONIC_CMOVL: return Cond{SF | OF, "sf != of"};
        case ZYDIS_MNEMONIC_JNL: case ZYDIS_MNEMONIC_SETNL: case ZYDIS_MNEMONIC_CMOVNL: return Cond{SF | OF, "sf == of"};
        case ZYDIS_MNEMONIC_JLE: case ZYDIS_MNEMONIC_SETLE: case ZYDIS_MNEMONIC_CMOVLE: return Cond{ZF | SF | OF, "(zf || sf != of)"};
        case ZYDIS_MNEMONIC_JNLE: case ZYDIS_MNEMONIC_SETNLE: case ZYDIS_MNEMONIC_CMOVNLE: return Cond{ZF | SF | OF, "(!zf && sf == of)"};
        default: return std::nullopt;
    }
}

std::optional<Cond> fcmov_cond(ZydisMnemonic m) {
    switch (m) {
        case ZYDIS_MNEMONIC_FCMOVB: return Cond{CF, "cf"};
        case ZYDIS_MNEMONIC_FCMOVNB: return Cond{CF, "!cf"};
        case ZYDIS_MNEMONIC_FCMOVE: return Cond{ZF, "zf"};
        case ZYDIS_MNEMONIC_FCMOVNE: return Cond{ZF, "!zf"};
        case ZYDIS_MNEMONIC_FCMOVBE: return Cond{CF | ZF, "(cf || zf)"};
        case ZYDIS_MNEMONIC_FCMOVNBE: return Cond{CF | ZF, "(!cf && !zf)"};
        case ZYDIS_MNEMONIC_FCMOVU: return Cond{PF, "pf"};
        case ZYDIS_MNEMONIC_FCMOVNU: return Cond{PF, "!pf"};
        default: return std::nullopt;
    }
}

bool is_setcc(ZydisMnemonic m) {
    switch (m) {
        case ZYDIS_MNEMONIC_SETO: case ZYDIS_MNEMONIC_SETNO: case ZYDIS_MNEMONIC_SETB: case ZYDIS_MNEMONIC_SETNB:
        case ZYDIS_MNEMONIC_SETZ: case ZYDIS_MNEMONIC_SETNZ: case ZYDIS_MNEMONIC_SETBE: case ZYDIS_MNEMONIC_SETNBE:
        case ZYDIS_MNEMONIC_SETS: case ZYDIS_MNEMONIC_SETNS: case ZYDIS_MNEMONIC_SETP: case ZYDIS_MNEMONIC_SETNP:
        case ZYDIS_MNEMONIC_SETL: case ZYDIS_MNEMONIC_SETNL: case ZYDIS_MNEMONIC_SETLE: case ZYDIS_MNEMONIC_SETNLE:
            return true;
        default:
            return false;
    }
}

bool is_shift(ZydisMnemonic m) {
    return m == ZYDIS_MNEMONIC_SHL || m == ZYDIS_MNEMONIC_SHR || m == ZYDIS_MNEMONIC_SAR;
}

// ---- Conditions computed where their flags are made (FnEmitter::plan_fusion).
// The conditions on more than one flag: unsigned below-or-equal and the
// signed comparisons. A jcc, setcc or cmovcc whose flags come, on every path,
// from a cmp, sub, test, and, or or xor reads a bool its producers compute
// from their operands (`int32_t(a) < int32_t(b)` for cmp then jl) instead of
// sf, of and zf, which the host compiler doesn't put back together.
// The floating-point compares (comiss, fcomi and the rest) make the first two
// as well: a NaN operand sets CF and ZF, so below-or-equal is !(a > b).
// The last, feq, is a == b (neither a NaN), for MSVC's test of float equality,
// `ucomiss; lahf; test ah, 0x44; jp`: PF there is the parity of ZF and PF,
// even when the compare found unequal (neither set) or unordered (both).
constexpr std::array<const char*, 7> kFused = {"be", "nbe", "l", "nl", "le", "nle", "feq"};
constexpr int kFeq = 6;

int fused_kind(ZydisMnemonic m) {
    const auto c = cond_of(m);
    if (!c) return -1;
    const std::string_view e = c->expr;
    for (const auto& [k, x] : {std::pair{0, "(cf || zf)"}, std::pair{1, "(!cf && !zf)"}, std::pair{2, "sf != of"},
                               std::pair{3, "sf == of"}, std::pair{4, "(zf || sf != of)"}, std::pair{5, "(!zf && sf == of)"}})
        if (e == x) return k;
    return -1;
}

// The condition `kind` after producer p, from the a, b and r (width w,
// masked) that the arithmetic emitter declares; nullopt: p doesn't make one.
std::optional<std::string> fused_expr(const Insn& p, int kind) {
    switch (p.mnem) {  // from the floats a and b (the x87's a_ and b_) of the emitter's compare
        case ZYDIS_MNEMONIC_COMISS: case ZYDIS_MNEMONIC_UCOMISS:
            if (kind == kFeq) return "a == b";
            return kind == 0 ? std::optional<std::string>("!(a > b)") : kind == 1 ? std::optional<std::string>("a > b") : std::nullopt;
        case ZYDIS_MNEMONIC_FCOMI: case ZYDIS_MNEMONIC_FCOMIP: case ZYDIS_MNEMONIC_FUCOMI: case ZYDIS_MNEMONIC_FUCOMIP:
            if (kind == kFeq) return "a_ == b_";
            return kind == 0 ? std::optional<std::string>("!(a_ > b_)") : kind == 1 ? std::optional<std::string>("a_ > b_") : std::nullopt;
        default: break;
    }
    if (kind == kFeq) return std::nullopt;
    const int w = p.nops >= 1 ? p.op[0].size : 0;
    if (w != 8 && w != 16 && w != 32) return std::nullopt;
    auto sx = [&](const char* v) { return std::format("int{}_t({})", w, v); };
    static constexpr std::array<const char*, 6> kOp = {"<=", ">", "<", ">=", "<=", ">"};
    switch (p.mnem) {
        case ZYDIS_MNEMONIC_CMP: case ZYDIS_MNEMONIC_SUB:  // r = a - b: CF a < b, ZF a == b, SF ^ OF a < b signed
            if (kind <= 1) return std::format("a {} b", kOp[size_t(kind)]);
            return std::format("{} {} {}", sx("a"), kOp[size_t(kind)], sx("b"));
        case ZYDIS_MNEMONIC_TEST: case ZYDIS_MNEMONIC_AND: case ZYDIS_MNEMONIC_OR: case ZYDIS_MNEMONIC_XOR:
            // CF = OF = 0: below-or-equal is ZF, the signed ones compare r with 0.
            if (kind <= 1) return kind == 0 ? "r == 0u" : "r != 0u";
            return std::format("{} {} 0", sx("r"), kOp[size_t(kind)]);
        default:
            return std::nullopt;
    }
}

// Flag effects: `use` = read, `kill` = definitely overwritten (for liveness),
// `defined` = overwritten with an architecturally defined value. Reading a
// flag that was killed but not defined (an "undefined" flag) is an error.
struct FlagFx {
    uint8_t use = 0, kill = 0, defined = 0;
};

bool shift_by_cl(const Insn& i) { return i.nops >= 2 && i.op[1].kind == Operand::Kind::Reg; }
bool is_double_shift(ZydisMnemonic m) { return m == ZYDIS_MNEMONIC_SHLD || m == ZYDIS_MNEMONIC_SHRD; }
bool dshift_by_cl(const Insn& i) { return i.nops >= 3 && i.op[2].kind == Operand::Kind::Reg; }
uint32_t shift_imm(const Insn& i) { return i.nops >= 2 ? uint32_t(i.op[1].imm & 31) : 1; }

FlagFx flag_fx(const Insn& i) {
    const ZydisMnemonic m = i.mnem;
    if (auto c = cond_of(m)) return {c->use, 0, 0};
    if (auto c = fcmov_cond(m)) return {c->use, 0, 0};
    switch (m) {
        case ZYDIS_MNEMONIC_ADD: case ZYDIS_MNEMONIC_SUB: case ZYDIS_MNEMONIC_CMP: case ZYDIS_MNEMONIC_NEG:
            return {0, ALLF, ALLF};
        case ZYDIS_MNEMONIC_ADC: case ZYDIS_MNEMONIC_SBB:
            return {CF, ALLF, ALLF};
        case ZYDIS_MNEMONIC_INC: case ZYDIS_MNEMONIC_DEC:
            return {0, ALLF & ~CF, ALLF & ~CF};
        case ZYDIS_MNEMONIC_AND: case ZYDIS_MNEMONIC_OR: case ZYDIS_MNEMONIC_XOR: case ZYDIS_MNEMONIC_TEST:
            return {0, ALLF, ALLF & ~AF};
        case ZYDIS_MNEMONIC_SHL: case ZYDIS_MNEMONIC_SHR: case ZYDIS_MNEMONIC_SAR: {
            if (shift_by_cl(i)) return {0, 0, 0};  // the count may be 0: flags then pass through
            const uint32_t n = shift_imm(i);
            if (n == 0) return {0, 0, 0};
            uint8_t def = CF | ZF | SF | PF;
            if (n == 1) def |= OF;  // OF is only defined for 1-bit shifts (SAR: cleared)
            return {0, ALLF, def};
        }
        case ZYDIS_MNEMONIC_IMUL: case ZYDIS_MNEMONIC_MUL:
            return {0, ALLF, CF | OF};
        case ZYDIS_MNEMONIC_DIV: case ZYDIS_MNEMONIC_IDIV:
            return {0, ALLF, 0};
        case ZYDIS_MNEMONIC_COMISS: case ZYDIS_MNEMONIC_UCOMISS:
            return {0, ALLF, ALLF};
        case ZYDIS_MNEMONIC_LAHF:
            return {SF | ZF | AF | PF | CF, 0, 0};
        case ZYDIS_MNEMONIC_SAHF:
            return {0, SF | ZF | AF | PF | CF, SF | ZF | AF | PF | CF};
        case ZYDIS_MNEMONIC_STC: case ZYDIS_MNEMONIC_CLC:
            return {0, CF, CF};
        case ZYDIS_MNEMONIC_CMC:
            return {CF, CF, CF};
        case ZYDIS_MNEMONIC_SHLD: case ZYDIS_MNEMONIC_SHRD: {
            if (dshift_by_cl(i)) return {0, 0, 0};  // the count may be 0: flags then pass through
            const uint32_t n = i.nops >= 3 ? uint32_t(i.op[2].imm & 31) : 0;
            if (n == 0) return {0, 0, 0};
            return {0, ALLF, uint8_t(CF | ZF | SF | PF | (n == 1 ? OF : 0))};
        }
        case ZYDIS_MNEMONIC_BSF: case ZYDIS_MNEMONIC_BSR:
            return {0, ALLF, ZF};
        case ZYDIS_MNEMONIC_ROL: case ZYDIS_MNEMONIC_ROR: {
            if (shift_by_cl(i) || !shift_imm(i)) return {0, 0, 0};
            return {0, CF | OF, uint8_t(CF | (shift_imm(i) == 1 ? OF : 0))};
        }
        case ZYDIS_MNEMONIC_RCL: case ZYDIS_MNEMONIC_RCR: {
            if (shift_by_cl(i)) return {CF, 0, 0};
            const uint32_t n = shift_imm(i);
            if (n % (i.op[0].size + 1u) == 0) return {0, 0, 0};
            return {CF, CF | OF, uint8_t(CF | (n == 1 ? OF : 0))};
        }
        case ZYDIS_MNEMONIC_SCASB: case ZYDIS_MNEMONIC_SCASW: case ZYDIS_MNEMONIC_SCASD:
        case ZYDIS_MNEMONIC_CMPSB: case ZYDIS_MNEMONIC_CMPSW: case ZYDIS_MNEMONIC_CMPSD:
            // rep: with ecx = 0 nothing runs and the flags pass through.
            return i.has_rep() ? FlagFx{0, 0, 0} : FlagFx{0, ALLF, ALLF};
        case ZYDIS_MNEMONIC_CALL:
            // The callee's flags aren't modelled: any flag read after a call
            // (before a write) is reported, never guessed.
            return {0, ALLF, 0};
        case ZYDIS_MNEMONIC_PUSHF: case ZYDIS_MNEMONIC_PUSHFD:
            // Copies every flag, defined or not, to the stack (CPUID probes):
            // rejected as unsupported, not as a read of an undefined flag.
            return {};
        default:
            // Other instructions use Zydis' flag table.
            if (i.has_rep()) return {i.flags_read, 0, 0};  // rep with ecx = 0 executes nothing
            return {i.flags_read, i.flags_written, i.flags_defined};
    }
}

// ------------------------------------------------------------------ registers
constexpr std::array<const char*, 8> kGpr = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
// x87 control state, held in locals like the general registers.
constexpr std::array<const char*, 4> kX87 = {"ftop", "ftag", "fpcw", "fpsw"};
enum { FTOP, FTAG, FPCW, FPSW };
enum Gpr : int { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };

struct RegInfo {
    int gpr;     // index into kGpr
    int width;   // 8, 16, 32
    bool high8;  // ah/ch/dh/bh
    const char* name() const { return kGpr[size_t(gpr)]; }
};

std::optional<RegInfo> gpr(ZydisRegister r) {
    if (r >= ZYDIS_REGISTER_EAX && r <= ZYDIS_REGISTER_EDI) return RegInfo{r - ZYDIS_REGISTER_EAX, 32, false};
    if (r >= ZYDIS_REGISTER_AX && r <= ZYDIS_REGISTER_DI) return RegInfo{r - ZYDIS_REGISTER_AX, 16, false};
    switch (r) {
        case ZYDIS_REGISTER_AL: return RegInfo{EAX, 8, false};
        case ZYDIS_REGISTER_CL: return RegInfo{ECX, 8, false};
        case ZYDIS_REGISTER_DL: return RegInfo{EDX, 8, false};
        case ZYDIS_REGISTER_BL: return RegInfo{EBX, 8, false};
        case ZYDIS_REGISTER_AH: return RegInfo{EAX, 8, true};
        case ZYDIS_REGISTER_CH: return RegInfo{ECX, 8, true};
        case ZYDIS_REGISTER_DH: return RegInfo{EDX, 8, true};
        case ZYDIS_REGISTER_BH: return RegInfo{EBX, 8, true};
        default: return std::nullopt;
    }
}

int mm_index(ZydisRegister r) {
    return r >= ZYDIS_REGISTER_MM0 && r <= ZYDIS_REGISTER_MM7 ? r - ZYDIS_REGISTER_MM0 : -1;
}

int xmm_index(ZydisRegister r) {
    return r >= ZYDIS_REGISTER_XMM0 && r <= ZYDIS_REGISTER_XMM7 ? r - ZYDIS_REGISTER_XMM0 : -1;
}

constexpr uint32_t mask_of(int w) { return w == 32 ? 0xFFFFFFFFu : (1u << w) - 1; }
constexpr uint32_t sign_of(int w) { return 1u << (w - 1); }
// "(expr)" masked to width w; no mask needed for 32-bit uint32_t arithmetic.
std::string masked(std::string_view e, int w) {
    return w == 32 ? std::format("({})", e) : std::format("(({}) & 0x{:X}u)", e, mask_of(w));
}

// esp/ebp as offsets from esp at entry, for the stack-balance check.
constexpr int64_t kStackUnknown = INT64_MIN;
struct StackState {
    int64_t esp = kStackUnknown, ebp = kStackUnknown;
    bool seen = false;
};

// ------------------------------------------------------------------ emitter
// Thrown when a function's x87 stack can't be kept in locals after all (an
// instruction that moves TOP at run time): Lifter::lift lifts it again with
// the stack in the Context.
struct X87Dynamic {};

class FnEmitter {
public:
    FnEmitter(Decoder& d, const Function& f, const Conventions* conv, bool x87_locals,
              const std::unordered_map<uint32_t, uint32_t>* touched,
              const std::unordered_map<uint32_t, Lifter::Inline>* inl, bool inline_mode)
        : dec_(d), f_(f), conv_(conv), touched_(touched), inl_(inl), x87_locals_(x87_locals), inline_mode_(inline_mode) {}
    std::string run();
    // What a direct call to it adds to esp, if proven (Lifter::stack_pops).
    // Instead of run().
    std::optional<uint32_t> stack_pops(const std::unordered_map<uint32_t, uint32_t>& known);
    // Those of its direct callees (Lifter::set_stack).
    void set_pops(const std::unordered_map<uint32_t, uint32_t>* pops) { pops_ = pops; }
    // What the generated code references (Lifter::Refs), once run.
    void refs(Lifter::Refs& r) const {
        r.regs = used_;
        // With the stack in locals, TOP and the tags are read at entry and
        // written at each exit and call (fb, rtag), not through used_.
        if (x87_ || fstatic_) r.regs |= (1u << (16 + FTOP)) | (1u << (16 + FTAG));
        if (r.regs & (1u << (16 + FTAG))) r.regs |= 1u << (16 + FTOP);  // the tags are relative to TOP (use_fx)
        r.callees.assign(callees_.begin(), callees_.end());
        r.opaque = opaque_;
        r.inlined = inlined_;
    }
    // Lifter::Inline's register masks, once run in inline mode.
    uint32_t byref() const { return used_ & kByRef; }
    uint32_t byref_written() const { return written_ & kByRef; }
    // The Refs bits an inlined leaf takes by reference: the general and xmm
    // registers, the x87 control and status words. TOP, the tags and the x87
    // stack go through the Context (with the stack in locals they are fb,
    // rtag and fr0-7, relative to each function's own base).
    static constexpr uint32_t kByRef = 0xFFFFu | (1u << (16 + FPCW)) | (1u << (16 + FPSW));

private:
    uint8_t flags_in(uint32_t a) const { return conv_ && conv_->flags_in.contains(a) ? conv_->flags_in.at(a) : 0; }
    uint8_t flags_out(uint32_t a) const { return conv_ && conv_->flags_out.contains(a) ? conv_->flags_out.at(a) : 0; }
    // flag_fx plus the conventions: a ret passes flags_out on, a call or tail
    // call passes the callee's flags_in and receives its flags_out.
    FlagFx fx_of(const Insn& i) const {
        FlagFx fx = flag_fx(i);
        if (i.is_ret()) fx.use |= flags_out(f_.start);
        const auto t = i.rel_target();
        if (t && (i.is_call() || ((i.is_jmp() || i.is_cond_branch()) && !idx_.contains(*t)))) fx.use |= flags_in(*t);
        if (t && i.is_call()) fx.defined |= flags_out(*t);
        return fx;
    }
    // c.eflags <-> flag locals, for a mask.
    static std::string pack_flags(uint8_t mask);
    static std::string unpack_flags(uint8_t mask);

    [[noreturn]] void fail(const Insn& i, LiftFailure::Kind k, std::string detail) const {
        throw Abort{{k, i.addr, dec_.format(i), Decoder::mnemonic_name(i.mnem), std::move(detail)}};
    }
    [[noreturn]] void unsupported(const Insn& i, std::string detail) const {
        fail(i, LiftFailure::Kind::Unsupported, std::move(detail));
    }

    // operand helpers
    std::string addr(const Insn& i, const Operand& o);
    // The address as the rt::ld/st helpers' arguments: `a` or `a, d` (maddr).
    std::string maddr(const Insn& i, const Operand& o);
    std::optional<uint32_t> mmio_register(const Insn& i, const Operand& o, int w);
    std::optional<uint64_t> read_only(const Operand& o, int bytes) const;
    std::string read(const Insn& i, const Operand& o, int w);
    std::string write(const Insn& i, const Operand& o, int w, std::string_view v);
    std::string xmm_lane0(const Insn& i, const Operand& o);  // 32-bit source: xmm lane 0 or m32
    std::string xmm128(const Insn& i, const Operand& o, bool aligned);
    int xmm_dst(const Insn& i, const Operand& o);             // destination xmm index (marks it written)
    int width(const Insn& i, const Operand& o) const;

    // Register bookkeeping: `use` = referenced (declared in the prologue),
    // `mark` = modified (also stored back at every exit). An unrecorded
    // reference is a compile error in the generated code, never a silent bug.
    // Each is also recorded for the current instruction (ruse_, rdef_), for
    // the stores and loads at calls and exits (sync). A mark counts as a use
    // too: a partial or conditional write keeps the rest of the old value.
    void use_bit(uint32_t b) {
        used_ |= b;
        if (cur_ < ruse_.size()) ruse_[cur_] |= b;
    }
    void def_bit(uint32_t b) {
        use_bit(b);
        written_ |= b;
        if (cur_ < rdef_.size()) rdef_[cur_] |= b;
    }
    void use(int g) { use_bit(1u << g); }
    void use_xmm(int x) { use_bit(1u << (8 + x)); }
    void mark(int g) { def_bit(1u << g); }
    void mark_xmm(int x) { def_bit(1u << (8 + x)); }
    // x87 control state held in locals: bit 16 + k of used_/written_ for kX87[k].
    // With the stack in locals (fstatic_), TOP and the tags are fb and rtag
    // instead: anything else touching them moves TOP at run time.
    // The Context's tags are relative to its TOP (rt::ftag_rel): moving TOP
    // rewrites them, so the tags are stored with it, and whatever can touch
    // the tags is taken to touch TOP (refs(), so the stores at a call).
    void use_fx(int k) {
        if (fstatic_ && (k == FTOP || k == FTAG)) throw X87Dynamic{};
        use_bit(1u << (16 + k));
    }
    void mark_fx(int k) {
        use_fx(k);
        def_bit(1u << (16 + k));
        if (k == FTOP) def_bit(1u << (16 + FTAG));
    }

    // ---- The x87 stack in locals (fstatic_). Where the stack's depth at
    // every instruction is known at lift time relative to a base, ST(k) is a
    // local named at lift time: fr{(k - d) & 7}, d being the instruction's
    // depth (pushes less pops since the base) and the locals holding the
    // physical registers c.st[(fb + j) & 7]. fb is TOP at the base: entry,
    // then after each call (the callee may push a result), when it is read
    // again from c.ftop. rtag is the tag word relative to fb (bit j: register
    // fb + j), as the Context's is to TOP: the two differ by the depth, a
    // shift known at lift time. At a call or an exit only the registers
    // written since the last one (on some path) are stored, and after a call
    // only those read before being written again are loaded (sync), as for
    // the general registers; TOP and the tags only if a push, a pop or a tag
    // set or cleared since the last one may have changed them (ftw_).
    void plan_x87(const std::vector<std::vector<size_t>>& succ, const std::vector<bool>& falls);
    std::string st(int k);    // ST(k), read
    std::string stw(int k);   // ST(k), read and written (no longer known narrow)
    std::string stdef(int k); // ST(k), written only (no longer known narrow)
    int slot(int k) const { return (k - fd_now_) & 7; }
    // ---- Narrow values. With precision control at 24 bits, the helpers'
    // fast case wants both operands narrow24 (rt::x87_binop). Some values
    // are, by how they were made: loaded from a float (fld m32), 0 and 1, a
    // 16-bit integer, and any result of the precision-controlled arithmetic
    // made while precision control was at 24 bits (or a NaN, which the
    // helpers' finite test catches). fnar_ holds, for the stack's locals as
    // emission reaches an instruction, those known to be one of these
    // unless precision control has changed since they were made: the rt::
    // helpers' N then drops their tests where precision control is at 24
    // bits now, so it was when they were made. Only along straight-line
    // code: a label, a call that may touch the x87 and anything writing
    // the control word forget it all; any other write to a local forgets it.
    uint8_t fnar_ = 0;
    bool narrow(int k) const { return fstatic_ && ((fnar_ >> slot(k)) & 1u); }
    void set_narrow(int k, bool n) {
        if (!fstatic_) return;
        const uint8_t b = uint8_t(1u << slot(k));
        fnar_ = n ? uint8_t(fnar_ | b) : uint8_t(fnar_ & ~b);
    }
    // ---- Registers and x87 state to the Context before a call or an exit,
    // and back after a call. The Context holds the guest state exactly at
    // each of those points and nowhere else. Which locals are stored and
    // loaded is known only once every instruction is emitted (sync): \x01k\x02
    // marks where instruction k's stores go, \x04k\x02 and \x03k\x02 where the
    // registers' and the x87 stack's loads after its call go.
    void sync(const std::vector<std::vector<size_t>>& succ, const std::vector<bool>& falls);
    std::string wb() {
        sync_[cur_] = true;
        if (cur_ < wbd_.size()) wbd_[cur_] = fd_now_;
        return std::format("\x01{}\x02", cur_);
    }
    // After a call that may move TOP: the base is TOP plus the depth after
    // it, the tags the Context's shifted by that depth.
    std::string reload() const {
        std::string s = std::format("\x04{}\x02", cur_);
        if (fstatic_ && !x87_passes(*ins_[cur_])) {
            const unsigned d = unsigned(fd_.at(cur_ + 1)) & 7u;
            s += d ? std::format("fb = (c.ftop + {0}u) & 7u; rtag = rt::tag_rotr(c.ftag, {0}u);", d) : std::string("fb = c.ftop; rtag = c.ftag;");
            s += std::format("\x03{}\x02 ", cur_);
        }
        return s;
    }
    // An instruction changing TOP or the tags with the stack in locals (a
    // push, a pop, a tag set or cleared): they are stored at the next call
    // or exit (sync).
    void tag_op() {
        if (cur_ < ftw_.size()) ftw_[cur_] = true;
    }
    // A direct call whose callee can't touch the x87 (Lifter::set_touched):
    // with the stack in locals, its depth, registers and tags carry over the
    // call as they are, nothing stored or loaded.
    bool x87_passes(const Insn& i) const {
        if (!i.is_call() || !touched_) return false;
        const auto t = i.rel_target();
        if (!t || (conv_ && conv_->returns_past_caller.contains(*t))) return false;
        const auto it = touched_->find(*t);
        return it != touched_->end() && (it->second & (0xFu << 16)) == 0;
    }

    void line(std::string_view s) {
        out_ += "    ";
        out_ += s;
        out_ += '\n';
    }
    // live_out: the flags later instructions read as bools; check_out: as
    // any reader (fused conditions included), for the undefined-flag check.
    void emit(const Insn& i, uint8_t live_out, uint8_t check_out);
    void plan_fusion(const std::vector<std::vector<size_t>>& succ);
    void emit_fused(const Insn& i) {  // the conditions plan_fusion asks of producer i
        for (int k = 0; k < int(kFused.size()); ++k)
            if (pfuse_[cur_] & (1u << k)) line(std::format("k_{} = {};", kFused[size_t(k)], *fused_expr(i, k)));
    }
    std::vector<uint8_t> pfuse_;   // per producer: the fused conditions (bit kind) it computes
    std::vector<int8_t> cfuse_;    // per consumer: the fused condition it reads, or -1
    uint8_t fused_any_ = 0;        // the fused conditions declared
    bool emit_x87(const Insn& i, uint8_t need);
    int st_index(const Insn& i, const Operand& o);
    std::string fsrc(const Insn& i, const Operand& o);  // x87 source operand as a double
    void fpush(const std::string& v, bool narrow = false);
    void fpop();
    // Direction flag at instruction i (0 or 1; unknown is an error).
    int direction(const Insn& i) const {
        if (df_now_ > 1) unsupported(i, "direction flag not known statically");
        return df_now_;
    }
    uint8_t df_now_ = 0;
    // Backward branches (loops) tick in test builds, so a harness can stop a runaway loop.
    static std::string tick(const Insn& i, uint32_t t) { return t <= i.addr ? "QILIN_TICK(); " : ""; }
    void emit_szp(uint8_t need, int w);
    void check_stack_balance(const std::vector<std::vector<size_t>>& succ);
    void build(std::vector<std::vector<size_t>>& succ, std::vector<bool>& falls);

    std::string callee(uint32_t t) {
        callees_.insert(t);
        return Lifter::name(t);
    }
    std::string opaque(std::string s) {
        opaque_ = true;
        return s;
    }
    // A small leaf's body run here (Lifter::set_inline), at instruction i:
    // `il_XXXXXXXX(c, m, back_, <its registers>);`, which i then reads and
    // writes as its own (the caller declares back_).
    std::string run_inline(const Insn& i, uint32_t t) {
        const Lifter::Inline& in = inl_->at(t);
        if (!touched_ || !touched_->contains(t) || flags_in(t) || flags_out(t) || (conv_ && conv_->returns_past_caller.contains(t)))
            unsupported(i, std::format("{:08X} can't run inline here", t));
        use_bit(in.regs);
        def_bit(in.written);
        inlined_.push_back(t);
        std::string args;
        for (int g = 0; g < 8; ++g)
            if (in.regs & (1u << g)) args += std::format(", {}", kGpr[size_t(g)]);
        for (int x = 0; x < 8; ++x)
            if (in.regs & (1u << (8 + x))) args += std::format(", xmm{}", x);
        for (const int k : {FPCW, FPSW})
            if (in.regs & (1u << (16 + k))) args += std::format(", {}", kX87[size_t(k)]);
        return std::format("{}(c, m, back_{});", Lifter::inline_name(t), args);
    }
    // A direct tail call to t from instruction i, after QILIN_TAIL(). To a
    // small leaf that touches no x87 stack, its body runs here and the
    // function then returns as the leaf's ret would: its return address in
    // c.ret_to, and the registers (the leaf's writes too) stored after it.
    // Anything else gets its registers stored and is called.
    std::string tail_call(const Insn& i, uint32_t t) {
        if (inl_ && inl_->contains(t) && touched_ && touched_->contains(t) && (touched_->at(t) & (3u << (16 + FTOP))) == 0) {
            const std::string run = run_inline(i, t);
            return std::format("uint32_t back_ = 0u; {} c.ret_to = back_; {}return;", run, wb());
        }
        return std::format("{}{}{}(c); return;", wb(), flags_in(t) ? pack_flags(flags_in(t)) + " " : std::string(), callee(t));
    }

    Decoder& dec_;
    const Function& f_;
    const Conventions* conv_;
    const std::unordered_map<uint32_t, uint32_t>* touched_;
    const std::unordered_map<uint32_t, Lifter::Inline>* inl_;  // small leaves run inline (Lifter::set_inline)
    std::vector<uint32_t> inlined_;  // those this function's calls run, once per call
    std::set<uint32_t> callees_;  // direct call and tail-call targets
    bool opaque_ = false;         // calls or jumps through dispatch, or runs a native hook
    std::vector<const Insn*> ins_;
    std::unordered_map<uint32_t, size_t> idx_;
    uint32_t used_ = 0;     // bit g: GPR g referenced; bit 8+x: xmm x; bit 16+k: x87 kX87[k]
    uint32_t written_ = 0;  // same bits: modified
    bool x87_ = false;      // uses the x87 register stack (needs ST())
    bool calls_ = false;    // has a call that returns here (needs reload())
    bool esp0_ = false;     // needs its entry esp (a call that may return past it)
    bool x87_locals_;       // may keep the x87 stack in locals
    bool inline_mode_;      // emitting il_XXXXXXXX (Lifter::lift_inline): byref() are the caller's locals
    bool fstatic_ = false;  // does: fd_ holds each instruction's depth
    std::vector<int> fd_;   // the x87 depth at each instruction, relative to fb
    std::vector<bool> fturn_;  // per instruction: an edge from it changes the base (plan_x87)
    int fd_now_ = 0;        // the depth as the current instruction is emitted
    size_t cur_ = 0;        // the current instruction's index
    uint8_t fused_ = 0, fwritten_ = 0;  // locals fr0..fr7 referenced / written
    uint8_t entry_live_ = 0;            // locals read before being written from entry
    uint32_t reg_entry_live_ = 0;       // used_ bits read before being written from entry
    std::vector<uint8_t> fuse_, fdef_;  // per instruction: the locals it reads / writes
    std::vector<bool> ftw_;             // per instruction: changes TOP or the tags (tag_op)
    std::vector<int> wbd_;              // per call or exit: the x87 depth where it stores (wb)
    std::vector<bool> sync_;            // per instruction: stores to the Context (a call or an exit)
    std::vector<uint32_t> ruse_, rdef_; // per instruction: the used_ / written_ bits it references / modifies
    std::vector<uint32_t> cut_;         // per call: the used_ bits its callee may touch (stored before, loaded after)
    const std::unordered_map<uint32_t, uint32_t>* pops_ = nullptr;  // Lifter::set_stack
    std::vector<uint32_t> sp_after_;    // per direct call: what its callee adds to esp, if proven (else 0)
    uint8_t mm_used_ = 0;               // the MMX registers it names: locals mm0..mm7 (synced as the others)
    std::string out_;
};

int FnEmitter::width(const Insn& i, const Operand& o) const {
    const int w = o.size;
    if (w != 8 && w != 16 && w != 32) unsupported(i, std::format("operand width {}", w));
    return w;
}

// fs: is the thread information block (on the Xbox, the KPCR's NT_TIB):
// fs:[0] is the head of the thread's exception-registration chain, which
// functions with C++ exception handling link and unlink. It lives in guest
// memory at c.fs_base, so the chain is kept exactly as the original keeps it.
// A device register: an absolute 32-bit access in the register space.
// Anything else there (a different width, or an address computed from
// registers) isn't modelled and fails the lift.
std::optional<uint32_t> FnEmitter::mmio_register(const Insn& i, const Operand& o, int w) {
    const uint32_t d = uint32_t(o.disp);
    const bool absolute = o.base == ZYDIS_REGISTER_NONE && o.index == ZYDIS_REGISTER_NONE && o.seg != ZYDIS_REGISTER_FS;
    constexpr uint32_t kMmioLo = 0xFD000000u, kMmioHi = 0xFF000000u;  // as rt::kMmioLo/kMmioHi in guest.hpp
    if (!absolute || d < kMmioLo || d >= kMmioHi) return std::nullopt;
    if (w != 32 || (d & 3)) unsupported(i, "a device register access that isn't an aligned 32-bit load or store");
    return d;
}

// The bytes of an absolute memory operand in a read-only data section of the
// executable (.rdata: not writable, not code, present in the file), read at
// lift time: the x87 maths' constants (`fmul dword ptr [0x1B7E54]`, about one
// x87 instruction in seven in this game). The lifted code then holds the
// constant itself, which the compiler folds through the precision-control
// helpers, instead of a load and its checks. The kernel thunk table, which
// the loader fills in, is never one.
std::optional<uint64_t> FnEmitter::read_only(const Operand& o, int bytes) const {
    if (o.kind != Operand::Kind::Mem || o.base != ZYDIS_REGISTER_NONE || o.index != ZYDIS_REGISTER_NONE) return std::nullopt;
    if (o.seg != ZYDIS_REGISTER_NONE && o.seg != ZYDIS_REGISTER_DS) return std::nullopt;
    const Xbe& x = dec_.xbe();
    const uint32_t a = uint32_t(o.disp);
    const XbeSection* s = x.section_at(a);
    if (!s || s->code || s->writable() || !s->preload() || uint64_t(a) + uint64_t(bytes) > s->file_end()) return std::nullopt;
    const uint64_t thunks_end = uint64_t(x.kthunk) + 4 * (x.kernel_imports.size() + 1);
    if (x.kthunk && a < thunks_end && uint64_t(a) + uint64_t(bytes) > x.kthunk) return std::nullopt;
    uint64_t v = 0;
    for (int k = 0; k < bytes; ++k) v |= uint64_t(x.u8(a + uint32_t(k))) << (8 * k);
    return v;
}

std::string FnEmitter::addr(const Insn& i, const Operand& o) {
    const bool fs = o.seg == ZYDIS_REGISTER_FS;
    if (!fs && o.seg != ZYDIS_REGISTER_DS && o.seg != ZYDIS_REGISTER_SS && o.seg != ZYDIS_REGISTER_ES &&
        o.seg != ZYDIS_REGISTER_NONE)
        unsupported(i, "segment override (gs:) not supported");
    std::string e = fs ? "c.fs_base" : "";
    if (o.base != ZYDIS_REGISTER_NONE) {
        auto r = gpr(o.base);
        if (!r || r->width != 32) unsupported(i, "base register");
        use(r->gpr);
        if (!e.empty()) e += " + ";
        e += r->name();
    }
    if (o.index != ZYDIS_REGISTER_NONE) {
        auto r = gpr(o.index);
        if (!r || r->width != 32) unsupported(i, "index register");
        use(r->gpr);
        if (!e.empty()) e += " + ";
        e += r->name();
        if (o.scale > 1) e += std::format(" * {}u", o.scale);
    }
    const uint32_t d = uint32_t(o.disp);
    if (d || e.empty()) {
        if (!e.empty()) e += " + ";
        e += std::format("0x{:X}u", d);
    }
    return std::format("uint32_t({})", e);
}

// A register (or registers) plus a displacement from 1 to rt::kDispMax - 1:
// the helpers' `a, d` form, which adds d in 64 bits (guest.hpp: exact, or a
// stop in the guard pages past 4 GB where the x86 would have wrapped).
// Anything else (an absolute address, fs:, a negative displacement) is
// addr()'s 32-bit sum.
std::string FnEmitter::maddr(const Insn& i, const Operand& o) {
    constexpr uint32_t kDispMax = 0x8000u;  // rt::kDispMax
    const uint32_t d = uint32_t(o.disp);
    if (o.seg == ZYDIS_REGISTER_FS || (o.base == ZYDIS_REGISTER_NONE && o.index == ZYDIS_REGISTER_NONE) || d == 0 || d >= kDispMax)
        return addr(i, o);
    Operand r = o;
    r.disp = 0;
    std::string a = addr(i, r);
    if (o.index == ZYDIS_REGISTER_NONE) a = a.substr(9, a.size() - 10);  // uint32_t(eax) -> eax
    return std::format("{}, 0x{:X}u", a, d);
}

std::string FnEmitter::read(const Insn& i, const Operand& o, int w) {
    switch (o.kind) {
        case Operand::Kind::Reg: {
            auto r = gpr(o.reg);
            if (!r) unsupported(i, "register operand");
            use(r->gpr);
            if (r->width == 32) return r->name();
            if (r->width == 16) return std::format("({} & 0xFFFFu)", r->name());
            if (r->high8) return std::format("(({} >> 8) & 0xFFu)", r->name());
            return std::format("({} & 0xFFu)", r->name());
        }
        case Operand::Kind::Mem: {
            if (const auto r = mmio_register(i, o, w)) return std::format("rt::mmio_read32(0x{:X}u, 0x{:X}u)", *r, i.addr);
            const std::string a = maddr(i, o);
            if (w == 8) return std::format("uint32_t(rt::ld8(m, {}, 0x{:X}u))", a, i.addr);
            if (w == 16) return std::format("uint32_t(rt::ld16(m, {}, 0x{:X}u))", a, i.addr);
            if (w == 32) return std::format("rt::ld32(m, {}, 0x{:X}u)", a, i.addr);
            unsupported(i, "memory operand width");
        }
        case Operand::Kind::Imm:
            return std::format("0x{:X}u", uint32_t(o.imm) & mask_of(w));
        default:
            unsupported(i, "operand kind");
    }
}

std::string FnEmitter::write(const Insn& i, const Operand& o, int w, std::string_view v) {
    switch (o.kind) {
        case Operand::Kind::Reg: {
            auto r = gpr(o.reg);
            if (!r) unsupported(i, "destination register");
            mark(r->gpr);
            if (r->width == 32) return std::format("{} = {};", r->name(), v);
            if (r->width == 16) return std::format("rt::set_lo16({}, {});", r->name(), v);
            if (r->high8) return std::format("rt::set_hi8({}, {});", r->name(), v);
            return std::format("rt::set_lo8({}, {});", r->name(), v);
        }
        case Operand::Kind::Mem: {
            if (const auto r = mmio_register(i, o, w)) return std::format("rt::mmio_write32(0x{:X}u, {}, 0x{:X}u);", *r, v, i.addr);
            const std::string a = maddr(i, o);
            if (w == 8) return std::format("rt::st8(m, {}, uint8_t({}), 0x{:X}u);", a, v, i.addr);
            if (w == 16) return std::format("rt::st16(m, {}, uint16_t({}), 0x{:X}u);", a, v, i.addr);
            if (w == 32) return std::format("rt::st32(m, {}, {}, 0x{:X}u);", a, v, i.addr);
            unsupported(i, "memory operand width");
        }
        default:
            unsupported(i, "destination");
    }
}

std::string FnEmitter::xmm_lane0(const Insn& i, const Operand& o) {
    if (o.kind == Operand::Kind::Reg) {
        const int x = xmm_index(o.reg);
        if (x < 0) unsupported(i, "expected an xmm register");
        use_xmm(x);
        return std::format("xmm{}.u[0]", x);
    }
    if (o.kind == Operand::Kind::Mem) return std::format("rt::ld32(m, {}, 0x{:X}u)", maddr(i, o), i.addr);
    unsupported(i, "SSE operand");
}

std::string FnEmitter::xmm128(const Insn& i, const Operand& o, bool aligned) {
    if (o.kind == Operand::Kind::Reg) {
        const int x = xmm_index(o.reg);
        if (x < 0) unsupported(i, "expected an xmm register");
        use_xmm(x);
        return std::format("xmm{}", x);
    }
    if (o.kind == Operand::Kind::Mem)
        return std::format("rt::ld128(m, {}, {}, 0x{:X}u)", addr(i, o), aligned, i.addr);
    unsupported(i, "SSE operand");
}

int FnEmitter::xmm_dst(const Insn& i, const Operand& o) {
    const int x = o.kind == Operand::Kind::Reg ? xmm_index(o.reg) : -1;
    if (x < 0) unsupported(i, "expected an xmm destination");
    mark_xmm(x);
    return x;
}

void FnEmitter::emit_szp(uint8_t need, int w) {
    if (need & ZF) line("zf = r == 0;");
    if (need & SF) line(std::format("sf = (r & 0x{:X}u) != 0;", sign_of(w)));
    if (need & PF) line("pf = rt::parity8(r);");
}

void FnEmitter::emit(const Insn& i, uint8_t live_out, uint8_t check_out) {
    const FlagFx fx = fx_of(i);
    uint8_t need = live_out & fx.kill;
    if (check_out & fx.kill & ~fx.defined)
        fail(i, LiftFailure::Kind::UndefinedFlag,
             i.is_call() ? "a flag is read after this call before being written (the callee's flags aren't modelled)"
                         : "a later instruction reads a flag this one leaves undefined");
    if ((is_shift(i.mnem) && shift_by_cl(i)) || (is_double_shift(i.mnem) && dshift_by_cl(i))) {
        // Count in cl may be 0 (flags unchanged) or > 1 (OF undefined): only CF/ZF/SF/PF are safe to model.
        if (check_out & (OF | AF)) fail(i, LiftFailure::Kind::UndefinedFlag, "OF/AF read after a shift by cl");
        need = live_out & (CF | ZF | SF | PF);
    }
    if ((i.mnem == ZYDIS_MNEMONIC_ROL || i.mnem == ZYDIS_MNEMONIC_ROR || i.mnem == ZYDIS_MNEMONIC_RCL ||
         i.mnem == ZYDIS_MNEMONIC_RCR) && shift_by_cl(i)) {
        if (check_out & OF) fail(i, LiftFailure::Kind::UndefinedFlag, "OF read after a rotate by cl");
        need = live_out & CF;
    }

    const Operand& d = i.op[0];
    const Operand& s = i.op[1];
    const ZydisMnemonic M = i.mnem;

    if (auto c = cond_of(M)) {
        const std::string cx = cfuse_[cur_] >= 0 ? std::format("k_{}", kFused[size_t(cfuse_[cur_])]) : std::string(c->expr);
        if (i.is_cond_branch()) {
            const uint32_t t = *i.rel_target();
            if (idx_.contains(t)) line(std::format("if ({}) {{ {}goto L_{:08X}; }}", cx, tick(i, t), t));
            else line(std::format("if ({}) {{ QILIN_TAIL(); {} }}  // conditional tail call", cx, tail_call(i, t)));
            return;
        }
        if (is_setcc(M)) {
            line(write(i, d, 8, std::format("uint32_t({})", cx)));
            return;
        }
        // cmovcc: the source is read (and can fault) even when the condition is false.
        const int w = width(i, d);
        line(std::format("{{ uint32_t v = {}; if ({}) {{ {} }} }}", read(i, s, w), cx, write(i, d, w, "v")));
        return;
    }

    switch (M) {
        case ZYDIS_MNEMONIC_NOP:
        case ZYDIS_MNEMONIC_SFENCE:  // orders non-temporal stores: nothing to do for one guest thread at a time
        case ZYDIS_MNEMONIC_PREFETCHNTA: case ZYDIS_MNEMONIC_PREFETCHT0: case ZYDIS_MNEMONIC_PREFETCHT1:
        case ZYDIS_MNEMONIC_PREFETCHT2:
            return;
        case ZYDIS_MNEMONIC_INT3:
            line(std::format("rt::trap(0x{:X}u, \"int3\");", i.addr));
            return;
        case ZYDIS_MNEMONIC_MOV: {
            if (d.kind == Operand::Kind::Reg && s.kind == Operand::Kind::Reg && d.reg == s.reg) return;  // mov edi, edi
            const int w = width(i, d);
            line(write(i, d, w, read(i, s, w)));
            return;
        }
        case ZYDIS_MNEMONIC_MOVZX: case ZYDIS_MNEMONIC_MOVSX: {
            const int wd = width(i, d), ws = width(i, s);
            std::string v = read(i, s, ws);
            if (M == ZYDIS_MNEMONIC_MOVSX)
                v = std::format("uint32_t(int32_t(int{}_t({})))", ws, v);
            line(write(i, d, wd, masked(v, wd)));
            return;
        }
        case ZYDIS_MNEMONIC_LEA: {
            Operand effective = s;
            effective.seg = ZYDIS_REGISTER_NONE;  // LEA reads an offset and ignores all segment overrides.
            line(write(i, d, width(i, d), addr(i, effective)));
            return;
        }
        case ZYDIS_MNEMONIC_XCHG: {
            const int w = width(i, d);
            line(std::format("{{ uint32_t a = {}, b = {}; {} {} }}", read(i, d, w), read(i, s, w), write(i, d, w, "b"),
                             write(i, s, w, "a")));
            return;
        }
        case ZYDIS_MNEMONIC_XADD: {
            // xadd d, s: d = d + s and s = the old d, flags as add. (One
            // guest processor runs at a time, so lock adds nothing.)
            const int w = width(i, d);
            const uint32_t sg = sign_of(w);
            line("{");
            line(std::format("uint32_t a = {}, b = {};", read(i, d, w), read(i, s, w)));
            line(std::format("[[maybe_unused]] uint32_t r = {};", masked("a + b", w)));
            if (need & CF) line("cf = r < a;");
            if (need & OF) line(std::format("of = ((a ^ r) & (b ^ r) & 0x{:X}u) != 0;", sg));
            if (need & AF) line("af = ((a ^ b ^ r) & 0x10u) != 0;");
            emit_szp(need, w);
            // A memory destination may use the source register in its address.
            // Store it before changing that register. For identical registers,
            // the sum is the last assignment.
            if (d.kind == Operand::Kind::Mem) line(write(i, d, w, "r"));
            line(write(i, s, w, "a"));
            if (d.kind != Operand::Kind::Mem) line(write(i, d, w, "r"));
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_CMPXCHG: {
            const int w = width(i, d);
            mark(EAX);
            line("{");
            line(std::format("const uint32_t a = {}, b = {}, v = {};", masked("eax", w), read(i, d, w), read(i, s, w)));
            line(std::format("[[maybe_unused]] const uint32_t r = {};", masked("a - b", w)));
            if (need & CF) line("cf = a < b;");
            if (need & OF) line(std::format("of = ((a ^ b) & (a ^ r) & 0x{:X}u) != 0;", sign_of(w)));
            if (need & AF) line("af = ((a ^ b ^ r) & 0x10u) != 0;");
            emit_szp(need, w);
            line(std::format("if (a == b) {{ {} }} else {{", write(i, d, w, "v")));
            // The memory operand has a write cycle even when the compare fails.
            if (d.kind == Operand::Kind::Mem) line(write(i, d, w, "b"));
            if (w == 32) line("eax = b;");
            else line(std::format("rt::set_lo{}(eax, b);", w));
            line("}");
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_ADD: case ZYDIS_MNEMONIC_SUB: case ZYDIS_MNEMONIC_CMP: case ZYDIS_MNEMONIC_ADC:
        case ZYDIS_MNEMONIC_SBB: case ZYDIS_MNEMONIC_AND: case ZYDIS_MNEMONIC_OR: case ZYDIS_MNEMONIC_XOR:
        case ZYDIS_MNEMONIC_TEST: {
            const int w = width(i, d);
            const uint32_t sg = sign_of(w);
            // xor r, r / sub r, r: the result and flags are constant (common idiom).
            const bool same = d.kind == Operand::Kind::Reg && s.kind == Operand::Kind::Reg && d.reg == s.reg &&
                              (M == ZYDIS_MNEMONIC_XOR || M == ZYDIS_MNEMONIC_SUB);
            const char* expr = nullptr;
            switch (M) {
                case ZYDIS_MNEMONIC_ADD: expr = "a + b"; break;
                case ZYDIS_MNEMONIC_SUB: case ZYDIS_MNEMONIC_CMP: expr = "a - b"; break;
                case ZYDIS_MNEMONIC_ADC: expr = "a + b + uint32_t(cf)"; break;
                case ZYDIS_MNEMONIC_SBB: expr = "a - b - uint32_t(cf)"; break;
                case ZYDIS_MNEMONIC_AND: case ZYDIS_MNEMONIC_TEST: expr = "a & b"; break;
                case ZYDIS_MNEMONIC_OR: expr = "a | b"; break;
                default: expr = "a ^ b"; break;
            }
            line("{");
            line(std::format("uint32_t a = {}, b = {};", same ? "0u" : read(i, d, w), same ? "0u" : read(i, s, w)));
            line(std::format("[[maybe_unused]] uint32_t r = {};", masked(expr, w)));
            const bool add = M == ZYDIS_MNEMONIC_ADD || M == ZYDIS_MNEMONIC_ADC;
            const bool sub = M == ZYDIS_MNEMONIC_SUB || M == ZYDIS_MNEMONIC_CMP || M == ZYDIS_MNEMONIC_SBB;
            if (add || sub) {
                if (need & CF) {
                    if (M == ZYDIS_MNEMONIC_ADD) line("cf = r < a;");
                    else if (M == ZYDIS_MNEMONIC_ADC) line("cf = cf ? (r <= a) : (r < a);");
                    else if (M == ZYDIS_MNEMONIC_SBB) line("cf = cf ? (a <= b) : (a < b);");
                    else line("cf = a < b;");
                }
                if (need & OF) {
                    if (add) line(std::format("of = ((a ^ r) & (b ^ r) & 0x{:X}u) != 0;", sg));
                    else line(std::format("of = ((a ^ b) & (a ^ r) & 0x{:X}u) != 0;", sg));
                }
                if (need & AF) line("af = ((a ^ b ^ r) & 0x10u) != 0;");
            } else {
                if (need & CF) line("cf = false;");
                if (need & OF) line("of = false;");
            }
            if (cfuse_[cur_] == kFeq) {  // test ah, 0x44 after lahf (plan_fusion)
                emit_szp(need & uint8_t(~PF), w);
                if (need & PF) line("pf = !k_feq;");
            } else {
                emit_szp(need, w);
            }
            emit_fused(i);
            if (M != ZYDIS_MNEMONIC_CMP && M != ZYDIS_MNEMONIC_TEST) line(write(i, d, w, "r"));
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_BSWAP: {  // flags unchanged
            if (width(i, d) != 32) unsupported(i, "16-bit bswap (undefined)");
            line(write(i, d, 32, std::format("std::byteswap(uint32_t({}))", read(i, d, 32))));
            return;
        }
        case ZYDIS_MNEMONIC_INC: case ZYDIS_MNEMONIC_DEC: case ZYDIS_MNEMONIC_NEG: case ZYDIS_MNEMONIC_NOT: {
            const int w = width(i, d);
            const uint32_t sg = sign_of(w);
            line("{");
            line(std::format("uint32_t a = {};", read(i, d, w)));
            if (M == ZYDIS_MNEMONIC_INC) {
                line(std::format("uint32_t r = {};", masked("a + 1u", w)));
                if (need & OF) line(std::format("of = r == 0x{:X}u;", sg));
                if (need & AF) line("af = (r & 0xFu) == 0;");
            } else if (M == ZYDIS_MNEMONIC_DEC) {
                line(std::format("uint32_t r = {};", masked("a - 1u", w)));
                if (need & OF) line(std::format("of = a == 0x{:X}u;", sg));
                if (need & AF) line("af = (a & 0xFu) == 0;");
            } else if (M == ZYDIS_MNEMONIC_NEG) {
                line(std::format("uint32_t r = {};", masked("0u - a", w)));
                if (need & CF) line("cf = a != 0;");
                if (need & OF) line(std::format("of = a == 0x{:X}u;", sg));
                if (need & AF) line("af = ((a ^ r) & 0x10u) != 0;");
            } else {
                line(std::format("uint32_t r = {};", masked("~a", w)));
            }
            if (M != ZYDIS_MNEMONIC_NOT) emit_szp(need, w);
            line(write(i, d, w, "r"));
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_SHL: case ZYDIS_MNEMONIC_SHR: case ZYDIS_MNEMONIC_SAR: {
            const int w = width(i, d);
            const uint32_t sg = sign_of(w);
            if (!shift_by_cl(i) && shift_imm(i) == 0) return;  // no-op; flags unchanged
            if (shift_by_cl(i)) use(ECX);
            const std::string cnt = shift_by_cl(i) ? "(ecx & 31u)" : std::format("{}u", shift_imm(i));
            line("{");
            line(std::format("const uint32_t n = {};", cnt));
            line("if (n) {");
            line(std::format("uint32_t a = {};", read(i, d, w)));
            if (M == ZYDIS_MNEMONIC_SHL) {
                line(std::format("uint64_t wide = uint64_t(a) << n; uint32_t r = {};", masked("uint32_t(wide)", w)));
                if (need & CF) line(std::format("cf = ((wide >> {}) & 1u) != 0;", w));
                if (need & OF) line(std::format("of = ((r & 0x{:X}u) != 0) != (((wide >> {}) & 1u) != 0);", sg, w));
            } else if (M == ZYDIS_MNEMONIC_SHR) {
                line(std::format("uint32_t r = {};", masked("a >> n", w)));
                if (need & CF) line("cf = ((a >> (n - 1u)) & 1u) != 0;");
                if (need & OF) line(std::format("of = (a & 0x{:X}u) != 0;", sg));
            } else {
                line(std::format("int32_t sa = int32_t(int{}_t(a)); uint32_t r = {};", w, masked("uint32_t(sa >> n)", w)));
                if (need & CF) line("cf = ((sa >> (n - 1u)) & 1) != 0;");
                if (need & OF) line("of = false;");
            }
            emit_szp(need, w);
            line(write(i, d, w, "r"));
            line("}");
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_IMUL: case ZYDIS_MNEMONIC_MUL: {
            const int w = width(i, d);
            if (i.nops == 1) {  // edx:eax = eax * r/m32
                if (w == 8) {  // ax = al * r/m8; CF = OF = the product doesn't fit in al
                    use(EAX);
                    mark(EAX);
                    line("{");
                    if (M == ZYDIS_MNEMONIC_IMUL) {
                        line(std::format("const int32_t p = int32_t(int8_t(eax)) * int32_t(int8_t({}));", read(i, d, 8)));
                        if (need & (CF | OF)) line("cf = of = p != int32_t(int8_t(p));");
                    } else {
                        line(std::format("const uint32_t p = (eax & 0xFFu) * uint32_t(uint8_t({}));", read(i, d, 8)));
                        if (need & (CF | OF)) line("cf = of = (p >> 8) != 0;");
                    }
                    line("eax = (eax & 0xFFFF0000u) | (uint32_t(p) & 0xFFFFu);");
                    line("}");
                    return;
                }
                if (w == 16) {  // dx:ax = ax * r/m16
                    mark(EAX);
                    mark(EDX);
                    line("{");
                    if (M == ZYDIS_MNEMONIC_IMUL) {
                        line(std::format("const int32_t p = int32_t(int16_t(eax)) * int32_t(int16_t({}));", read(i, d, 16)));
                        if (need & (CF | OF)) line("cf = of = p != int32_t(int16_t(p));");
                    } else {
                        line(std::format("const uint32_t p = (eax & 0xFFFFu) * uint32_t(uint16_t({}));", read(i, d, 16)));
                        if (need & (CF | OF)) line("cf = of = (p >> 16) != 0;");
                    }
                    line("rt::set_lo16(eax, uint32_t(p)); rt::set_lo16(edx, uint32_t(p) >> 16);");
                    line("}");
                    return;
                }
                mark(EAX);
                mark(EDX);
                line("{");
                if (M == ZYDIS_MNEMONIC_IMUL) {
                    line(std::format("const int64_t p = int64_t(int32_t(eax)) * int64_t(int32_t({}));", read(i, d, 32)));
                    line("eax = uint32_t(uint64_t(p)); edx = uint32_t(uint64_t(p) >> 32);");
                    if (need & (CF | OF)) line("cf = of = p != int64_t(int32_t(eax));");
                } else {
                    line(std::format("const uint64_t p = uint64_t(eax) * uint64_t({});", read(i, d, 32)));
                    line("eax = uint32_t(p); edx = uint32_t(p >> 32);");
                    if (need & (CF | OF)) line("cf = of = edx != 0;");
                }
                line("}");
                return;
            }
            const Operand& a = i.nops == 3 ? i.op[1] : i.op[0];
            const Operand& b = i.nops == 3 ? i.op[2] : i.op[1];
            if (w == 16) {  // r16 = low 16 bits of the signed product; CF = OF = it doesn't fit in 16 bits
                line("{");
                line(std::format("const int32_t p = int32_t(int16_t({})) * int32_t(int16_t({}));", read(i, a, 16), read(i, b, 16)));
                line("const uint32_t r = uint32_t(p) & 0xFFFFu;");
                if (need & (CF | OF)) line("cf = of = p != int32_t(int16_t(r));");
                line(write(i, d, 16, "r"));
                line("}");
                return;
            }
            if (w != 32) unsupported(i, "8-bit imul");
            line("{");
            line(std::format("const int64_t p = int64_t(int32_t({})) * int64_t(int32_t({}));", read(i, a, 32), read(i, b, 32)));
            line("const uint32_t r = uint32_t(uint64_t(p));");
            if (need & (CF | OF)) line("cf = of = p != int64_t(int32_t(r));");
            line(write(i, d, 32, "r"));
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_DIV: case ZYDIS_MNEMONIC_IDIV: {
            const int w = width(i, d);
            const bool signed_divide = M == ZYDIS_MNEMONIC_IDIV;
            mark(EAX);
            if (w != 8) mark(EDX);
            if (w == 32) {
                line(std::format("rt::{}(eax, edx, {}, 0x{:X}u);", signed_divide ? "idiv32" : "div32", read(i, d, 32), i.addr));
                return;
            }
            line("{");
            line(std::format("const uint32_t dv = {};", read(i, d, w)));
            line(std::format("if (dv == 0) rt::trap(0x{:X}u, \"divide by zero (#DE)\");", i.addr));
            const char* dividend = w == 8 ? "uint16_t(eax)" : "((edx & 0xFFFFu) << 16) | (eax & 0xFFFFu)";
            const char* divisor = signed_divide ? "sd" : "dv";
            if (!signed_divide) {
                line(std::format("const uint64_t n = {}; const uint64_t q = n / dv;", dividend));
                line(std::format("if (q > UINT{}_MAX) rt::trap(0x{:X}u, \"divide overflow (#DE)\");", w, i.addr));
            } else {
                line(std::format("const int64_t n = int{}_t({}); const int64_t sd = int{}_t(dv);", 2 * w, dividend, w));
                line("const int64_t q = n / sd;");
                line(std::format("if (q > INT{0}_MAX || q < INT{0}_MIN) rt::trap(0x{1:X}u, \"divide overflow (#DE)\");", w, i.addr));
            }
            if (w == 8) line(std::format("rt::set_lo16(eax, uint8_t(q) | (uint32_t(uint8_t(n % {})) << 8));", divisor));
            else line(std::format("rt::set_lo16(eax, uint32_t(q)); rt::set_lo16(edx, uint32_t(n % {}));", divisor));
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_CDQ: use(EAX); mark(EDX); line("edx = uint32_t(int32_t(eax) >> 31);"); return;
        case ZYDIS_MNEMONIC_CWD: use(EAX); mark(EDX); line("rt::set_lo16(edx, uint32_t(int32_t(int16_t(eax)) >> 15));"); return;
        case ZYDIS_MNEMONIC_CWDE: mark(EAX); line("eax = uint32_t(int32_t(int16_t(eax)));"); return;
        case ZYDIS_MNEMONIC_CBW: mark(EAX); line("rt::set_lo16(eax, uint32_t(int32_t(int8_t(eax))));"); return;
        case ZYDIS_MNEMONIC_XLAT: {  // al = [ebx + al]
            if (i.address_width != 32) unsupported(i, "xlat with 16-bit addressing");
            if (i.attributes & ZYDIS_ATTRIB_HAS_SEGMENT_GS) unsupported(i, "xlat with gs:");
            use(EAX);
            use(EBX);
            mark(EAX);
            const char* base = i.attributes & ZYDIS_ATTRIB_HAS_SEGMENT_FS ? "c.fs_base + " : "";
            line(std::format("rt::set_lo8(eax, rt::ld8(m, {}ebx + (eax & 0xFFu), 0x{:X}u));", base, i.addr));
            return;
        }
        case ZYDIS_MNEMONIC_LAHF:
            mark(EAX);
            line("rt::set_hi8(eax, (uint32_t(sf) << 7) | (uint32_t(zf) << 6) | (uint32_t(af) << 4) | (uint32_t(pf) << 2) | 2u | uint32_t(cf));");
            return;
        case ZYDIS_MNEMONIC_SAHF:
            use(EAX);
            line("{ const uint32_t h = (eax >> 8) & 0xFFu; sf = h & 0x80u; zf = h & 0x40u; af = h & 0x10u; pf = h & 0x04u; cf = h & 0x01u; }");
            return;
        case ZYDIS_MNEMONIC_STC: line("cf = true;"); return;
        case ZYDIS_MNEMONIC_CLC: line("cf = false;"); return;
        case ZYDIS_MNEMONIC_CMC: line("cf = !cf;"); return;
        case ZYDIS_MNEMONIC_PUSH: {
            const int w = i.operand_width;
            mark(ESP);
            // The value is read before esp moves (push esp pushes the old value).
            line(std::format("{{ const uint32_t v = {0}; esp -= {1}u; rt::st{2}(m, esp, uint{2}_t(v), 0x{3:X}u); }}",
                             read(i, d, w), w / 8, w, i.addr));
            return;
        }
        case ZYDIS_MNEMONIC_POP: {
            const int w = width(i, d);
            mark(ESP);
            // A memory destination is addressed after esp has been incremented.
            line(std::format("{{ const uint32_t v = rt::ld{}(m, esp, 0x{:X}u); esp += {}u; {} }}", w, i.addr, w / 8, write(i, d, w, "v")));
            return;
        }
        case ZYDIS_MNEMONIC_LEAVE:
            mark(ESP);
            mark(EBP);
            line(std::format("esp = ebp; ebp = rt::ld32(m, esp, 0x{:X}u); esp += 4u;", i.addr));
            return;
        case ZYDIS_MNEMONIC_CALL: {
            // The target operand is read before the push (`call [esp+4]` sees the old esp).
            std::string target;
            const auto t = i.rel_target();
            if (!t) {
                if (width(i, d) != 32) unsupported(i, "16-bit indirect call");
                target = read(i, d, 32);
            }
            mark(ESP);
            const uint32_t ret = i.end();
            if (t && inl_ && inl_->contains(*t)) {
                // A small leaf run here (Lifter::set_inline): the registers
                // it references are ours, passed by reference, so the call
                // reads and writes them as an instruction would and nothing
                // of them is stored or loaded; only the x87 state it touches
                // goes through the Context. The return address is pushed and
                // popped in guest memory as ever, and checked here.
                const std::string run = run_inline(i, *t);
                cut_[cur_] = touched_->at(*t) & ~kByRef;
                std::string code = std::format("{{ esp -= 4u; rt::st32(m, esp, 0x{:X}u, 0x{:X}u); {}uint32_t back_ = 0u; {} ",
                                               ret, i.addr, wb(), run);
                if (idx_.contains(ret)) code += std::format("{}rt::check_return(back_, 0x{:X}u, 0x{:X}u); }}", reload(), ret, i.addr);
                else code += std::format("rt::trap(0x{:X}u, \"returned from a call the CFG took as no-return\"); }}", i.addr);
                line(code);
                calls_ = true;
                return;
            }
            // What the callee can't touch stays in our locals over the call
            // (Lifter::set_touched). One that may return past us returns
            // through our frame, our registers unstored: it touches all.
            if (t && touched_ && touched_->contains(*t) && !(conv_ && conv_->returns_past_caller.contains(*t)))
                cut_[cur_] = touched_->at(*t);
            // A callee proven to return with esp moved by a known amount
            // (Lifter::set_stack): esp after it is ours plus that, not read
            // back from the Context.
            if (t && pops_ && !(conv_ && conv_->returns_past_caller.contains(*t)))
                if (const auto it = pops_->find(*t); it != pops_->end()) sp_after_[cur_] = it->second;
            std::string code = "{ ";
            if (!t) code += std::format("const uint32_t t = {}; ", target);
            code += std::format("esp -= 4u; rt::st32(m, esp, 0x{:X}u, 0x{:X}u); {}", ret, i.addr, wb());
            if (t && flags_in(*t)) code += pack_flags(flags_in(*t)) + " ";
            code += t ? std::format("{}(c); ", callee(*t)) : opaque("static DispatchCache dc_; dispatch(c, t, dc_); ");
            if (t && flags_out(*t)) code += unpack_flags(flags_out(*t)) + " ";
            if (t && conv_ && conv_->returns_past_caller.contains(*t) && idx_.contains(ret)) {
                // Returned past us (Conventions::returns_past_caller): our own
                // return address is popped, esp is where our `ret` leaves it.
                code += std::format("if (c.ret_to != 0x{:X}u && c.esp == esp0_ + 4u) {{ return; }} ", ret);
                esp0_ = true;
            }
            if (idx_.contains(ret)) code += std::format("{}rt::check_return(c, 0x{:X}u, 0x{:X}u); }}", reload(), ret, i.addr);
            else code += std::format("rt::trap(0x{:X}u, \"returned from a call the CFG took as no-return\"); }}", i.addr);
            line(code);
            calls_ = true;
            return;
        }
        case ZYDIS_MNEMONIC_RET: {
            const uint32_t n = i.nops >= 1 && d.kind == Operand::Kind::Imm ? uint32_t(d.imm & 0xFFFF) : 0;
            mark(ESP);
            if (const uint8_t o = flags_out(f_.start)) line(pack_flags(o));
            const bool hooked = conv_ && conv_->after_return.contains(f_.start);
            if (inline_mode_) {  // the return address goes back to the caller's check (back_)
                if (hooked) unsupported(i, "a hooked function can't run inline");
                line(std::format("back_ = rt::ld32(m, esp, 0x{:X}u); esp += {}u; {}return;", i.addr, 4 + n, wb()));
                return;
            }
            line(std::format("c.ret_to = rt::ld32(m, esp, 0x{:X}u); esp += {}u; {}{}return;", i.addr, 4 + n, wb(),
                             hooked ? std::format("rt::after_return(c, 0x{:X}u); ", f_.start) : std::string()));
            return;
        }
        case ZYDIS_MNEMONIC_JMP: {
            if (auto t = i.rel_target()) {
                if (idx_.contains(*t)) line(std::format("{}goto L_{:08X};", tick(i, *t), *t));
                else line(std::format("{{ QILIN_TAIL(); {} }}  // tail call", tail_call(i, *t)));
                return;
            }
            if (const auto rj = std::ranges::find(f_.rjmps, i.addr, &RegisterJump::at); rj != f_.rjmps.end()) {
                // A subroutine's return through a register (RegisterJump).
                use(gpr(rj->reg)->gpr);
                if (std::ranges::any_of(rj->targets, [&](uint32_t x) { return x <= i.addr; })) line("QILIN_TICK();");
                line(std::format("switch ({}) {{", gpr(rj->reg)->name()));
                for (const uint32_t x : rj->targets) line(std::format("    case 0x{:X}u: goto L_{:08X};", x, x));
                line(std::format("    default: rt::trap(0x{:X}u, \"a jump through a register to none of its function's labels\");", i.addr));
                line("}");
                return;
            }
            const auto jt = std::ranges::find(f_.jtabs, i.addr, &JumpTable::at);
            if (jt == f_.jtabs.end()) {
                // Indirect tail call (jmp eax, jmp [eax+0x14], jmp [0x304EC4]).
                if (width(i, d) != 32) unsupported(i, "16-bit indirect jump");
                line(std::format("{{ const uint32_t t = {}; QILIN_TAIL(); {}{}return; }}  // indirect tail call",
                                 read(i, d, 32), wb(), opaque("static DispatchCache dc_; dispatch(c, t, dc_); ")));
                return;
            }
            use(gpr(d.index)->gpr);
            if (std::ranges::any_of(jt->targets, [&](uint32_t x) { return x <= i.addr; })) line("QILIN_TICK();");
            line(std::format("switch ({}) {{", gpr(d.index)->name()));
            for (size_t k = 0; k < jt->entries.size(); ++k)
                if (jt->entries[k])
                    line(std::format("    case {}u: goto L_{:08X};", uint32_t(jt->first) + uint32_t(k), jt->entries[k]));
            line(std::format("    default: rt::trap(0x{:X}u, \"jump table index outside the recovered table\");", i.addr));
            line("}");
            return;
        }
        // ---- string ops. DF is tracked statically (df_now_); F2 and F3 both
        // mean rep for stos/movs, F3 is repe and F2 repne for cmps ----
        case ZYDIS_MNEMONIC_STD: case ZYDIS_MNEMONIC_CLD:
            return;  // the direction is resolved per string instruction at lift time
        case ZYDIS_MNEMONIC_STOSB: case ZYDIS_MNEMONIC_STOSW: case ZYDIS_MNEMONIC_STOSD: {
            const int sz = M == ZYDIS_MNEMONIC_STOSB ? 1 : M == ZYDIS_MNEMONIC_STOSW ? 2 : 4;
            const bool back = direction(i) == 1;
            use(EAX);
            mark(EDI);
            if (i.has_rep()) {
                mark(ECX);
                if (back) line(std::format("rt::rep_stos_back(m, edi, ecx, eax, {}u, 0x{:X}u);", sz, i.addr));
                else line(std::format("rt::rep_stos{}(m, edi, ecx, eax, 0x{:X}u);", sz * 8, i.addr));
            } else {
                line(std::format("rt::st{0}(m, edi, uint{0}_t(eax), 0x{1:X}u); edi {2}= {3}u;", sz * 8, i.addr, back ? '-' : '+', sz));
            }
            return;
        }
        case ZYDIS_MNEMONIC_MOVSB: case ZYDIS_MNEMONIC_MOVSW: case ZYDIS_MNEMONIC_MOVSD: {
            if (M == ZYDIS_MNEMONIC_MOVSD && i.nops > 0) unsupported(i, "SSE2 movsd");  // (implausible on a P3 anyway)
            const int sz = M == ZYDIS_MNEMONIC_MOVSB ? 1 : M == ZYDIS_MNEMONIC_MOVSW ? 2 : 4;
            const bool back = direction(i) == 1;
            mark(ESI);
            mark(EDI);
            if (i.has_rep()) {
                mark(ECX);
                line(std::format("rt::rep_movs{}(m, esi, edi, ecx, {}u, 0x{:X}u);", back ? "_back" : "", sz, i.addr));
            } else {
                line(std::format("rt::st{0}(m, edi, rt::ld{0}(m, esi, 0x{1:X}u), 0x{1:X}u); esi {2}= {3}u; edi {2}= {3}u;", sz * 8,
                                 i.addr, back ? '-' : '+', sz));
            }
            return;
        }
        case ZYDIS_MNEMONIC_BSF: case ZYDIS_MNEMONIC_BSR: {
            // Zero source: ZF set, destination unchanged (as the Pentium III and the emulator leave it).
            const int w = width(i, d);
            line(std::format("{{ const uint32_t v_ = {}; if (v_ == 0u) {{ zf = true; }} else {{ zf = false; {} }} }}", read(i, s, w),
                             write(i, d, w, M == ZYDIS_MNEMONIC_BSF ? "uint32_t(std::countr_zero(v_))" : "uint32_t(31 - std::countl_zero(v_))")));
            return;
        }
        case ZYDIS_MNEMONIC_BT: case ZYDIS_MNEMONIC_BTS: case ZYDIS_MNEMONIC_BTR: case ZYDIS_MNEMONIC_BTC: {
            // CF = the bit; BTS/BTR/BTC then set, clear or flip it (OF, SF,
            // AF and PF are left undefined: flag_fx takes Zydis' table; ZF
            // is untouched). A register bit offset into memory addresses a
            // bit string: the offset is signed and its high bits pick the
            // dword (the C runtime's strpbrk and strcspn build a 256-bit
            // table on the stack with `bts [esp], eax`). An immediate offset
            // is taken modulo 32.
            if (width(i, d) != 32) unsupported(i, "16-bit bit test");
            const bool by_reg = s.kind == Operand::Kind::Reg;
            line("{");
            line(std::format("const uint32_t o_ = {};", by_reg ? read(i, s, 32) : std::format("{}u", uint32_t(s.imm) & 31u)));
            if (d.kind == Operand::Kind::Mem) {
                if (mmio_register(i, d, 32)) unsupported(i, "bit test of a hardware register");
                const std::string base = addr(i, d);
                line(std::format("const uint32_t a_ = {};", by_reg ? std::format("uint32_t({} + uint32_t(int32_t(o_) >> 5) * 4u)", base) : base));
                line(std::format("const uint32_t v_ = rt::ld32(m, a_, 0x{:X}u);", i.addr));
            } else {
                line(std::format("const uint32_t v_ = {};", read(i, d, 32)));
            }
            line("const uint32_t b_ = 1u << (o_ & 31u);");
            if (need & CF) line("cf = (v_ & b_) != 0;");
            if (M != ZYDIS_MNEMONIC_BT) {
                const char* r = M == ZYDIS_MNEMONIC_BTS ? "(v_ | b_)" : M == ZYDIS_MNEMONIC_BTR ? "(v_ & ~b_)" : "(v_ ^ b_)";
                if (d.kind == Operand::Kind::Mem) line(std::format("rt::st32(m, a_, {}, 0x{:X}u);", r, i.addr));
                else line(write(i, d, 32, r));
            }
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_JCXZ:
        case ZYDIS_MNEMONIC_JECXZ: {  // flags untouched
            use(ECX);
            const uint32_t t = *i.rel_target();
            const char* counter = M == ZYDIS_MNEMONIC_JCXZ ? "(ecx & 0xFFFFu)" : "ecx";
            if (idx_.contains(t)) line(std::format("if ({} == 0u) {{ {}goto L_{:08X}; }}", counter, tick(i, t), t));
            else line(std::format("if ({} == 0u) {{ QILIN_TAIL(); {} }}  // conditional tail call", counter, tail_call(i, t)));
            return;
        }
        case ZYDIS_MNEMONIC_SHLD: case ZYDIS_MNEMONIC_SHRD: {
            if (width(i, d) != 32) unsupported(i, "16-bit double shift");
            const bool by_cl = dshift_by_cl(i);
            const uint32_t imm = by_cl ? 0 : uint32_t(i.op[2].imm & 31);
            if (!by_cl && imm == 0) return;  // no-op; flags unchanged
            if (by_cl) use(ECX);
            line("{");
            line(std::format("const uint32_t n = {};", by_cl ? std::string("(ecx & 31u)") : std::format("{}u", imm)));
            line("if (n) {");
            line(std::format("const uint32_t a = {}, b = {};", read(i, d, 32), read(i, s, 32)));
            if (M == ZYDIS_MNEMONIC_SHLD) {
                line("const uint32_t r = (a << n) | (b >> (32u - n));");
                if (need & CF) line("cf = ((a >> (32u - n)) & 1u) != 0;");
            } else {
                line("const uint32_t r = (a >> n) | (b << (32u - n));");
                if (need & CF) line("cf = ((a >> (n - 1u)) & 1u) != 0;");
            }
            if (need & OF) line("of = ((r ^ a) & 0x80000000u) != 0;");  // count 1 only (flag_fx)
            emit_szp(need, 32);
            line(write(i, d, 32, "r"));
            line("}");
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_ROL: case ZYDIS_MNEMONIC_ROR: {
            // The count is masked to 5 bits; a count of 0 changes nothing,
            // flags included. CF is the bit rotated last into the end it
            // lands at; OF is defined for counts of 1 (as for RCL/RCR).
            const int w = width(i, d);
            const bool left = M == ZYDIS_MNEMONIC_ROL;
            if (shift_by_cl(i)) use(ECX);
            const std::string n = shift_by_cl(i) ? "(ecx & 31u)" : std::format("{}u", shift_imm(i) & 31);
            line("{");
            line(std::format("const uint32_t n0 = {}; const uint32_t a = {};", n, read(i, d, w)));
            line("if (n0) {");
            line(std::format("const uint32_t n = n0 % {}u;", w));
            const std::string r = left ? std::format("n ? ((a << n) | (a >> ({} - n))) : a", w) : std::format("n ? ((a >> n) | (a << ({} - n))) : a", w);
            line(std::format("const uint32_t r = {};", masked(r, w)));
            if (left) {
                if (need & CF) line("cf = (r & 1u) != 0;");
                if (need & OF) line(std::format("of = (((r >> {}) & 1u) != 0) != ((r & 1u) != 0);", w - 1));
            } else {
                if (need & CF) line(std::format("cf = ((r >> {}) & 1u) != 0;", w - 1));
                if (need & OF) line(std::format("of = (((r >> {}) ^ (r >> {})) & 1u) != 0;", w - 1, w - 2));
            }
            line(write(i, d, w, "r"));
            line("}");
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_RCL: case ZYDIS_MNEMONIC_RCR: {
            const int w = width(i, d), ring_width = w + 1;
            const bool by_cl = shift_by_cl(i), left = M == ZYDIS_MNEMONIC_RCL;
            const uint32_t immediate = shift_imm(i) % uint32_t(ring_width);
            if (!by_cl && !immediate) return;
            if (by_cl) use(ECX);
            const std::string count = by_cl ? std::format("(ecx & 31u) % {}u", ring_width) : std::format("{}u", immediate);
            line("{");
            line(std::format("const uint32_t n = {};", count));
            line("if (n) {");
            line(std::format("const uint64_t bits = (uint64_t(cf) << {}) | uint64_t({});", w, read(i, d, w)));
            const std::string result = left ? std::format("(bits << n) | (bits >> ({}u - n))", ring_width)
                                            : std::format("(bits >> n) | (bits << ({}u - n))", ring_width);
            line(std::format("const uint64_t rotated = {};", result));
            line(std::format("const uint32_t r = {};", masked("uint32_t(rotated)", w)));
            if (need & CF) line(std::format("cf = ((rotated >> {}) & 1u) != 0;", w));
            if (need & OF)
                line(std::format("of = (((rotated >> {}) ^ (r >> {})) & 1u) != 0;", left ? w : w - 2, w - 1));
            line(write(i, d, w, "r"));
            line("}");
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_SCASB: case ZYDIS_MNEMONIC_SCASW: case ZYDIS_MNEMONIC_SCASD: {
            const int sz = M == ZYDIS_MNEMONIC_SCASB ? 1 : M == ZYDIS_MNEMONIC_SCASW ? 2 : 4;
            const int w = sz * 8;
            const char step = direction(i) == 1 ? '-' : '+';
            use(EAX);
            mark(EDI);
            auto flags = [&](uint8_t want) {  // al/ax/eax - [edi]
                line(std::format("[[maybe_unused]] uint32_t r = {};", masked("a - b", w)));
                if (want & CF) line("cf = a < b;");
                if (want & OF) line(std::format("of = ((a ^ b) & (a ^ r) & 0x{:X}u) != 0;", sign_of(w)));
                if (want & AF) line("af = ((a ^ b ^ r) & 0x10u) != 0;");
                emit_szp(want, w);
            };
            const std::string acc = masked("eax", w), load = std::format("uint32_t(rt::ld{}(m, edi, 0x{:X}u))", w, i.addr);
            if (i.has_rep()) {
                mark(ECX);
                line("{");
                line(std::format("const uint32_t a = {}; uint32_t b = 0u; bool ran = false;", acc));
                const bool native = sz == 1 && step == '+' && i.has_repne();
                if (native)
                    line(std::format("ran = ecx != 0; b = rt::rep_scan8(m, edi, ecx, uint8_t(a), 0x{:X}u);", i.addr));
                else
                    line(std::format("while (ecx) {{ b = {}; edi {}= {}u; ecx -= 1u; ran = true; if (a {} b) break; }}", load, step, sz,
                                     i.has_repne() ? "==" : "!="));
                if (live_out & ALLF) {
                    line("if (ran) {");
                    flags(live_out);
                    line("}");
                } else {
                    // The scalar loop uses b to decide when to stop. Only the
                    // native helper's result needs an explicit unused marker.
                    line(native ? "(void)ran; (void)b;" : "(void)ran;");
                }
                line("}");
            } else {
                line("{");
                line(std::format("const uint32_t a = {}, b = {}; edi {}= {}u;", acc, load, step, sz));
                flags(need);
                line("}");
            }
            return;
        }
        case ZYDIS_MNEMONIC_CMPSB: case ZYDIS_MNEMONIC_CMPSW: case ZYDIS_MNEMONIC_CMPSD: {
            if (M == ZYDIS_MNEMONIC_CMPSD && i.nops > 0) unsupported(i, "SSE2 cmpsd");
            const int sz = M == ZYDIS_MNEMONIC_CMPSB ? 1 : M == ZYDIS_MNEMONIC_CMPSW ? 2 : 4;
            const int w = sz * 8;
            const char step = direction(i) == 1 ? '-' : '+';
            mark(ESI);
            mark(EDI);
            // Flags of the last comparison: [esi] - [edi].
            auto flags = [&](uint8_t want) {
                line(std::format("[[maybe_unused]] uint32_t r = {};", masked("a - b", w)));
                if (want & CF) line("cf = a < b;");
                if (want & OF) line(std::format("of = ((a ^ b) & (a ^ r) & 0x{:X}u) != 0;", sign_of(w)));
                if (want & AF) line("af = ((a ^ b ^ r) & 0x10u) != 0;");
                emit_szp(want, w);
            };
            auto load = [&](const char* r) { return std::format("uint32_t(rt::ld{}(m, {}, 0x{:X}u))", w, r, i.addr); };
            if (i.has_rep()) {
                // repe: continue while equal; repne: while not equal. With ecx = 0
                // nothing runs and the flags keep their values.
                mark(ECX);
                line("{");
                line("uint32_t a = 0u, b = 0u; bool ran = false;");
                if (sz == 1 && step == '+' && !i.has_repne())
                    line(std::format("ran = ecx != 0; rt::rep_compare8(m, esi, edi, ecx, a, b, 0x{:X}u);", i.addr));
                else
                    line(std::format("while (ecx) {{ a = {}; b = {}; esi {}= {}u; edi {}= {}u; ecx -= 1u; ran = true; if (a {} b) break; }}",
                                     load("esi"), load("edi"), step, sz, step, sz, i.has_repne() ? "==" : "!="));
                if (live_out & ALLF) {
                    line("if (ran) {");
                    flags(live_out);
                    line("}");
                } else {
                    line("(void)ran;");
                }
                line("}");
            } else {
                line("{");
                line(std::format("const uint32_t a = {}, b = {}; esi {}= {}u; edi {}= {}u;", load("esi"), load("edi"), step, sz,
                                 step, sz));
                flags(need);
                line("}");
            }
            return;
        }
        // ---- scalar SSE ----
        case ZYDIS_MNEMONIC_MOVSS: {
            if (d.kind == Operand::Kind::Mem) {
                line(std::format("rt::st32(m, {}, {}, 0x{:X}u);", maddr(i, d), xmm_lane0(i, s), i.addr));
            } else if (s.kind == Operand::Kind::Mem) {  // load: upper lanes are zeroed
                std::string value = xmm_lane0(i, s);
                // Ghoulies' projection builder reads its far clamp from
                // read-only data. Supply it here for the active camera only.
                if (conv_ && conv_->camera_far_limit && conv_->before_entry.contains(f_.start) &&
                    s.base == ZYDIS_REGISTER_NONE && s.index == ZYDIS_REGISTER_NONE && s.seg == ZYDIS_REGISTER_DS &&
                    uint32_t(s.disp) == conv_->camera_far_limit)
                    value = std::format("rt::camera_far_limit(m, {}, 0x{:X}u)", maddr(i, s), i.addr);
                // The same for the constants the shadows' floor cells are chosen by.
                if (conv_ && conv_->shadow_floor && conv_->shadow_floor == f_.start &&
                    s.base == ZYDIS_REGISTER_NONE && s.index == ZYDIS_REGISTER_NONE && s.seg == ZYDIS_REGISTER_DS &&
                    conv_->shadow_cell_edges.contains(uint32_t(s.disp)))
                    value = std::format("rt::shadow_cell_edge(m, {}, 0x{:X}u)", maddr(i, s), i.addr);
                line(std::format("xmm{} = rt::Xmm{{{{{}, 0u, 0u, 0u}}}};", xmm_dst(i, d), value));
            } else {  // register move: lane 0 only
                line(std::format("xmm{}.u[0] = {};", xmm_dst(i, d), xmm_lane0(i, s)));
            }
            return;
        }
        case ZYDIS_MNEMONIC_EMMS:
            mark_fx(FTAG);
            line("ftag = 0u;");
            return;
        case ZYDIS_MNEMONIC_RDTSC:
            mark(0);
            mark(2);
            line(std::format("{{ const uint64_t t_ = rt::rdtsc(0x{:X}u); eax = uint32_t(t_); edx = uint32_t(t_ >> 32); }}", i.addr));
            return;
        case ZYDIS_MNEMONIC_MOVD: case ZYDIS_MNEMONIC_PADDW: case ZYDIS_MNEMONIC_PADDSW: case ZYDIS_MNEMONIC_PSUBUSW:
        case ZYDIS_MNEMONIC_PMULLW: case ZYDIS_MNEMONIC_PMULHW: case ZYDIS_MNEMONIC_POR: case ZYDIS_MNEMONIC_PXOR:
        case ZYDIS_MNEMONIC_PAND: case ZYDIS_MNEMONIC_PANDN:
        case ZYDIS_MNEMONIC_PSLLW: case ZYDIS_MNEMONIC_PSLLD: case ZYDIS_MNEMONIC_PSLLQ:
        case ZYDIS_MNEMONIC_PSRLW: case ZYDIS_MNEMONIC_PSRLD: case ZYDIS_MNEMONIC_PSRLQ:
        case ZYDIS_MNEMONIC_PSRAW: case ZYDIS_MNEMONIC_PSRAD:
        case ZYDIS_MNEMONIC_PADDD: case ZYDIS_MNEMONIC_PSUBD: case ZYDIS_MNEMONIC_PSUBW: case ZYDIS_MNEMONIC_PSUBSW:
        case ZYDIS_MNEMONIC_PACKSSDW: case ZYDIS_MNEMONIC_PACKSSWB: case ZYDIS_MNEMONIC_PACKUSWB: case ZYDIS_MNEMONIC_PMADDWD:
        case ZYDIS_MNEMONIC_PADDB: case ZYDIS_MNEMONIC_PSUBB:
        case ZYDIS_MNEMONIC_PCMPEQB: case ZYDIS_MNEMONIC_PCMPEQW: case ZYDIS_MNEMONIC_PCMPEQD:
        case ZYDIS_MNEMONIC_PCMPGTB: case ZYDIS_MNEMONIC_PCMPGTW: case ZYDIS_MNEMONIC_PCMPGTD:
        case ZYDIS_MNEMONIC_PAVGB: case ZYDIS_MNEMONIC_PAVGW: case ZYDIS_MNEMONIC_PMINUB: case ZYDIS_MNEMONIC_PMAXUB:
        case ZYDIS_MNEMONIC_PMINSW: case ZYDIS_MNEMONIC_PMAXSW: case ZYDIS_MNEMONIC_PADDUSB: case ZYDIS_MNEMONIC_PSUBUSB:
        case ZYDIS_MNEMONIC_PADDUSW: case ZYDIS_MNEMONIC_PADDSB: case ZYDIS_MNEMONIC_PSUBSB: case ZYDIS_MNEMONIC_PMULHUW:
        case ZYDIS_MNEMONIC_PUNPCKLBW: case ZYDIS_MNEMONIC_PUNPCKHBW: case ZYDIS_MNEMONIC_PUNPCKLDQ: case ZYDIS_MNEMONIC_PUNPCKHDQ: {
            const bool dm = d.kind == Operand::Kind::Reg && mm_index(d.reg) >= 0;
            const bool sm = s.kind == Operand::Kind::Reg && mm_index(s.reg) >= 0;
            if (!dm && !sm) unsupported(i, "this form (not MMX)");
            mark_fx(FTOP);
            mark_fx(FTAG);
            line("ftop = 0u; ftag = 0xFFu;");
            if (M == ZYDIS_MNEMONIC_MOVD) {  // 32 bits to or from the low half; loads zero the high half
                if (dm) line(std::format("c.mm[{}] = uint64_t({});", mm_index(d.reg), read(i, s, 32)));
                else line(write(i, d, 32, std::format("uint32_t(c.mm[{}])", mm_index(s.reg))));
                return;
            }
            if (!dm) unsupported(i, "MMX destination");
            const int r = mm_index(d.reg);
            std::string src;
            if (sm) src = std::format("c.mm[{}]", mm_index(s.reg));
            else if (s.kind == Operand::Kind::Mem && s.size == 32) src = std::format("uint64_t(rt::ld32(m, {}, 0x{:X}u))", maddr(i, s), i.addr);
            else if (s.kind == Operand::Kind::Mem) src = std::format("rt::ld64(m, {}, 0x{:X}u)", maddr(i, s), i.addr);
            else if (s.kind == Operand::Kind::Imm) src = std::format("uint64_t({}u)", uint32_t(s.imm & 0xFF));
            else unsupported(i, "MMX source operand");
            const std::string a = std::format("c.mm[{}]", r);
            std::string e;
            switch (M) {
                case ZYDIS_MNEMONIC_PADDW: e = std::format("rt::mmx::paddw({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PADDSW: e = std::format("rt::mmx::paddsw({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSUBUSW: e = std::format("rt::mmx::psubusw({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PMULLW: e = std::format("rt::mmx::pmullw({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PMULHW: e = std::format("rt::mmx::pmulhw({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_POR: e = std::format("({} | {})", a, src); break;
                case ZYDIS_MNEMONIC_PXOR: e = sm && s.reg == d.reg ? "uint64_t(0)" : std::format("({} ^ {})", a, src); break;
                case ZYDIS_MNEMONIC_PAND: e = std::format("({} & {})", a, src); break;
                case ZYDIS_MNEMONIC_PANDN: e = std::format("(~{} & {})", a, src); break;
                case ZYDIS_MNEMONIC_PSLLW: e = std::format("rt::mmx::shl<uint16_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSLLD: e = std::format("rt::mmx::shl<uint32_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSLLQ: e = std::format("rt::mmx::shl<uint64_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSRLW: e = std::format("rt::mmx::shr<uint16_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSRLD: e = std::format("rt::mmx::shr<uint32_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSRLQ: e = std::format("rt::mmx::shr<uint64_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSRAW: e = std::format("rt::mmx::sar<int16_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PADDD: e = std::format("rt::mmx::add<uint32_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PADDB: e = std::format("rt::mmx::add<uint8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSUBD: e = std::format("rt::mmx::sub<uint32_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSUBW: e = std::format("rt::mmx::sub<uint16_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSUBB: e = std::format("rt::mmx::sub<uint8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSUBSW: e = std::format("rt::mmx::psubsw({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PACKSSDW: e = std::format("rt::mmx::packssdw({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PACKSSWB: e = std::format("rt::mmx::packsswb({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PACKUSWB: e = std::format("rt::mmx::packuswb({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PMADDWD: e = std::format("rt::mmx::pmaddwd({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSRAD: e = std::format("rt::mmx::sar<int32_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PCMPEQB: e = std::format("rt::mmx::cmpeq<uint8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PCMPEQW: e = std::format("rt::mmx::cmpeq<uint16_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PCMPEQD: e = std::format("rt::mmx::cmpeq<uint32_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PCMPGTB: e = std::format("rt::mmx::cmpgt<int8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PCMPGTW: e = std::format("rt::mmx::cmpgt<int16_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PCMPGTD: e = std::format("rt::mmx::cmpgt<int32_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PAVGB: e = std::format("rt::mmx::avg<uint8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PAVGW: e = std::format("rt::mmx::avg<uint16_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PMINUB: e = std::format("rt::mmx::min<uint8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PMAXUB: e = std::format("rt::mmx::max<uint8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PMINSW: e = std::format("rt::mmx::min<int16_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PMAXSW: e = std::format("rt::mmx::max<int16_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PADDUSB: e = std::format("rt::mmx::addsat<uint8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PADDUSW: e = std::format("rt::mmx::addsat<uint16_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PADDSB: e = std::format("rt::mmx::addsat<int8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSUBUSB: e = std::format("rt::mmx::subsat<uint8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PSUBSB: e = std::format("rt::mmx::subsat<int8_t>({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PMULHUW: e = std::format("rt::mmx::pmulhuw({}, {})", a, src); break;
                case ZYDIS_MNEMONIC_PUNPCKLBW: e = std::format("rt::mmx::unpack<uint8_t>({}, {}, false)", a, src); break;
                case ZYDIS_MNEMONIC_PUNPCKHBW: e = std::format("rt::mmx::unpack<uint8_t>({}, {}, true)", a, src); break;
                case ZYDIS_MNEMONIC_PUNPCKLDQ: e = std::format("rt::mmx::unpack<uint32_t>({}, {}, false)", a, src); break;
                case ZYDIS_MNEMONIC_PUNPCKHDQ: e = std::format("rt::mmx::unpack<uint32_t>({}, {}, true)", a, src); break;
                default: unsupported(i, "MMX operation");
            }
            line(std::format("c.mm[{}] = {};", r, e));
            return;
        }
        case ZYDIS_MNEMONIC_MOVNTQ:  // a non-temporal store: as movq to memory, the cache hint aside
        case ZYDIS_MNEMONIC_MOVQ: case ZYDIS_MNEMONIC_PUNPCKLWD: case ZYDIS_MNEMONIC_PUNPCKHWD: {
            const bool dm = d.kind == Operand::Kind::Reg && mm_index(d.reg) >= 0;
            const bool sm = s.kind == Operand::Kind::Reg && mm_index(s.reg) >= 0;
            if (!dm && !sm) unsupported(i, "this form (not MMX)");
            // Any MMX instruction: TOP 0, every x87 register in use.
            mark_fx(FTOP);
            mark_fx(FTAG);
            line("ftop = 0u; ftag = 0xFFu;");
            auto src64 = [&]() -> std::string {
                if (sm) return std::format("c.mm[{}]", mm_index(s.reg));
                if (s.kind == Operand::Kind::Mem && s.size == 32) return std::format("uint64_t(rt::ld32(m, {}, 0x{:X}u))", maddr(i, s), i.addr);
                if (s.kind == Operand::Kind::Mem) return std::format("rt::ld64(m, {}, 0x{:X}u)", maddr(i, s), i.addr);
                unsupported(i, "MMX source operand");
            };
            if (M == ZYDIS_MNEMONIC_MOVQ || M == ZYDIS_MNEMONIC_MOVNTQ) {
                if (dm) line(std::format("c.mm[{}] = {};", mm_index(d.reg), src64()));
                else if (d.kind == Operand::Kind::Mem) line(std::format("rt::st64(m, {}, c.mm[{}], 0x{:X}u);", maddr(i, d), mm_index(s.reg), i.addr));
                else unsupported(i, "movq destination");
                return;
            }
            if (!dm) unsupported(i, "MMX destination");
            // Interleave the 16-bit words of the low (or high) halves: dst, src, dst, src.
            const bool hi = M == ZYDIS_MNEMONIC_PUNPCKHWD;
            line(std::format("{{ const uint64_t a = c.mm[{0}] >> {1}, b = {2} >> {1}; c.mm[{0}] = (a & 0xFFFFu) | ((b & 0xFFFFu) << 16) | "
                             "(((a >> 16) & 0xFFFFu) << 32) | (((b >> 16) & 0xFFFFu) << 48); }}",
                             mm_index(d.reg), hi ? 32 : 0, src64()));
            return;
        }
        case ZYDIS_MNEMONIC_MOVNTPS:  // a non-temporal store: as movaps to memory, the cache hint aside
        case ZYDIS_MNEMONIC_MOVAPS: case ZYDIS_MNEMONIC_MOVUPS: {
            const bool al = M != ZYDIS_MNEMONIC_MOVUPS;
            if (d.kind == Operand::Kind::Mem)
                line(std::format("rt::st128(m, {}, {}, {}, 0x{:X}u);", addr(i, d), xmm128(i, s, al), al, i.addr));
            else
                line(std::format("xmm{} = {};", xmm_dst(i, d), xmm128(i, s, al)));
            return;
        }
        case ZYDIS_MNEMONIC_ADDSS: case ZYDIS_MNEMONIC_SUBSS: case ZYDIS_MNEMONIC_MULSS: case ZYDIS_MNEMONIC_DIVSS: {
            const char* op = M == ZYDIS_MNEMONIC_ADDSS ? "addss" : M == ZYDIS_MNEMONIC_SUBSS ? "subss" : M == ZYDIS_MNEMONIC_MULSS ? "mulss" : "divss";
            const int x = xmm_dst(i, d);
            line(std::format("xmm{0}.u[0] = rt::{1}(xmm{0}.u[0], {2});", x, op, xmm_lane0(i, s)));
            return;
        }
        case ZYDIS_MNEMONIC_MINSS: case ZYDIS_MNEMONIC_MAXSS: {
            const int x = xmm_dst(i, d);
            line(std::format("xmm{0}.u[0] = rt::{1}(xmm{0}.u[0], {2});", x, M == ZYDIS_MNEMONIC_MINSS ? "minss" : "maxss",
                             xmm_lane0(i, s)));
            return;
        }
        case ZYDIS_MNEMONIC_SQRTSS:
            line(std::format("xmm{}.u[0] = rt::sqrtss({});", xmm_dst(i, d), xmm_lane0(i, s)));
            return;
        case ZYDIS_MNEMONIC_XORPS: case ZYDIS_MNEMONIC_ANDPS: case ZYDIS_MNEMONIC_ORPS: case ZYDIS_MNEMONIC_ANDNPS: {
            const int x = xmm_dst(i, d);
            if (M == ZYDIS_MNEMONIC_XORPS && s.is_reg(d.reg)) {
                line(std::format("xmm{} = rt::Xmm{{}};", x));
                return;
            }
            const char* e = M == ZYDIS_MNEMONIC_XORPS ? "a ^ b" : M == ZYDIS_MNEMONIC_ANDPS ? "a & b" : M == ZYDIS_MNEMONIC_ORPS ? "a | b" : "~a & b";
            line(std::format("{{ const rt::Xmm s = {1}; for (int k = 0; k < 4; ++k) {{ const uint32_t a = xmm{0}.u[k], b = s.u[k]; xmm{0}.u[k] = {2}; }} }}",
                             x, xmm128(i, s, true), e));
            return;
        }
        // ---- packed SSE (XGraphics maths): each lane exactly as the scalar op
        case ZYDIS_MNEMONIC_ADDPS: case ZYDIS_MNEMONIC_SUBPS: case ZYDIS_MNEMONIC_MULPS: case ZYDIS_MNEMONIC_DIVPS:
        case ZYDIS_MNEMONIC_MINPS: case ZYDIS_MNEMONIC_MAXPS: {
            const char* op = M == ZYDIS_MNEMONIC_ADDPS ? "addps" : M == ZYDIS_MNEMONIC_SUBPS ? "subps" : M == ZYDIS_MNEMONIC_MULPS ? "mulps"
                           : M == ZYDIS_MNEMONIC_DIVPS ? "divps" : M == ZYDIS_MNEMONIC_MINPS ? "minps" : "maxps";
            const int x = xmm_dst(i, d);
            line(std::format("xmm{0} = rt::{2}(xmm{0}, {1});", x, xmm128(i, s, true), op));
            return;
        }
        case ZYDIS_MNEMONIC_CMPPS: case ZYDIS_MNEMONIC_CMPSS: {
            const int x = xmm_dst(i, d);
            const uint32_t predicate = uint32_t(i.op[2].imm) & 7u;
            if (M == ZYDIS_MNEMONIC_CMPSS)
                line(std::format("xmm{0}.u[0] = rt::cmpss<{1}>(xmm{0}.u[0], {2});", x, predicate, xmm_lane0(i, s)));
            else
                line(std::format("xmm{0} = rt::cmpps<{1}>(xmm{0}, {2});", x, predicate, xmm128(i, s, true)));
            return;
        }
        case ZYDIS_MNEMONIC_MOVMSKPS:
            line(write(i, d, 32, std::format("rt::movmskps({})", xmm128(i, s, false))));
            return;
        case ZYDIS_MNEMONIC_SHUFPS: {
            const int x = xmm_dst(i, d);
            const uint32_t imm = uint32_t(i.op[2].imm & 0xFF);
            line(std::format("xmm{0} = rt::shufps<0x{2:02X}u>(xmm{0}, {1});", x, xmm128(i, s, true), imm));
            return;
        }
        case ZYDIS_MNEMONIC_UNPCKLPS: case ZYDIS_MNEMONIC_UNPCKHPS: {
            const int x = xmm_dst(i, d);
            const int b = M == ZYDIS_MNEMONIC_UNPCKLPS ? 0 : 2;
            line(std::format("{{ const rt::Xmm d_ = xmm{0}, s_ = {1}; xmm{0} = rt::Xmm{{{{d_.u[{2}], s_.u[{2}], d_.u[{3}], s_.u[{3}]}}}}; }}", x,
                             xmm128(i, s, true), b, b + 1));
            return;
        }
        case ZYDIS_MNEMONIC_MOVLPS: case ZYDIS_MNEMONIC_MOVHPS: {  // lanes 0-1 / 2-3 to or from 64 bits of memory
            const int lo = M == ZYDIS_MNEMONIC_MOVLPS ? 0 : 2;
            if (d.kind == Operand::Kind::Mem) {
                const int x = xmm_index(s.reg);
                if (x < 0) unsupported(i, "expected an xmm register");
                use_xmm(x);
                line(std::format("rt::st64(m, {}, uint64_t(xmm{}.u[{}]) | uint64_t(xmm{}.u[{}]) << 32, 0x{:X}u);", maddr(i, d), x, lo, x, lo + 1, i.addr));
            } else {
                if (s.kind != Operand::Kind::Mem) unsupported(i, "register form");
                const int x = xmm_dst(i, d);
                line(std::format("{{ const uint64_t v_ = rt::ld64(m, {}, 0x{:X}u); xmm{}.u[{}] = uint32_t(v_); xmm{}.u[{}] = uint32_t(v_ >> 32); }}",
                                 maddr(i, s), i.addr, x, lo, x, lo + 1));
            }
            return;
        }
        case ZYDIS_MNEMONIC_MOVHLPS: case ZYDIS_MNEMONIC_MOVLHPS: {
            const int x = xmm_dst(i, d), y = xmm_index(s.reg);
            if (y < 0) unsupported(i, "expected an xmm register");
            use_xmm(y);
            if (M == ZYDIS_MNEMONIC_MOVHLPS) line(std::format("{{ const rt::Xmm s_ = xmm{1}; xmm{0}.u[0] = s_.u[2]; xmm{0}.u[1] = s_.u[3]; }}", x, y));
            else line(std::format("{{ const rt::Xmm s_ = xmm{1}; xmm{0}.u[2] = s_.u[0]; xmm{0}.u[3] = s_.u[1]; }}", x, y));
            return;
        }
        case ZYDIS_MNEMONIC_COMISS: case ZYDIS_MNEMONIC_UCOMISS: {
            const int x = xmm_index(d.reg);
            if (x < 0) unsupported(i, "expected an xmm register");
            use_xmm(x);
            line(std::format("{{ const float a = rt::f32(xmm{}.u[0]), b = rt::f32({});", x, xmm_lane0(i, s)));
            line("  [[maybe_unused]] const bool un = a != a || b != b;");
            if (need & ZF) line("  zf = un || a == b;");
            if (need & PF) line("  pf = un;");
            if (need & CF) line("  cf = !(a >= b);");  // unordered too
            if (need & OF) line("  of = false;");
            if (need & SF) line("  sf = false;");
            if (need & AF) line("  af = false;");
            emit_fused(i);
            line("}");
            return;
        }
        case ZYDIS_MNEMONIC_CVTSI2SS:
            line(std::format("xmm{}.u[0] = rt::u32(float(int32_t({})));", xmm_dst(i, d), read(i, s, 32)));
            return;
        case ZYDIS_MNEMONIC_CVTPS2PI: case ZYDIS_MNEMONIC_CVTTPS2PI: {
            // Two floats (xmm lanes 0-1, or 64 bits of memory) to two int32 in an MMX register.
            const int r = d.kind == Operand::Kind::Reg ? mm_index(d.reg) : -1;
            if (r < 0) unsupported(i, "expected an MMX destination");
            mark_fx(FTOP);
            mark_fx(FTAG);
            line("ftop = 0u; ftag = 0xFFu;");
            std::string lo, hi;
            if (s.kind == Operand::Kind::Reg) {
                const int x = xmm_index(s.reg);
                if (x < 0) unsupported(i, "expected an xmm source");
                use_xmm(x);
                lo = std::format("xmm{}.u[0]", x), hi = std::format("xmm{}.u[1]", x);
            } else if (s.kind == Operand::Kind::Mem) {
                lo = std::format("rt::ld32(m, {}, 0x{:X}u)", maddr(i, s), i.addr);
                hi = std::format("rt::ld32(m, {} + 4u, 0x{:X}u)", addr(i, s), i.addr);
            } else {
                unsupported(i, "SSE operand");
            }
            const char* f = M == ZYDIS_MNEMONIC_CVTTPS2PI ? "cvtt_f32_i32" : "cvt_f32_i32";
            line(std::format("c.mm[{}] = uint64_t(rt::{}(rt::f32({}))) | (uint64_t(rt::{}(rt::f32({}))) << 32);", r, f, lo, f, hi));
            return;
        }
        case ZYDIS_MNEMONIC_PSHUFW: {
            // Each 16-bit lane of the destination from the source lane the immediate's 2-bit field names.
            const int r = d.kind == Operand::Kind::Reg ? mm_index(d.reg) : -1;
            if (r < 0) unsupported(i, "expected an MMX destination");
            const Operand& im = i.op[2];
            if (im.kind != Operand::Kind::Imm) unsupported(i, "pshufw without an immediate");
            std::string src;
            if (s.kind == Operand::Kind::Reg && mm_index(s.reg) >= 0) src = std::format("c.mm[{}]", mm_index(s.reg));
            else if (s.kind == Operand::Kind::Mem) src = std::format("rt::ld64(m, {}, 0x{:X}u)", maddr(i, s), i.addr);
            else unsupported(i, "MMX source operand");
            mark_fx(FTOP);
            mark_fx(FTAG);
            line("ftop = 0u; ftag = 0xFFu;");
            const uint32_t sel = uint32_t(im.imm) & 0xFF;
            line(std::format("{{ const uint64_t v_ = {}; c.mm[{}] = ((v_ >> {}) & 0xFFFFu) | (((v_ >> {}) & 0xFFFFu) << 16) | (((v_ >> {}) & 0xFFFFu) << 32) | (((v_ >> {}) & 0xFFFFu) << 48); }}",
                             src, r, 16 * (sel & 3), 16 * (sel >> 2 & 3), 16 * (sel >> 4 & 3), 16 * (sel >> 6 & 3)));
            return;
        }
        case ZYDIS_MNEMONIC_CVTPI2PS: {
            // Two int32 (an MMX register or 64 bits of memory) to floats in xmm lanes 0-1.
            const int x = xmm_dst(i, d);
            std::string src;
            if (s.kind == Operand::Kind::Reg && mm_index(s.reg) >= 0) src = std::format("c.mm[{}]", mm_index(s.reg));
            else if (s.kind == Operand::Kind::Mem) src = std::format("rt::ld64(m, {}, 0x{:X}u)", maddr(i, s), i.addr);
            else unsupported(i, "MMX source operand");
            line(std::format("{{ const uint64_t v_ = {}; xmm{}.u[0] = rt::u32(float(int32_t(uint32_t(v_)))); xmm{}.u[1] = rt::u32(float(int32_t(uint32_t(v_ >> 32)))); }}",
                             src, x, x));
            if (s.kind == Operand::Kind::Reg) {
                mark_fx(FTOP);
                mark_fx(FTAG);
                line("ftop = 0u; ftag = 0xFFu;");
            }
            return;
        }
        case ZYDIS_MNEMONIC_CVTTSS2SI: case ZYDIS_MNEMONIC_CVTSS2SI:
            if (width(i, d) != 32) unsupported(i, "unexpected destination");
            line(write(i, d, 32, std::format("rt::{}(rt::f32({}))", M == ZYDIS_MNEMONIC_CVTTSS2SI ? "cvtt_f32_i32" : "cvt_f32_i32",
                                             xmm_lane0(i, s))));
            return;
        default:
            break;
    }
    if (i.isa_ext == ZYDIS_ISA_EXT_X87 && emit_x87(i, need)) return;
    if (i.isa_ext == ZYDIS_ISA_EXT_X87) fail(i, LiftFailure::Kind::X87, "x87 instruction not supported yet");
    unsupported(i, "instruction not supported yet");
}

// ---------------------------------------------------------------- x87 (slice 3)
// The register stack lives in the Context (c.st, physical order); TOP, the
// tag bits, the control and status words are locals (see kX87). ST(i) is
// c.st[(ftop + i) & 7]. Arithmetic goes through rt::fadd & co, which apply
// precision control exactly (see guest.hpp). Where the stack's depth is known
// at lift time, the registers are locals instead (fstatic_, plan_x87).
int FnEmitter::st_index(const Insn& i, const Operand& o) {
    if (o.kind != Operand::Kind::Reg || o.reg < ZYDIS_REGISTER_ST0 || o.reg > ZYDIS_REGISTER_ST7)
        unsupported(i, "x87 register operand");
    return int(o.reg - ZYDIS_REGISTER_ST0);
}

std::string FnEmitter::st(int k) {
    if (!fstatic_) return std::format("ST({}u)", k);
    const int j = slot(k);
    fused_ |= uint8_t(1u << j);
    fuse_[cur_] |= uint8_t(1u << j);
    return std::format("fr{}", j);
}

std::string FnEmitter::stw(int k) {
    if (!fstatic_) return st(k);
    fdef_[cur_] |= uint8_t(1u << slot(k));
    fwritten_ |= uint8_t(1u << slot(k));
    set_narrow(k, false);
    return st(k);
}

std::string FnEmitter::stdef(int k) {
    if (!fstatic_) return st(k);
    const int j = slot(k);
    fused_ |= uint8_t(1u << j);
    fwritten_ |= uint8_t(1u << j);
    fdef_[cur_] |= uint8_t(1u << j);
    set_narrow(k, false);
    return std::format("fr{}", j);
}

std::string FnEmitter::fsrc(const Insn& i, const Operand& o) {
    if (o.kind == Operand::Kind::Reg) return st(st_index(i, o));
    if (o.kind != Operand::Kind::Mem) unsupported(i, "x87 operand");
    if (o.size == 32 || o.size == 64)
        if (const auto k = read_only(o, o.size / 8))
            return o.size == 32 ? std::format("rt::f32_raw(0x{:08X}u)", *k) : std::format("rt::f64_raw(0x{:016X}ull)", *k);
    const std::string a = maddr(i, o);
    if (o.size == 32) return std::format("rt::f32_raw(rt::ld32(m, {}, 0x{:X}u))", a, i.addr);
    if (o.size == 64) return std::format("rt::f64_raw(rt::ld64(m, {}, 0x{:X}u))", a, i.addr);
    unsupported(i, std::format("{}-bit x87 memory operand", o.size));
}

void FnEmitter::fpush(const std::string& v, bool narrow) {
    if (fstatic_) {
        ++fd_now_;
        const std::string r = stdef(0);
        line(std::format("{{ const double v_ = {}; {} = v_; rtag |= 0x{:X}u; }}", v, r, 1u << slot(0)));
        tag_op();
        set_narrow(0, narrow);
        return;
    }
    mark_fx(FTOP);
    mark_fx(FTAG);
    line(std::format("{{ const double v_ = {}; ftop = (ftop - 1u) & 7u; ftag |= 1u << ftop; ST(0u) = v_; }}", v));
}

void FnEmitter::fpop() {
    if (fstatic_) {
        line(std::format("rtag &= 0x{:X}u;", ~(1u << slot(0)) & 0xFFu));
        --fd_now_;
        tag_op();
        return;
    }
    mark_fx(FTOP);
    mark_fx(FTAG);
    line("ftag &= ~(1u << ftop); ftop = (ftop + 1u) & 7u;");
}

bool FnEmitter::emit_x87(const Insn& i, uint8_t need) {
    const ZydisMnemonic M = i.mnem;
    const Operand& d = i.op[0];
    x87_ = true;
    if (!fstatic_) use_fx(FTOP);
    if (const auto condition = fcmov_cond(M)) {
        const int k = st_index(i, i.op[1]);
        const bool result_narrow = narrow(0) && narrow(k);
        const std::string src = st(k), dst = stw(0);
        line(std::format("if ({}) {} = {};", condition->expr, dst, src));
        set_narrow(0, result_narrow);
        return true;
    }
    auto int_src = [&](const Operand& o) {
        if (o.kind != Operand::Kind::Mem) unsupported(i, "x87 integer operand");
        const std::string a = maddr(i, o);
        if (o.size == 16) return std::format("double(int16_t(rt::ld16(m, {}, 0x{:X}u)))", a, i.addr);
        if (o.size == 32) return std::format("double(int32_t(rt::ld32(m, {}, 0x{:X}u)))", a, i.addr);
        if (o.size == 64) return std::format("double(int64_t(rt::ld64(m, {}, 0x{:X}u)))", a, i.addr);
        unsupported(i, "x87 integer operand width");
    };
    // Arithmetic: dst = dst op src, or src op dst for the reversed forms.
    // The result is narrow (or a NaN) if precision control is at 24 bits
    // (fnar_); the operands known so give the helper its N (rt::kNarrowA/B).
    auto arith = [&](const char* fn, bool reversed, bool integer, bool pop) {
        use_fx(FPCW);
        const Operand* mem = i.nops == 1 ? &d : i.nops == 2 && i.op[1].kind == Operand::Kind::Mem ? &i.op[1] : nullptr;
        const int k = i.nops == 2 ? st_index(i, d) : i.nops == 0 ? 1 : 0;  // the destination ST(k)
        const bool ndst = narrow(k);
        bool nsrc = false;
        // A float from memory, not a constant: the helper converts it (rt::x87_m32).
        if (mem && !integer && mem->size == 32 && !read_only(*mem, 4)) {
            const std::string a = maddr(i, *mem);
            const std::string dst = stw(k);
            const std::string name = std::format("{}{}_m32", fn, reversed ? "r" : "");
            line(std::format("{0} = rt::{1}{2}(fpcw, {0}, rt::ld32(m, {3}, 0x{4:X}u));", dst, name, ndst ? "<1u>" : "", a, i.addr));
            set_narrow(k, true);
            if (pop) fpop();
            return;
        }
        std::string dst, src;
        if (i.nops == 0) {
            nsrc = narrow(0);
            dst = stw(1);  // faddp with no operands: st1 op= st0, pop
            src = st(0);
        } else if (i.nops == 1) {
            // A float constant is narrow24 or a NaN, and so is a 16-bit integer.
            nsrc = integer ? d.size == 16 : d.size == 32;
            src = integer ? int_src(d) : fsrc(i, d);
            dst = stw(0);
        } else {
            nsrc = i.op[1].kind == Operand::Kind::Reg ? narrow(st_index(i, i.op[1])) : i.op[1].size == 32;
            dst = stw(k);
            src = fsrc(i, i.op[1]);
        }
        const unsigned n = (reversed ? (nsrc ? 1u : 0u) | (ndst ? 2u : 0u) : (ndst ? 1u : 0u) | (nsrc ? 2u : 0u));
        const std::string t = n ? std::format("<{}u>", n) : std::string();
        line(reversed ? std::format("{0} = rt::{1}{3}(fpcw, {2}, {0});", dst, fn, src, t)
                      : std::format("{0} = rt::{1}{3}(fpcw, {0}, {2});", dst, fn, src, t));
        set_narrow(k, true);
        if (pop) fpop();
    };
    // ST(0) = f(ST(0)), and the like: {0} in the pattern is ST(0).
    auto unary = [&](std::string_view pattern) {
        const std::string r = stw(0);
        line(std::vformat(pattern, std::make_format_args(r)));
    };
    switch (M) {
        case ZYDIS_MNEMONIC_FADD: arith("fadd", false, false, false); return true;
        case ZYDIS_MNEMONIC_FADDP: arith("fadd", false, false, true); return true;
        case ZYDIS_MNEMONIC_FIADD: arith("fadd", false, true, false); return true;
        case ZYDIS_MNEMONIC_FSUB: arith("fsub", false, false, false); return true;
        case ZYDIS_MNEMONIC_FSUBP: arith("fsub", false, false, true); return true;
        case ZYDIS_MNEMONIC_FISUB: arith("fsub", false, true, false); return true;
        case ZYDIS_MNEMONIC_FSUBR: arith("fsub", true, false, false); return true;
        case ZYDIS_MNEMONIC_FSUBRP: arith("fsub", true, false, true); return true;
        case ZYDIS_MNEMONIC_FISUBR: arith("fsub", true, true, false); return true;
        case ZYDIS_MNEMONIC_FMUL: arith("fmul", false, false, false); return true;
        case ZYDIS_MNEMONIC_FMULP: arith("fmul", false, false, true); return true;
        case ZYDIS_MNEMONIC_FIMUL: arith("fmul", false, true, false); return true;
        case ZYDIS_MNEMONIC_FDIV: arith("fdiv", false, false, false); return true;
        case ZYDIS_MNEMONIC_FDIVP: arith("fdiv", false, false, true); return true;
        case ZYDIS_MNEMONIC_FIDIV: arith("fdiv", false, true, false); return true;
        case ZYDIS_MNEMONIC_FDIVR: arith("fdiv", true, false, false); return true;
        case ZYDIS_MNEMONIC_FDIVRP: arith("fdiv", true, false, true); return true;
        case ZYDIS_MNEMONIC_FIDIVR: arith("fdiv", true, true, false); return true;

        case ZYDIS_MNEMONIC_FLD:
            if (d.kind == Operand::Kind::Reg) {
                const bool n = narrow(st_index(i, d));
                fpush(fsrc(i, d), n);
            } else if (const auto k = d.size == 32 || d.size == 64 ? read_only(d, d.size / 8) : std::nullopt)
                fpush(d.size == 32 ? std::format("rt::fld32(0x{:08X}u)", *k) : std::format("rt::fld64(0x{:016X}ull)", *k), d.size == 32);
            else if (d.size == 32) fpush(std::format("rt::fld32(rt::ld32(m, {}, 0x{:X}u))", maddr(i, d), i.addr), true);
            else if (d.size == 64) fpush(std::format("rt::fld64(rt::ld64(m, {}, 0x{:X}u))", maddr(i, d), i.addr));
            else if (d.size == 80) {
                const std::string a = addr(i, d);
                fpush(std::format("rt::fld80(rt::ld64(m, {0}, 0x{1:X}u), rt::ld16(m, {0} + 8u, 0x{1:X}u))", a, i.addr));
            } else unsupported(i, "x87 load size");
            return true;
        case ZYDIS_MNEMONIC_FILD: fpush(int_src(d), d.size == 16); return true;
        case ZYDIS_MNEMONIC_FLDZ: fpush("0.0", true); return true;
        case ZYDIS_MNEMONIC_FLD1: fpush("1.0", true); return true;
        // The x87's constants are 64-bit; these are their nearest doubles.
        case ZYDIS_MNEMONIC_FLDPI: fpush("rt::dfrom(0x400921FB54442D18ull)"); return true;
        case ZYDIS_MNEMONIC_FLDLG2: fpush("rt::dfrom(0x3FD34413509F79FFull)"); return true;
        case ZYDIS_MNEMONIC_FLDLN2: fpush("rt::dfrom(0x3FE62E42FEFA39EFull)"); return true;
        case ZYDIS_MNEMONIC_FLDL2E: fpush("rt::dfrom(0x3FF71547652B82FEull)"); return true;
        case ZYDIS_MNEMONIC_FLDL2T: fpush("rt::dfrom(0x400A934F0979A371ull)"); return true;

        case ZYDIS_MNEMONIC_FST: case ZYDIS_MNEMONIC_FSTP: {
            const bool pop = M == ZYDIS_MNEMONIC_FSTP;
            if (d.kind == Operand::Kind::Reg) {
                const int k = st_index(i, d);
                if (k != 0) {  // the destination holds a value now, even if it was empty
                    if (fstatic_) {
                        const bool n = narrow(0);
                        const std::string dst = stdef(k), src = st(0);
                        line(std::format("{} = {}; rtag |= 0x{:X}u;", dst, src, 1u << slot(k)));
                        set_narrow(k, n);
                        tag_op();
                    } else {
                        mark_fx(FTAG);
                        line(std::format("ST({0}u) = ST(0u); ftag |= 1u << ((ftop + {0}u) & 7u);", k));
                    }
                }
            } else if (d.size == 32) {
                use_fx(FPCW);
                line(std::format("rt::st32(m, {}, rt::fst32(fpcw, {}), 0x{:X}u);", maddr(i, d), st(0), i.addr));
            } else if (d.size == 64) {
                line(std::format("rt::st64(m, {}, rt::dbits({}), 0x{:X}u);", maddr(i, d), st(0), i.addr));
            } else if (d.size == 80 && pop) {  // fstp m80 (there is no fst m80): exact, every double is an extended real
                line(std::format("rt::st80(m, {}, {}, 0x{:X}u);", addr(i, d), st(0), i.addr));
            } else {
                unsupported(i, "x87 store size");
            }
            if (pop) fpop();
            return true;
        }
        case ZYDIS_MNEMONIC_FIST: case ZYDIS_MNEMONIC_FISTP:
            if (d.kind != Operand::Kind::Mem || (d.size != 16 && d.size != 32 && !(d.size == 64 && M == ZYDIS_MNEMONIC_FISTP)))
                unsupported(i, "integer store width");
            use_fx(FPCW);
            line(std::format("rt::st{0}(m, {1}, rt::fist{0}(fpcw, {2}), 0x{3:X}u);", d.size, maddr(i, d), st(0), i.addr));
            if (M == ZYDIS_MNEMONIC_FISTP) fpop();
            return true;

        case ZYDIS_MNEMONIC_FXCH: {
            const int k = i.nops == 0 ? 1 : st_index(i, i.nops == 2 ? i.op[1] : d);
            const bool n0 = narrow(0), nk = narrow(k);
            const std::string a = stw(0), b = stw(k);
            line(std::format("{{ const double t_ = {0}; {0} = {1}; {1} = t_; }}", a, b));
            set_narrow(0, nk);
            set_narrow(k, n0);
            return true;
        }
        case ZYDIS_MNEMONIC_FCHS: case ZYDIS_MNEMONIC_FABS: {  // the sign only: as narrow as it was
            const bool n = narrow(0);
            unary(M == ZYDIS_MNEMONIC_FCHS ? "{0} = rt::dfrom(rt::dbits({0}) ^ 0x8000000000000000ull);"
                                           : "{0} = rt::dfrom(rt::dbits({0}) & 0x7FFFFFFFFFFFFFFFull);");
            set_narrow(0, n);
            return true;
        }
        case ZYDIS_MNEMONIC_FSQRT: {
            use_fx(FPCW);
            const bool n = narrow(0);
            unary(n ? "{0} = rt::fsqrt<1u>(fpcw, {0});" : "{0} = rt::fsqrt(fpcw, {0});");
            set_narrow(0, true);
            return true;
        }
        case ZYDIS_MNEMONIC_FSIN: case ZYDIS_MNEMONIC_FCOS:
            // Out of range is finite |x| >= 2^63 only (rt::x87_trig_in_range): a NaN or an infinity gives a NaN, C2 clear.
            mark_fx(FPSW);
            unary(M == ZYDIS_MNEMONIC_FSIN
                      ? "if (rt::x87_trig_in_range({0})) {{ {0} = rt::fsin({0}); fpsw &= ~0x600u; }} else {{ fpsw = (fpsw & ~0x200u) | 0x400u; }}"
                      : "if (rt::x87_trig_in_range({0})) {{ {0} = rt::fcos({0}); fpsw &= ~0x600u; }} else {{ fpsw = (fpsw & ~0x200u) | 0x400u; }}");
            return true;
        case ZYDIS_MNEMONIC_FSINCOS: case ZYDIS_MNEMONIC_FPTAN:
            // In range they push, out of range they leave the stack as it is:
            // the depth is known only at run time.
            if (fstatic_) throw X87Dynamic{};
            mark_fx(FPSW);
            // A NaN or an infinity is in range: an invalid operation, whose
            // NaN results push like any others (only finite |x| >= 2^63 sets C2).
            line("if (rt::x87_trig_in_range(ST(0u))) {");
            if (M == ZYDIS_MNEMONIC_FSINCOS) {  // ST0 = sin, then push cos
                line("double c_ = 0.0; ST(0u) = rt::fsincos(ST(0u), c_); fpsw &= ~0x600u;");
                fpush("c_");
            } else {
                line("ST(0u) = rt::ftan(ST(0u)); fpsw &= ~0x600u;");
                fpush("1.0");
            }
            line("} else { fpsw = (fpsw & ~0x200u) | 0x400u; }");
            return true;
        case ZYDIS_MNEMONIC_FPREM: {  // st0 = st0 rem st1, the quotient truncated; C0 C3 C1 = its low bits, C2 clear (done)
            mark_fx(FPSW);
            const std::string a = stw(0), b = st(1);
            line(std::format("{0} = rt::fprem({0}, {1}, fpsw);", a, b));
            return true;
        }
        case ZYDIS_MNEMONIC_FPATAN: case ZYDIS_MNEMONIC_FYL2X: {
            const std::string a = stw(1), b = st(0);
            line(std::format("{0} = rt::{2}({0}, {1});", a, b, M == ZYDIS_MNEMONIC_FPATAN ? "fpatan" : "fyl2x"));
            fpop();
            return true;
        }

        case ZYDIS_MNEMONIC_FCOMI: case ZYDIS_MNEMONIC_FCOMIP: case ZYDIS_MNEMONIC_FUCOMI: case ZYDIS_MNEMONIC_FUCOMIP: {
            const int k = st_index(i, i.nops == 2 ? i.op[1] : d);
            const std::string a = st(0), b = st(k);
            line(std::format("{{ const double a_ = {}, b_ = {}; [[maybe_unused]] const bool un_ = a_ != a_ || b_ != b_;", a, b));
            if (need & ZF) line("zf = un_ || a_ == b_;");
            if (need & PF) line("pf = un_;");
            if (need & CF) line("cf = !(a_ >= b_);");  // unordered too
            if (need & OF) line("of = false;");
            if (need & SF) line("sf = false;");
            if (need & AF) line("af = false;");
            emit_fused(i);
            line("}");
            if (M == ZYDIS_MNEMONIC_FCOMIP || M == ZYDIS_MNEMONIC_FUCOMIP) fpop();
            return true;
        }
        case ZYDIS_MNEMONIC_FCOM: case ZYDIS_MNEMONIC_FCOMP: case ZYDIS_MNEMONIC_FCOMPP:
        case ZYDIS_MNEMONIC_FUCOM: case ZYDIS_MNEMONIC_FUCOMP: case ZYDIS_MNEMONIC_FUCOMPP: case ZYDIS_MNEMONIC_FTST:
        case ZYDIS_MNEMONIC_FICOM: case ZYDIS_MNEMONIC_FICOMP: {
            mark_fx(FPSW);
            std::string src;
            if (M == ZYDIS_MNEMONIC_FTST) src = "0.0";
            else if (M == ZYDIS_MNEMONIC_FICOM || M == ZYDIS_MNEMONIC_FICOMP) src = int_src(d);
            else if (i.nops == 1 && d.kind == Operand::Kind::Mem && d.size == 32 && !read_only(d, 4))
                src = std::format("rt::f32_cmp(rt::ld32(m, {}, 0x{:X}u))", maddr(i, d), i.addr);  // compared only: any NaN will do
            else if (i.nops == 1) src = fsrc(i, d);
            else if (i.nops == 2) src = fsrc(i, i.op[1]);
            else src = st(1);
            line(std::format("fpsw = rt::fcom_codes(fpsw, {}, {});", st(0), src));
            const int pops = (M == ZYDIS_MNEMONIC_FCOMP || M == ZYDIS_MNEMONIC_FUCOMP || M == ZYDIS_MNEMONIC_FICOMP) ? 1
                             : (M == ZYDIS_MNEMONIC_FCOMPP || M == ZYDIS_MNEMONIC_FUCOMPP) ? 2 : 0;
            for (int k = 0; k < pops; ++k) fpop();
            return true;
        }
        case ZYDIS_MNEMONIC_FNSTSW: {
            use_fx(FPSW);
            const std::string top = fstatic_ ? std::format("((fb - {}u) & 7u)", unsigned(fd_now_) & 7u) : std::string("ftop");
            const std::string sw = std::format("((fpsw & ~0x3800u) | ({} << 11)) & 0xFFFFu", top);
            if (d.kind == Operand::Kind::Reg) {
                if (d.reg != ZYDIS_REGISTER_AX) unsupported(i, "fnstsw to a register other than ax");
                mark(EAX);
                line(std::format("eax = (eax & 0xFFFF0000u) | ({});", sw));
            } else {
                line(std::format("rt::st16(m, {}, uint16_t({}), 0x{:X}u);", maddr(i, d), sw, i.addr));
            }
            return true;
        }
        case ZYDIS_MNEMONIC_FNSAVE: case ZYDIS_MNEMONIC_FRSTOR:
        case ZYDIS_MNEMONIC_FNSTENV: case ZYDIS_MNEMONIC_FLDENV: {
            const char* helper = M == ZYDIS_MNEMONIC_FNSAVE ? "fnsave" : M == ZYDIS_MNEMONIC_FRSTOR ? "frstor"
                                 : M == ZYDIS_MNEMONIC_FNSTENV ? "fnstenv" : "fldenv";
            for (int k : {FTOP, FTAG, FPCW, FPSW}) mark_fx(k);
            x87_ = true;
            line(std::format("rt::{}{}(m, {}, {}ftop, ftag, fpcw, fpsw, 0x{:X}u);", helper,
                             i.operand_width == 16 ? "<true>" : "", addr(i, d),
                             M == ZYDIS_MNEMONIC_FLDENV ? "" : "c.st, ", i.addr));
            return true;
        }
        case ZYDIS_MNEMONIC_FNINIT:
            for (int k : {FTOP, FTAG, FPCW, FPSW}) mark_fx(k);
            line("rt::fninit(ftop, ftag, fpcw, fpsw);");
            return true;
        case ZYDIS_MNEMONIC_FNSTCW:
            use_fx(FPCW);
            line(std::format("rt::st16(m, {}, uint16_t(fpcw), 0x{:X}u);", maddr(i, d), i.addr));
            return true;
        case ZYDIS_MNEMONIC_FLDCW:
            mark_fx(FPCW);
            line(std::format("fpcw = uint32_t(rt::ld16(m, {}, 0x{:X}u));", maddr(i, d), i.addr));
            return true;
        case ZYDIS_MNEMONIC_FWAIT: case ZYDIS_MNEMONIC_FNOP:
            return true;
        case ZYDIS_MNEMONIC_FFREE:
            if (fstatic_) {
                line(std::format("rtag &= 0x{:X}u;", ~(1u << slot(st_index(i, d))) & 0xFFu));
                tag_op();
                return true;
            }
            mark_fx(FTAG);
            line(std::format("ftag &= ~(1u << ((ftop + {}u) & 7u));", st_index(i, d)));
            return true;
        case ZYDIS_MNEMONIC_FRNDINT:
            use_fx(FPCW);
            unary("{0} = rt::frndint(fpcw, {0});");
            return true;
        case ZYDIS_MNEMONIC_F2XM1:
            unary("{0} = rt::f2xm1({0});");
            return true;
        case ZYDIS_MNEMONIC_FSCALE: {
            const std::string a = stw(0), b = st(1);
            line(std::format("{0} = rt::fscale({0}, {1});", a, b));
            return true;
        }
        case ZYDIS_MNEMONIC_FXAM:
            mark_fx(FPSW);
            if (fstatic_) {
                line(std::format("fpsw = rt::fxam_codes(fpsw, ((rtag >> {}u) & 1u) == 0, {});", slot(0), st(0)));
                return true;
            }
            use_fx(FTAG);
            line("fpsw = rt::fxam_codes(fpsw, ((ftag >> (ftop & 7u)) & 1u) == 0, ST(0u));");
            return true;
        case ZYDIS_MNEMONIC_FNCLEX:  // clears the exception flags, keeps the condition codes
            mark_fx(FPSW);
            line("fpsw &= 0x4700u;");
            return true;
        case ZYDIS_MNEMONIC_FINCSTP: mark_fx(FTOP); line("ftop = (ftop + 1u) & 7u;"); return true;
        case ZYDIS_MNEMONIC_FDECSTP: mark_fx(FTOP); line("ftop = (ftop - 1u) & 7u;"); return true;
        default:
            return false;
    }
}

// The x87 stack's change in depth across an instruction (pushes less pops),
// for plan_x87; nullopt: known only at run time.
std::optional<int> x87_depth_change(const Insn& i) {
    switch (i.mnem) {
        case ZYDIS_MNEMONIC_FLD: case ZYDIS_MNEMONIC_FILD: case ZYDIS_MNEMONIC_FLDZ: case ZYDIS_MNEMONIC_FLD1:
        case ZYDIS_MNEMONIC_FLDPI: case ZYDIS_MNEMONIC_FLDLG2: case ZYDIS_MNEMONIC_FLDLN2: case ZYDIS_MNEMONIC_FLDL2E:
        case ZYDIS_MNEMONIC_FLDL2T:
            return 1;
        case ZYDIS_MNEMONIC_FADDP: case ZYDIS_MNEMONIC_FSUBP: case ZYDIS_MNEMONIC_FSUBRP: case ZYDIS_MNEMONIC_FMULP:
        case ZYDIS_MNEMONIC_FDIVP: case ZYDIS_MNEMONIC_FDIVRP: case ZYDIS_MNEMONIC_FSTP: case ZYDIS_MNEMONIC_FISTP:
        case ZYDIS_MNEMONIC_FCOMP: case ZYDIS_MNEMONIC_FUCOMP: case ZYDIS_MNEMONIC_FCOMIP: case ZYDIS_MNEMONIC_FUCOMIP:
        case ZYDIS_MNEMONIC_FICOMP: case ZYDIS_MNEMONIC_FPATAN: case ZYDIS_MNEMONIC_FYL2X:
            return -1;
        case ZYDIS_MNEMONIC_FCOMPP: case ZYDIS_MNEMONIC_FUCOMPP:
            return -2;
        case ZYDIS_MNEMONIC_FSINCOS: case ZYDIS_MNEMONIC_FPTAN: case ZYDIS_MNEMONIC_FNSAVE: case ZYDIS_MNEMONIC_FRSTOR:
        case ZYDIS_MNEMONIC_FNSTENV: case ZYDIS_MNEMONIC_FLDENV: case ZYDIS_MNEMONIC_FNINIT:
        case ZYDIS_MNEMONIC_FINCSTP: case ZYDIS_MNEMONIC_FDECSTP:
            return std::nullopt;
        default:
            return 0;  // anything else that moves TOP (an MMX instruction) is caught as it is emitted (use_fx)
    }
}

// Each instruction's x87 depth relative to its base, by a forward pass. The
// base is entry, or the last call before the instruction: a call is a new
// base, whose value is whatever the code after it needs, so where a call's
// path and another meet, the call's base is tied to the other's (a weighted
// union-find: each base's value relative to its root). Where paths meet at
// different depths relative to the same root, the edge that brings another
// depth than the planned one turns the locals to that (fturn_): a loop that
// pushes four values and empties them with ffree goes round with TOP four
// lower, as D3DX's matrix product does. An instruction whose effect is known
// only at run time leaves the stack in the Context.
void FnEmitter::plan_x87(const std::vector<std::vector<size_t>>& succ, const std::vector<bool>& falls) {
    const size_t n = ins_.size();
    bool any = false;
    for (const Insn* i : ins_) {
        if (i->isa_ext != ZYDIS_ISA_EXT_X87) continue;
        if (!x87_depth_change(*i)) return;
        any = true;
    }
    if (!any) return;
    std::vector<int> parent, weight;  // base b: value(b) = value(parent[b]) + weight[b]
    auto find = [&](int b) {
        int w = 0;
        while (parent[size_t(b)] != b) {
            w += weight[size_t(b)];
            b = parent[size_t(b)];
        }
        return std::pair{b, w};  // value(b) = value(root) + w
    };
    auto new_base = [&] {
        parent.push_back(int(parent.size()));
        weight.push_back(0);
        return int(parent.size()) - 1;
    };
    constexpr int kUnset = INT_MIN;
    std::vector<int> base(n, kUnset), off(n, 0);  // depth at k = value(base[k]) + off[k]
    std::vector<size_t> work;
    auto reach = [&](size_t t, int b, int o) {
        if (base[t] == kUnset) {
            base[t] = b;
            off[t] = o;
            work.push_back(t);
            return;
        }
        const auto [r1, w1] = find(b);
        const auto [r2, w2] = find(base[t]);
        if (r1 == r2) return;  // the planned depth, or an edge that turns
        parent[size_t(r1)] = r2;  // value(r1) + w1 + o == value(r2) + w2 + off[t]
        weight[size_t(r1)] = w2 + off[t] - w1 - o;
    };
    const size_t entry = idx_.at(f_.start);
    reach(entry, new_base(), 0);
    for (size_t seed = 0;;) {
        while (!work.empty()) {
            const size_t k = work.back();
            work.pop_back();
            const Insn& i = *ins_[k];
            const int o = off[k] + (i.isa_ext == ZYDIS_ISA_EXT_X87 ? *x87_depth_change(i) : 0);
            for (const size_t t : succ[k]) {
                const bool after_call = i.is_call() && falls[k] && t == k + 1 && !x87_passes(i);
                after_call ? reach(t, new_base(), 0) : reach(t, base[k], o);
            }
        }
        while (seed < n && base[seed] != kUnset) ++seed;
        if (seed == n) break;
        reach(seed, new_base(), 0);  // code only unreached code reaches: a base of its own
    }
    // Entry's root has the value that puts entry at depth 0; any other root is free: 0.
    const auto [er, ew] = find(base[entry]);
    fd_.assign(n, 0);
    for (size_t k = 0; k < n; ++k) {
        const auto [r, w] = find(base[k]);
        fd_[k] = w + off[k] - (r == er ? ew : 0);
    }
    fturn_.assign(n, false);
    for (size_t k = 0; k < n; ++k) {
        const Insn& i = *ins_[k];
        const int after = fd_[k] + (i.isa_ext == ZYDIS_ISA_EXT_X87 ? *x87_depth_change(i) : 0);
        for (const size_t t : succ[k])
            if (!(i.is_call() && falls[k] && t == k + 1 && !x87_passes(i)) && fd_[t] != after) fturn_[k] = true;
    }
    fstatic_ = true;
    fuse_.assign(n, 0);
    fdef_.assign(n, 0);
    ftw_.assign(n, false);
    wbd_.assign(n, 0);
}

// Which locals each store (\x01k\x02) and load (\x04k\x02, \x03k\x02) takes,
// once every instruction is emitted: for the general, xmm and x87 control
// registers (ruse_, rdef_) and for the x87 stack's locals (fuse_, fdef_).
// Dirty, forward: written since the last call on some path; stored at a call
// or an exit (with whatever that instruction itself writes before it: the
// return address' push, a ret's pop). Live, backward: read (or stored)
// before being written; loaded at entry and after a call. A call's edge to
// its return ends both: everything dirty is stored before and whatever is
// read next is loaded after, so the Context is the guest's state at every
// call, return and tail call, and only there.
void FnEmitter::sync(const std::vector<std::vector<size_t>>& succ, const std::vector<bool>& falls) {
    const size_t n = ins_.size();
    auto call_edge = [&](size_t k, size_t t) { return ins_[k]->is_call() && falls[k] && t == k + 1; };
    struct Flow {
        std::vector<uint32_t> dirty, live;
    };
    // cut: per instruction, what a call or exit there stores (and a call
    // loads after); the rest passes over a call's edge to its return.
    auto solve = [&](const std::vector<uint32_t>& uses, const std::vector<uint32_t>& defs, const std::vector<uint32_t>& cut) {
        Flow f{std::vector<uint32_t>(n, 0), std::vector<uint32_t>(n, 0)};
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t k = 0; k < n; ++k)
                for (const size_t t : succ[k]) {
                    const uint32_t d = f.dirty[t] | ((f.dirty[k] | defs[k]) & (call_edge(k, t) ? ~cut[k] : ~0u));
                    if (d != f.dirty[t]) f.dirty[t] = d, changed = true;
                }
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t k = n; k-- > 0;) {
                uint32_t out = 0;
                for (const size_t t : succ[k]) out |= f.live[t] & (call_edge(k, t) ? ~cut[k] : ~0u);
                const uint32_t in = uses[k] | (sync_[k] ? f.dirty[k] & cut[k] : 0) | (out & ~defs[k]);
                if (in != f.live[k]) f.live[k] = in, changed = true;
            }
        }
        return f;
    };
    const Flow r = solve(ruse_, rdef_, cut_);
    reg_entry_live_ = r.live[idx_.at(f_.start)];
    // The x87 stack's locals are bits 0-7; bit 8 is TOP and the tags
    // (kTags), dirty after a push, a pop or a tag changed (ftw_).
    constexpr uint32_t kTags = 0x100u;
    Flow x;
    std::vector<uint32_t> xdefs;
    if (fstatic_) {
        std::vector<uint32_t> cut(n, ~0u);
        for (size_t k = 0; k < n; ++k)
            if (x87_passes(*ins_[k])) cut[k] = 0;
        xdefs.assign(fdef_.begin(), fdef_.end());
        for (size_t k = 0; k < n; ++k)
            if (ftw_[k]) xdefs[k] |= kTags;
        x = solve(std::vector<uint32_t>(fuse_.begin(), fuse_.end()), xdefs, cut);
        entry_live_ = uint8_t(x.live[idx_.at(f_.start)]);
    }
    constexpr uint32_t kTopTags = 3u << (16 + FTOP);
    std::string done;
    done.reserve(out_.size());
    for (size_t p = 0; p < out_.size();) {
        const char ch = out_[p];
        if (ch != '\x01' && ch != '\x03' && ch != '\x04') {
            done += ch;
            ++p;
            continue;
        }
        const size_t e = out_.find('\x02', p);
        const size_t k = std::stoul(out_.substr(p + 1, e - p - 1));
        if (ch == '\x01') {
            // Inline, the registers are the caller's own: nothing to store.
            const uint32_t stores = (r.dirty[k] | rdef_[k]) & cut_[k] & (inline_mode_ ? ~kByRef : ~0u);
            for (int g = 0; g < 8; ++g)
                if (stores & (1u << g)) done += std::format("c.{0} = {0}; ", kGpr[size_t(g)]);
            for (int j = 0; j < 8; ++j)
                if (stores & (1u << (8 + j))) done += std::format("c.xmm[{0}] = xmm{0}; ", j);
            for (int j = 0; j < 8; ++j)
                if (mm_used_ & (1u << j)) done += std::format("c.mm[{0}] = mm{0}; ", j);
            // Moving TOP at run time (not fstatic_), the tags are physical
            // here, relative to TOP in the Context: stored after TOP, with it.
            if ((stores & kTopTags) && (cut_[k] & kTopTags) != kTopTags)
                unsupported(*ins_[k], "the x87 TOP and tags stored apart");
            for (int j = 0; j < 4; ++j)
                if (stores & (1u << (16 + j)))
                    done += j == FTAG ? std::string("c.ftag = rt::ftag_rel(ftag, c.ftop); ") : std::format("c.{0} = {0}; ", kX87[size_t(j)]);
            if (fstatic_ && !x87_passes(*ins_[k])) {
                for (unsigned j = 0; j < 8; ++j)
                    if (x.dirty[k] & (1u << j)) done += std::format("c.st[(fb + {0}u) & 7u] = fr{0}; ", j);
                // TOP is the base less the depth here; the tags shift by it.
                if ((x.dirty[k] | xdefs[k]) & kTags) {
                    const unsigned d = unsigned(wbd_[k]) & 7u;
                    done += d ? std::format("c.ftop = (fb - {0}u) & 7u; c.ftag = rt::tag_rotl(rtag, {0}u); ", d)
                              : std::string("c.ftop = fb; c.ftag = rtag; ");
                }
            }
        } else if (ch == '\x04') {
            const uint32_t loads = r.live[k + 1] & cut_[k];
            for (int g = 0; g < 8; ++g)
                if (loads & (1u << g))
                    done += g == ESP && sp_after_[k] ? std::format("esp = uint32_t(esp + {}u); ", sp_after_[k])
                                                     : std::format("{0} = c.{0}; ", kGpr[size_t(g)]);
            for (int j = 0; j < 8; ++j)
                if (loads & (1u << (8 + j))) done += std::format("xmm{0} = c.xmm[{0}]; ", j);
            for (int j = 0; j < 8; ++j)
                if (mm_used_ & (1u << j)) done += std::format("mm{0} = c.mm[{0}]; ", j);
            for (int j = 0; j < 4; ++j)
                if (loads & (1u << (16 + j)))
                    done += j == FTAG ? std::string("ftag = rt::ftag_phys(c.ftag, c.ftop); ") : std::format("{0} = c.{0}; ", kX87[size_t(j)]);
        } else {
            for (unsigned j = 0; j < 8; ++j)
                if (x.live[k + 1] & (1u << j)) done += std::format(" fr{0} = c.st[(fb + {0}u) & 7u];", j);
        }
        p = e + 1;
    }
    out_ = std::move(done);
}

// Which conditions are fused (kFused): reaching definitions of each flag, a
// forward pass. A flag's sources at an instruction are the producers whose
// value can reach it, or unknown (-1: entry, a call, anything else that may
// write the flag, including an instruction that writes it only sometimes,
// such as a rep scas or a shift by cl). A condition is fused when every
// source of each of its flags is a producer that writes all of them and
// makes the condition (fused_expr); each such producer then computes it into
// k_<cond>. No other instruction writes k_<cond>, and any producer between
// one and the reader would be a source itself, so the reader sees its own.
void FnEmitter::plan_fusion(const std::vector<std::vector<size_t>>& succ) {
    const size_t n = ins_.size();
    pfuse_.assign(n, 0);
    cfuse_.assign(n, -1);
    // test ah, 0x44 straight after a lahf, the only way to it: its PF asks for feq.
    std::vector<int> preds(n, 0);
    for (size_t k = 0; k < n; ++k)
        for (const size_t t : succ[k]) ++preds[t];
    auto equality_test = [&](size_t k) {
        const Insn& i = *ins_[k];
        return i.mnem == ZYDIS_MNEMONIC_TEST && i.nops >= 2 && i.op[0].is_reg(ZYDIS_REGISTER_AH) &&
               i.op[1].kind == Operand::Kind::Imm && (i.op[1].imm & 0xFF) == 0x44 && k > 0 && i.addr != f_.start && preds[k] == 1 &&
               ins_[k - 1]->mnem == ZYDIS_MNEMONIC_LAHF && ins_[k - 1]->end() == i.addr;
    };
    bool any = false;
    for (size_t k = 0; k < n && !any; ++k) any = fused_kind(ins_[k]->mnem) >= 0 || equality_test(k);
    if (!any) return;
    using Sources = std::array<std::vector<int>, 6>;  // per flag (CF PF AF ZF SF OF), sorted
    constexpr size_t kMaxSources = 16;
    auto add = [](std::vector<int>& v, int p) {
        const auto it = std::ranges::lower_bound(v, p);
        if (it == v.end() || *it != p) v.insert(it, p);
    };
    auto producer = [&](const Insn& i) { return fused_expr(i, 0).has_value(); };
    std::vector<Sources> in(n);
    std::vector<bool> seen(n, false);
    std::vector<size_t> work;
    for (size_t k = 0; k < n; ++k)
        if (!preds[k] || ins_[k]->addr == f_.start) {
            for (auto& v : in[k]) v = {-1};
            seen[k] = true;
            work.push_back(k);
        }
    while (!work.empty()) {
        const size_t k = work.back();
        work.pop_back();
        const Insn& i = *ins_[k];
        const FlagFx fx = fx_of(i);
        const uint8_t may = uint8_t(fx.kill | fx.defined | i.flags_written | (i.is_call() ? ALLF : 0));
        Sources out = in[k];
        for (size_t f = 0; f < 6; ++f) {
            const uint8_t bit = uint8_t(1u << f);
            if (fx.kill & bit) out[f] = {producer(i) ? int(k) : -1};
            else if (may & bit) add(out[f], -1);
        }
        for (const size_t t : succ[k]) {
            bool changed = !seen[t];
            seen[t] = true;
            for (size_t f = 0; f < 6; ++f)
                for (const int p : out[f]) {
                    if (in[t][f].size() == 1 && in[t][f][0] == -1) break;
                    const size_t before = in[t][f].size();
                    add(in[t][f], p);
                    if (in[t][f].size() > kMaxSources) in[t][f] = {-1};
                    if (in[t][f].size() != before) changed = true;
                }
            if (changed) work.push_back(t);
        }
    }
    for (size_t k = 0; k < n; ++k) {
        const bool equality = equality_test(k);  // its flags are those the lahf before it reads
        const int kind = equality ? kFeq : fused_kind(ins_[k]->mnem);
        if (kind < 0 || !seen[k]) continue;
        const uint8_t uses = equality ? uint8_t(ZF | PF) : cond_of(ins_[k]->mnem)->use;
        const Sources& reach = in[equality ? k - 1 : k];
        std::vector<int> from;
        bool ok = true;
        for (size_t f = 0; f < 6 && ok; ++f)
            if (uses & (1u << f))
                for (const int p : reach[f]) {
                    if (p < 0 || (fx_of(*ins_[size_t(p)]).kill & uses) != uses || !fused_expr(*ins_[size_t(p)], kind)) ok = false;
                    else add(from, p);
                }
        if (!ok || from.empty()) continue;
        cfuse_[k] = int8_t(kind);
        fused_any_ |= uint8_t(1u << kind);
        for (const int p : from) pfuse_[size_t(p)] |= uint8_t(1u << kind);
    }
}

// Forward analysis of esp (and ebp) as constant offsets from esp at entry.
// Every `ret` must find esp back at offset 0, and nothing may pop the return
// address; otherwise this "function" is a fragment of another one (or not
// code), and lifting it would be wrong.
void FnEmitter::check_stack_balance(const std::vector<std::vector<size_t>>& succ) {
    constexpr int64_t UNK = kStackUnknown;
    std::vector<StackState> in(ins_.size());
    const size_t entry = idx_.at(f_.start);
    in[entry] = {0, UNK, true};
    std::vector<size_t> work{entry};
    while (!work.empty()) {
        const size_t k = work.back();
        work.pop_back();
        StackState st = in[k];
        const Insn& i = *ins_[k];
        const Operand& d = i.op[0];
        const Operand& s = i.op[1];
        auto add = [&](int64_t v) {
            if (st.esp != UNK) st.esp += v;
        };
        switch (i.mnem) {
            case ZYDIS_MNEMONIC_PUSH: add(-int64_t(i.operand_width / 8)); break;
            case ZYDIS_MNEMONIC_POP:
                add(i.operand_width / 8);
                if (st.esp != UNK && st.esp > 0)
                    fail(i, LiftFailure::Kind::Fragment, "pops its own return address");
                if (d.is_reg(ZYDIS_REGISTER_ESP) || d.is_reg(ZYDIS_REGISTER_SP)) st.esp = UNK;
                if (d.is_reg(ZYDIS_REGISTER_EBP) || d.is_reg(ZYDIS_REGISTER_BP)) st.ebp = UNK;
                break;
            case ZYDIS_MNEMONIC_LEAVE:
                st.esp = st.ebp == UNK ? UNK : st.ebp + 4;
                st.ebp = UNK;
                break;
            case ZYDIS_MNEMONIC_CALL:
                // The callee pops its return address, and its arguments too
                // if it ends in `ret n`: n isn't known here.
                st.esp = UNK;
                break;
            case ZYDIS_MNEMONIC_RET:
                if (st.esp != UNK && st.esp != 0)
                    fail(i, LiftFailure::Kind::Fragment, std::format("stack not balanced at ret (esp {:+})", st.esp));
                break;
            default:
                if (i.nops >= 1 && d.is_reg(ZYDIS_REGISTER_ESP)) {
                    if (i.mnem == ZYDIS_MNEMONIC_SUB && s.kind == Operand::Kind::Imm) add(-int64_t(int32_t(s.imm)));
                    else if (i.mnem == ZYDIS_MNEMONIC_ADD && s.kind == Operand::Kind::Imm) add(int64_t(int32_t(s.imm)));
                    else if (i.mnem == ZYDIS_MNEMONIC_MOV && s.is_reg(ZYDIS_REGISTER_EBP)) st.esp = st.ebp;
                    else if (i.mnem == ZYDIS_MNEMONIC_LEA && s.index == ZYDIS_REGISTER_NONE &&
                             (s.base == ZYDIS_REGISTER_ESP || s.base == ZYDIS_REGISTER_EBP)) {
                        const int64_t b = s.base == ZYDIS_REGISTER_ESP ? st.esp : st.ebp;
                        st.esp = b == UNK ? UNK : b + s.disp;
                    } else if (i.mnem != ZYDIS_MNEMONIC_CMP && i.mnem != ZYDIS_MNEMONIC_TEST) {
                        st.esp = UNK;
                    }
                } else if (i.nops >= 1 && d.is_reg(ZYDIS_REGISTER_EBP) && i.mnem != ZYDIS_MNEMONIC_CMP &&
                           i.mnem != ZYDIS_MNEMONIC_TEST && i.mnem != ZYDIS_MNEMONIC_PUSH) {
                    st.ebp = (i.mnem == ZYDIS_MNEMONIC_MOV && s.is_reg(ZYDIS_REGISTER_ESP)) ? st.esp : UNK;
                }
                break;
        }
        for (const size_t t : succ[k]) {
            StackState& o = in[t];
            if (!o.seen) {
                o = st;
                o.seen = true;
                work.push_back(t);
                continue;
            }
            StackState merged = o;
            if (merged.esp != st.esp) merged.esp = UNK;
            if (merged.ebp != st.ebp) merged.ebp = UNK;
            if (merged.esp != o.esp || merged.ebp != o.ebp) {
                o = merged;
                work.push_back(t);
            }
        }
    }
}

// The instructions and their successors.
void FnEmitter::build(std::vector<std::vector<size_t>>& succ, std::vector<bool>& falls) {
    for (const uint32_t a : f_.insns) {
        idx_[a] = ins_.size();
        ins_.push_back(dec_.decode(a));
    }
    const size_t n = ins_.size();
    succ.assign(n, {});
    falls.assign(n, false);
    auto need_idx = [&](const Insn& i, uint32_t t) -> size_t {
        auto it = idx_.find(t);
        if (it == idx_.end())
            fail(i, LiftFailure::Kind::BadControlFlow, std::format("branch target {:08X} is not an instruction of this function", t));
        return it->second;
    };
    for (size_t k = 0; k < n; ++k) {
        const Insn& i = *ins_[k];
        if (const char* why = i.implausible_reason()) fail(i, LiftFailure::Kind::Implausible, why);
        if (i.is_ret() || i.mnem == ZYDIS_MNEMONIC_INT3) continue;
        if (i.is_jmp()) {
            if (auto t = i.rel_target()) {
                if (idx_.contains(*t)) succ[k].push_back(idx_.at(*t));  // else a tail call: an exit
            } else if (auto jt = std::ranges::find(f_.jtabs, i.addr, &JumpTable::at); jt != f_.jtabs.end()) {
                for (const uint32_t x : jt->targets) succ[k].push_back(need_idx(i, x));
            } else if (auto rj = std::ranges::find(f_.rjmps, i.addr, &RegisterJump::at); rj != f_.rjmps.end()) {
                for (const uint32_t x : rj->targets) succ[k].push_back(need_idx(i, x));
            }
            continue;
        }
        if (i.is_cond_branch()) {
            auto t = i.rel_target();
            if (!t) fail(i, LiftFailure::Kind::BadControlFlow, "conditional branch without a target");
            if (idx_.contains(*t)) succ[k].push_back(idx_.at(*t));  // else a conditional tail call
        }
        // A call the CFG took as no-return (int3 or the end of the function
        // follows) has no fallthrough; the generated code traps if it returns.
        if (i.is_call() && !idx_.contains(i.end())) continue;
        falls[k] = true;
        succ[k].push_back(need_idx(i, i.end()));
    }
}

// Whether the stack walk (stack_pops) follows what i does to esp and ebp:
// the explicit writes it models or gives up on, and the implicit ones of
// push, pop, leave, call and ret, and a tail call's into a small leaf run
// inline (a way out: returns as its target). run() checks every write the
// emitter records against it, so a new way of writing either fails loudly.
bool is_sp(const Operand& o) { return o.is_reg(ZYDIS_REGISTER_ESP) || o.is_reg(ZYDIS_REGISTER_SP); }
bool is_bp(const Operand& o) { return o.is_reg(ZYDIS_REGISTER_EBP) || o.is_reg(ZYDIS_REGISTER_BP); }
bool sp_followed(const Insn& i) {
    if (i.is_jmp() || i.is_cond_branch()) return true;
    switch (i.mnem) {
        case ZYDIS_MNEMONIC_PUSH: case ZYDIS_MNEMONIC_POP: case ZYDIS_MNEMONIC_LEAVE: case ZYDIS_MNEMONIC_CALL:
        case ZYDIS_MNEMONIC_RET: case ZYDIS_MNEMONIC_XCHG: case ZYDIS_MNEMONIC_XADD: case ZYDIS_MNEMONIC_CMPXCHG:
            return true;
        default:
            return i.nops >= 1 && (is_sp(i.op[0]) || is_bp(i.op[0]));
    }
}

std::optional<uint32_t> FnEmitter::stack_pops(const std::unordered_map<uint32_t, uint32_t>& known) {
    std::vector<std::vector<size_t>> succ;
    std::vector<bool> falls;
    build(succ, falls);
    // Helpers that pop past their return address or return past their
    // caller, and functions native code runs beside: not followed.
    if (conv_ && (conv_->stack_glue.contains(f_.start) || conv_->returns_past_caller.contains(f_.start) ||
                  conv_->before_entry.contains(f_.start) || conv_->after_return.contains(f_.start)))
        return std::nullopt;
    constexpr int64_t UNK = kStackUnknown;
    const size_t n = ins_.size();
    std::vector<StackState> in(n);
    const size_t entry = idx_.at(f_.start);
    in[entry] = {0, UNK, true};
    std::vector<size_t> work{entry};
    std::optional<uint32_t> pops;
    bool proven = true;
    // A way out: esp must be the entry's (the return address on top) and
    // what follows add the same as every other way out.
    auto out = [&](int64_t esp, std::optional<uint32_t> p) {
        if (esp != 0 || !p || (pops && *pops != *p)) proven = false;
        else pops = p;
    };
    auto known_of = [&](uint32_t t) -> std::optional<uint32_t> {
        const auto it = known.find(t);
        return it == known.end() ? std::nullopt : std::optional<uint32_t>(it->second);
    };
    // Whether a direct callee may write ebp (Lifter::set_touched): if not,
    // our ebp is what it was.
    auto keeps_ebp = [&](uint32_t t) {
        if (!touched_) return false;
        const auto it = touched_->find(t);
        return it != touched_->end() && !(it->second & (1u << EBP));
    };
    while (!work.empty() && proven) {
        const size_t k = work.back();
        work.pop_back();
        StackState st = in[k];
        const Insn& i = *ins_[k];
        const Operand& d = i.op[0];
        const Operand& s = i.op[1];
        auto add = [&](int64_t v) {
            if (st.esp != UNK) st.esp += v;
        };
        switch (i.mnem) {
            case ZYDIS_MNEMONIC_PUSH: add(-int64_t(i.operand_width / 8)); break;
            case ZYDIS_MNEMONIC_POP:
                add(i.operand_width / 8);
                if (st.esp != UNK && st.esp > 0) proven = false;  // its own return address
                if (is_sp(d)) st.esp = UNK;
                if (is_bp(d)) st.ebp = UNK;
                break;
            case ZYDIS_MNEMONIC_LEAVE:
                st.esp = st.ebp == UNK ? UNK : st.ebp + 4;
                st.ebp = UNK;
                break;
            case ZYDIS_MNEMONIC_CALL: {
                const auto t = i.rel_target();
                if (t && conv_ && conv_->returns_past_caller.contains(*t)) proven = false;
                const auto p = t ? known_of(*t) : std::nullopt;
                st.esp = p && st.esp != UNK ? st.esp - 4 + int64_t(*p) : UNK;
                if (!(t && keeps_ebp(*t))) st.ebp = UNK;
                break;
            }
            case ZYDIS_MNEMONIC_RET:
                out(st.esp, 4u + (i.nops >= 1 && d.kind == Operand::Kind::Imm ? uint32_t(d.imm & 0xFFFF) : 0u));
                break;
            case ZYDIS_MNEMONIC_XCHG: case ZYDIS_MNEMONIC_XADD: case ZYDIS_MNEMONIC_CMPXCHG:
                for (const Operand* o : {&d, &s}) {
                    if (is_sp(*o)) st.esp = UNK;
                    if (is_bp(*o)) st.ebp = UNK;
                }
                break;
            default:
                // Part of either (sp, bp): not followed.
                if (i.nops >= 1 && d.is_reg(ZYDIS_REGISTER_SP)) st.esp = UNK;
                else if (i.nops >= 1 && d.is_reg(ZYDIS_REGISTER_BP)) st.ebp = UNK;
                else if (i.nops >= 1 && d.is_reg(ZYDIS_REGISTER_ESP)) {
                    if (i.mnem == ZYDIS_MNEMONIC_SUB && s.kind == Operand::Kind::Imm) add(-int64_t(int32_t(s.imm)));
                    else if (i.mnem == ZYDIS_MNEMONIC_ADD && s.kind == Operand::Kind::Imm) add(int64_t(int32_t(s.imm)));
                    else if (i.mnem == ZYDIS_MNEMONIC_MOV && s.is_reg(ZYDIS_REGISTER_EBP)) st.esp = st.ebp;
                    else if (i.mnem == ZYDIS_MNEMONIC_LEA && s.index == ZYDIS_REGISTER_NONE &&
                             (s.base == ZYDIS_REGISTER_ESP || s.base == ZYDIS_REGISTER_EBP)) {
                        const int64_t b = s.base == ZYDIS_REGISTER_ESP ? st.esp : st.ebp;
                        st.esp = b == UNK ? UNK : b + s.disp;
                    } else if (i.mnem != ZYDIS_MNEMONIC_CMP && i.mnem != ZYDIS_MNEMONIC_TEST) {
                        st.esp = UNK;
                    }
                } else if (i.nops >= 1 && d.is_reg(ZYDIS_REGISTER_EBP) && i.mnem != ZYDIS_MNEMONIC_CMP && i.mnem != ZYDIS_MNEMONIC_TEST) {
                    st.ebp = (i.mnem == ZYDIS_MNEMONIC_MOV && s.is_reg(ZYDIS_REGISTER_ESP)) ? st.esp : UNK;
                }
                break;
        }
        // Tail calls: a jump out, taken or conditional, returns as its target does.
        if (const auto t = i.rel_target(); t && (i.is_jmp() || i.is_cond_branch()) && !idx_.contains(*t)) out(st.esp, known_of(*t));
        if (i.is_jmp() && !i.rel_target() && succ[k].empty()) proven = false;  // through dispatch
        for (const size_t t : succ[k]) {
            StackState& o = in[t];
            if (!o.seen) {
                o = st;
                o.seen = true;
                work.push_back(t);
                continue;
            }
            StackState merged = o;
            if (merged.esp != st.esp) merged.esp = UNK;
            if (merged.ebp != st.ebp) merged.ebp = UNK;
            if (merged.esp != o.esp || merged.ebp != o.ebp) {
                o = merged;
                work.push_back(t);
            }
        }
    }
    return proven ? pops : std::nullopt;
}

std::string FnEmitter::run() {
    std::vector<std::vector<size_t>> succ;
    std::vector<bool> falls;
    build(succ, falls);
    const size_t n = ins_.size();

    if (!(conv_ && conv_->stack_glue.contains(f_.start))) check_stack_balance(succ);
    ruse_.assign(n, 0);
    rdef_.assign(n, 0);
    cut_.assign(n, Lifter::kAllRegs);
    sp_after_.assign(n, 0);
    if (conv_ && (conv_->before_entry.contains(f_.start) || conv_->after_return.contains(f_.start))) opaque_ = true;
    sync_.assign(n, false);
    if (inline_mode_) use(ESP);  // QILIN_FRAME's entry esp: the caller's local
    if (x87_locals_) plan_x87(succ, falls);

    // Backward flag liveness to a fixpoint.
    std::vector<uint8_t> live_in(n, 0), live_out(n, 0);
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t k = n; k-- > 0;) {
            uint8_t out = 0;
            for (const size_t s : succ[k]) out |= live_in[s];
            const FlagFx fx = fx_of(*ins_[k]);
            const uint8_t in = fx.use | (out & ~fx.kill);
            if (out != live_out[k] || in != live_in[k]) {
                live_out[k] = out;
                live_in[k] = in;
                changed = true;
            }
        }
    }
    if (const uint8_t in = flags_in(f_.start); in) {
        line(unpack_flags(in));  // first line of the body
    }
    if (live_in[idx_.at(f_.start)] & ~flags_in(f_.start))
        throw Abort{{LiftFailure::Kind::Fragment, f_.start, {}, {}, "flags are read before being written"}};
    // The flags read as bools: a fused condition's aren't (a conditional
    // tail call still passes its target's flags_in).
    plan_fusion(succ);
    std::vector<uint8_t> blive_in(n, 0), blive_out(n, 0);
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t k = n; k-- > 0;) {
            uint8_t out = 0;
            for (const size_t s : succ[k]) out |= blive_in[s];
            const Insn& i = *ins_[k];
            const FlagFx fx = fx_of(i);
            uint8_t use = fx.use;
            if (cfuse_[k] >= 0) {
                const auto t = i.rel_target();
                use = i.is_cond_branch() && t && !idx_.contains(*t) ? flags_in(*t) : 0;
            }
            const uint8_t in = uint8_t(use | (out & ~fx.kill));
            if (out != blive_out[k] || in != blive_in[k]) {
                blive_out[k] = out;
                blive_in[k] = in;
                changed = true;
            }
        }
    }

    // Direction flag, forward: clear on entry and after a call (MSVC ABI), set
    // by std, cleared by cld; 2 = differs between paths. It must be clear at
    // every call and exit.
    std::vector<uint8_t> df(n, 0xFF);
    {
        std::vector<bool> has_pred(n, false);
        for (size_t k = 0; k < n; ++k)
            for (const size_t t : succ[k]) has_pred[t] = true;
        std::vector<size_t> work;
        for (size_t k = 0; k < n; ++k)
            if (!has_pred[k] || ins_[k]->addr == f_.start) {
                df[k] = 0;
                work.push_back(k);
            }
        while (!work.empty()) {
            const size_t k = work.back();
            work.pop_back();
            const ZydisMnemonic mn = ins_[k]->mnem;
            const uint8_t out = mn == ZYDIS_MNEMONIC_STD ? 1 : (mn == ZYDIS_MNEMONIC_CLD || ins_[k]->is_call()) ? 0 : df[k];
            for (const size_t t : succ[k]) {
                const uint8_t v = df[t] == 0xFF ? out : (df[t] == out ? out : 2);
                if (v != df[t]) {
                    df[t] = v;
                    work.push_back(t);
                }
            }
        }
        for (size_t k = 0; k < n; ++k) {
            const Insn& i = *ins_[k];
            const bool exits = i.is_call() || i.is_ret() || (i.is_jmp() && !(i.rel_target() && idx_.contains(*i.rel_target()))) ||
                               (i.is_cond_branch() && i.rel_target() && !idx_.contains(*i.rel_target()));
            if (exits && df[k] != 0 && df[k] != 0xFF) unsupported(i, "direction flag set at a call or exit");
        }
    }

    // Labels: every branch target and every non-adjacent fallthrough.
    std::set<uint32_t> labels;
    for (size_t k = 0; k < n; ++k) {
        for (const size_t s : succ[k])
            if (!(falls[k] && s == k + 1 && ins_[k]->end() == ins_[s]->addr)) labels.insert(ins_[s]->addr);
        // A branch to the next instruction (jnz $+2) still names its target.
        if (ins_[k]->is_cond_branch())
            if (auto t = ins_[k]->rel_target(); t && idx_.contains(*t)) labels.insert(*t);
    }
    if (ins_.front()->addr != f_.start) labels.insert(f_.start);

    // From depth `have` to depth `want`, TOP and every register staying what
    // they are: the base moves by the difference and the locals against it.
    auto turn = [](int have, int want) {
        const unsigned by = unsigned(want - have) & 7u;
        std::string s = "    { const double t_[8] = {fr0, fr1, fr2, fr3, fr4, fr5, fr6, fr7}; ";
        for (unsigned j = 0; j < 8; ++j) s += std::format("fr{} = t_[{}]; ", j, (j + by) & 7u);
        return s + std::format("fb = (fb + {0}u) & 7u; rtag = rt::tag_rotr(rtag, {0}u); }}\n", by);
    };
    std::string turns;
    if (ins_.front()->addr != f_.start) out_ += std::format("    goto L_{:08X};\n", f_.start);
    for (size_t k = 0; k < n; ++k) {
        const Insn& i = *ins_[k];
        if (labels.contains(i.addr)) {
            out_ += std::format("L_{:08X}:;\n", i.addr);
            fnar_ = 0;  // other paths meet here
        }
        out_ += std::format("    // {:08X}  {}\n", i.addr, dec_.format(i));
        df_now_ = df[k] == 0xFF ? 0 : df[k];
        cur_ = k;
        if (fstatic_) fd_now_ = fd_[k];
        const size_t start = out_.size();
        std::string fall_turn;
        emit(i, blive_out[k], live_out[k]);
        // The locals reloaded after a call, and a new control word, leave nothing known narrow.
        if ((i.is_call() && !x87_passes(i)) || (rdef_[k] & (1u << (16 + FPCW)))) fnar_ = 0;
        if (fstatic_)  // the depth the emitter reached is the plan's at every successor (a call starts a base of its own)
            for (const size_t t : succ[k])
                if (!(i.is_call() && t == k + 1 && !x87_passes(i)) && fd_[t] != fd_now_) {
                    if (!fturn_[k])
                        unsupported(i, std::format("x87 depth {} after it, {} planned at {:08X}", fd_now_, fd_[t], ins_[t]->addr));
                    // The locals turn on the way there: after the instruction
                    // if it runs on to it, else behind a label of the edge's own.
                    fuse_[k] = fdef_[k] = fused_ = fwritten_ = 0xFF;
                    tag_op();
                    fnar_ = 0;
                    const uint32_t to = ins_[t]->addr;
                    if (falls[k] && to == i.end()) fall_turn = turn(fd_now_, fd_[t]);
                    if (const std::string jump = std::format("goto L_{:08X};", to); out_.find(jump, start) != std::string::npos) {
                        const std::string by = std::format("goto T_{:08X}_{:08X};", i.addr, to);
                        for (size_t at = start; (at = out_.find(jump, at)) != std::string::npos; at += by.size()) out_.replace(at, jump.size(), by);
                        turns += std::format("T_{:08X}_{:08X}:;\n{}    {}\n", i.addr, to, turn(fd_now_, fd_[t]), jump);
                    }
                }
        out_ += fall_turn;
        if (falls[k] && !(k + 1 < n && ins_[k + 1]->addr == i.end())) out_ += std::format("    goto L_{:08X};\n", i.end());
    }
    out_ += turns;  // (behind the last instruction, which never runs on)
    for (size_t k = 0; k < n; ++k)
        if ((rdef_[k] & ((1u << ESP) | (1u << EBP))) && !sp_followed(*ins_[k]))
            unsupported(*ins_[k], "writes esp or ebp in a way the stack walk (stack_pops) doesn't follow");
    if (inline_mode_ && (!callees_.empty() || opaque_ || calls_ || esp0_ || flags_in(f_.start) || flags_out(f_.start) ||
                         (conv_ && conv_->stack_glue.contains(f_.start))))
        throw Abort{{LiftFailure::Kind::Unsupported, f_.start, {}, {}, "not a leaf: it can't run inline"}};
    for (int k = 0; k < 8; ++k) {  // MMX registers: locals, synced by sync (mm_used_)
        const std::string in_context = std::format("c.mm[{}]", k), local = std::format("mm{}", k);
        if (out_.find(in_context) == std::string::npos) continue;
        mm_used_ |= uint8_t(1u << k);
        opaque_ = true;  // not a leaf to inline, and its callers sync everything: MMX isn't in Refs' bits
        for (size_t at = 0; (at = out_.find(in_context, at)) != std::string::npos; at += local.size()) out_.replace(at, in_context.size(), local);
    }
    sync(succ, falls);

    // Prologue: the registers this function references, loaded if they are
    // read before being written (sync). The others start at 0, which no
    // path reads.
    auto init = [&](uint32_t bit, std::string_view from, std::string_view zero) {
        return reg_entry_live_ & bit ? std::string(from) : std::string(zero);
    };
    std::string gprs, xmms;
    const uint32_t own = inline_mode_ ? used_ & ~kByRef : used_;  // the locals declared here
    for (int g = 0; g < 8; ++g)
        if (own & (1u << g))
            gprs += std::format("{}{} = {}", gprs.empty() ? "" : ", ", kGpr[size_t(g)],
                                init(1u << g, std::format("c.{}", kGpr[size_t(g)]), "0u"));
    for (int x = 0; x < 8; ++x)
        if (own & (1u << (8 + x)))
            xmms += std::format("{}xmm{} = {}", xmms.empty() ? "" : ", ", x, init(1u << (8 + x), std::format("c.xmm[{}]", x), "rt::Xmm{}"));
    std::string fx;
    for (int k = 0; k < 4; ++k)
        if (own & (1u << (16 + k)))
            fx += std::format("{}{} = {}", fx.empty() ? "" : ", ", kX87[size_t(k)],
                              init(1u << (16 + k), k == FTAG ? std::string("rt::ftag_phys(c.ftag, c.ftop)") : std::format("c.{}", kX87[size_t(k)]),
                                   "0u"));

    std::string fn;
    if (inline_mode_) {
        // il_XXXXXXXX (Lifter::lift_inline): the caller's guest memory view,
        // the return address' slot for its check, its registers by reference.
        fn = std::format("QILIN_HOT static void {}([[maybe_unused]] rt::Context& c, [[maybe_unused]] const rt::Mem& m, uint32_t& back_",
                         Lifter::inline_name(f_.start));
        for (int g = 0; g < 8; ++g)
            if (used_ & (1u << g)) fn += std::format(", {}uint32_t& {}", g == ESP ? "[[maybe_unused]] " : "", kGpr[size_t(g)]);
        for (int x = 0; x < 8; ++x)
            if (used_ & (1u << (8 + x))) fn += std::format(", rt::Xmm& xmm{}", x);
        for (const int k : {FPCW, FPSW})
            if (used_ & (1u << (16 + k))) fn += std::format(", uint32_t& {}", kX87[size_t(k)]);
        fn += ") {\n";
        fn += std::format("    QILIN_FRAME(0x{:X}u, esp);\n", f_.start);
    } else {
        fn = std::format("void {}(rt::Context& c) {{\n", Lifter::name(f_.start));
        fn += std::format("    QILIN_FRAME(0x{:X}u, c.esp);\n", f_.start);
        if (conv_ && conv_->before_entry.contains(f_.start))
            fn += conv_->instead.contains(f_.start) ? std::format("    if (rt::instead_of(c, 0x{:X}u)) return;\n", f_.start)
                                                    : std::format("    rt::before_entry(c, 0x{:X}u);\n", f_.start);
        fn += "    [[maybe_unused]] const rt::Mem m{c.mem, c.mem_size};\n";
    }
    if (esp0_) fn += "    const uint32_t esp0_ = c.esp;\n";
    // The MMX registers the function names: locals (out_ names them so
    // since sync), loaded at entry, stored at every call and exit and loaded
    // again after a call, all of them (which a callee changes isn't
    // tracked). In the Context each operation loaded and stored its
    // register, as the host compiler can't tell that guest memory isn't the
    // Context.
    std::string mms;
    for (int k = 0; k < 8; ++k)
        if (mm_used_ & (1u << k)) mms += std::format("{}mm{} = c.mm[{}]", mms.empty() ? "" : ", ", k, k);
    if (!gprs.empty()) fn += std::format("    uint32_t {};\n", gprs);
    if (!xmms.empty()) fn += std::format("    rt::Xmm {};\n", xmms);
    if (!mms.empty()) fn += std::format("    uint64_t {};\n", mms);
    if (!fx.empty()) fn += std::format("    uint32_t {};\n", fx);
    if (x87_ && !fstatic_) fn += "    [[maybe_unused]] auto ST = [&](uint32_t k) -> double& { return c.st[(ftop + k) & 7u]; };\n";
    if (fstatic_) {
        // The x87 stack in locals (plan_x87): fr{j} is register fb + j, rtag's bit j its tag.
        // Those not read before being written start at 0, which no path reads.
        std::string ld;
        for (unsigned j = 0; j < 8; ++j)
            if ((fused_ | fwritten_) & (1u << j))
                ld += std::format("{}fr{} = {}", ld.empty() ? "" : ", ", j,
                                  entry_live_ & (1u << j) ? std::format("c.st[(fb + {}u) & 7u]", j) : std::string("0.0"));
        fn += "    [[maybe_unused]] uint32_t fb = c.ftop;\n    [[maybe_unused]] uint32_t rtag = c.ftag;\n";
        if (!ld.empty()) fn += std::format("    double {};\n", ld);
    }
    fn += "    [[maybe_unused]] bool cf = false, pf = false, af = false, zf = false, sf = false, of = false;\n";
    if (fused_any_) {
        std::string k;
        for (size_t j = 0; j < kFused.size(); ++j)
            if (fused_any_ & (1u << j)) k += std::format("{}k_{} = false", k.empty() ? "" : ", ", kFused[j]);
        fn += std::format("    bool {};\n", k);
    }
    fn += out_;
    fn += "}\n";
    return fn;
}

}  // namespace

std::string Lifter::name(uint32_t addr) { return std::format("fn_{:08X}", addr); }

std::string Lifter::chunk_name(int k) { return std::format("lifted_{:03}.cpp", k); }

std::optional<int> Lifter::chunk_index(std::string_view file_name) {
    if (file_name.size() < 11 || !file_name.starts_with("lifted_") || !file_name.ends_with(".cpp")) return std::nullopt;
    const std::string_view digits = file_name.substr(7, file_name.size() - 11);
    if (digits.size() < 3 || !std::ranges::all_of(digits, [](char ch) { return ch >= '0' && ch <= '9'; })) return std::nullopt;
    int k = 0;
    const auto [p, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), k);
    if (ec != std::errc{} || p != digits.data() + digits.size()) return std::nullopt;
    return k;
}

std::unordered_map<uint32_t, uint32_t> Lifter::close(const std::unordered_map<uint32_t, Refs>& refs) {
    std::unordered_map<uint32_t, uint32_t> t;
    for (const auto& [a, r] : refs) t[a] = r.opaque ? kAllRegs : r.regs;
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto& [a, r] : refs) {
            uint32_t& m = t[a];
            if (m == kAllRegs) continue;
            uint32_t v = m;
            for (const uint32_t g : r.callees) {
                const auto it = t.find(g);
                v |= it == t.end() ? kAllRegs : it->second;
            }
            if (v != m) m = v, changed = true;
        }
    }
    return t;
}

namespace {
constexpr struct { uint8_t bit; const char* name; int x86; } kFlagBits[] = {
    {CF, "cf", 0}, {PF, "pf", 2}, {AF, "af", 4}, {ZF, "zf", 6}, {SF, "sf", 7}, {OF, "of", 11}};
}  // namespace

std::string FnEmitter::pack_flags(uint8_t mask) {
    std::string e = "c.eflags = 0u";
    for (auto& f : kFlagBits)
        if (mask & f.bit) e += std::format(" | ({} ? 0x{:X}u : 0u)", f.name, 1u << f.x86);
    return e + ";";
}

std::string FnEmitter::unpack_flags(uint8_t mask) {
    std::string e;
    for (auto& f : kFlagBits)
        if (mask & f.bit) e += std::format("{}{} = (c.eflags & 0x{:X}u) != 0;", e.empty() ? "" : " ", f.name, 1u << f.x86);
    return e;
}

std::string Lifter::inline_name(uint32_t addr) { return std::format("il_{:08X}", addr); }

std::optional<uint32_t> Lifter::stack_pops(const Function& f, const std::unordered_map<uint32_t, uint32_t>& known) {
    try {
        FnEmitter e(dec_, f, conv_, false, touched_, nullptr, false);
        return e.stack_pops(known);
    } catch (const Abort&) {
        return std::nullopt;
    }
}

std::unordered_map<uint32_t, uint32_t> Lifter::stack_effects(const std::vector<Function>& fns) {
    std::unordered_map<uint32_t, uint32_t> pops;
    std::vector<const Function*> left;
    for (const Function& f : fns) left.push_back(&f);
    // Each round proves those whose callees the rounds before proved; a
    // function proven stays so, and it ends when a round proves none.
    for (bool more = true; more;) {
        more = false;
        std::vector<const Function*> still;
        for (const Function* f : left) {
            if (const auto p = stack_pops(*f, pops)) {
                pops.emplace(f->start, *p);
                more = true;
            } else {
                still.push_back(f);
            }
        }
        left = std::move(still);
    }
    return pops;
}

std::expected<std::string, LiftFailure> Lifter::lift(const Function& f, Refs* refs) {
    try {
        try {
            FnEmitter e(dec_, f, conv_, true, touched_, inline_, false);
            e.set_pops(pops_);
            std::string s = e.run();
            if (refs) e.refs(*refs);
            return s;
        } catch (const X87Dynamic&) {
            FnEmitter e(dec_, f, conv_, false, touched_, inline_, false);  // the x87 stack in the Context
            e.set_pops(pops_);
            std::string s = e.run();
            if (refs) e.refs(*refs);
            return s;
        }
    } catch (const Abort& a) {
        return std::unexpected(a.f);
    }
}

bool Lifter::inlinable(const Function& f, const Refs& refs, const Conventions* conv, size_t max_insns) {
    // No x87 either: measured, such a leaf's body (the stack synced through
    // the Context on both sides, the arithmetic's inlined fast paths) grew
    // the callers far more than the call cost, and the race ran no faster.
    if (f.insns.size() > max_insns || !refs.callees.empty() || refs.opaque || (refs.regs & (0xFu << 16))) return false;
    if (!conv) return true;
    const uint32_t a = f.start;
    return !conv->flags_in.contains(a) && !conv->flags_out.contains(a) && !conv->stack_glue.contains(a) &&
           !conv->returns_past_caller.contains(a) && !conv->before_entry.contains(a) && !conv->after_return.contains(a);
}

std::expected<Lifter::Inline, LiftFailure> Lifter::lift_inline(const Function& f) {
    auto once = [&](bool x87_locals) {
        FnEmitter e(dec_, f, conv_, x87_locals, touched_, nullptr, true);
        Inline in;
        in.text = e.run();
        in.regs = e.byref();
        in.written = e.byref_written();
        return in;
    };
    try {
        try {
            return once(true);
        } catch (const X87Dynamic&) {
            return once(false);
        }
    } catch (const Abort& a) {
        return std::unexpected(a.f);
    }
}

}  // namespace qilin

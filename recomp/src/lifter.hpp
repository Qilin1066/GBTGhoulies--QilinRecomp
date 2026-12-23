// x86 -> C++ lifter.
//
// Each guest function becomes one C++ function `void fn_XXXXXXXX(Context&)`:
//   - guest registers are host locals, so the host compiler can
//     register-allocate them: loaded at entry and after a call only where
//     they are read next, stored at a call or exit only where written since
//     the last one (the Context holds the guest state there, nowhere else);
//   - EFLAGS are individual bools, and a flag is only computed where a later
//     instruction can read it (backward liveness over the function's CFG);
//   - basic blocks are labels, branches are gotos, jump tables are switches;
//   - scalar SSE maps to host float ops on lane 0 (bit-exact IEEE single).
//
// Anything not supported is an error naming the instruction. Nothing is
// skipped or approximated silently.
#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cfg.hpp"
#include "decoder.hpp"

namespace qilin {

struct LiftFailure {
    enum class Kind : uint8_t {
        Fragment,          // not a whole function (unbalanced stack, flags live on entry)
        Unsupported,       // an instruction the lifter doesn't handle yet
        X87,               // x87 (slice 3)
        UndefinedFlag,     // reads a flag the previous writer leaves undefined
        Implausible,       // an instruction retail MSVC code never contains
        BadControlFlow,    // branch outside the function, missing target...
    };
    Kind kind;
    uint32_t addr = 0;      // offending instruction (or the function start)
    std::string insn;       // its text, when there is one
    std::string mnemonic;   // its mnemonic, when there is one
    std::string detail;

    std::string message() const;    // "0001234A mov ...: detail"
    std::string category() const;   // stable bucket for reports, e.g. "unsupported [pushfd]"
};

// Hand-written assembly helpers (the CRT's x87 maths and SEH frames) that
// break the usual function contract, listed by address. Each entry is a
// reviewed exception, never inferred.
struct Conventions {
    // Flags passed in to / out of a function, as a mask of the lifter's flag
    // bits (CF 1, PF 2, AF 4, ZF 8, SF 16, OF 32). They travel in c.eflags,
    // at their x86 bit positions.
    std::map<uint32_t, uint8_t> flags_in, flags_out;
    // Frame helpers and shared epilogues that pop past their own return
    // address or return with esp moved (__SEH_prolog, `pop edx; ret` tails):
    // the stack-balance check is skipped. The generated code follows esp at
    // run time either way; callers still check where they're returned to.
    std::set<uint32_t> stack_glue;
    // Helpers that return past their caller and functions with native entry
    // or return hooks. These affect register summaries, inlining and the
    // stack walk.
    std::set<uint32_t> returns_past_caller;
    std::set<uint32_t> after_return;
    std::set<uint32_t> before_entry;
    std::set<uint32_t> instead;     // those of before_entry that native code may do whole (rt::instead_of)
    uint32_t camera_far_limit = 0;  // read by the hooked projection builder
    uint32_t shadow_floor = 0;             // the function laying shadows on the floor, and
    std::set<uint32_t> shadow_cell_edges;  // the constants it reads through rt::shadow_cell_edge
};

class Lifter {
public:
    explicit Lifter(Decoder& dec, const Conventions* conv = nullptr) : dec_(dec), conv_(conv) {}

    // Lifts one function to a C++ definition (no x87 yet: slice 3).
    //
    // Calls (slice 2): a direct `call T` pushes the guest return address,
    // stores the registers written since the last call, calls fn_T, loads the
    // ones read next and checks the callee returned to the call site. A jump out
    // of the function is a tail call. Indirect calls and jumps go through
    // rt::call (the generated function table, then rt::call_unlifted).
    // Every fn_T a function calls must be defined: lifted, or a stub that
    // forwards to rt::call_unlifted (qilin lift generates those).
    // With `refs`, what the generated function references is reported too.
    struct Refs;
    std::expected<std::string, LiftFailure> lift(const Function& f, Refs* refs = nullptr);

    // What a lifted function's code can read or write of the Context's
    // registers: the general registers (bits 0-7, eax..edi), xmm0-7 (bits
    // 8-15), the x87's TOP, tags, control and status words (bits 16-19).
    // Calls it makes are followed: its direct callees and tail-call targets;
    // `opaque` means it can run code nobody can see from here (a call or jump
    // through dispatch, a native hook). The x87 stack's registers aren't
    // included: they are stored and loaded at every call.
    struct Refs {
        uint32_t regs = 0;
        std::vector<uint32_t> callees;
        bool opaque = false;
        std::vector<uint32_t> inlined;  // the small leaves its calls run inline (set_inline), once per call
    };
    static constexpr uint32_t kAllRegs = 0xFFFFFu;
    // Every lifted function's registers with its callees', transitively: a
    // function absent from `refs` (no lifted body: a stub, a native) or
    // reaching an opaque one gets kAllRegs.
    static std::unordered_map<uint32_t, uint32_t> close(const std::unordered_map<uint32_t, Refs>& refs);
    // Given those, a direct call keeps the caller's registers its callee
    // can't touch in the caller's locals: neither stored before it nor loaded
    // after (the map must outlive the Lifter's use of it).
    void set_touched(const std::unordered_map<uint32_t, uint32_t>* touched) { touched_ = touched; }

    // Small leaf functions run in their callers (lift-time inlining). A leaf
    // here makes no call or tail call, direct or not, runs no hook, touches
    // no x87 state (Lifter::inlinable; lift_inline itself handles x87 code,
    // which goes through the Context), and has none of the conventions' exceptions (flags passed in or out, stack
    // glue, returning past its caller). Its body is lifted a second time as
    // `il_XXXXXXXX`, an always-inlined static function the files that call
    // it each get a copy of: the general and xmm registers and the x87
    // control and status words it references are the caller's locals,
    // passed by reference, so neither side stores or loads them; the return
    // address is still pushed and popped through guest memory and handed
    // back (`back_`) for the caller's check; the x87 stack, TOP and tags go
    // through the Context as at any call. The out-of-line fn_XXXXXXXX stays,
    // for indirect calls, tail calls and the table.
    struct Inline {
        std::string text;      // the definition of il_XXXXXXXX
        uint32_t regs = 0;     // the Refs::regs bits it takes by reference
        uint32_t written = 0;  // of those, the ones it may write
    };
    static constexpr size_t kInlineMaxInsns = 12;
    // Whether f is a small leaf (refs: its first pass's).
    static bool inlinable(const Function& f, const Refs& refs, const Conventions* conv, size_t max_insns = kInlineMaxInsns);
    std::expected<Inline, LiftFailure> lift_inline(const Function& f);
    // Given those, a direct call to one runs il_XXXXXXXX (the map must
    // outlive the Lifter's use of it; set_touched must be set too).
    void set_inline(const std::unordered_map<uint32_t, Inline>* inl) { inline_ = inl; }

    // What a direct call to f adds to esp once it returns (4, its return
    // address, plus a `ret n`'s n), where every way out of f is proven to
    // leave esp so: a walk of esp (and ebp, which `mov esp, ebp` and `leave`
    // read) as offsets from entry, through push, pop, constant adjustments
    // and direct calls to callees in `known` (ebp kept over a callee that
    // can't touch it: set_touched first). Tail calls return as their target.
    // Not proven (nullopt): an esp unknown at a way out or two ways out that
    // differ, a call that may return past f, a jump through dispatch, and
    // the conventions' stack glue, returns_past_caller and hooked functions.
    std::optional<uint32_t> stack_pops(const Function& f, const std::unordered_map<uint32_t, uint32_t>& known);
    // stack_pops for every function, each round with the last's results,
    // until a round proves no more (set_touched first).
    std::unordered_map<uint32_t, uint32_t> stack_effects(const std::vector<Function>& fns);
    // Given those, esp after a direct call to one is computed, not read
    // back from the Context (the map must outlive the Lifter's use of it).
    void set_stack(const std::unordered_map<uint32_t, uint32_t>* pops) { pops_ = pops; }

    static std::string name(uint32_t addr);
    static std::string inline_name(uint32_t addr);
    // `qilin lift`'s output files: lifted_000.cpp, lifted_001.cpp, ...
    // (three digits at least, more past 999), and the number of a file so
    // named (nullopt: some other file).
    static std::string chunk_name(int k);
    static std::optional<int> chunk_index(std::string_view file_name);

private:
    Decoder& dec_;
    const Conventions* conv_;
    const std::unordered_map<uint32_t, uint32_t>* touched_ = nullptr;
    const std::unordered_map<uint32_t, Inline>* inline_ = nullptr;
    const std::unordered_map<uint32_t, uint32_t>* pops_ = nullptr;
};

}  // namespace qilin

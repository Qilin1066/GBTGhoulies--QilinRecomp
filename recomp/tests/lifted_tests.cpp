// What `qilin lift` writes, compiled and run: tests.cpp's synthetic XBE is
// lifted while this is built (CMakeLists.txt), linked with the differential
// test's harness, and its functions are called. So every compiler CI has
// compiles lifted code, the harness and the generated tables, and runs them;
// without a disc nothing else does. Bounds-checked memory, as in the
// differential test.
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "guest.hpp"
#include "xbe.hpp"

// tools/difftest/harness.cpp
extern "C" int qd_context_size();
extern "C" int qd_function_count();
extern "C" uint32_t qd_function_addr(int i);
extern "C" int qd_call(uint32_t addr, qilin::rt::Context* c, char* err, int errlen);

namespace {

int failures = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

constexpr uint32_t kStack = 0x8000, kTib = 0x5000, kReturn = 0x11223344, kEax = 0xAABBCC00;

struct Guest {
    std::vector<uint8_t> memory = std::vector<uint8_t>(0x20000, 0);
    qilin::rt::Context c{};
    char error[200] = "";

    explicit Guest(const qilin::Xbe& xbe) {
        std::memcpy(memory.data() + xbe.base, xbe.image().data(), xbe.image().size());
        c.mem = memory.data();
        c.mem_size = memory.size();
        c.fs_base = kTib;
        c.fpcw = 0x27F;
        c.esp = kStack;
        c.eax = kEax;
    }
    uint32_t load(uint32_t a) const {
        uint32_t v;
        std::memcpy(&v, memory.data() + a, 4);
        return v;
    }
    void store(uint32_t a, uint32_t v) { std::memcpy(memory.data() + a, &v, 4); }
    // As a guest call: the arguments above the return address.
    int call(uint32_t fn, std::initializer_list<uint32_t> args = {}) {
        store(c.esp, kReturn);
        uint32_t at = c.esp;
        for (uint32_t v : args) store(at += 4, v);
        return qd_call(fn, &c, error, sizeof error);
    }
    // Back where it was called from, with only its return address popped.
    bool returned() const { return c.ret_to == kReturn && c.esp == kStack + 4; }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: qilin_lifted_tests <the synthetic XBE it was built from>\n");
        return 2;
    }
    const auto xbe = qilin::Xbe::load(argv[1]);
    if (!xbe) {
        std::fprintf(stderr, "%s: %s\n", argv[1], xbe.error().c_str());
        return 1;
    }

    // The tables: every function found by its address, nothing else.
    CHECK(qd_context_size() == int(sizeof(qilin::rt::Context)));
    CHECK(qd_function_count() >= 12);
    for (int i = 0; i < qd_function_count(); ++i) {
        const uint32_t a = qd_function_addr(i);
        const qilin::gen::Entry* e = qilin::gen::lookup(a);
        CHECK(e && e->addr == a && e->fn == qilin::gen::kFunctions[i].fn);
        CHECK(!i || qd_function_addr(i - 1) < a);
    }
    CHECK(!qilin::gen::lookup(0) && !qilin::gen::lookup(0x11001) && !qilin::gen::lookup(0xFFFFFFFF));
    {
        Guest g(*xbe);
        CHECK(g.call(0x11001) == 1);
    }

    // Jump tables: by a dword index, through a byte table, with its bound in a register, and below its base.
    struct Case {
        uint32_t fn, argument, eax;
    };
    for (const auto& [fn, argument, eax] : std::initializer_list<Case>{
             {0x11010, 0, 0}, {0x11010, 1, 1}, {0x11010, 2, 0xFFFFFFFF}, {0x11010, 3, 0xFFFFFFFF}, {0x11010, 0x80000000, 0xFFFFFFFF},
             {0x11100, 0, 0}, {0x11100, 1, 1}, {0x11100, 0x82, 0}, {0x11100, 0x83, 1}, {0x11100, 0x84, 0xFFFFFFFF}, {0x11100, 0x102, 0},
             {0x11300, 0, 1}, {0x11300, 1, 0xFFFFFFFF}, {0x11300, 2, 0}, {0x11300, 3, 0}, {0x11300, 4, kEax},
             {0x11340, 0, kEax + 1}, {0x11340, 1, kEax + 2}, {0x11340, 3, kEax + 4}, {0x11340, 4, 0}, {0x11340, 0xFFFFFFFF, 0}}) {
        Guest g(*xbe);
        const int code = g.call(fn, {argument});
        if (code != 0 || g.c.eax != eax || !g.returned()) {
            std::fprintf(stderr, "%08X(%X): %d %s, eax %08X, not %08X\n", fn, argument, code, g.error, g.c.eax, eax);
            CHECK(!"a jump table's case");
        }
    }

    // A loop, and a call through the table (the indirect calls' way).
    {
        Guest g(*xbe);
        g.c.ecx = 5;
        CHECK(g.call(0x112A0) == 0 && g.c.eax == 1 && g.c.ecx == 0 && g.returned());
        Guest h(*xbe);
        h.store(kStack, kReturn);
        h.store(kStack + 4, 1);
        CHECK(qilin::rt::is_lifted(0x11010));
        qilin::rt::call(h.c, 0x11010);
        CHECK(h.c.eax == 1 && h.returned());
    }

    // rep movsd backwards over itself, then a comparison of no bytes.
    {
        Guest g(*xbe);
        for (uint32_t k = 0; k < 4; ++k) g.store(0x6000 + 4 * k, 100 + k);
        g.c.esi = 0x6000 + 8;
        g.c.edi = 0x6000 + 12;
        g.c.ecx = 3;
        CHECK(g.call(0x11360) == 0 && g.c.eax == 1 && g.returned());
        CHECK(g.load(0x6000) == 100 && g.load(0x6004) == 100 && g.load(0x6008) == 101 && g.load(0x600C) == 102);
        CHECK(g.c.esi == 0x6000 - 4 && g.c.edi == 0x6000 && g.c.ecx == 0);
    }

    // x87: twice the product, its sign changed below 1.
    struct Product {
        float a, b;
        double result;
    };
    for (const auto& [a, b, result] : std::initializer_list<Product>{{2, 3, 12}, {0.25f, 0.5f, -0.25}, {1, 0.5f, 1}}) {
        Guest g(*xbe);
        CHECK(g.call(0x11370, {std::bit_cast<uint32_t>(a), std::bit_cast<uint32_t>(b)}) == 0 && g.returned());
        CHECK((g.c.ftag & 0xFF) == 1 && g.c.st[g.c.ftop & 7] == result);
    }

    // A sum whose loop leaves TOP one lower each round, past the stack's eight
    // registers: every one holds what the CPU's would, and only the last is valid.
    for (const uint32_t rounds : {1u, 3u, 8u, 21u}) {
        Guest g(*xbe);
        const uint32_t top = g.c.ftop = 5;
        g.c.ftag = 1;
        double want[8];
        for (uint32_t k = 0; k < 8; ++k) want[k] = g.c.st[k] = 1000.0 + k;
        for (uint32_t k = 1; k <= rounds; ++k) want[(top - k) & 7] = 0.5 + want[(top - k + 1) & 7];
        g.c.ecx = rounds;
        CHECK(g.call(0x112C0, {std::bit_cast<uint32_t>(0.5f)}) == 0 && g.returned() && g.c.ecx == 0);
        CHECK(g.c.ftop == ((top - rounds) & 7) && g.c.ftag == 1);
        for (uint32_t k = 0; k < 8; ++k) CHECK(g.c.st[k] == want[k]);
    }

    // An exception frame linked into the thread's chain and taken out again.
    {
        Guest g(*xbe);
        g.store(kTib, 0x7F00);           // the chain's head
        g.store(kTib + 0x7F00 + 0x18, 0x1234);
        CHECK(g.call(0x11390) == 0 && g.c.eax == 0x1234 && g.c.ecx == 0x7F00 && g.load(kTib) == 0x7F00 && g.returned());
    }

    // What can't go on stops with its address: code that isn't lifted, memory outside the guest's.
    {
        Guest g(*xbe);
        CHECK(g.call(0x11000, {0}) == 2 && std::strstr(g.error, "00011130"));
        Guest h(*xbe);
        h.c.esi = h.c.edi = 0x30000;
        h.c.ecx = 1;
        CHECK(h.call(0x11360) == 2 && std::strstr(h.error, "out of bounds"));
    }

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("lifted code: all tests passed");
    return failures != 0;
}

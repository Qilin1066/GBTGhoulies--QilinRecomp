// Guest RAM: one block of memory seen at three guest addresses, as on the
// Xbox. Physical memory is at 0 (the flat address space titles use), and
// the kernel maps it again at 0x80000000 (contiguous memory, which D3D hands
// out as `Data | 0x80000000`) and at 0xF0000000 (write-combined, which D3D's
// surface locks return). The game writes pixels and vertices through both,
// so they are real views of the same pages, inside one 4 GB host
// reservation: lifted code addresses guest memory as base + address with
// nothing extra per access. Above RAM, up to rt::kVirtualLimit, is the
// title's virtual memory: host pages there are inaccessible until the
// title commits them (commit_guest_pages), and RAM is charged for what's
// committed, not for the address space (host.cpp's physical budget).
// RAM's first 64 KB is seen once more just past the 4 GB, at base + 4 GB:
// lifted code adds a register and a displacement (below rt::kDispMax) in
// 64 bits, and where the x86's 32-bit sum would wrap to the bottom of
// memory, the host's lands there, on the same bytes the x86 would reach.
//
// Lifted code doesn't check its accesses (unless built with
// QILIN_CHECKED_MEMORY): every guest address is inside the reservation, and
// what isn't mapped there faults. The fault handler here turns such a fault
// into the runtime's stop, naming the guest address, as a checked access
// would; a fault anywhere else goes on to whatever handled it before.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "fatal.hpp"
#include "host.hpp"
#include "trouble.hpp"
#include "build_line.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <mach-o/ldsyms.h>
#endif
#if defined(QILIN_IOS)
#include <mach/mach.h>
#include <mach/mach_error.h>
#include <mach/vm_map.h>
#endif

// Where the program's image begins, for a code address as an offset in it.
#if defined(_WIN32)
extern "C" IMAGE_DOS_HEADER __ImageBase;
#elif !defined(__APPLE__)
extern "C" __attribute__((weak, visibility("hidden"))) const char __ehdr_start[];
#endif

namespace qilin::host {
namespace {

// The computer has no memory left for the game's: a stop like the others,
// with the build and a save being written kept (an abort said and kept neither).
[[noreturn]] void commit_failed(size_t bytes, const std::string& why) {
    qilin::finish_log();
    qilin::say_build_line(stderr);
    std::fprintf(stderr, "qilin: stopped: the computer has no %zu KB of memory left for the game (%s): close other programs\n", bytes >> 10, why.c_str());
    const std::string_view report = trouble_report();
    std::fwrite(report.data(), 1, report.size(), stderr);
    qilin::report_fatal("The computer has no memory left for the game.");  // shown on iPadOS (fatal.hpp)
    settle_file_work();
    std::_Exit(3);
}

constexpr uint64_t k4G = uint64_t(1) << 32;
// The wrap view: RAM's first kWrap bytes again at 4 GB. It covers every
// access a register plus a displacement below rt::kDispMax can make past
// 4 GB, 16 bytes wide at most; 64 KB is a whole number of host pages on
// every host (4, 16 or 64 KB) and Windows' 64 KB mapping granularity.
constexpr uint64_t kWrap = 0x10000;
static_assert(rt::kDispMax + 16 <= kWrap, "the wrap view must cover register + displacement past 4 GB");
constexpr uint64_t kReservation = k4G + kWrap;  // the guest's 4 GB, and the wrap view

struct View {
    uint64_t at;
    uint64_t size;
};

// The views of `ram` bytes: physical memory, then the two kernel windows,
// each as much of RAM as fits below the device registers (0xFD000000),
// then RAM's first 64 KB again at 4 GB, where register + displacement
// wraps (map_guest_ram requires at least 64 KB of RAM).
std::vector<View> views(uint32_t ram) {
    return {{0, ram},
            {rt::kRamCachedAlias, std::min<uint64_t>(ram, rt::kMmioLo - rt::kRamCachedAlias)},
            {rt::kRamWriteCombinedAlias, std::min<uint64_t>(ram, rt::kMmioLo - rt::kRamWriteCombinedAlias)},
            {k4G, kWrap}};
}

#if defined(_WIN32)
using VirtualAlloc2Fn = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
using MapViewOfFile3Fn = PVOID(WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);

uint8_t* map(uint32_t ram, std::string* error) {
    // Placeholder reservations (Windows 10 1803 and later): reserve the
    // range, split a placeholder out for each view, and map the section into it.
    const HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    const auto alloc2 = kb ? reinterpret_cast<VirtualAlloc2Fn>(reinterpret_cast<void*>(GetProcAddress(kb, "VirtualAlloc2"))) : nullptr;
    const auto map3 = kb ? reinterpret_cast<MapViewOfFile3Fn>(reinterpret_cast<void*>(GetProcAddress(kb, "MapViewOfFile3"))) : nullptr;
    if (!alloc2 || !map3) {
        *error = "this Windows has no VirtualAlloc2/MapViewOfFile3 (Windows 10 version 1803 or later is needed)";
        return nullptr;
    }
    const HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, ram, nullptr);
    if (!section) {
        *error = "CreateFileMapping failed (" + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    auto* base = static_cast<uint8_t*>(alloc2(nullptr, nullptr, kReservation, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0));
    if (!base) {
        *error = "can't reserve 4 GB of address space (" + std::to_string(GetLastError()) + ")";
        CloseHandle(section);
        return nullptr;
    }
    for (const View& v : views(ram)) {
        if (!VirtualFree(base + v.at, v.size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) ||
            !map3(section, GetCurrentProcess(), base + v.at, 0, v.size, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0)) {
            const DWORD why = GetLastError();
            char at[24];
            std::snprintf(at, sizeof at, "%llX", static_cast<unsigned long long>(v.at));  // as the guest's addresses are named
            *error = std::string("can't map guest RAM at ") + at + " (" + std::to_string(why) + ")";
            CloseHandle(section);
            return nullptr;
        }
    }
    CloseHandle(section);  // the views keep it
    // The virtual memory: an ordinary reservation, committed page by page.
    const SIZE_T vsize = SIZE_T(rt::kVirtualLimit) - ram;
    if (!VirtualFree(base + ram, vsize, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) ||
        !alloc2(GetCurrentProcess(), base + ram, vsize, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0)) {
        *error = "can't reserve the guest's virtual memory (" + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    return base;
}

void host_commit(uint8_t* p, size_t n) {
    if (!VirtualAlloc(p, n, MEM_COMMIT, PAGE_READWRITE)) {
        commit_failed(n, "error " + std::to_string(GetLastError()));
    }
}
void host_free(uint8_t* p, size_t n) { VirtualFree(p, n, MEM_DECOMMIT); }
// Kept: still the process's, but no access (committed pages only).
void host_keep(uint8_t* p, size_t n) {
    DWORD was = 0;
    if (!VirtualProtect(p, n, PAGE_NOACCESS, &was)) VirtualFree(p, n, MEM_DECOMMIT);
}
void host_take_back(uint8_t* p, size_t n) {
    DWORD was = 0;
    if (!VirtualProtect(p, n, PAGE_READWRITE, &was)) host_commit(p, n);
}
size_t host_page() { return 0x1000; }
bool host_read_only(uint8_t* p, size_t n, std::string* error) {
    DWORD old = 0;
    if (VirtualProtect(p, n, PAGE_READONLY, &old)) return true;
    *error = "VirtualProtect failed (" + std::to_string(GetLastError()) + ")";
    return false;
}
#else
#if defined(QILIN_IOS)
// iPadOS and iOS: an app's sandbox allows no POSIX shared memory (shm_open),
// so RAM is one Mach memory object, mapped at each view's place over the
// reservation (vm_map, VM_FLAGS_OVERWRITE), as Dolphin's iOS memory arena
// does. The 4 GB reservation itself is the same; a device that doesn't give
// an app that much address space says so here (the fix is the extended
// virtual addressing entitlement, docs/platforms.md).
uint8_t* map(uint32_t ram, std::string* error) {
    void* r = mmap(nullptr, kReservation, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (r == MAP_FAILED) {
        *error = std::string("can't reserve 4 GB of address space: ") + std::strerror(errno) +
                 " (this iPad gives the app less: it needs the extended virtual addressing entitlement)";
        return nullptr;
    }
    auto* base = static_cast<uint8_t*>(r);
    const mach_port_t task = mach_task_self();
    vm_address_t block = 0;
    kern_return_t kr = vm_allocate(task, &block, ram, VM_FLAGS_ANYWHERE);
    if (kr != KERN_SUCCESS) {
        *error = std::string("can't create guest RAM: ") + mach_error_string(kr);
        return nullptr;
    }
    memory_object_size_t size = ram;
    mach_port_t entry = MACH_PORT_NULL;
    kr = mach_make_memory_entry_64(task, &size, block, VM_PROT_READ | VM_PROT_WRITE, &entry, MACH_PORT_NULL);
    vm_deallocate(task, block, ram);  // the entry keeps the memory
    if (kr != KERN_SUCCESS || size < ram) {
        *error = std::string("can't create guest RAM: ") + mach_error_string(kr);
        return nullptr;
    }
    for (const View& v : views(ram)) {
        vm_address_t at = vm_address_t(base + v.at);
        kr = vm_map(task, &at, vm_size_t(v.size), 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, entry, 0, FALSE,
                    VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
        if (kr != KERN_SUCCESS) {
            *error = std::string("can't map guest RAM: ") + mach_error_string(kr);
            mach_port_deallocate(task, entry);
            return nullptr;
        }
    }
    mach_port_deallocate(task, entry);  // the mappings keep it
    return base;  // the virtual memory is the reservation's own pages: no access until committed
}
#else
uint8_t* map(uint32_t ram, std::string* error) {
    int fd = -1;
#if defined(__linux__)
    fd = memfd_create("qilin-guest-ram", MFD_CLOEXEC);
#else
    // A named object only for as long as it takes to open and unlink it.
    const std::string name = "/qilin-ram-" + std::to_string(getpid());
    fd = shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) shm_unlink(name.c_str());
#endif
    if (fd < 0 || ftruncate(fd, off_t(ram)) != 0) {
        *error = std::string("can't create guest RAM: ") + std::strerror(errno);
        if (fd >= 0) close(fd);
        return nullptr;
    }
    void* r = mmap(nullptr, kReservation, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (r == MAP_FAILED) {
        *error = std::string("can't reserve 4 GB of address space: ") + std::strerror(errno);
        close(fd);
        return nullptr;
    }
    auto* base = static_cast<uint8_t*>(r);
    for (const View& v : views(ram)) {
        if (mmap(base + v.at, v.size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) {
            *error = std::string("can't map guest RAM: ") + std::strerror(errno);
            close(fd);
            return nullptr;
        }
    }
    close(fd);  // the mappings keep it
    return base;  // the virtual memory is the reservation's own pages: no access until committed
}
#endif  // the map

size_t host_page() {
    static const size_t page = size_t(sysconf(_SC_PAGESIZE));
    return page;
}
void host_commit(uint8_t* p, size_t n) {
    if (mprotect(p, n, PROT_READ | PROT_WRITE) != 0) {
        commit_failed(n, std::strerror(errno));
    }
}
void host_free(uint8_t* p, size_t n) {  // fresh inaccessible pages, the old ones returned to the host
    mmap(p, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
}
void host_keep(uint8_t* p, size_t n) {  // the same pages, no access
    if (mprotect(p, n, PROT_NONE) != 0) host_free(p, n);
}
void host_take_back(uint8_t* p, size_t n) { host_commit(p, n); }
bool host_read_only(uint8_t* p, size_t n, std::string* error) {
    if (mprotect(p, n, PROT_READ) == 0) return true;
    *error = std::string("mprotect failed: ") + std::strerror(errno);
    return false;
}
#endif

uint8_t* g_base = nullptr;

// The read-only data protect_guest_pages made so (the XBE's read-only
// sections), for the stop to name: a fault there can only be a write.
struct ReadOnly {
    uint32_t lo, hi;
};
ReadOnly g_read_only[8];
int g_read_only_count = 0;

// The stop for an access to guest memory that isn't mapped: written with
// nothing but write(2)-like calls, as it runs in a fault handler. At or
// past 4 GB (the wrap view, which faults only where its pages are
// read-only) the access was a register plus a displacement that wrapped:
// the address named is the wrapped one, the x86's.
// Then where the code was (describe_fault): the address alone, of a bad
// pointer, doesn't say which of the game's functions used it.
[[noreturn]] void stop_at(uintptr_t host_address, uintptr_t pc) {
    static std::atomic<bool> stopping{false};
    if (stopping.exchange(true)) std::_Exit(3);  // a fault in this report: what's written stands
    qilin::finish_log(true);
    const bool past_4g = uint64_t(host_address - uintptr_t(g_base)) >= k4G;
    const uint32_t guest = uint32_t(host_address - uintptr_t(g_base));
    bool read_only = false;
    for (int k = 0; k < g_read_only_count; ++k) read_only = read_only || (guest >= g_read_only[k].lo && guest < g_read_only[k].hi);
    char plain[] = "qilin: stopped: guest memory access at 00000000, which isn't mapped (or is read-only)\n";
    char wrapped[] = "qilin: stopped: guest memory access at 00000000 (register + displacement past 4 GB, wrapped), which isn't mapped (or is read-only)\n";
    char written_ro[] =
        "qilin: stopped: the game wrote to read-only data at 00000000 (an XBE section that isn't writable: qilin lift read "
        "constants from it, so lifted code and memory would disagree)\n";
    char* const line = past_4g ? wrapped : read_only ? written_ro : plain;
    const size_t n = past_4g ? sizeof wrapped - 1 : read_only ? sizeof written_ro - 1 : sizeof plain - 1;
    char* digits = std::strchr(line, '0');  // the eight digits
    for (int k = 7; k >= 0; --k) digits[7 - k] = "0123456789ABCDEF"[(guest >> (4 * k)) & 0xF];
    // The build's line first (build_line.hpp), with its end.
#if defined(_WIN32)
    DWORD written = 0;
    const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (qilin::g_build_line_size) {
        WriteFile(err, qilin::g_build_line, DWORD(qilin::g_build_line_size), &written, nullptr);
        WriteFile(err, "\n", 1, &written, nullptr);
    }
    WriteFile(err, line, DWORD(n), &written, nullptr);
    char where[512];
    WriteFile(err, where, DWORD(describe_fault(where, sizeof where, pc)), &written, nullptr);
    const std::string_view report = trouble_report();
    WriteFile(err, report.data(), DWORD(report.size()), &written, nullptr);
#else
    if (qilin::g_build_line_size) {
        [[maybe_unused]] const ssize_t build = write(2, qilin::g_build_line, qilin::g_build_line_size);
        [[maybe_unused]] const ssize_t end = write(2, "\n", 1);
    }
    [[maybe_unused]] const ssize_t written = write(2, line, n);
    char where[512];
    [[maybe_unused]] const ssize_t place = write(2, where, describe_fault(where, sizeof where, pc));
    const std::string_view report = trouble_report();
    [[maybe_unused]] const ssize_t rest = write(2, report.data(), report.size());
#endif
    qilin::keep_stop(line + 16, n - 17);  // shown at the next start where nobody sees the log (fatal.hpp): from "guest memory", less the line's end
    settle_file_work();  // a save the game was writing keeps its history's copy, as at rt::trap's stops
    std::fflush(stdout);  // the log's last lines, which _Exit drops
    std::_Exit(3);
}

bool in_reservation(uintptr_t a) { return g_base && a >= uintptr_t(g_base) && a - uintptr_t(g_base) < kReservation; }

#if defined(_WIN32)
LONG CALLBACK on_fault(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 && in_reservation(uintptr_t(r->ExceptionInformation[1])))
        stop_at(uintptr_t(r->ExceptionInformation[1]), uintptr_t(r->ExceptionAddress));
    return EXCEPTION_CONTINUE_SEARCH;
}
void install_fault_handler() {
    // Mapping again must not accumulate vectored handlers.
    static void* const installed = AddVectoredExceptionHandler(1, on_fault);
    (void)installed;
}
#else
struct sigaction g_previous_segv{}, g_previous_bus{};
void on_fault(int sig, siginfo_t* info, void* context) {
    if (in_reservation(uintptr_t(info->si_addr))) stop_at(uintptr_t(info->si_addr), fault_pc(context));
    // Not guest memory: as before this handler was installed.
    const struct sigaction& previous = sig == SIGBUS ? g_previous_bus : g_previous_segv;
    if (previous.sa_flags & SA_SIGINFO) {
        if (previous.sa_sigaction) return previous.sa_sigaction(sig, info, context);
    } else if (previous.sa_handler != SIG_DFL && previous.sa_handler != SIG_IGN && previous.sa_handler) {
        return previous.sa_handler(sig);
    }
    signal(sig, SIG_DFL);  // the fault happens again on return, and ends the process as it would have
}
void install_fault_handler() {
    // Capturing our own handler as "previous" on a second mapping would
    // recurse forever when a fault outside guest memory needs forwarding.
    static const bool installed = [] {
        struct sigaction a{};
        a.sa_sigaction = on_fault;
        a.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&a.sa_mask);
        sigaction(SIGSEGV, &a, &g_previous_segv);
        sigaction(SIGBUS, &a, &g_previous_bus);  // macOS protection faults
        return true;
    }();
    (void)installed;
}
#endif

// How far into the program's own image `pc` is, or 0 if it isn't in it.
uintptr_t image_offset(uintptr_t pc) {
#if defined(_WIN32)
    const auto image = reinterpret_cast<uintptr_t>(&__ImageBase);
    const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + uintptr_t(__ImageBase.e_lfanew));
    const uintptr_t size = headers->OptionalHeader.SizeOfImage;
#else
#if defined(__APPLE__)
    const auto image = reinterpret_cast<uintptr_t>(&_mh_execute_header);
#else
    const auto image = reinterpret_cast<uintptr_t>(__ehdr_start);
#endif
    const uintptr_t size = uintptr_t(1) << 28;  // (its size isn't at hand: far beyond any build's)
#endif
    return image && pc > image && pc - image < size ? pc - image : 0;
}

}  // namespace

size_t describe_fault(char* out, size_t size, uintptr_t pc) {
    size_t n = 0;
    const auto text = [&](const char* t) {
        while (*t && n < size) out[n++] = *t++;
    };
    const auto hex = [&](uint64_t v, int digits) {
        while (digits < 16 && v >> (4 * digits)) ++digits;
        for (int k = digits - 1; k >= 0 && n < size; --k) out[n++] = "0123456789ABCDEF"[(v >> (4 * k)) & 15u];
    };
    if (pc) {
        text("  in the code at ");
        hex(pc, 8);
        if (const uintptr_t offset = image_offset(pc)) text(" (the program +0x"), hex(offset, 1), text(")");
        uintptr_t past = 0;
        if (const uint32_t fn = g_lifted_function_at ? g_lifted_function_at(pc, &past) : 0)
            text(", in or just after the game's function "), hex(fn, 8), text(" (+0x"), hex(past, 1), text(")");
        text("\n");
    }
    // The guest's side, as rt::trap gives it (a register the lifted code was
    // holding in a local may be a few instructions old).
    if (const rt::Context* c = current_context()) {
        const struct { const char* name; uint32_t value; } registers[] = {
            {"  eax ", c->eax}, {" ecx ", c->ecx}, {" edx ", c->edx}, {" ebx ", c->ebx},
            {" esp ", c->esp},  {" ebp ", c->ebp}, {" esi ", c->esi}, {" edi ", c->edi}};
        for (const auto& r : registers) text(r.name), hex(r.value, 8);
        text("\n");
        const auto word = [c](uint32_t a) {  // from RAM only: anywhere else could fault again
            uint32_t v = 0;
            if (c->mem && uint64_t(a) + 4 <= std::min<uint64_t>(rt::g_ram_size, c->mem_size)) std::memcpy(&v, c->mem + a, 4);
            return v;
        };
        const uint32_t thread = c->fs_base ? word(c->fs_base + 0x28) : 0;  // the KPCR's CurrentThread
        if (const uint32_t id = thread ? word(thread + 0x12C) : 0) {      // its ETHREAD's UniqueThread
            char digits[11];
            size_t at = sizeof digits - 1;
            digits[at] = 0;
            for (uint32_t v = id; v; v /= 10) digits[--at] = char('0' + v % 10);
            text("  on guest thread "), text(digits + at), text("\n");
        }
    }
    return n;
}

#if !defined(_WIN32)
uintptr_t fault_pc(const void* context) {
    if (!context) return 0;
    [[maybe_unused]] const auto& machine = static_cast<const ucontext_t*>(context)->uc_mcontext;
#if defined(__APPLE__) && defined(__x86_64__)
    return uintptr_t(machine->__ss.__rip);
#elif defined(__APPLE__) && defined(__aarch64__)
    return uintptr_t(__darwin_arm_thread_state64_get_pc(machine->__ss));
#elif defined(__linux__) && defined(__x86_64__)
    return uintptr_t(machine.gregs[REG_RIP]);
#elif defined(__linux__) && defined(__aarch64__)
    return uintptr_t(machine.pc);
#else
    return 0;
#endif
}
#endif

uint8_t* map_guest_ram(uint32_t ram_size, std::string* error) {
    if (ram_size == 0 || ram_size % 0x10000) {
        *error = "guest RAM must be a non-zero multiple of 64 KB";
        return nullptr;
    }
    uint8_t* base = map(ram_size, error);
    if (!base) return nullptr;
    rt::g_ram_aliases = true, rt::g_ram_size = ram_size, g_base = base;
    install_fault_handler();
    // Every page of RAM made now, not when the game first touches it: the
    // host's first touch of each (a fault, and a page zeroed) otherwise
    // lands in the frames where a new scene's data comes in, a stutter.
    // The memory is the game's own to fill, all of it in use soon anyway.
    const size_t page = host_page();
    for (size_t at = 0; at < ram_size; at += page) base[at] = 0;
    return base;
}

// The host pages under guest pages [at, at + size) of the virtual memory:
// committing makes every host page they touch accessible (a host page
// may be larger than the guest's 4 KB); freeing takes only the host
// pages they cover whole, as others may hold committed guest pages too.
//
// Freed pages aren't handed back to the host at once: up to kKeep bytes of
// them stay the process's, with no access (a stray read still faults), and
// are given out again as they are when the title next commits them. The
// game's heap decommits and commits megabytes as scenes change, and pages
// fresh from the host cost a fault and a zeroing each as they're first
// touched, in the frame that loads the scene: 50 ms of it in one, measured.
// What the title reads in a page it commits is zeros either way
// (VirtualMemory::commit clears it).
namespace {
constexpr size_t kKeep = size_t(64) << 20;
struct Pages {
    std::vector<bool> committed, kept;  // by host page, from the reservation's start
    size_t kept_bytes = 0;
};
Pages& pages() {
    static Pages p;
    return p;
}
// Calls f(first, count) for each run of pages in [lo, hi) for which is(page) holds.
template <typename Is, typename F>
void runs(size_t lo, size_t hi, Is is, F f) {
    for (size_t k = lo; k < hi;) {
        if (!is(k)) {
            ++k;
            continue;
        }
        size_t end = k + 1;
        while (end < hi && is(end)) ++end;
        f(k, end - k);
        k = end;
    }
}
}  // namespace

void commit_guest_pages(uint32_t at, uint32_t size) {
    if (!g_base || !size) return;
    const size_t page = host_page();
    const size_t lo = (size_t(at) & ~(page - 1)) / page, hi = ((size_t(at) + size + page - 1) & ~(page - 1)) / page;
    Pages& p = pages();
    if (p.committed.size() < hi) p.committed.resize(hi), p.kept.resize(hi);
    runs(lo, hi, [&](size_t k) { return bool(p.kept[k]); }, [&](size_t first, size_t n) {
        host_take_back(g_base + first * page, n * page);
        p.kept_bytes -= n * page;
        for (size_t k = first; k < first + n; ++k) p.kept[k] = false;
    });
    runs(lo, hi, [&](size_t k) { return !p.committed[k]; }, [&](size_t first, size_t n) {
        host_commit(g_base + first * page, n * page);
        for (size_t k = first; k < first + n; ++k) p.committed[k] = true;
    });
}
void free_guest_pages(uint32_t at, uint32_t size) {
    if (!g_base || !size) return;
    const size_t page = host_page();
    const size_t lo = ((size_t(at) + page - 1) & ~(page - 1)) / page, hi = std::min(((size_t(at) + size) & ~(page - 1)) / page, pages().committed.size());
    Pages& p = pages();
    // The ones in use until now: kept while there's room, else handed back.
    runs(lo, hi, [&](size_t k) { return p.committed[k] && !p.kept[k]; }, [&](size_t first, size_t n) {
        if (p.kept_bytes + n * page <= kKeep) {
            host_keep(g_base + first * page, n * page);
            p.kept_bytes += n * page;
            for (size_t k = first; k < first + n; ++k) p.kept[k] = true;
        } else {
            host_free(g_base + first * page, n * page);
            for (size_t k = first; k < first + n; ++k) p.committed[k] = false;
        }
    });
}

// Only whole host pages (16 KB on Apple's ARM): a page the range shares with
// a writable neighbour stays writable. Pages in RAM's first 64 KB are made
// read-only in the wrap view at 4 GB too, so a wrapped write faults as the
// direct one does.
bool protect_guest_pages(uint32_t at, uint32_t size, std::string* error) {
    if (!g_base || uint64_t(at) + size > rt::g_ram_size) {
        *error = "not inside guest RAM";
        return false;
    }
    const size_t page = host_page();
    const size_t lo = (size_t(at) + page - 1) & ~(page - 1), hi = (size_t(at) + size) & ~(page - 1);
    if (hi <= lo) return true;
    if (!host_read_only(g_base + lo, hi - lo, error)) return false;
    if (g_read_only_count < int(std::size(g_read_only))) g_read_only[g_read_only_count++] = {uint32_t(lo), uint32_t(hi)};
    return lo >= kWrap || host_read_only(g_base + k4G + lo, std::min<size_t>(hi, kWrap) - lo, error);
}

// The calling thread's CPU time, in milliseconds: its work, not its waits.
double thread_cpu_ms() {
#if defined(_WIN32)
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0;
    auto ms = [](FILETIME f) { return double(uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime) / 1e4; };
    return ms(kernel) + ms(user);
#else
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return double(t.tv_sec) * 1e3 + double(t.tv_nsec) / 1e6;
#endif
}

}  // namespace qilin::host

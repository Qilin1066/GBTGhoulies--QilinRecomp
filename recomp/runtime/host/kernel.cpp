// Native replacements for the Xbox kernel (xboxkrnl.exe) functions the game's
// libraries import, by ordinal, and the processor control region (KPCR) that
// fs points at. Each follows the kernel's documented behaviour on the guest's
// own data structures, so lifted code that looks inside them (the C runtime's
// locks, XAPI's thread data) sees what it would on the Xbox.
#include <algorithm>
#include <chrono>
#include <map>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <atomic>
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>

#include "clock.hpp"
#include "host.hpp"
#include "sched.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {

rt::Mem mem(const rt::Context& c) { return rt::Mem{c.mem, c.mem_size}; }
uint32_t ld(const rt::Context& c, uint32_t a) { return rt::ld32(mem(c), a, 0); }
void st(const rt::Context& c, uint32_t a, uint32_t v) { rt::st32(mem(c), a, v, 0); }

// ---------------------------------------------------------------- critical sections
// RTL_CRITICAL_SECTION (28 bytes): a KEVENT (Type, Absolute, Size, Inserted,
// SignalState, WaitListHead), then LockCount (+0x10, -1 when free),
// RecursionCount (+0x14) and OwningThread (+0x18, the owner's KTHREAD).
constexpr uint32_t kCsLock = 0x10, kCsRecursion = 0x14, kCsOwner = 0x18;

void init_event(const rt::Context& c, uint32_t ev, uint8_t type, bool signalled) {
    const rt::Mem m = mem(c);
    rt::st8(m, ev, type, 0);                       // NotificationEvent 0, SynchronizationEvent 1
    rt::st8(m, ev + 1, 0, 0);                      // Absolute
    rt::st8(m, ev + 2, 4, 0);                      // Size: sizeof(KEVENT) / 4
    rt::st8(m, ev + 3, 0, 0);                      // Inserted
    st(c, ev + 4, signalled ? 1u : 0u);            // SignalState
    st(c, ev + 8, ev + 8);                         // WaitListHead: empty, linked to itself
    st(c, ev + 12, ev + 8);
}

// VOID RtlInitializeCriticalSection(PRTL_CRITICAL_SECTION) (291)
void rtl_initialize_critical_section(rt::Context& c) {
    const uint32_t cs = arg(c, 0);
    init_event(c, cs, 1, false);
    st(c, cs + kCsLock, 0xFFFFFFFFu);
    st(c, cs + kCsRecursion, 0);
    st(c, cs + kCsOwner, 0);
    ret(c, c.eax, 4);
}

// VOID RtlEnterCriticalSection(PRTL_CRITICAL_SECTION) (277)
void rtl_enter_critical_section(rt::Context& c) {
    const uint32_t cs = arg(c, 0), me = current_thread(c);
    const uint32_t lock = ld(c, cs + kCsLock) + 1;
    st(c, cs + kCsLock, lock);
    if (lock != 0) {  // already held
        if (ld(c, cs + kCsOwner) == me) {
            st(c, cs + kCsRecursion, ld(c, cs + kCsRecursion) + 1);
            return ret(c, c.eax, 4);
        }
        sched::wait_object(cs);  // the section's event, which the owner sets when it leaves
        st(c, cs + kCsOwner, me);
        st(c, cs + kCsRecursion, 1);
    } else {
        st(c, cs + kCsOwner, me);
        st(c, cs + kCsRecursion, 1);
    }
    ret(c, c.eax, 4);
}

// VOID RtlLeaveCriticalSection(PRTL_CRITICAL_SECTION) (294)
void rtl_leave_critical_section(rt::Context& c) {
    const uint32_t cs = arg(c, 0);
    const uint32_t rec = ld(c, cs + kCsRecursion) - 1;
    st(c, cs + kCsRecursion, rec);
    const uint32_t lock = ld(c, cs + kCsLock) - 1;
    st(c, cs + kCsLock, lock);
    if (rec == 0) {
        st(c, cs + kCsOwner, 0);
        if (int32_t(lock) >= 0) sched::set_event(cs, 1);  // a waiter takes it, boosted as by NT's hand-over
    }
    ret(c, c.eax, 4);
}

// BOOLEAN RtlTryEnterCriticalSection(PRTL_CRITICAL_SECTION) (306)
void rtl_try_enter_critical_section(rt::Context& c) {
    const uint32_t cs = arg(c, 0), me = current_thread(c);
    uint32_t got = 1;
    if (ld(c, cs + kCsLock) == 0xFFFFFFFFu) {
        st(c, cs + kCsLock, 0);
        st(c, cs + kCsOwner, me);
        st(c, cs + kCsRecursion, 1);
    } else if (ld(c, cs + kCsOwner) == me) {
        st(c, cs + kCsLock, ld(c, cs + kCsLock) + 1);
        st(c, cs + kCsRecursion, ld(c, cs + kCsRecursion) + 1);
    } else {
        got = 0;
    }
    ret(c, (c.eax & 0xFFFFFF00u) | got, 4);
}

// VOID RtlDeleteCriticalSection(PRTL_CRITICAL_SECTION): not a kernel export
// on the Xbox (XAPI's is empty), so nothing here.


// ---------------------------------------------------------------- memory
constexpr uint32_t kStatusSuccess = 0, kStatusInvalidParameter = 0xC000000D, kStatusNoMemory = 0xC0000017,
                   kStatusConflictingAddresses = 0xC0000018, kStatusMemoryNotAllocated = 0xC00000A0;
constexpr uint32_t kMemCommit = 0x1000, kMemReserve = 0x2000, kMemDecommit = 0x4000, kMemRelease = 0x8000,
                   kMemTopDown = 0x100000;

// The address space an address is in: the title's virtual memory above
// RAM, or RAM (an allocation at a fixed address there, or contiguous memory).
VirtualMemory& space_of(uint32_t addr) { return addr >= virtual_memory().lo() ? virtual_memory() : vm(); }

// NTSTATUS NtAllocateVirtualMemory(PVOID* BaseAddress, ULONG_PTR ZeroBits,
//     PSIZE_T RegionSize, ULONG AllocationType, ULONG Protect) (184)
// As the Xbox's kernel, the address space is separate from RAM: a
// reservation costs none of it, committed pages do, and committing more
// than there is fails with STATUS_NO_MEMORY. Reservations at a fixed
// address in RAM's range are RAM, as the runtime's address space has it.
void nt_allocate_virtual_memory(rt::Context& c) {
    const uint32_t pbase = arg(c, 0), psize = arg(c, 2), type = arg(c, 3), protect = arg(c, 4);
    uint32_t base = ld(c, pbase);
    const uint32_t size = ld(c, psize);
    uint32_t status = kStatusSuccess;
    if (!(type & (kMemCommit | kMemReserve)) || size == 0) {
        status = kStatusInvalidParameter;
    } else if ((type & kMemReserve) || base == 0) {  // a new reservation, committed too if asked
        VirtualMemory& v = base ? space_of(base) : virtual_memory();
        const uint32_t at = v.reserve(base, size, protect, (type & kMemTopDown) != 0);
        const uint32_t bytes = at ? v.region_size(at) : 0;
        // RAM's reservations count as soon as they're made; virtual memory, its committed pages.
        const uint64_t more = &v == &vm() || !(type & kMemCommit) ? 0 : bytes;
        if (at && !physical_room(more)) {
            v.release(at);
            out_of_memory("NtAllocateVirtualMemory", size);
            status = kStatusNoMemory;
        } else if (!at) {
            status = base ? kStatusConflictingAddresses : kStatusNoMemory;
            if (!base) out_of_memory("NtAllocateVirtualMemory", size);
        } else {
            // A commit that fails takes its reservation back with it: never
            // success with memory that can't be used, nor a reservation orphaned.
            if ((type & kMemCommit) && !v.commit(at, bytes, protect)) {
                v.release(at);
                status = kStatusConflictingAddresses;
            } else {
                st(c, pbase, at);
                st(c, psize, bytes);
            }
        }
    } else {  // commit inside an existing reservation
        VirtualMemory& v = space_of(base);
        const uint32_t first = base & ~(VirtualMemory::kPage - 1);
        const uint64_t end = (uint64_t(base) + size + VirtualMemory::kPage - 1) & ~uint64_t(VirtualMemory::kPage - 1);
        if (end > uint64_t(UINT32_MAX) || end <= first) {  // past the address space
            status = kStatusInvalidParameter;
        } else if (&v == &virtual_memory() && !physical_room(v.uncommitted_bytes(base, size))) {
            out_of_memory("NtAllocateVirtualMemory (commit)", size);
            status = kStatusNoMemory;
        } else if (!v.commit(base, size, protect)) {
            status = kStatusConflictingAddresses;
        } else {
            st(c, pbase, first);
            st(c, psize, uint32_t(end - first));
        }
    }
    ret(c, status, 20);
}

// NTSTATUS NtFreeVirtualMemory(PVOID* BaseAddress, PSIZE_T RegionSize, ULONG FreeType) (199)
void nt_free_virtual_memory(rt::Context& c) {
    const uint32_t pbase = arg(c, 0), psize = arg(c, 1), type = arg(c, 2);
    const uint32_t base = ld(c, pbase), size = ld(c, psize);
    VirtualMemory& v = space_of(base);
    uint32_t status = kStatusSuccess;
    if (type == kMemRelease) {
        const uint32_t bytes = v.region_size(base);
        if (!bytes || (size != 0 && size != bytes)) status = kStatusMemoryNotAllocated;
        else {
            v.release(base);
            st(c, psize, bytes);
        }
    } else if (type == kMemDecommit) {
        if (!v.decommit(base, size)) {
            status = kStatusMemoryNotAllocated;
        } else {  // the range decommitted, in whole pages, back to the caller
            const uint32_t first = base & ~(VirtualMemory::kPage - 1);
            const uint64_t end = size ? (uint64_t(base) + size + VirtualMemory::kPage - 1) & ~uint64_t(VirtualMemory::kPage - 1)
                                      : uint64_t(base) + v.region_size(base);
            st(c, pbase, first);
            st(c, psize, uint32_t(end - first));
        }
    } else {
        status = kStatusInvalidParameter;
    }
    ret(c, status, 12);
}

// NTSTATUS NtQueryVirtualMemory(PVOID BaseAddress, PMEMORY_BASIC_INFORMATION) (217)
// MEMORY_BASIC_INFORMATION: BaseAddress, AllocationBase, AllocationProtect,
// RegionSize, State, Protect, Type.
void nt_query_virtual_memory(rt::Context& c) {
    const uint32_t addr = arg(c, 0), out = arg(c, 1);
    const VirtualMemory& v = vm();
    const uint32_t page = addr & ~(VirtualMemory::kPage - 1);
    VirtualMemory::Info i{};
    if (auto q = v.query(addr)) {
        i = *q;
    } else if (auto vq = virtual_memory().query(addr)) {
        i = *vq;
    } else if (addr < v.lo()) {  // the image: committed, MEM_IMAGE
        i = {page, 0x10000, 0x40, v.lo() - page, VirtualMemory::kMemCommit, 0x40, 0x1000000};
    } else if (addr < memory_map().ram_size) {  // the main stack and the kernel's area: committed
        i = {page, v.hi(), 4, memory_map().ram_size - page, VirtualMemory::kMemCommit, 4, VirtualMemory::kMemPrivate};
    } else {
        ret(c, kStatusInvalidParameter, 8);
        return;
    }
    const uint32_t f[7] = {i.base, i.allocation_base, i.allocation_protect, i.size, i.state, i.protect, i.type};
    for (uint32_t k = 0; k < 7; ++k) st(c, out + 4 * k, f[k]);
    ret(c, kStatusSuccess, 8);
}

// PVOID MmAllocateContiguousMemoryEx(SIZE_T NumberOfBytes, ULONG_PTR LowestAcceptableAddress,
//     ULONG_PTR HighestAcceptableAddress, ULONG_PTR Alignment, ULONG Protect) (166)
// The Xbox hands out physical pages from the top of RAM, mapped at
// 0x80000000 + physical; the runtime's address space is flat, so the guest
// gets the RAM address itself, from the top down, within the limits.
void mm_allocate_contiguous_memory_ex(rt::Context& c) {
    ret(c, contiguous(arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4)), 20);
}
// PVOID MmAllocateContiguousMemory(SIZE_T NumberOfBytes) (165)
void mm_allocate_contiguous_memory(rt::Context& c) { ret(c, contiguous(arg(c, 0), 0, 0xFFFFFFFFu, 0, 4), 4); }
// VOID MmFreeContiguousMemory(PVOID BaseAddress) (171)
// The address may be in either kernel window onto RAM: the XDK's Direct3D
// keeps a resource's data as a physical address and frees it as
// `Data | 0x80000000`, so the window's bits come off (before, such a free
// found no allocation and the memory leaked). Anything that isn't an
// allocation's base is logged once (the kernel would corrupt its page
// lists); a checked build (QILIN_CHECKED_MEMORY) stops there.
void mm_free_contiguous_memory(rt::Context& c) {
    const uint32_t a = arg(c, 0), base = a >= 0x80000000u ? a & (kPhysicalLimit - 1) : a;
    if (!vm().release(base)) {
        static std::string why;
        why = strf("MmFreeContiguousMemory(%08X): not contiguous memory's base", a);
#if defined(QILIN_CHECKED_BUILD)
        rt::trap(kernel_addr(171), why.c_str());
#else
        static bool said = false;
        if (!std::exchange(said, true)) std::fprintf(stderr, "qilin: %s (left alone; said once)\n", why.c_str());
#endif
    }
    ret(c, c.eax, 4);
}
// ULONG_PTR MmGetPhysicalAddress(PVOID BaseAddress) (173). Contiguous memory
// is backed by the same guest RAM at the flat address and in the two kernel
// memory windows.
void mm_get_physical_address(rt::Context& c) {
    const uint32_t addr = arg(c, 0);
    const uint64_t ram_size = std::min<uint64_t>(c.mem_size, memory_map().ram_size);
    uint32_t physical = addr;
    if (addr - rt::kRamCachedAlias < ram_size) {
        physical = addr - rt::kRamCachedAlias;
    } else if (addr >= rt::kRamWriteCombinedAlias && addr < rt::kMmioLo) {
        physical = addr - rt::kRamWriteCombinedAlias;
    }
    if (physical >= ram_size) {
        const auto page = virtual_memory().query(addr);
        if (page && page->state == VirtualMemory::kMemCommit)
            rt::trap(kernel_addr(173), "MmGetPhysicalAddress: committed virtual pages have no physical RAM mapping");
        return ret(c, 0, 4);
    }
    const auto page = vm().query(physical);
    ret(c, page && page->state != VirtualMemory::kMemCommit ? 0 : physical, 4);
}

// VOID MmPersistContiguousMemory(PVOID, SIZE_T, BOOLEAN) (178): keeps memory
// across a reboot into another title. Nothing to do.
void mm_persist_contiguous_memory(rt::Context& c) { ret(c, c.eax, 12); }

// VOID MmSetAddressProtect(PVOID BaseAddress, ULONG NumberOfBytes, ULONG
// NewProtect) (182): a range's page protection and caching (XAPI's
// XPhysicalProtect, for write-combined contiguous memory the GPU reads). The
// host's memory has no caching types and the runtime doesn't fault on
// access, so read-write with any caching (PAGE_NOCACHE 0x200,
// PAGE_WRITECOMBINE 0x400) changes nothing; anything that would make the
// range fault stops, since the runtime wouldn't.
void mm_set_address_protect(rt::Context& c) {
    const uint32_t protect = arg(c, 2), access = protect & 0xFF;
    if ((access != 0x04 && access != 0x40) || (protect & ~0x6FFu)) {
        static std::string why;
        why = strf("MmSetAddressProtect: protection %#x of %08X (%u bytes)", protect, arg(c, 0), arg(c, 1));
        rt::trap(kernel_addr(182), why.c_str());
    }
    ret(c, c.eax, 12);
}

// NTSTATUS MmQueryStatistics(PMM_STATISTICS) (181): Length (must be 36),
// TotalPhysicalPages, AvailablePages, VirtualMemoryBytesCommitted,
// VirtualMemoryBytesReserved, CachePagesCommitted, PoolPagesCommitted,
// StackPagesCommitted, ImagePagesCommitted.
void mm_query_statistics(rt::Context& c) {
    const uint32_t out = arg(c, 0);
    if (ld(c, out) != 36) {
        ret(c, kStatusInvalidParameter, 4);
        return;
    }
    const VirtualMemory& v = vm();
    const uint32_t page = VirtualMemory::kPage, total = memory_map().ram_size / page;
    const uint32_t image = v.lo() / page, stack = MemoryMap::kStackSize / page, kernel = (memory_map().ram_size - memory_map().stack_top()) / page;
    const VirtualMemory& vv = virtual_memory();
    const uint64_t committed_bytes = v.committed_bytes() + vv.committed_bytes();
    const uint32_t used = image + stack + kernel + uint32_t(committed_bytes / page);
    const uint32_t f[8] = {total, used < total ? total - used : 0, uint32_t(committed_bytes),
                           uint32_t(v.reserved_bytes() + vv.reserved_bytes()), 0, 0, stack, image};
    for (uint32_t k = 0; k < 8; ++k) st(c, out + 4 + 4 * k, f[k]);
    ret(c, kStatusSuccess, 4);
}

// ---------------------------------------------------------------- HAL
// VOID HalRegisterShutdownNotification(PHAL_SHUTDOWN_REGISTRATION, BOOLEAN Register) (47):
// the runtime never shuts the console down, so the routines never run.
void hal_register_shutdown_notification(rt::Context& c) { ret(c, c.eax, 8); }

// ---------------------------------------------------------------- dispatcher objects
// VOID KeInitializeDpc(PKDPC, PKDEFERRED_ROUTINE, PVOID DeferredContext) (107):
// Type (DpcObject 19), Inserted, DpcListEntry, DeferredRoutine (+0x0C),
// DeferredContext, SystemArgument1, SystemArgument2.
void ke_initialize_dpc(rt::Context& c) {
    const uint32_t dpc = arg(c, 0);
    rt::st16(mem(c), dpc, 19, 0);
    rt::st8(mem(c), dpc + 2, 0, 0);
    st(c, dpc + 4, 0);
    st(c, dpc + 8, 0);
    st(c, dpc + 0x0C, arg(c, 1));
    st(c, dpc + 0x10, arg(c, 2));
    ret(c, c.eax, 12);
}

// VOID KeInitializeTimerEx(PKTIMER, TIMER_TYPE) (113): a dispatcher header
// (Type 8 + TimerType, Size 10 dwords, not signalled, empty wait list), then
// DueTime, TimerListEntry, Dpc and Period, all clear.
void ke_initialize_timer_ex(rt::Context& c) {
    const uint32_t t = arg(c, 0);
    init_event(c, t, uint8_t(8 + arg(c, 1)), false);
    rt::st8(mem(c), t + 2, 10, 0);
    for (uint32_t k = 0x10; k < 0x28; k += 4) st(c, t + k, 0);
    ret(c, c.eax, 8);
}

// ---------------------------------------------------------------- settings
// NTSTATUS ExQueryNonVolatileSetting(ULONG ValueIndex, PULONG Type, PVOID Value,
//     ULONG ValueLength, PULONG ResultLength) (24): the console's EEPROM
// settings. The runtime has no console: a North American retail Xbox with
// factory settings, English, 60 Hz.
struct Setting {
    uint32_t index, value;
    const char* what;
};
// The audio setting (XC_AUDIO_FLAGS): stereo, or surround with Dolby
// Digital (2 | 0x10000) when the sound device takes 5.1, so the game and
// DirectSound's 3D calculator pan to the back speakers (set_audio_surround).
uint32_t g_audio_flags = 0;
uint32_t g_language = 1;  // XC_LANGUAGE_ENGLISH; the settings' [console] language
// XC_VIDEO_FLAGS_WIDESCREEN (0x10000) beside the 60 Hz flag: the game draws
// for a 16:9 screen (squeezed into its 640×480 frame, as on a 16:9 TV).
bool g_widescreen = false;
Setting kSettings[] = {
    {0x002, 0, "time zone bias"},        {0x007, 1, "language: English"},
    {0x008, 0x00400000, "video: 60 Hz"}, {0x009, 0, "audio: stereo"},
    {0x00A, 0, "parental control, games"}, {0x00B, 0, "parental control password"},
    {0x00C, 0, "parental control, movies"}, {0x011, 0, "misc flags: no auto power-down"},
    {0x012, 1, "DVD region 1"},          {0x103, 0x00400100, "AV region: NTSC-M"},
    {0x104, 1, "game region: North America"},
};
void ex_query_non_volatile_setting(rt::Context& c) {
    const uint32_t index = arg(c, 0), ptype = arg(c, 1), value = arg(c, 2), len = arg(c, 3), plen = arg(c, 4);
    const auto it = std::ranges::find(kSettings, index, &Setting::index);
    if (index == 0x009 && it != std::end(kSettings)) it->value = g_audio_flags;
    if (index == 0x007 && it != std::end(kSettings)) it->value = g_language;
    if (index == 0x008 && it != std::end(kSettings)) it->value = g_widescreen ? 0x00410000u : 0x00400000u;
    if (index == 0xFF) {
        // XC_MAX_OS: the whole user section of the settings, as the EEPROM
        // keeps it (XAPI's GetTimeZoneInformation reads the time zone from
        // it): checksum, time zone bias, standard and daylight names, their
        // change dates and biases, language, video and audio flags, parental
        // controls, and the network settings, 0x60 bytes. Built from the same
        // values the single settings return (misc flags at 0x58 and the DVD
        // region at 0x5C too); the time zone is UTC with no daylight saving,
        // and what has no single setting is zero.
        constexpr uint32_t kUserSection = 0x60;
        if (len < kUserSection) {
            ret(c, 0xC0000023, 20);  // STATUS_BUFFER_TOO_SMALL
            return;
        }
        auto setting = [](uint32_t i) {
            const auto s = std::ranges::find(kSettings, i, &Setting::index);
            return s != std::end(kSettings) ? s->value : 0u;
        };
        for (uint32_t k = 0; k < kUserSection; k += 4) st(c, value + k, 0);
        st(c, value + 0x30, g_language);
        st(c, value + 0x34, g_widescreen ? 0x00410000u : 0x00400000u);
        st(c, value + 0x38, g_audio_flags);
        st(c, value + 0x3C, setting(0x00A));
        st(c, value + 0x40, setting(0x00B));
        st(c, value + 0x44, setting(0x00C));
        st(c, value + 0x58, setting(0x011));
        st(c, value + 0x5C, setting(0x012));  // DVD region, as XC_DVD_REGION answers
        if (ptype) st(c, ptype, 3);  // REG_BINARY
        if (plen) st(c, plen, kUserSection);
        ret(c, kStatusSuccess, 20);
        return;
    }
    if (it == std::end(kSettings)) {
        static std::string why;
        why = strf("ExQueryNonVolatileSetting: setting %#x isn't modelled yet", index);
        rt::trap(kernel_addr(24), why.c_str());
    }
    if (len < 4) {
        ret(c, 0xC0000023, 20);  // STATUS_BUFFER_TOO_SMALL
        return;
    }
    if (ptype) st(c, ptype, 4);  // REG_DWORD
    st(c, value, it->value);
    if (plen) st(c, plen, 4);
    ret(c, kStatusSuccess, 20);
}

// ---------------------------------------------------------------- Rtl
// ULONG RtlNtStatusToDosError(NTSTATUS) (301): the Win32 error XAPI stores as
// the last error. As NT's: a customer code (bit 29) is returned as it is,
// severity 0xD is read as 0xC, and facilities 0xC001, 0x8007 and 0xC007 carry
// their Win32 error in the low word. Otherwise the table: NT's mapping for
// every status the runtime and its file system return. A status outside it
// stops the runtime (runtime.md), since NT maps most statuses to an error of
// their own and answering ERROR_MR_MID_NOT_FOUND for one it maps would hide a
// gap in the table.
struct StatusMap {
    uint32_t status, error;
};
constexpr StatusMap kDosErrors[] = {
    {0x00000000, 0},   {0x00000080, 128}, {0x000000C0, 737}, {0x00000102, 1460}, {0x00000103, 997},
    {0x40000000, 698}, {0x40000024, 721}, {0x40000025, 722}, {0x80000005, 234}, {0x80000006, 18}, {0xC0000001, 31},
    {0xC0000002, 1},   {0xC0000008, 6},   {0xC000000D, 87},  {0xC000000F, 2},   {0xC0000010, 1},
    {0xC0000011, 38},  {0xC0000017, 8},   {0xC0000018, 487}, {0xC0000022, 5},   {0xC0000023, 122},
    {0xC0000033, 123}, {0xC0000034, 2},   {0xC0000035, 183}, {0xC000003A, 3},   {0xC0000043, 32},
    {0xC000007F, 112}, {0xC00000A0, 487}, {0xC00000A2, 19}, {0xC00000BA, 5},   {0xC0000101, 145}, {0xC0000103, 267},
    {0xC0000120, 995}, {0xC0000005, 998},  // (a buffer outside guest memory: ERROR_NOACCESS)
    // Statuses the runtime returns only to a call made wrongly (too short a
    // buffer, a handle of another type, a mutant released by a thread that
    // doesn't own it, a thread resumed past its limit): XAPI turns them into
    // its last error like any other.
    {0xC0000004, 24},  {0xC0000024, 6},   {0xC0000046, 288}, {0xC0000047, 298}, {0xC000004A, 156},
    {0xC000004B, 5},   {0xC0000056, 5},  // (a file marked for deletion: ERROR_ACCESS_DENIED)
};
uint32_t dos_error(uint32_t status) {
    if (status & 0x20000000u) return status;  // customer-defined codes
    if ((status >> 28) == 0xD) status &= ~0x10000000u;
    const uint32_t facility = status >> 16;
    if (facility == 0xC001 || facility == 0x8007 || facility == 0xC007) return status & 0xFFFFu;
    const auto it = std::ranges::find(kDosErrors, status, &StatusMap::status);
    if (it == std::end(kDosErrors)) {
        static std::string why;
        why = strf("RtlNtStatusToDosError: status %08X isn't in the table yet", status);
        rt::trap(kernel_addr(301), why.c_str());
    }
    return it->error;
}
void rtl_nt_status_to_dos_error(rt::Context& c) { ret(c, dos_error(arg(c, 0)), 4); }

// VOID NtUserIoApcDispatcher(PVOID ApcContext, PIO_STATUS_BLOCK, ULONG Reserved)
// (232): the APC routine XAPI's ReadFileEx and WriteFileEx give the kernel.
// It calls the caller's completion routine (the APC context) with the Win32
// error (0 for success), the bytes transferred and the OVERLAPPED, whose
// first two fields are the I/O status block.
void nt_user_io_apc_dispatcher(rt::Context& c) {
    const uint32_t routine = arg(c, 0), iosb = arg(c, 1);
    const uint32_t status = ld(c, iosb), information = ld(c, iosb + 4);
    const uint32_t error = int32_t(status) >= 0 ? 0 : dos_error(status);
    sched::call_guest(c, routine, {error, information, iosb});
    ret(c, 0, 12);
}

// ---------------------------------------------------------------- timers
// BOOLEAN KeSetTimerEx(PKTIMER, LARGE_INTEGER DueTime, LONG Period, PKDPC) (150);
// KeSetTimer (149) is the same with no period. A negative due time is
// relative. They fire on the scheduler's clock (sched.cpp).
int64_t due_of(rt::Context& c) { return int64_t(uint64_t(arg(c, 2)) << 32 | arg(c, 1)); }
void ke_set_timer(rt::Context& c) { ret(c, sched::set_timer(c, arg(c, 0), due_of(c), 0, arg(c, 3)), 16); }
void ke_set_timer_ex(rt::Context& c) { ret(c, sched::set_timer(c, arg(c, 0), due_of(c), arg(c, 3), arg(c, 4)), 20); }
// BOOLEAN KeCancelTimer(PKTIMER) (97)
void ke_cancel_timer(rt::Context& c) { ret(c, sched::cancel_timer(c, arg(c, 0)) ? 1u : 0u, 4); }

struct KernelFn {
    const char* name;
    uint16_t arg_bytes;  // checked against the export table at registration
    HleFn fn;
};
// ---------------------------------------------------------------- strings
// ANSI_STRING / STRING: USHORT Length, USHORT MaximumLength, PCHAR Buffer.

// VOID RtlInitAnsiString(PANSI_STRING, PCSZ) (289)
void rtl_init_ansi_string(rt::Context& c) {
    const uint32_t s = arg(c, 0), src = arg(c, 1);
    uint32_t n = 0;
    if (src)
        while (n < 0xFFFE && rt::ld8(mem(c), src + n, 0)) ++n;
    rt::st16(mem(c), s, uint16_t(n), 0);
    rt::st16(mem(c), s + 2, uint16_t(src ? n + 1 : 0), 0);
    st(c, s + 4, src);
    ret(c, c.eax, 8);
}

// VOID RtlInitUnicodeString(PUNICODE_STRING, PCWSTR) (290)
void rtl_init_unicode_string(rt::Context& c) {
    const uint32_t s = arg(c, 0), src = arg(c, 1);
    uint32_t n = 0;
    if (src)
        while (n < 0xFFFC && rt::ld16(mem(c), src + n, 0)) n += 2;
    rt::st16(mem(c), s, uint16_t(n), 0);
    rt::st16(mem(c), s + 2, uint16_t(src ? n + 2 : 0), 0);
    st(c, s + 4, src);
    ret(c, c.eax, 8);
}

// VOID RtlFreeAnsiString(PANSI_STRING) (286) and RtlFreeUnicodeString (287).
void rtl_free_counted_string(rt::Context& c) {
    const uint32_t s = arg(c, 0);
    if (const uint32_t address = ld(c, s + 4)) sched::free_pool(address);
    st(c, s, 0);
    st(c, s + 4, 0);
    ret(c, c.eax, 4);
}

void copy_string_bytes(const rt::Mem& m, uint32_t dst, uint32_t src, uint32_t size) {
    if (!size) return;
    rt::check(m, src, size, 0);
    rt::check(m, dst, size, 0);
    rt::traced(dst, size);
    std::memmove(m.base + dst, m.base + src, size);
}

template <bool Wide>
void rtl_copy_string(rt::Context& c) {
    const rt::Mem m = mem(c);
    const uint32_t d = arg(c, 0), s = arg(c, 1);
    uint32_t count = 0;
    if (s) {
        const uint32_t max = rt::ld16(m, d + 2, 0);
        count = std::min<uint32_t>(rt::ld16(m, s, 0), max);
        if constexpr (Wide) count &= ~1u;
        const uint32_t dst = ld(c, d + 4);
        copy_string_bytes(m, dst, ld(c, s + 4), count);
        // NT ends the copy with a NUL where there's room past it, the ANSI
        // string's as the Unicode one's (RtlAppendStringToString doesn't).
        if constexpr (Wide) {
            if (count + 2 <= max) rt::st16(m, dst + count, 0, 0);
        } else {
            if (count < max) rt::st8(m, dst + count, 0, 0);
        }
    }
    rt::st16(m, d, uint16_t(count), 0);
    ret(c, c.eax, 8);
}

template <bool Wide>
uint32_t append_string(rt::Context& c, uint32_t d, uint32_t src, uint32_t bytes) {
    constexpr uint32_t buffer_too_small = 0xC0000023;
    if (!bytes) return kStatusSuccess;
    const rt::Mem m = mem(c);
    const uint32_t n = rt::ld16(m, d, 0), max = rt::ld16(m, d + 2, 0);
    const uint32_t total = n + bytes;
    if (total > max) return buffer_too_small;
    const uint32_t dst = ld(c, d + 4);
    copy_string_bytes(m, dst + n, src, bytes);
    if constexpr (Wide) {
        if (total + 2 <= max) rt::st16(m, dst + total, 0, 0);
    }
    rt::st16(m, d, uint16_t(total), 0);
    return kStatusSuccess;
}

template <bool Wide>
void rtl_append_string(rt::Context& c) {
    const uint32_t d = arg(c, 0), s = arg(c, 1);
    ret(c, append_string<Wide>(c, d, ld(c, s + 4), rt::ld16(mem(c), s, 0)), 8);
}

void rtl_append_unicode_to_string(rt::Context& c) {
    const rt::Mem m = mem(c);
    const uint32_t d = arg(c, 0), src = arg(c, 1);
    if (!src) return ret(c, kStatusSuccess, 8);
    const uint32_t current = rt::ld16(m, d, 0), capacity = rt::ld16(m, d + 2, 0);
    const uint32_t room = capacity >= current ? capacity - current : 0;
    uint32_t bytes = 0;
    while (bytes <= room && rt::ld16(m, src + bytes, 0)) bytes += 2;
    ret(c, append_string<true>(c, d, src, bytes), 8);
}

uint16_t upper_string_char(uint16_t ch) {
    return ch >= 'a' && ch <= 'z' ? uint16_t(ch - ('a' - 'A')) : ch;
}

template <bool Wide, bool Equal>
void rtl_compare_string(rt::Context& c) {
    const rt::Mem m = mem(c);
    const uint32_t a = arg(c, 0), b = arg(c, 1);
    const uint32_t na = rt::ld16(m, a, 0), nb = rt::ld16(m, b, 0);
    int32_t difference = int32_t(na) - int32_t(nb);
    if constexpr (Equal) {
        if (difference) return ret(c, c.eax & ~0xFFu, 12);
    }
    const bool fold = (arg(c, 2) & 0xFFu) != 0;
    constexpr uint32_t width = Wide ? 2 : 1;
    const uint32_t pa = ld(c, a + 4), pb = ld(c, b + 4);
    for (uint32_t remaining = std::min(na, nb) / width, i = 0; i < remaining; ++i) {
        const uint32_t offset = i * width;
        uint16_t x = Wide ? rt::ld16(m, pa + offset, 0) : rt::ld8(m, pa + offset, 0);
        uint16_t y = Wide ? rt::ld16(m, pb + offset, 0) : rt::ld8(m, pb + offset, 0);
        if (fold) {  // RtlUpperChar / RtlUpcaseUnicodeChar: the order puts "_" after "A", as the kernel's does
            x = upper_string_char(x);
            y = upper_string_char(y);
        }
        if (x != y) {
            difference = int32_t(x) - int32_t(y);
            break;
        }
    }
    if constexpr (Equal) ret(c, (c.eax & ~0xFFu) | uint32_t(difference == 0), 12);
    else ret(c, uint32_t(difference), 12);
}

void rtl_create_unicode_string(rt::Context& c) {
    const rt::Mem m = mem(c);
    const uint32_t d = arg(c, 0), src = arg(c, 1);
    constexpr uint32_t max_chars_bytes = 0xFFFC;
    uint32_t bytes = 0, buffer = 0;
    if (src) {
        while (bytes <= max_chars_bytes && rt::ld16(m, src + bytes, 0)) bytes += 2;
        if (bytes <= max_chars_bytes) buffer = sched::allocate_pool(bytes + 2);
    }
    if (buffer) {
        copy_string_bytes(m, buffer, src, bytes + 2);
        rt::st16(m, d, uint16_t(bytes), 0);
        rt::st16(m, d + 2, uint16_t(bytes + 2), 0);
        st(c, d + 4, buffer);
    }
    ret(c, (c.eax & ~0xFFu) | uint32_t(buffer != 0), 8);
}

bool string_integer_base(uint32_t base) {
    return base == 2 || base == 8 || base == 10 || base == 16;
}

void rtl_integer_to_unicode_string(rt::Context& c) {
    const rt::Mem m = mem(c);
    uint32_t value = arg(c, 0), base = arg(c, 1);
    const uint32_t d = arg(c, 2);
    if (!base) base = 10;
    if (!string_integer_base(base)) return ret(c, kStatusInvalidParameter, 12);
    char digits[32];
    uint32_t count = 0;
    do {
        digits[count++] = "0123456789ABCDEF"[value % base];
        value /= base;
    } while (value);
    const uint32_t bytes = count * 2;
    rt::st16(m, d, uint16_t(bytes), 0);
    if (bytes + 2 > rt::ld16(m, d + 2, 0)) return ret(c, 0x80000005, 12);
    const uint32_t dst = ld(c, d + 4);
    for (uint32_t i = 0; i < count; ++i) rt::st16(m, dst + 2 * i, uint16_t(digits[count - 1 - i]), 0);
    rt::st16(m, dst + bytes, 0, 0);
    ret(c, kStatusSuccess, 12);
}

void rtl_unicode_string_to_integer(rt::Context& c) {
    const rt::Mem m = mem(c);
    const uint32_t s = arg(c, 0), out = arg(c, 2);
    uint32_t base = arg(c, 1);
    if (base && !string_integer_base(base)) return ret(c, kStatusInvalidParameter, 12);
    if (!out) return ret(c, 0xC0000005, 12);
    const uint32_t count = rt::ld16(m, s, 0) / 2, src = ld(c, s + 4);
    const auto read = [&](uint32_t i) { return rt::ld16(m, src + 2 * i, 0); };
    uint32_t i = 0;
    while (i < count && read(i) <= ' ' && read(i) != 0) ++i;
    bool negative = false;
    if (i < count && (read(i) == '-' || read(i) == '+')) negative = read(i++) == '-';
    if (!base) {
        base = 10;
        if (i + 1 < count && read(i) == '0') {
            switch (read(i + 1)) {
                case 'x': base = 16; i += 2; break;
                case 'o': base = 8; i += 2; break;
                case 'b': base = 2; i += 2; break;
            }
        }
    }
    uint32_t value = 0;
    for (; i < count; ++i) {
        const uint16_t ch = upper_string_char(read(i));
        const uint32_t digit = ch >= '0' && ch <= '9' ? uint32_t(ch - '0')
                             : ch >= 'A' && ch <= 'F' ? uint32_t(ch - 'A' + 10) : 16u;
        if (digit >= base) break;
        value = value * base + digit;
    }
    st(c, out, negative ? 0u - value : value);
    ret(c, kStatusSuccess, 12);
}

// NTSTATUS RtlUnicodeStringToAnsiString(PANSI_STRING Dest, PUNICODE_STRING Src,
//     BOOLEAN AllocateDestinationString) (308)
// The Xbox kernel's code page is Latin-1: characters below 0x100 map to
// their byte, the rest to '?'. The result is NUL-terminated, and a buffer
// too short takes what fits with STATUS_BUFFER_OVERFLOW.
void rtl_unicode_string_to_ansi_string(rt::Context& c) {
    const uint32_t d = arg(c, 0), sp = arg(c, 1);
    const uint32_t chars = rt::ld16(mem(c), sp, 0) / 2u, src = ld(c, sp + 4);
    uint32_t max, buf;
    if (arg(c, 2) & 0xFF) {
        max = chars + 1;
        buf = sched::allocate_pool(max);
        if (!buf) return ret(c, kStatusNoMemory, 12);
        rt::st16(mem(c), d + 2, uint16_t(max), 0);
        st(c, d + 4, buf);
    } else {
        max = rt::ld16(mem(c), d + 2, 0);
        buf = ld(c, d + 4);
    }
    uint32_t status = 0, with_nul = chars + 1;
    if (with_nul > max) {
        if (max == 0) {
            ret(c, 0x80000005, 12);
            return;
        }
        status = 0x80000005;  // STATUS_BUFFER_OVERFLOW
        with_nul = max;
    }
    const uint32_t n = with_nul - 1;
    for (uint32_t k = 0; k < n; ++k) {
        const uint16_t w = rt::ld16(mem(c), src + 2 * k, 0);
        rt::st8(mem(c), buf + k, w < 0x100 ? uint8_t(w) : uint8_t('?'), 0);
    }
    rt::st8(mem(c), buf + n, 0, 0);
    rt::st16(mem(c), d, uint16_t(n), 0);
    ret(c, status, 12);
}

// SIZE_T RtlCompareMemoryUlong(PVOID Source, SIZE_T Length, ULONG Pattern) (271):
// the bytes from the start, in whole ULONGs, that equal the pattern.
void rtl_compare_memory_ulong(rt::Context& c) {
    const uint32_t src = arg(c, 0), len = arg(c, 1) & ~3u, pat = arg(c, 2);
    uint32_t k = 0;
    while (k < len && ld(c, src + k) == pat) k += 4;
    ret(c, k, 12);
}

// VOID RtlRaiseException(PEXCEPTION_RECORD) (302): the guest's own exception
// dispatch isn't modelled; stop with the code it raised.
void rtl_raise_exception(rt::Context& c) {
    static std::string why;
    why = strf("RtlRaiseException: guest raised exception %08X at %08X", ld(c, arg(c, 0)), ld(c, arg(c, 0) + 12));
    rt::trap(0, why.c_str());
}

// ULONGLONG KeQueryInterruptTime(void) (125): 100 ns ticks since boot.
void ke_query_interrupt_time(rt::Context& c) {
    const uint64_t ticks = sched::interrupt_time();
    c.edx = uint32_t(ticks >> 32);
    ret(c, uint32_t(ticks), 0);
}

// VOID KeQuerySystemTime(PLARGE_INTEGER) (128): 100 ns since 1601, UTC.
void ke_query_system_time(rt::Context& c) {
    rt::st64(mem(c), arg(c, 0), uint64_t(clock::system_time()), 0);
    ret(c, c.eax, 4);
}

// TIME_FIELDS: Year, Month (1-12), Day, Hour, Minute, Second, Millisecond,
// Weekday (0 Sunday), each a SHORT. Times are 100 ns since 1601-01-01, a
// Monday, in the proleptic Gregorian calendar.
constexpr int64_t kTicksPerMs = 10000, kMsPerDay = 86400000;
// Days from 1601-01-01 to the given date (Howard Hinnant's civil-days algorithm, shifted).
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = unsigned(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + int64_t(doe) - 584694;  // 584694: 0000-03-01 to 1601-01-01
}

// VOID RtlTimeToTimeFields(PLARGE_INTEGER Time, PTIME_FIELDS) (305)
void rtl_time_to_time_fields(rt::Context& c) {
    const rt::Mem m = mem(c);
    // A time before 1601 (a FILETIME never set, a damaged save's) reads as
    // 1601-01-01: the console's gives meaningless fields, not a stop.
    const int64_t t = std::max<int64_t>(0, int64_t(rt::ld64(m, arg(c, 0), 0)));
    const uint32_t f = arg(c, 1);
    const int64_t ms = t / kTicksPerMs, days = ms / kMsPerDay;
    const uint32_t in_day = uint32_t(ms % kMsPerDay);
    // Civil date from days since 1601-01-01 (the same algorithm, inverted).
    const int64_t z = days + 584694;
    const int64_t era = z / 146097;
    const unsigned doe = unsigned(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned day = doy - (153 * mp + 2) / 5 + 1, month = mp < 10 ? mp + 3 : mp - 9;
    const int64_t year = int64_t(yoe) + era * 400 + (month <= 2);
    rt::st16(m, f + 0, uint16_t(year), 0);
    rt::st16(m, f + 2, uint16_t(month), 0);
    rt::st16(m, f + 4, uint16_t(day), 0);
    rt::st16(m, f + 6, uint16_t(in_day / 3600000), 0);
    rt::st16(m, f + 8, uint16_t(in_day / 60000 % 60), 0);
    rt::st16(m, f + 10, uint16_t(in_day / 1000 % 60), 0);
    rt::st16(m, f + 12, uint16_t(in_day % 1000), 0);
    rt::st16(m, f + 14, uint16_t((days + 1) % 7), 0);  // 1601-01-01 was a Monday
    ret(c, c.eax, 8);
}

// BOOLEAN RtlTimeFieldsToTime(PTIME_FIELDS, PLARGE_INTEGER Time) (304):
// FALSE, and nothing stored, for fields that aren't a date and time.
void rtl_time_fields_to_time(rt::Context& c) {
    const rt::Mem m = mem(c);
    const uint32_t f = arg(c, 0);
    auto field = [&](uint32_t k) { return int32_t(int16_t(rt::ld16(m, f + 2 * k, 0))); };
    const int32_t year = field(0), month = field(1), day = field(2), hour = field(3), minute = field(4), second = field(5), milli = field(6);
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (year < 1601 || year >= 30828 || month < 1 || month > 12 || day < 1 || day > kDays[month - 1] + (month == 2 && leap) ||
        hour < 0 || hour > 23 ||
        minute < 0 || minute > 59 || second < 0 || second > 59 || milli < 0 || milli > 999) {
        ret(c, 0, 8);
        return;
    }
    const int64_t days = days_from_civil(year, unsigned(month), unsigned(day));
    const int64_t ms = days * kMsPerDay + int64_t(hour) * 3600000 + minute * 60000 + second * 1000 + milli;
    rt::st64(m, arg(c, 1), uint64_t(ms * kTicksPerMs), 0);
    ret(c, 1, 8);
}

// ---------------------------------------------------------------- XBE sections
// XBEIMAGE_SECTION: Flags, VirtualAddress, VirtualSize, FileAddress, FileSize,
// SectionName, SectionReferenceCount (+0x18), HeadSharedPageReferenceCount
// (+0x1C), TailSharedPageReferenceCount (+0x20) — the last two point at
// USHORT counts of the sections using the first and last pages.
std::vector<DemandSection>& demand_sections() {
    static std::vector<DemandSection> d;
    return d;
}
const DemandSection* demand_section(uint32_t header) {
    for (const DemandSection& d : demand_sections())
        if (d.header == header) return &d;
    return nullptr;
}
void shared_pages(rt::Context& c, uint32_t header, int delta) {
    const uint32_t head = ld(c, header + 0x1C), tail = ld(c, header + 0x20);
    rt::st16(mem(c), head, uint16_t(rt::ld16(mem(c), head, 0) + delta), 0);
    if (tail != head) rt::st16(mem(c), tail, uint16_t(rt::ld16(mem(c), tail, 0) + delta), 0);
}

// NTSTATUS XeLoadSection(PXBEIMAGE_SECTION) (327): the first load reads the
// section's file data in and zeroes the rest of its virtual size.
void xe_load_section(rt::Context& c) {
    const uint32_t h = arg(c, 0);
    const uint32_t count = ld(c, h + 0x18);
    if (count == 0) {
        const DemandSection* d = demand_section(h);
        if (!d) {
            static std::string why;
            why = strf("XeLoadSection: %08X isn't one of the XBE's section headers", h);
            rt::trap(0, why.c_str());
        }
        rt::check(mem(c), d->va, d->vsize, 0);
        std::memset(c.mem + d->va, 0, d->vsize);
        std::memcpy(c.mem + d->va, d->bytes.data(), d->bytes.size());  // (a preloaded section never gets here: its count starts at 1)
        shared_pages(c, h, +1);
    }
    st(c, h + 0x18, count + 1);
    ret(c, 0, 4);
}

// NTSTATUS XeUnloadSection(PXBEIMAGE_SECTION) (328): the last unload frees
// the section's pages; here its memory goes back to zero.
void xe_unload_section(rt::Context& c) {
    const uint32_t h = arg(c, 0);
    const uint32_t count = ld(c, h + 0x18);
    if (count == 0) {
        ret(c, 0xC000000D, 4);  // STATUS_INVALID_PARAMETER
        return;
    }
    if (count == 1) {
        if (const DemandSection* d = demand_section(h)) std::memset(c.mem + d->va, 0, d->vsize);
        shared_pages(c, h, -1);
    }
    st(c, h + 0x18, count - 1);
    ret(c, 0, 4);
}

// ---------------------------------------------------------------- IRQL
// The current IRQL is the KPCR's Irql byte (+0x24), which XAPI reads
// directly. At DISPATCH_LEVEL and above nothing preempts the running code
// and DPCs wait; lowering it below runs what waited (sched.cpp).
constexpr uint8_t kDispatchLevel = 2;
uint8_t irql(const rt::Context& c) { return rt::ld8(mem(c), c.fs_base + 0x24, 0); }
void set_irql(const rt::Context& c, uint8_t v) { rt::st8(mem(c), c.fs_base + 0x24, v, 0); }

// KIRQL FASTCALL KfRaiseIrql(KIRQL NewIrql) (160): NewIrql in cl.
void kf_raise_irql(rt::Context& c) {
    const uint8_t old = irql(c), to = uint8_t(c.ecx);
    if (to < old) rt::trap(0, "KfRaiseIrql: lowering the IRQL (a bug check on the Xbox)");
    set_irql(c, to);
    ret(c, (c.eax & ~0xFFu) | old, 0);
}
// VOID FASTCALL KfLowerIrql(KIRQL NewIrql) (161)
void kf_lower_irql(rt::Context& c) {
    const uint8_t to = uint8_t(c.ecx);
    if (to > irql(c)) rt::trap(0, "KfLowerIrql: raising the IRQL (a bug check on the Xbox)");
    set_irql(c, to);
    ret(c, c.eax, 0);
    if (to < kDispatchLevel && rt::g_preempt.load()) rt::preempt();
}
// KIRQL KeRaiseIrqlToDpcLevel(VOID) (129)
void ke_raise_irql_to_dpc_level(rt::Context& c) {
    const uint8_t old = irql(c);
    if (old > kDispatchLevel) rt::trap(0, "KeRaiseIrqlToDpcLevel: called above DISPATCH_LEVEL");
    set_irql(c, kDispatchLevel);
    ret(c, (c.eax & ~0xFFu) | old, 0);
}

// ---------------------------------------------------------------- performance counter
// LARGE_INTEGER KeQueryPerformanceCounter(VOID) (126) and
// KeQueryPerformanceFrequency(VOID) (127), in edx:eax: what XAPI's
// QueryPerformanceCounter and QueryPerformanceFrequency call in builds that
// don't read rdtsc themselves. The counter is the console's ACPI timer,
// 3.375 MHz; every caller divides by the frequency, so only the two agreeing
// matters. It runs off the time-stamp counter, so the time the game stood
// still under the settings menu is taken off it too, and with virtual time
// each read costs at least one ACPI tick. Samples advance strictly (some
// titles expect it): two host reads inside one ACPI tick wait, a bounded
// time, for its next tick.
constexpr uint64_t kPerformanceHz = 3375000, kTscHz = 733333333;
constexpr std::chrono::nanoseconds kPerformanceCounterCost{300};
uint64_t performance_counter_ticks() {
    const uint64_t t = tsc_now();
    return t / kTscHz * kPerformanceHz + t % kTscHz * kPerformanceHz / kTscHz;
}
void ke_query_performance_counter(rt::Context& c) {
    const bool virt = clock::is_virtual();
    if (virt) clock::spend(kPerformanceCounterCost);
    uint64_t n = performance_counter_ticks();
    if (!virt) {
        static thread_local uint64_t previous = 0;
        if (n == previous) {
            const auto deadline = clock::Clock::now() + kPerformanceCounterCost;
            while (n == previous && clock::Clock::now() < deadline) n = performance_counter_ticks();
            if (n == previous) n = performance_counter_ticks();
        }
        previous = n;
    }
    c.edx = uint32_t(n >> 32);
    ret(c, uint32_t(n), 0);
}
void ke_query_performance_frequency(rt::Context& c) {
    c.edx = 0;
    ret(c, uint32_t(kPerformanceHz), 0);
}

// PVOID MmAllocateSystemMemory(SIZE_T NumberOfBytes, ULONG Protect) (167) and
// ULONG MmFreeSystemMemory(PVOID BaseAddress, SIZE_T NumberOfBytes) (172):
// pages from the kernel's own pool (XAPI's CopyFileEx takes its copy buffer
// here). Physical pages, so the same RAM as contiguous memory; the free
// answers the pages it gave back.
void mm_allocate_system_memory(rt::Context& c) { ret(c, contiguous(arg(c, 0), 0, 0xFFFFFFFFu, VirtualMemory::kPage, arg(c, 1)), 8); }
void mm_free_system_memory(rt::Context& c) {
    const uint32_t base = arg(c, 0), bytes = vm().region_size(base);
    if (!bytes) {
        static std::string why;
        why = strf("MmFreeSystemMemory: %08X isn't an allocation of MmAllocateSystemMemory", base);
        rt::trap(kernel_addr(172), why.c_str());
    }
    vm().release(base);
    ret(c, bytes / VirtualMemory::kPage, 8);
}

std::map<uint32_t, uint32_t> g_kernel_stacks;  // StackLimit -> StackBase

// ULONG MmQueryAllocationSize(PVOID BaseAddress) (180): the byte size of a
// page allocation (DirectSound accounts for and clears the whole of one made
// by MmAllocateContiguousMemoryEx with it, page padding included).
void mm_query_allocation_size(rt::Context& c) {
    const uint32_t addr = arg(c, 0);
    uint32_t base = addr;
    if (addr - rt::kRamCachedAlias < kPhysicalLimit) {
        base -= rt::kRamCachedAlias;
    } else if (addr >= rt::kRamWriteCombinedAlias && addr < rt::kMmioLo) {
        base -= rt::kRamWriteCombinedAlias;
    }
    uint32_t size = vm().region_size(base);
    if (!size && addr == base && g_kernel_stacks.contains(base)) {
        const uint32_t reservation = virtual_memory().region_size(base - VirtualMemory::kPage);
        if (reservation) size = reservation - VirtualMemory::kPage;
    }
    ret(c, size, 4);
}

// PVOID MmCreateKernelStack(ULONG NumberOfBytes, BOOLEAN DebuggerThread) (169):
// the stack's top; the page below its limit has no backing (a guard). A
// fiber allocator may subtract its size from the top to find the limit.
void mm_create_kernel_stack(rt::Context& c) {
    constexpr uint32_t page = VirtualMemory::kPage, read_write = 4;
    const uint32_t bytes = arg(c, 0);
    // Debugger stacks draw from devkit memory, which retail titles do not have.
    if (bytes == 0 || (arg(c, 1) & 0xFF)) return ret(c, 0, 8);
    const uint64_t committed = (uint64_t(bytes) + page - 1) & ~uint64_t(page - 1);
    VirtualMemory& v = virtual_memory();
    const uint32_t reservation = committed + page <= UINT32_MAX && physical_room(committed)
                                     ? v.reserve(0, uint32_t(committed + page), read_write, true)
                                     : 0;
    const uint32_t limit = reservation + page;
    if (!reservation || !v.commit(limit, uint32_t(committed), read_write)) {
        if (reservation) v.release(reservation);
        out_of_memory("MmCreateKernelStack", bytes);
        return ret(c, 0, 8);
    }
    const uint32_t top = limit + bytes;
    g_kernel_stacks.emplace(limit, top);
    ret(c, top, 8);
}

// VOID MmDeleteKernelStack(PVOID StackBase, PVOID StackLimit) (170)
void mm_delete_kernel_stack(rt::Context& c) {
    const uint32_t top = arg(c, 0), limit = arg(c, 1);
    const auto stack = g_kernel_stacks.find(limit);
    if (stack == g_kernel_stacks.end() || stack->second != top || !virtual_memory().release(limit - VirtualMemory::kPage)) {
        static std::string why;
        why = strf("MmDeleteKernelStack: %08X..%08X is not a live kernel stack", limit, top);
        rt::trap(kernel_addr(170), why.c_str());
    }
    g_kernel_stacks.erase(stack);
    ret(c, c.eax, 8);
}

// NTSTATUS RtlAnsiStringToUnicodeString(PUNICODE_STRING Dest, PSTRING Src,
//     BOOLEAN AllocateDestinationString) (260): XAPI's MultiByteToWideChar.
// The kernel's code page is Latin-1: each byte is its character. A
// destination too short for the string and its NUL gets nothing and
// STATUS_BUFFER_OVERFLOW.
void rtl_ansi_string_to_unicode_string(rt::Context& c) {
    const uint32_t d = arg(c, 0), sp = arg(c, 1);
    const uint32_t n = rt::ld16(mem(c), sp, 0), src = ld(c, sp + 4);
    const uint32_t bytes = 2 * n + 2;
    uint32_t buf;
    if (arg(c, 2) & 0xFF) {
        if (bytes > 0xFFFEu) return ret(c, kStatusInvalidParameter, 12);
        buf = sched::allocate_pool(bytes);
        if (!buf) return ret(c, kStatusNoMemory, 12);
        rt::st16(mem(c), d + 2, uint16_t(bytes), 0);
        st(c, d + 4, buf);
    } else {
        if (bytes > rt::ld16(mem(c), d + 2, 0)) return ret(c, 0x80000005, 12);  // STATUS_BUFFER_OVERFLOW
        buf = ld(c, d + 4);
    }
    for (uint32_t k = 0; k < n; ++k) rt::st16(mem(c), buf + 2 * k, rt::ld8(mem(c), src + k, 0), 0);
    rt::st16(mem(c), buf + 2 * n, 0, 0);
    rt::st16(mem(c), d, uint16_t(2 * n), 0);
    ret(c, kStatusSuccess, 12);
}

// VOID HalReturnToFirmware(FIRMWARE_REENTRY Routine) (49): the console
// restarts, into the dashboard or the title XLaunchNewImage named (XAPI
// passes HalQuickRebootRoutine, 2, and XapiBootToDash after the game's main
// returns). The runtime has nothing to restart into, so the run ends here,
// cleanly: the player shut down in order (shutdown_player) and the process
// left as the other ways out leave it, through std::exit.
void hal_return_to_firmware(rt::Context& c) {
    static constexpr const char* kRoutines[] = {"halt", "reboot", "quick reboot", "debugger reboot", "fatal error reboot"};
    const uint32_t routine = arg(c, 0);
    std::printf("qilin_run: the game left (HalReturnToFirmware: %s); the console would restart now\n",
                routine < std::size(kRoutines) ? kRoutines[routine] : "unknown routine");
    std::fflush(stdout);
    const int code = routine == 4 ? 1 : 0;
    shutdown_player(code);
    std::exit(code);
}

// VOID DbgBreakPoint(VOID) (5): where a program's own failed checks end, once it has printed what failed. The console
// would wait for a debugger there, so the run stops, naming the check and what was printed last.
void dbg_break_point(rt::Context& c) {
    rt::trap(kernel_addr(5), failed_check_text(rt::ld32(mem(c), c.esp, 0)).c_str());
}

// ULONG __cdecl DbgPrint(PCSTR Format, ...) (8): a message for a debugger. The caller takes its arguments off the stack.
void dbg_print(rt::Context& c) {
    std::string text = debug_print_text(c);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    for (char& ch : text)
        if (static_cast<unsigned char>(ch) < 0x20) ch = ' ';
    note_guest_message(text);
    static std::atomic<int> said{0};  // (the first few: a game may print in every frame)
    const int n = said.load() <= 20 ? ++said : 21;
    if (n <= 20) std::fprintf(stderr, "[guest] %s%s\n", text.c_str(), n == 20 ? " (what it prints after this isn't kept)" : "");
    ret(c, 0, 0);
}

// AvGetSavedDataAddress (2), AvSetSavedDataAddress (4): the display data a
// title keeps across a reboot; AvSendTVEncoderOption (3): the analog
// encoder's settings, which Vulkan's host display has no use for.
uint32_t g_saved_display_data = 0;
void av_get_saved_data_address(rt::Context& c) { ret(c, g_saved_display_data, 0); }
void av_set_saved_data_address(rt::Context& c) {
    g_saved_display_data = arg(c, 0);
    ret(c, c.eax, 4);
}
void av_send_tv_encoder_option(rt::Context& c) {
    const uint32_t option = arg(c, 1);
    if (option != 9 || arg(c, 3)) rt::trap(0, "AvSendTVEncoderOption: unsupported command");
    ret(c, c.eax, 16);
}

constexpr KernelFn kKernel[] = {
    {"DbgBreakPoint", 0, dbg_break_point},
    {"DbgPrint", 0, dbg_print},
    {"AvGetSavedDataAddress", 0, av_get_saved_data_address},
    {"AvSetSavedDataAddress", 4, av_set_saved_data_address},
    {"AvSendTVEncoderOption", 16, av_send_tv_encoder_option},
    {"KeQueryPerformanceCounter", 0, ke_query_performance_counter},
    {"KeQueryPerformanceFrequency", 0, ke_query_performance_frequency},
    {"MmAllocateSystemMemory", 8, mm_allocate_system_memory},
    {"MmCreateKernelStack", 8, mm_create_kernel_stack},
    {"MmDeleteKernelStack", 8, mm_delete_kernel_stack},
    {"MmFreeSystemMemory", 8, mm_free_system_memory},
    {"RtlAnsiStringToUnicodeString", 12, rtl_ansi_string_to_unicode_string},
    {"HalReturnToFirmware", 4, hal_return_to_firmware},
    {"KfRaiseIrql", 4, kf_raise_irql},
    {"KfLowerIrql", 4, kf_lower_irql},
    {"KeRaiseIrqlToDpcLevel", 0, ke_raise_irql_to_dpc_level},
    {"XeLoadSection", 4, xe_load_section},
    {"XeUnloadSection", 4, xe_unload_section},
    {"RtlInitAnsiString", 8, rtl_init_ansi_string},
    {"RtlInitUnicodeString", 8, rtl_init_unicode_string},
    {"RtlFreeAnsiString", 4, rtl_free_counted_string},
    {"RtlFreeUnicodeString", 4, rtl_free_counted_string},
    {"RtlCopyString", 8, rtl_copy_string<false>},
    {"RtlCopyUnicodeString", 8, rtl_copy_string<true>},
    {"RtlAppendStringToString", 8, rtl_append_string<false>},
    {"RtlAppendUnicodeStringToString", 8, rtl_append_string<true>},
    {"RtlAppendUnicodeToString", 8, rtl_append_unicode_to_string},
    {"RtlCompareString", 12, rtl_compare_string<false, false>},
    {"RtlCompareUnicodeString", 12, rtl_compare_string<true, false>},
    {"RtlEqualString", 12, rtl_compare_string<false, true>},
    {"RtlEqualUnicodeString", 12, rtl_compare_string<true, true>},
    {"RtlCreateUnicodeString", 8, rtl_create_unicode_string},
    {"RtlIntegerToUnicodeString", 12, rtl_integer_to_unicode_string},
    {"RtlUnicodeStringToInteger", 12, rtl_unicode_string_to_integer},
    {"RtlUnicodeStringToAnsiString", 12, rtl_unicode_string_to_ansi_string},
    {"RtlCompareMemoryUlong", 12, rtl_compare_memory_ulong},
    {"RtlRaiseException", 4, rtl_raise_exception},
    {"KeQueryInterruptTime", 0, ke_query_interrupt_time},
    {"KeQuerySystemTime", 4, ke_query_system_time},
    {"RtlTimeToTimeFields", 8, rtl_time_to_time_fields},
    {"RtlTimeFieldsToTime", 8, rtl_time_fields_to_time},
    {"RtlInitializeCriticalSection", 4, rtl_initialize_critical_section},
    {"RtlEnterCriticalSection", 4, rtl_enter_critical_section},
    {"RtlLeaveCriticalSection", 4, rtl_leave_critical_section},
    {"RtlTryEnterCriticalSection", 4, rtl_try_enter_critical_section},
    {"NtAllocateVirtualMemory", 20, nt_allocate_virtual_memory},
    {"NtFreeVirtualMemory", 12, nt_free_virtual_memory},
    {"NtQueryVirtualMemory", 8, nt_query_virtual_memory},
    {"MmAllocateContiguousMemoryEx", 20, mm_allocate_contiguous_memory_ex},
    {"MmAllocateContiguousMemory", 4, mm_allocate_contiguous_memory},
    {"MmFreeContiguousMemory", 4, mm_free_contiguous_memory},
    {"MmGetPhysicalAddress", 4, mm_get_physical_address},
    {"MmPersistContiguousMemory", 12, mm_persist_contiguous_memory},
    {"MmQueryAllocationSize", 4, mm_query_allocation_size},
    {"MmQueryStatistics", 4, mm_query_statistics},
    {"HalRegisterShutdownNotification", 8, hal_register_shutdown_notification},
    {"KeInitializeDpc", 12, ke_initialize_dpc},
    {"KeInitializeTimerEx", 8, ke_initialize_timer_ex},
    {"ExQueryNonVolatileSetting", 20, ex_query_non_volatile_setting},
    {"RtlNtStatusToDosError", 4, rtl_nt_status_to_dos_error},
    {"MmSetAddressProtect", 12, mm_set_address_protect},
    {"NtUserIoApcDispatcher", 12, nt_user_io_apc_dispatcher},
    {"KeSetTimer", 16, ke_set_timer},
    {"KeSetTimerEx", 20, ke_set_timer_ex},
    {"KeCancelTimer", 4, ke_cancel_timer},
};

}  // namespace

const KernelExport* kernel_export(std::string_view name) {
    for (uint32_t ord = 1; ord < 0x1000; ++ord)
        if (const KernelExport* e = kernel_export(ord); e && name == e->name) return e;
    return nullptr;
}

void init_kernel_data(rt::Context& c, uint32_t ordinal, uint32_t addr) {
    const rt::Mem m = mem(c);
    sched::set_data_export(ordinal, addr);
    switch (ordinal) {
        case 326: {  // XeImageFileName: an ANSI_STRING naming the running XBE, the string after it
            static constexpr char kName[] = "\\Device\\CdRom0\\default.xbe";
            const uint16_t n = uint16_t(sizeof kName - 1);
            rt::st16(m, addr, n, 0);
            rt::st16(m, addr + 2, uint16_t(n + 1), 0);
            st(c, addr + 4, addr + 8);
            for (uint16_t k = 0; k <= n; ++k) rt::st8(m, addr + 8 + k, uint8_t(kName[k]), 0);
            break;
        }
        case 40:  // HalDiskCachePartitionCount: the retail drive's three cache partitions
            st(c, addr, 3);
            break;
        case 357:  // IdexChannelObject: its queue of waiting requests (DeviceQueue.DeviceListHead) empty, a head that points
                   // at itself. XAPI's CancelIo walks it until it is back at the head: from zeros it never was.
            st(c, addr + 0x28, addr + 0x28);
            st(c, addr + 0x2C, addr + 0x28);
            break;
        default:  // the rest start as zero: no launch data (LaunchDataPage), retail hardware flags …
            break;
    }
}

namespace {
std::mutex g_message_lock;
std::string g_message;
}  // namespace
void note_guest_message(const std::string& text) {
    if (text.empty()) return;
    const std::lock_guard l(g_message_lock);
    g_message = text.substr(0, 400);
}
std::string failed_check_text(uint32_t caller) {
    const std::lock_guard l(g_message_lock);
    return strf("the game stopped itself at a failed check (DbgBreakPoint, called from %08X)", caller) +
           (g_message.empty() ? std::string() : "; its last message: " + g_message);
}

// What DbgPrint (8) was given, put together: the format, with its arguments in the usual conversions. A fault here would
// end the game over a message, so nothing is read that isn't there: RAM (at 0 and 0x80000000), and committed pages above.
namespace {
bool guest_byte(const rt::Context& c, uint32_t a, char& out) {
    const uint64_t ram = std::min<uint64_t>(c.mem_size, memory_map().ram_size);
    if (a >= rt::kRamCachedAlias && a - rt::kRamCachedAlias < ram) a -= rt::kRamCachedAlias;
    if (a >= ram) {
        const auto page = virtual_memory().query(a);
        if (!page || page->state != VirtualMemory::kMemCommit || page->protect == 0 || (page->protect & 0x101)) return false;  // (no access, guard)
    }
    out = char(rt::ld8(rt::Mem{c.mem, c.mem_size}, a, 0));
    return true;
}
std::string guest_text(const rt::Context& c, uint32_t a) {
    std::string text;
    for (char ch = 0; a && text.size() < 400 && guest_byte(c, a, ch) && ch; ++a) text += ch;
    return text;
}
}  // namespace
std::string debug_print_text(const rt::Context& c) {
    const std::string format = guest_text(c, arg(c, 0));
    std::string text;
    int next = 1;
    for (size_t i = 0; i < format.size() && text.size() < 400; ++i) {
        const size_t kind = format[i] == '%' ? format.find_first_not_of("-+ #0123456789.lh", i + 1) : std::string::npos;
        if (kind == std::string::npos) {
            text += format[i];
            continue;
        }
        const char k = format[kind];
        if (k == '%') text += '%';
        else if (std::string_view("diuxXpcs").find(k) == std::string_view::npos || next > 16) return text + format.substr(i);  // (how long that one is isn't known: the rest as it is)
        else {
            const uint32_t v = arg(c, next++);
            if (k == 's') text += v ? guest_text(c, v) : "(null)";
            else if (k == 'c') text += char(v);
            else if (k == 'd' || k == 'i') text += std::to_string(int32_t(v));
            else if (k == 'u') text += std::to_string(v);
            else text += strf(k == 'x' ? "%x" : k == 'X' ? "%X" : "%08X", v);
        }
        i = kind;
    }
    return text;
}

void set_demand_sections(std::vector<DemandSection> sections) { demand_sections() = std::move(sections); }

void preload_section(rt::Context& c, uint32_t header) {
    st(c, header + 0x18, 1);
    shared_pages(c, header, +1);
}

bool audio_surround() { return g_audio_flags != 0; }
void set_audio_surround(bool surround) { g_audio_flags = surround ? 0x00010002u : 0u; }
void set_console_language(uint32_t language) { g_language = language; }
uint32_t console_language() { return g_language; }
void set_console_widescreen(bool widescreen) { g_widescreen = widescreen; }

void register_kernel() {
    for (const KernelFn& k : kKernel) {
        const KernelExport* e = kernel_export(k.name);
        if (!e || e->data || e->arg_bytes != k.arg_bytes) {
            std::fprintf(stderr, "qilin: kernel replacement %s doesn't match the export table\n", k.name);
            std::abort();
        }
        register_hle(kernel_addr(e->ordinal), e->name, k.fn);
    }
    register_kernel_crypto();
    sched::register_kernel_sched();
}

// ---------------------------------------------------------------- KPCR
// fs points at the processor control region. Its first 0x1C bytes are the
// NT_TIB of the running thread (ExceptionList, StackBase, StackLimit, …,
// Self at +0x18); then SelfPcr (+0x1C), Prcb (+0x20, pointing at PrcbData),
// Irql (+0x24) and PrcbData (+0x28), whose first field is CurrentThread.
// KTHREAD: Header (0x10), MutantListHead, KernelTime, StackBase (+0x1C),
// StackLimit (+0x20), KernelStack (+0x24), TlsData (+0x28), State …
void init_main_thread(rt::Context& c, uint32_t kpcr, uint32_t kthread, uint32_t stack_top, uint32_t stack_size,
                      uint32_t tls_size) {
    std::memset(c.mem + kpcr, 0, 0x300);
    std::memset(c.mem + kthread, 0, kKThreadSize);
    st(c, kpcr + 0x00, 0xFFFFFFFFu);              // ExceptionList: the end of the chain
    st(c, kpcr + 0x04, stack_top);                // StackBase
    st(c, kpcr + 0x08, stack_top - stack_size);   // StackLimit
    st(c, kpcr + 0x18, kpcr);                     // NT_TIB.Self
    st(c, kpcr + 0x1C, kpcr);                     // SelfPcr
    st(c, kpcr + 0x20, kpcr + 0x28);              // Prcb
    st(c, kpcr + 0x28, kthread);                  // PrcbData.CurrentThread
    st(c, kthread + 0x1C, stack_top);             // StackBase
    st(c, kthread + 0x20, stack_top - stack_size);
    st(c, kthread + 0x28, tls_size ? stack_top - tls_size : 0);  // TlsData
    c.fs_base = kpcr;
}

uint32_t current_thread(const rt::Context& c) { return ld(c, c.fs_base + 0x28); }

}  // namespace qilin::host

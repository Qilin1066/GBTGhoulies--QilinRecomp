// The kernel's threads, waits, timers and DPCs (see sched.hpp).
//
// One mutex guards the scheduler. The guest thread holding the processor
// runs lifted code without it; it takes it to wait, signal, yield or be
// preempted. A clock thread keeps time: it ends waits whose time is up,
// fires timers, updates KeTickCount every millisecond, ends quanta, and
// when no guest thread runs, runs DPCs and hands the processor on.
//
// With virtual time (clock.hpp) there is no clock thread: the thread that
// leaves the processor idle moves the time on to the next wait's end or
// timer and does the clock's work itself, and lifted code's preemption
// points, which then always call preempt(), spend time and do it when
// something is due. Everything happens in an order the guest decides.
//
// Dispatcher objects stay in guest memory in the kernel's layout (the
// DISPATCHER_HEADER's Type and SignalState are what decide a wait), as
// XAPI and the game read them; who waits on what is kept here, so the
// headers' wait lists stay empty.
#include "sched.hpp"

#include <cerrno>
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#if !defined(_WIN32)
#include <cstdlib>
#include <functional>
#include <pthread.h>
#endif

#include "clock.hpp"
#include "fine_condition.hpp"
#include "host.hpp"
#include "kept_report.hpp"
#include "sent_messages.hpp"
#include "short_memory.hpp"
#include "strf.hpp"
#include "threads.hpp"
#include "time.hpp"
#include "trouble.hpp"

namespace qilin::rt {
void preempt();
}

namespace qilin::host::sched {
namespace {

rt::Mem mem(const rt::Context& c) { return rt::Mem{c.mem, c.mem_size}; }
uint32_t ld(const rt::Context& c, uint32_t a) { return rt::ld32(mem(c), a, 0); }
void st(const rt::Context& c, uint32_t a, uint32_t v) { rt::st32(mem(c), a, v, 0); }

constexpr uint32_t kStatusSuccess = 0, kStatusTimeout = 0x102, kStatusAbandoned = 0x80, kStatusNoYield = 0x40000024,
                   kStatusInvalidHandle = 0xC0000008, kStatusInvalidParameter = 0xC000000D, kStatusNoMemory = 0xC0000017,
                   kStatusTypeMismatch = 0xC0000024, kStatusMutantNotOwned = 0xC0000046, kStatusSemaphoreLimitExceeded = 0xC0000047,
                   kStatusSuspendCountExceeded = 0xC000004A, kStatusThreadTerminating = 0xC000004B,
                   kStatusUnsuccessful = 0xC0000001, kStatusUserApc = 0xC0;

// DISPATCHER_HEADER.Type
enum : uint8_t { kNotificationEvent = 0, kSynchronizationEvent = 1, kMutant = 2, kSemaphore = 5, kThreadObject = 6,
                 kNotificationTimer = 8, kSynchronizationTimer = 9 };

constexpr uint32_t kMutantOwner = 0x18, kMutantAbandoned = 0x1C;
constexpr uint32_t kSemaphoreLimit = 0x10;
// KTHREAD/ETHREAD fields this keeps: the header, StackBase (+0x1C),
// StackLimit (+0x20), TlsData (+0x28), Priority (+0x8C, the kernel's byte),
// and ETHREAD.UniqueThread (+0x12C), which GetCurrentThreadId reads.
constexpr uint32_t kThreadStackBase = 0x1C, kThreadStackLimit = 0x20, kThreadTls = 0x28, kThreadPriority = 0x8C,
                   kThreadUniqueId = 0x12C;
constexpr uint8_t kDispatchLevel = 2;
// The quantum: 20 ms, the Xbox kernel's (60 quantum units, 3 a clock tick
// of 1 ms).
constexpr auto kQuantum = std::chrono::milliseconds(20);
constexpr uint32_t kMaxWaitObjects = 64;

// A guest thread's host thread, detached. Lifted calls nest as deeply as
// the guest's, so off Windows it has a 16 MB stack (what Windows gives every
// thread of the desktop game): a std::thread gets the system's default,
// 512 KB on macOS, iPadOS and iOS, about 1 MB on Android, which the game's
// deepest calls can outgrow.
template <class F>
void start_host_thread(F body) {
#if !defined(_WIN32)
    auto* fn = new std::function<void()>(std::move(body));
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, size_t(16) << 20);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t id;
    const auto start = [](void* p) -> void* {
        std::unique_ptr<std::function<void()>> f(static_cast<std::function<void()>*>(p));
        guard_thread_stack();
        game_thread();
        (*f)();
        return nullptr;
    };
    int r = 0;
    do r = pthread_create(&id, &attr, start, fn);
    while (r == EAGAIN && wait_for_memory());
    pthread_attr_destroy(&attr);
    if (r != 0) {
        delete fn;
        std::fprintf(stderr, "qilin_run: can't start a thread (%s)\n", std::strerror(r));
        std::fflush(nullptr);
        std::abort();
    }
#else
    needed_thread([body = std::make_shared<F>(std::move(body))] {
        guard_thread_stack();
        (*body)();
    }).detach();
#endif
}

struct ThreadExit {};  // unwinds a terminated thread's host stack

struct Thread {
    uint32_t kthread = 0, id = 0;
    int priority = 8, increment = 0;  // the current priority; the base's increment over 8
    // The quantum whose end last lowered a boosted priority (each ends one step).
    Clock::time_point decayed_at{};
    bool running = false, terminated = false, ready = false;
    bool yielding = false;  // in yield_until: its wait ends when the processor would go idle
    bool pacing = false;    // in pace_until: its wait's end takes the processor from its own priority
    int suspend = 0;
    std::condition_variable cv;
    // A wait: the objects, any or all, until when; the status it ends with.
    bool waiting = false, wait_all = false;
    std::array<uint32_t, kMaxWaitObjects> objects;
    size_t object_count = 0;
    Clock::time_point deadline = Clock::time_point::max();
    uint32_t result = 0;
    std::vector<uint32_t> owned_mutants;
    // User-mode APCs queued to it (NtQueueApcThread): {routine, context, two
    // arguments}, run in order the next time it waits alertably in user mode.
    struct Apc {
        std::array<uint32_t, 4> args;
        uint32_t timer = 0;
    };
    std::deque<Apc> apcs;
    bool alertable = false;  // in such a wait now
    // The NT_TIB fields the processor's KPCR holds for the running thread.
    uint32_t exception_list = 0xFFFFFFFFu, stack_base = 0, stack_limit = 0;
    uint8_t irql = 0;  // the KPCR's Irql while it runs (switches happen below DISPATCH_LEVEL)
    rt::Context ctx{};  // a created thread's registers (the main thread's are the runtime's)
};

struct State {
    std::mutex mu;
    FineCondition clock_cv;  // (the clock's waits are a millisecond long while a thread runs: fine_condition.hpp)
    std::atomic<uint64_t> clock_looks{0};  // how often the clock thread woke
    Clock::time_point clock_until = Clock::time_point::min();  // what the clock thread waits for (min while it doesn't)
    std::vector<std::unique_ptr<Thread>> threads;
    Thread* current = nullptr;   // holding the processor
    Thread* prompt = nullptr;    // a frame's wait just over (pace_until): next at its priority
    bool dpc_running = false;    // the clock thread runs DPCs on an idle processor
    std::deque<Thread*> ready[32];
    std::vector<Thread*> waiting;
    std::deque<uint32_t> dpcs;   // queued KDPCs
    struct Timer {
        uint64_t due;            // interrupt time
        uint32_t period, dpc;    // ms
        Thread* apc_thread = nullptr;
        uint32_t apc_routine = 0, apc_context = 0;
    };
    std::map<uint32_t, Timer> timers;
    // The events, mutants, semaphores and timers NtCreate* made in the pool:
    // freed when the last handle and pointer reference is gone and nothing
    // waits on them, as the kernel deletes an unreferenced object. `kept`:
    // runtime code holds the object's address (dsound's notifications), so
    // it stays.
    struct ObjectReferences {
        uint32_t handles = 0, pointers = 0;
        bool kept = false;
    };
    std::map<uint32_t, ObjectReferences> object_references;
    Clock::time_point quantum_end;
    rt::Context* main = nullptr;
    GuestCall call = nullptr;
    rt::Context dpc_ctx{}, start_ctx{};  // DPCs' registers; a new thread's starting ones
    uint32_t tick_count = 0, thread_type = 0, event_type = 0, mutant_type = 0, semaphore_type = 0, timer_type = 0,
             file_type = 0;
    uint32_t next_id = 1;
    std::thread::id main_host;
    Clock::time_point start, next_ms;  // the clock's start (init_main); KeTickCount's last update
    bool idling = false;               // idle_advance is moving virtual time on
    void (*soon)() = nullptr;          // run_soon's
    // Kernel objects by handle: the object's guest address.
    std::map<uint32_t, uint32_t> handles;
    struct NamedObject {
        std::string key;
        uint32_t handles = 0;
        bool permanent = false;
    };
    std::map<std::string, uint32_t> named_objects;
    std::map<uint32_t, NamedObject> object_names;
    uint32_t next_handle = 0x40000;
    // The kernel's pool: chunks of contiguous memory, first fit.
    std::set<uint32_t> pool_direct;  // large blocks with their own reservations
    std::map<uint32_t, uint32_t> pool_free, pool_used;  // address → bytes
};
State& s() {
    static State* st = new State;  // never destroyed: threads may still wait on it at exit
    return *st;
}
thread_local Thread* t_self = nullptr;

// Virtual time: when the running thread next has something to do in
// preempt() (a wait's end, a timer, the quantum, the next tick), and
// whether a switch is wanted before then (a thread readied, a DPC queued).
std::atomic<Clock::rep> g_due{Clock::time_point::max().time_since_epoch().count()};
std::atomic<bool> g_switch{false};
void note_due(Clock::time_point t) {
    Clock::rep cur = g_due.load(std::memory_order_relaxed);
    const Clock::rep v = t.time_since_epoch().count();
    while (v < cur && !g_due.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
    }
}
void request_preempt() {
    rt::g_preempt.store(true);
    g_switch.store(true, std::memory_order_relaxed);
}

rt::Context& mc() { return *s().main; }
uint32_t kpcr() { return memory_map().kpcr(); }
uint8_t irql() { return rt::ld8(mem(mc()), kpcr() + 0x24, 0); }

// ------------------------------------------------------------ the processor
Thread* best_ready() {
    for (int p = 31; p >= 0; --p)
        if (!s().ready[p].empty()) return s().ready[p].front();
    return nullptr;
}

void ticks_go_on();

// Gives the processor to `t` (ready): the KPCR's thread fields become its.
void run(Thread* t) {
    auto& q = s().ready[t->priority];
    q.erase(std::find(q.begin(), q.end(), t));
    t->ready = false;
    s().current = t;
    t->running = true;
    const rt::Context& c = mc();
    st(c, kpcr() + 0x00, t->exception_list);
    st(c, kpcr() + 0x04, t->stack_base);
    st(c, kpcr() + 0x08, t->stack_limit);
    st(c, kpcr() + 0x28, t->kthread);
    rt::st8(mem(c), kpcr() + 0x24, t->irql, 0);
    s().quantum_end = clock::now() + kQuantum;
    note_due(s().quantum_end);
    if (!clock::is_virtual()) ticks_go_on();
    t->cv.notify_one();
}

// The clock thread woken before its next tick, if it has something to do by
// then: an end sooner than what it waits for, or a DPC to run on an idle
// processor. (Every switch woke it, twice: two system calls and another
// thread at the scheduler's lock, to find nothing due. The lock is held.)
void wake_clock(Clock::time_point due = Clock::time_point::max()) {
    if (due < s().clock_until || (!s().current && !s().dpcs.empty())) s().clock_cv.notify_one();
}

void make_ready(Thread* t);
void dispatch() {
    if (s().dpc_running) return;
    if (Thread* n = best_ready()) {
        run(n);
        return;
    }
    s().current = nullptr;
    // Nothing else to run: a thread giving way (yield_until) has the
    // processor back now rather than at its deadline. DPCs first: the
    // clock thread runs them on an idle processor, then dispatches again.
    // (Real time only: under virtual time yield_until is a plain wait.)
    if (!s().dpcs.empty()) return;
    for (auto it = s().waiting.begin(); it != s().waiting.end(); ++it) {
        Thread* t = *it;
        if (!t->yielding || t->suspend) continue;
        t->yielding = false;
        t->result = kStatusTimeout;
        t->waiting = false;
        s().waiting.erase(it);
        make_ready(t);
        return;
    }
}

void make_ready(Thread* t) {
    if (t->terminated || t->ready || t->running || t->suspend) return;
    s().ready[t->priority].push_back(t);
    t->ready = true;
    if (!s().current) dispatch();
    else if (t->priority > s().current->priority) request_preempt();
    wake_clock();
}

void idle_advance(std::unique_lock<std::mutex>& lk);

// Until it is `me`'s turn. The first thread has the window: while another
// guest thread has the processor and stands in the graphics driver or the
// system, what those send the window is answered (sent_messages.hpp).
void wait_for_turn(Thread* me, std::unique_lock<std::mutex>& lk) {
    const auto ready = [me] { return me->running; };
    if (me == s().threads.front().get()) wait_answering(me->cv, lk, ready);
    else me->cv.wait(lk, ready);
}

// The running thread gives up the processor; returns when it has it again.
void switch_out(Thread* me, std::unique_lock<std::mutex>& lk) {
    me->exception_list = ld(mc(), kpcr());
    me->irql = irql();
    me->running = false;
    if (s().current == me) {
        s().current = nullptr;
        dispatch();
    }
    if (clock::is_virtual() && !s().current) idle_advance(lk);
    wake_clock(me->waiting ? me->deadline : Clock::time_point::max());
    wait_for_turn(me, lk);
    set_current(&(me == s().threads.front().get() ? mc() : me->ctx));
}

// ------------------------------------------------------------ objects
uint8_t type_of(uint32_t o) { return rt::ld8(mem(mc()), o, 0); }
int32_t state_of(uint32_t o) { return int32_t(ld(mc(), o + 4)); }
bool is_event_type(uint8_t type) { return type == kNotificationEvent || type == kSynchronizationEvent; }
void set_state(uint32_t o, int32_t v) { st(mc(), o + 4, uint32_t(v)); }

bool signalled(uint32_t o, const Thread* t) {
    if (type_of(o) == kMutant) return state_of(o) > 0 || ld(mc(), o + kMutantOwner) == t->kthread;
    return state_of(o) > 0;
}
// What a satisfied wait does to the object: abandoned mutants report it.
uint32_t acquire(uint32_t o, Thread* t) {
    switch (type_of(o)) {
        case kSynchronizationEvent: case kSynchronizationTimer: set_state(o, 0); break;
        case kSemaphore: set_state(o, state_of(o) - 1); break;
        case kMutant: {
            const int32_t prev = state_of(o);
            set_state(o, prev - 1);
            if (prev > 0) {
                st(mc(), o + kMutantOwner, t->kthread);
                t->owned_mutants.push_back(o);
            }
            if (rt::ld8(mem(mc()), o + kMutantAbandoned, 0)) {
                rt::st8(mem(mc()), o + kMutantAbandoned, 0, 0);
                return kStatusAbandoned;
            }
            break;
        }
        default: break;  // notification events and timers, threads: stay signalled
    }
    return 0;
}
// A wait is satisfied: any, the first signalled (STATUS_WAIT_0 + index); all, every one.
std::optional<uint32_t> try_satisfy(Thread* t) {
    const auto objects = std::span(t->objects).first(t->object_count);
    if (t->wait_all) {
        for (uint32_t o : objects)
            if (!signalled(o, t)) return std::nullopt;
        uint32_t extra = 0;
        for (uint32_t o : objects) extra |= acquire(o, t);
        return objects.empty() ? std::nullopt : std::optional<uint32_t>(extra);
    }
    for (size_t i = 0; i < objects.size(); ++i)
        if (signalled(objects[i], t)) return acquire(objects[i], t) + uint32_t(i);
    return std::nullopt;
}
int priority_for(int increment);
// The kernel's priority boost: a thread whose wait something satisfies runs
// at its base priority plus the signaller's increment (KeSetEvent's, 1 for
// NtSetEvent's EVENT_INCREMENT), up to 15, if that's higher than it has;
// each quantum it then ends running takes one step off, down to its base
// (decay). So a thread woken by another of its own priority runs at once:
// the game's file thread, woken for each read by a thread that then polls
// for the result without waiting, gets the processor as on the console.
void boost(Thread* t, int increment) {
    const int base = priority_for(t->increment);
    const int p = std::min(base + increment, 15);
    if (increment <= 0 || base >= 16 || p <= t->priority) return;
    t->priority = p;
    rt::st8(mem(mc()), t->kthread + kThreadPriority, uint8_t(p), 0);
}
// A boosted thread's quantum ends: one step back towards its base.
void decay(Thread* t) {
    if (t->decayed_at == s().quantum_end) return;
    t->decayed_at = s().quantum_end;
    if (t->priority <= priority_for(t->increment)) return;
    --t->priority;
    rt::st8(mem(mc()), t->kthread + kThreadPriority, uint8_t(t->priority), 0);
}

// Something was signalled (with the signaller's priority increment): waits
// it satisfies end, in the order they began.
void signalled_changed(int increment = 0) {
    for (bool again = true; again;) {
        again = false;
        for (auto it = s().waiting.begin(); it != s().waiting.end(); ++it) {
            Thread* t = *it;
            // A suspended waiter takes nothing (NT breaks its wait for the
            // suspension): a sync event set while it's suspended goes to
            // another waiter, or stays set, and it waits again on resume.
            if (t->suspend) continue;
            if (auto r = try_satisfy(t)) {
                t->result = *r;
                t->waiting = false;
                s().waiting.erase(it);
                boost(t, increment);
                make_ready(t);
                again = true;
                break;
            }
        }
    }
}

void delete_object_if_unused(uint32_t object);

// The calling guest thread waits (KeWaitForMultipleObjects's semantics).
// An alertable user-mode wait ends with STATUS_USER_APC when an APC is
// queued (or already is); the caller then runs them (deliver_apcs).
uint32_t wait_locked(std::unique_lock<std::mutex>& lk, std::span<const uint32_t> objects, bool all,
                     std::optional<Clock::time_point> until, bool alertable) {
    Thread* me = t_self;
    if (!me) rt::trap(0, "a kernel wait outside a guest thread");
    std::ranges::copy(objects, me->objects.begin());
    me->object_count = objects.size();
    me->wait_all = all;
    // A signalled object first, then a queued APC (as NT's waits test them):
    // WaitForSingleObjectEx on a set event is WAIT_OBJECT_0 with an I/O
    // completion pending too, and the APC waits for the next alertable wait.
    if (auto r = try_satisfy(me)) return *r;
    if (alertable && !me->apcs.empty()) return kStatusUserApc;
    if (until && *until <= clock::now()) return kStatusTimeout;
    if (irql() >= kDispatchLevel) rt::trap(0, "a kernel wait at DISPATCH_LEVEL or above (a bug check on the Xbox)");
    me->alertable = alertable;
    me->waiting = true;
    me->deadline = until.value_or(Clock::time_point::max());
    s().waiting.push_back(me);
    note_due(me->deadline);
    switch_out(me, lk);
    me->alertable = false;
    if (!s().object_references.empty()) {
        for (uint32_t object : objects) delete_object_if_unused(object);
    }
    return me->result;
}

uint32_t wait(std::span<const uint32_t> objects, bool all, std::optional<Clock::time_point> until, bool alertable = false) {
    std::unique_lock lk(s().mu);
    return wait_locked(lk, objects, all, until, alertable);
}

uint32_t wait_single(uint32_t object, std::optional<Clock::time_point> until, bool alertable = false) {
    return wait(std::span(&object, 1), false, until, alertable);
}

// The calling thread's queued APCs, run in order on its own registers (as
// the kernel does on the way out of the wait), then the wait's status.
uint32_t deliver_apcs(rt::Context& c, uint32_t status) {
    if (status != kStatusUserApc) return status;
    Thread* me = t_self;
    for (;;) {
        std::array<uint32_t, 4> apc;
        {
            std::lock_guard lk(s().mu);
            if (me->apcs.empty()) break;
            apc = me->apcs.front().args;
            me->apcs.pop_front();
        }
        s().call(c, apc[0], {apc[1], apc[2], apc[3]});
    }
    return status;
}

// LARGE_INTEGER* timeout: null forever, negative relative, else an absolute system time.
std::optional<Clock::time_point> timeout_at(const rt::Context& c, uint32_t p) {
    if (!p) return std::nullopt;
    const int64_t v = int64_t(uint64_t(ld(c, p + 4)) << 32 | ld(c, p));
    // Relative (negative) or a system time (100 ns since 1601, against the
    // runtime's clock), saturating: INT64_MIN or a far date is a wait without end.
    return time::deadline(clock::now(), time::interval_ticks(v, uint64_t(clock::system_time())));
}

void queue_apc_locked(Thread* t, std::array<uint32_t, 4> args, uint32_t timer = 0) {
    if (!t || t->terminated) return;
    if (timer && std::ranges::any_of(t->apcs, [timer](const Thread::Apc& apc) { return apc.timer == timer; })) return;
    t->apcs.push_back({args, timer});
    if (t->waiting && t->alertable) {
        std::erase(s().waiting, t);
        t->waiting = false;
        t->result = kStatusUserApc;
        make_ready(t);
    }
}

// ------------------------------------------------------------ DPCs
// KDPC: Type, Inserted (+2), DpcListEntry, DeferredRoutine (+0xC),
// DeferredContext (+0x10), SystemArgument1 (+0x14), SystemArgument2 (+0x18).
// They run at DISPATCH_LEVEL, on their own registers and stack: the
// interrupted thread's registers live in its lifted code's locals.
void run_dpcs(std::unique_lock<std::mutex>& lk) {
    rt::Context& d = s().dpc_ctx;
    while (!s().dpcs.empty()) {
        const uint32_t dpc = s().dpcs.front();
        s().dpcs.pop_front();
        rt::st8(mem(mc()), dpc + 2, 0, 0);
        const uint32_t routine = ld(mc(), dpc + 0xC), context = ld(mc(), dpc + 0x10), a1 = ld(mc(), dpc + 0x14),
                       a2 = ld(mc(), dpc + 0x18);
        const uint8_t old = irql();
        rt::st8(mem(mc()), kpcr() + 0x24, kDispatchLevel, 0);
        lk.unlock();
        rt::Context* prev = current_context();
        set_current(&d);
        s().call(d, routine, {dpc, context, a1, a2});
        set_current(prev);
        lk.lock();
        rt::st8(mem(mc()), kpcr() + 0x24, old, 0);
    }
}

// ------------------------------------------------------------ the clock
void fire_timer(uint32_t t, State::Timer tm) {
    set_state(t, 1);
    signalled_changed();
    if (tm.apc_routine) {
        const uint64_t sys = uint64_t(clock::system_time());
        queue_apc_locked(tm.apc_thread, {tm.apc_routine, tm.apc_context, uint32_t(sys), uint32_t(sys >> 32)}, t);
    }
    if (tm.dpc && !rt::ld8(mem(mc()), tm.dpc + 2, 0)) {
        const uint64_t sys = uint64_t(clock::system_time());
        rt::st8(mem(mc()), tm.dpc + 2, 1, 0);
        st(mc(), tm.dpc + 0x14, uint32_t(sys));
        st(mc(), tm.dpc + 0x18, uint32_t(sys >> 32));
        s().dpcs.push_back(tm.dpc);
        request_preempt();
    }
}

// KeTickCount at `now`: milliseconds since the runtime started, less the
// time the game stood still under the settings menu. Only forward: the
// game's frame loop compares it unsigned.
void write_tick_count(Clock::time_point now) {
    if (!s().tick_count) return;
    const uint32_t ms = uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(now - s().start - game_clock_stopped(now)).count());
    if (int32_t(ms - ld(mc(), s().tick_count)) > 0) st(mc(), s().tick_count, ms);
}

// The clock's work at `now`: KeTickCount (milliseconds since the runtime
// started), waits whose time is up, timers that are due, the quantum, and
// on an idle processor the DPCs, then whoever is ready.
void process_time(std::unique_lock<std::mutex>& lk, Clock::time_point now) {
    // KeTickCount: milliseconds since the runtime started, less the time the
    // game stood still under the settings menu (it stays put meanwhile).
    if (now >= s().next_ms + std::chrono::milliseconds(1)) {
        // From one whole millisecond to the next: counted from a tick that came
        // late, the next was later still, and a third of them were never made.
        s().next_ms = clock::is_virtual() ? now : now - (now - s().next_ms) % std::chrono::milliseconds(1);
        game_clock_look(now);
        write_tick_count(now);
        // A thread that gave way to one below it (NtYieldExecution) has the
        // processor back within this millisecond, as under virtual time,
        // where every tick looks for a higher thread. It waited for the
        // lower one's quantum to end: up to 20 ms, a frame missed.
        if (const Thread* r = best_ready(); r && s().current && !clock::is_virtual() && r->priority > s().current->priority) request_preempt();
    }
    // Waits whose time is up.
    for (auto it = s().waiting.begin(); it != s().waiting.end();) {
        Thread* t = *it;
        if (t->deadline <= now) {
            t->result = kStatusTimeout;
            t->waiting = false;
            it = s().waiting.erase(it);
            make_ready(t);
            if (t->pacing && t->ready) {
                auto& q = s().ready[t->priority];  // first of its priority
                q.erase(std::find(q.begin(), q.end(), t));
                q.push_front(t);
                s().prompt = t;
                if (s().current && t->priority >= s().current->priority) request_preempt();
            }
        } else {
            ++it;
        }
    }
    // Timers that are due.
    const uint64_t it_now = interrupt_time();
    for (auto it = s().timers.begin(); it != s().timers.end();) {
        if (it->second.due > it_now) { ++it; continue; }
        const uint32_t t = it->first;
        State::Timer tm = it->second;
        if (tm.period) {
            it->second.due = time::next_period(tm.due, uint64_t(tm.period) * 10000, it_now);
            ++it;
        } else {
            rt::st8(mem(mc()), t + 3, 0, 0);  // no longer inserted
            it = s().timers.erase(it);
        }
        fire_timer(t, tm);
    }
    // The quantum: another thread of the running one's priority goes next.
    if (Thread* cur = s().current; cur && now >= s().quantum_end) {
        decay(cur);
        if (Thread* r = best_ready(); r && r->priority >= cur->priority) request_preempt();
        else s().quantum_end = now + kQuantum;
    }
    // An idle processor runs the DPCs, then whoever is ready.
    if (!s().current && !s().dpcs.empty() && !s().dpc_running) {
        s().dpc_running = true;
        run_dpcs(lk);
        s().dpc_running = false;
        dispatch();
    }
    if (!s().current) dispatch();
}

Clock::time_point next_wait_or_timer() {
    Clock::time_point next = Clock::time_point::max();
    for (Thread* w : s().waiting) next = std::min(next, w->deadline);
    for (const auto& [addr, tm] : s().timers) next = std::min(next, time::deadline(s().start, tm.due));
    return next;
}

// Under the settings menu KeTickCount stands still and the game with it, so
// the clock has only the waits and timers to keep: a look every 10 ms rather
// than each millisecond lets a laptop's processor rest (a sleep of the
// computer's, tsc.cpp's kAsleep, still shows).
//
// With no thread on the processor nobody reads KeTickCount, and no quantum
// runs: the clock sleeps until the next wait's end or timer (a tenth of a
// second at most, so that a computer's sleep still shows), and run() has the
// ticks go on. A game that keeps its frame rate with time to spare waits
// most of each frame, and a thousand wakes a second kept a handheld's or a
// laptop's processor from resting then.
Clock::time_point next_clock_deadline() {
    if (!clock::is_virtual() && !s().current) return std::min(s().next_ms + std::chrono::milliseconds(100), next_wait_or_timer());
    const bool resting = !clock::is_virtual() && game_clock_paused();
    return std::min(s().next_ms + std::chrono::milliseconds(resting ? 10 : 1), next_wait_or_timer());
}

// A thread has the processor after none had: KeTickCount as it is now, and
// the clock's thread back at its ticks if it sleeps past the next one.
void ticks_go_on() {
    if (const Clock::time_point now = clock::now(); now >= s().next_ms + std::chrono::milliseconds(1)) {
        s().next_ms = now - (now - s().next_ms) % std::chrono::milliseconds(1);
        write_tick_count(now);
    }
    if (next_clock_deadline() < s().clock_until) s().clock_cv.notify_one();
}

// Virtual time: when preempt() next has work (see g_due).
void update_due() {
    Clock::time_point t = next_clock_deadline();
    if (s().current) t = std::min(t, s().quantum_end);
    g_due.store(t.time_since_epoch().count(), std::memory_order_relaxed);
}

// Virtual time, the processor idle: on to the next wait's end or timer,
// doing the clock's work there, until a thread has the processor.
void idle_advance(std::unique_lock<std::mutex>& lk) {
    if (s().idling) return;
    s().idling = true;
    while (!s().current) {
        if (s().dpcs.empty()) {
            const Clock::time_point next = next_wait_or_timer();
            if (next == Clock::time_point::max()) rt::trap(0, "every guest thread waits with nothing to wake it (virtual time)");
            clock::advance_to(next);
        }
        process_time(lk, clock::now());
    }
    s().idling = false;
    update_due();
}

// A game that has stopped drawing (a hang players can only describe as "it
// froze"): what each guest thread is doing, once for each time, in the log.
// Looked at each second, from the first frame on; not under the menu.
// In virtual time only for scenes that play themselves (watch_play).
bool watch_frames(Clock::time_point now, std::chrono::seconds most) {
    static uint64_t frames = 0;
    static Clock::time_point changed = now, looked = now;
    static bool said = false;
    if (now - looked < std::chrono::seconds(1)) return false;
    const bool slept = now - looked > std::chrono::seconds(5);  // the computer did, or this thread was held up
    looked = now;
    if (const uint64_t shown = frames_shown(); shown != frames || !shown || slept || game_clock_paused()) {
        if (said && shown != frames) std::fprintf(stderr, "qilin: the game draws again\n"), kept_report::end_freeze();
        if (shown != frames) said = false;
        frames = shown;
        changed = now;
        return false;
    }
    if (said || now - changed < most) return false;
    said = true;
    // (Kept as well: a player ends it by force, and without the launcher the log goes with it.)
    kept_report::begin_freeze();
    const auto say = [](std::string_view text) { std::fwrite(text.data(), 1, text.size(), stderr), kept_report::add(text); };
    say(strf("qilin: no frame for %d seconds. The game's threads:\n", int(most.count())));
    for (const auto& t : s().threads) {
        if (t->terminated) continue;
        std::string doing = t.get() == s().current ? "runs" : t->suspend ? "suspended" : t->ready ? "ready" : t->waiting ? "waits for" : "neither runs nor waits";
        for (size_t k = 0; t->waiting && k < t->object_count; ++k)
            doing += strf(" %08X (type %u, state %d)", t->objects[k], unsigned(type_of(t->objects[k])), int(state_of(t->objects[k])));
        if (t->waiting && !t->object_count) doing += " a time";
        if (t->waiting && t->deadline != Clock::time_point::max())
            doing += strf(", %lld ms left", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(t->deadline - clock::now()).count()));
        say(strf("  thread %u, priority %d: %s\n", t->id, t->priority, doing.c_str()));
        // Where it is in the game. (One that waits stands still; the running one's stack is read as it goes.)
        const uint32_t esp = t.get() == s().threads.front().get() ? mc().esp : t->ctx.esp;
        char calls[1024];
        say({calls, describe_calls(calls, sizeof calls, mc(), esp, ld(mc(), t->kthread + kThreadStackBase))});
    }
    char more[8192];
    size_t n = describe_run(more, sizeof more);
    n += describe_events(more + n, sizeof more - n);
    say({more, n});
    return true;
}

std::atomic<bool> g_run_ends{false};

// Runs of --play have no clock thread, and are over in seconds: one that hangs
// is told apart from one whose time was up, and ends. One that's ending draws
// no more, and writes the pictures still waiting (--dump-frames): a minute.
void watch_play() {
    name_thread("play watch");
    for (Clock::time_point before = Clock::now();;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const Clock::time_point after = Clock::now();
        const auto late = std::chrono::duration_cast<std::chrono::milliseconds>(after - std::exchange(before, after)) - std::chrono::milliseconds(250);
        if (late.count() > 1000) {  // (this thread asks for next to nothing: other programs had the computer)
            std::printf("qilin_run: play: the computer held this run up for %lld ms\n", static_cast<long long>(late.count()));
            std::fflush(stdout);
        }
        const std::unique_lock lk(s().mu, std::try_to_lock);  // (held for good by the one that hangs, perhaps)
        if (!watch_frames(Clock::now(), std::chrono::seconds(g_run_ends ? 60 : 4))) continue;
        std::printf("qilin_run: play: HUNG: the game stopped drawing (its threads are in the log)\n");
        std::fflush(nullptr);
        if (std::getenv("QILIN_PROFILE")) std::exit(4);  // (its report is written at the exit)
        std::_Exit(4);
    }
}

void clock_thread() {
    name_thread("guest clock");
    run_on_time();
    std::unique_lock lk(s().mu);
    for (;;) {
        s().clock_until = next_clock_deadline();
        s().clock_cv.wait_until(lk, s().clock_until - std::chrono::duration_cast<Clock::duration>(clock::ahead()));
        s().clock_until = Clock::time_point::min();
        const Clock::time_point now = clock::now();
        s().clock_looks.fetch_add(1, std::memory_order_relaxed);
        process_time(lk, now);
        watch_frames(now, std::chrono::seconds(15));  // (sooner than players end it by force)
    }
}

// ------------------------------------------------------------ threads
Thread* thread_of(uint32_t kthread) {
    for (auto& t : s().threads)
        if (t->kthread == kthread) return t.get();
    return nullptr;
}

void terminate(Thread* me, std::unique_lock<std::mutex>& lk) {
    // The guest routine has returned or unwound. Waiters may now observe
    // its exit, but the thread object itself remains available by handle.
    vm().release(me->stack_limit);
    me->terminated = true;
    me->apcs.clear();
    for (uint32_t mutant : me->owned_mutants) {
        // Drop every recursion level. The first subsequent waiter acquires
        // the mutant and observes its abandoned state.
        set_state(mutant, 1);
        st(mc(), mutant + kMutantOwner, 0);
        rt::st8(mem(mc()), mutant + kMutantAbandoned, 1, 0);
    }
    for (uint32_t mutant : std::exchange(me->owned_mutants, {})) delete_object_if_unused(mutant);
    set_state(me->kthread, 1);  // a thread object is signalled when it ends
    signalled_changed();
    me->running = false;
    if (s().current == me) {
        s().current = nullptr;
        dispatch();
    }
    if (clock::is_virtual() && !s().current) idle_advance(lk);
}

uint32_t pool_alloc(uint32_t bytes);

// The object a handle names: kernel objects here, -2 the current thread.
uint32_t object_of(uint32_t h) {
    if (h == 0xFFFFFFFEu) return t_self ? t_self->kthread : 0;
    auto it = s().handles.find(h);
    return it == s().handles.end() ? 0 : it->second;
}
uint32_t new_handle_locked(uint32_t object) {
    const uint32_t h = s().next_handle;
    s().next_handle += 4;
    s().handles[h] = object;
    if (const auto timer = s().object_references.find(object); timer != s().object_references.end())
        ++timer->second.handles;
    if (const auto named = s().object_names.find(object); named != s().object_names.end())
        ++named->second.handles;
    return h;
}
uint32_t new_handle(uint32_t object) {
    std::lock_guard lk(s().mu);
    return new_handle_locked(object);
}

// ------------------------------------------------------------ the pool
uint32_t pool_alloc(uint32_t bytes) {
    const uint64_t rounded = (std::max(uint64_t(bytes), uint64_t{1}) + 15) & ~uint64_t{15};
    if (rounded > UINT32_MAX - (VirtualMemory::kPage - 1)) return 0;
    bytes = uint32_t(rounded);
    if (bytes >= 0x10000) {
        const uint32_t a = contiguous(bytes, 0, UINT32_MAX, 16, 4, false);
        if (!a) return 0;
        s().pool_direct.insert(a);
        s().pool_used[a] = bytes;
        std::memset(mc().mem + a, 0, bytes);
        return a;
    }
    for (auto it = s().pool_free.begin(); it != s().pool_free.end(); ++it) {
        if (it->second < bytes) continue;
        const uint32_t a = it->first, size = it->second;
        s().pool_free.erase(it);
        if (size > bytes) s().pool_free[a + bytes] = size - bytes;
        s().pool_used[a] = bytes;
        std::memset(mc().mem + a, 0, bytes);
        return a;
    }
    constexpr uint32_t chunk = 0x10000;
    const uint32_t a = contiguous(chunk, 0, 0xFFFFFFFFu, 16, 4);
    if (!a) return 0;
    s().pool_free[a] = chunk;
    return pool_alloc(bytes);
}
void pool_free(uint32_t a) {
    auto it = s().pool_used.find(a);
    if (it == s().pool_used.end()) rt::trap(0, "ExFreePool: not a pool block");
    if (s().pool_direct.erase(a)) {
        vm().release(a);
        s().pool_used.erase(it);
        return;
    }
    s().pool_free[a] = it->second;
    s().pool_used.erase(it);
    // Join neighbours.
    auto f = s().pool_free.find(a);
    if (auto n = std::next(f); n != s().pool_free.end() && f->first + f->second == n->first) {
        f->second += n->second;
        s().pool_free.erase(n);
    }
    if (f != s().pool_free.begin())
        if (auto p = std::prev(f); p->first + p->second == f->first) {
            p->second += f->second;
            s().pool_free.erase(f);
        }
}

void init_header(uint32_t o, uint8_t type, uint8_t size_dwords, int32_t state) {
    const rt::Mem m = mem(mc());
    rt::st8(m, o, type, 0);
    rt::st8(m, o + 1, 0, 0);
    rt::st8(m, o + 2, size_dwords, 0);
    rt::st8(m, o + 3, 0, 0);
    set_state(o, state);
    st(mc(), o + 8, o + 8);
    st(mc(), o + 12, o + 8);
}

int priority_for(int increment) {  // a base priority from the increment over the normal 8, saturating
    if (increment >= 16) return 15;
    if (increment <= -16) return 1;
    return std::clamp(8 + increment, 1, 15);
}

[[noreturn]] void unsupported(uint32_t ordinal, const std::string& what) {
    static std::string why;
    why = what;
    rt::trap(kernel_addr(ordinal), why.c_str());
}

// ------------------------------------------------------------ kernel functions
// NTSTATUS PsCreateSystemThreadEx(PHANDLE ThreadHandle, ULONG ThreadExtensionSize,
//     ULONG KernelStackSize, ULONG TlsDataSize, PHANDLE ThreadId, PKSTART_ROUTINE
//     StartRoutine, PVOID StartContext, BOOLEAN CreateSuspended, BOOLEAN
//     DebuggerThread, PKSYSTEM_ROUTINE SystemRoutine) (255): the ETHREAD in
// the pool, a stack in contiguous memory with the TLS block at its top
// (zeroed: the start routine fills it), then SystemRoutine(StartRoutine,
// StartContext) (XAPI's thread start) or StartRoutine(StartContext); when
// it returns, the thread ends.
void ps_create_system_thread_ex(rt::Context& c) {
    const uint32_t phandle = arg(c, 0), ext = arg(c, 1), kstack = arg(c, 2), tls = arg(c, 3), pid = arg(c, 4),
                   start = arg(c, 5), context = arg(c, 6), suspended = arg(c, 7) & 0xFF, system = arg(c, 9);
    const uint64_t stack_pages = (uint64_t(kstack) + 0xFFF) & ~uint64_t{0xFFF};
    const uint64_t tls_pages = (uint64_t(tls) + 0xFFF) & ~uint64_t{0xFFF};
    const uint64_t total = std::max(stack_pages, uint64_t{0x4000}) + tls_pages;
    if (total > UINT32_MAX || ext > UINT32_MAX - kKThreadSize) return ret(c, kStatusNoMemory, 40);
    const uint32_t stack = uint32_t(total);
    uint32_t ethread, base;
    auto t = std::make_unique<Thread>();
    {
        std::lock_guard lk(s().mu);
        ethread = pool_alloc(kKThreadSize + ext);
        base = ethread ? contiguous(stack, 0, 0xFFFFFFFFu, 0x1000, 4) : 0;
        if (!base) {
            if (ethread) pool_free(ethread);
            ret(c, kStatusNoMemory, 40);
            return;
        }
        std::memset(c.mem + base, 0, stack);
        t->id = s().next_id++;
    }
    const uint32_t top = base + stack;
    init_header(ethread, kThreadObject, uint8_t(kKThreadSize / 4), 0);
    st(c, ethread + kThreadStackBase, top);
    st(c, ethread + kThreadStackLimit, base);
    st(c, ethread + kThreadTls, tls ? top - tls : 0);
    rt::st8(mem(c), ethread + kThreadPriority, 8, 0);
    st(c, ethread + kThreadUniqueId, t->id);
    t->kthread = ethread;
    t->stack_base = top;
    t->stack_limit = base;
    t->suspend = suspended ? 1 : 0;
    // Registers: the main thread's starting state (memory, x87 control),
    // the stack below the TLS block, the start routine's arguments.
    t->ctx = s().start_ctx;
    t->ctx.esp = (top - tls) & ~15u;
    Thread* tp = t.get();
    const uint32_t routine = system ? system : start;
    start_host_thread([tp, routine, system, start, context] {
        t_self = tp;
        {
            std::unique_lock lk(s().mu);
            tp->cv.wait(lk, [&] { return tp->running; });
        }
        set_current(&tp->ctx);
        try {
            if (system) s().call(tp->ctx, routine, {start, context});
            else s().call(tp->ctx, routine, {context});
        } catch (const ThreadExit&) {
        }
        std::unique_lock lk(s().mu);
        terminate(tp, lk);
    });
    {
        std::lock_guard lk(s().mu);
        s().threads.push_back(std::move(t));
        if (!tp->suspend) make_ready(tp);
    }
    std::printf("qilin_run: thread %u started (%08X, priority %d)\n", tp->id, system ? start : routine, tp->priority);
    std::fflush(stdout);
    st(c, phandle, new_handle(ethread));
    if (pid) st(c, pid, tp->id);
    ret(c, kStatusSuccess, 40);
}

// VOID PsTerminateSystemThread(NTSTATUS ExitStatus) (258)
void ps_terminate_system_thread(rt::Context& c) {
    (void)c;
    Thread* me = t_self;
    if (!me || me == s().threads.front().get()) rt::trap(kernel_addr(258), "PsTerminateSystemThread on the main thread");
    throw ThreadExit{};
}

// NTSTATUS NtCreateEvent(PHANDLE, POBJECT_ATTRIBUTES, EVENT_TYPE, BOOLEAN InitialState) (189)
// Named events (OBJECT_ATTRIBUTES: RootDirectory, ObjectName, Attributes):
// kept by their directory and name, lower-cased. Creating one that exists
// opens it: a handle to the same object, with STATUS_OBJECT_NAME_EXISTS, as
// the kernel answers (Win32's CreateEvent then reports ERROR_ALREADY_EXISTS).
// Temporary objects lose their names when their last handle closes.
constexpr uint32_t kStatusObjectNameExists = 0x40000000;
void name_object(const std::string& key, uint32_t object, uint32_t attributes) {
    constexpr uint32_t kObjPermanent = 0x10;
    s().named_objects.emplace(key, object);
    s().object_names.emplace(object, State::NamedObject{key, 0, (attributes & kObjPermanent) != 0});
}
std::string object_key(rt::Context& c, uint32_t oa) {
    const rt::Mem m{c.mem, c.mem_size};
    const uint32_t name = ld(c, oa + 4), len = rt::ld16(m, name, 0), buf = ld(c, name + 4);
    std::string key = strf("%08X:", ld(c, oa));
    for (uint32_t k = 0; k < len; ++k) {
        const char ch = char(rt::ld8(m, buf + k, 0));
        key += ch >= 'A' && ch <= 'Z' ? char(ch - 'A' + 'a') : ch;
    }
    return key;
}

void nt_create_event(rt::Context& c) {
    const uint32_t ph = arg(c, 0), oa = arg(c, 1), type = arg(c, 2), initial = arg(c, 3) & 0xFF;
    if (type > 1) return ret(c, kStatusInvalidParameter, 16);
    const uint8_t kind = uint8_t(type ? kSynchronizationEvent : kNotificationEvent);
    const bool named = oa && ld(c, oa + 4);
    const std::string key = named ? object_key(c, oa) : std::string();
    // The handle made under the lock that found or made the object: another
    // thread's close of the name's last handle would free it in between.
    uint32_t handle, status = kStatusSuccess;
    {
        std::lock_guard lk(s().mu);
        uint32_t o = 0;
        if (named)
            if (const auto it = s().named_objects.find(key); it != s().named_objects.end()) o = it->second;
        if (o) {
            if (!is_event_type(type_of(o))) return ret(c, kStatusTypeMismatch, 16);
            status = kStatusObjectNameExists;
        } else {
            o = pool_alloc(16);
            if (!o) return ret(c, kStatusNoMemory, 16);
            init_header(o, kind, 4, initial ? 1 : 0);
            s().object_references.try_emplace(o);
            if (named) name_object(key, o, ld(c, oa + 8));
        }
        handle = new_handle_locked(o);
    }
    st(c, ph, handle);
    ret(c, status, 16);
}

// NTSTATUS NtCreateMutant(PHANDLE, POBJECT_ATTRIBUTES, BOOLEAN InitialOwner) (192)
void nt_create_mutant(rt::Context& c) {
    const uint32_t ph = arg(c, 0), oa = arg(c, 1), owner = arg(c, 2) & 0xFF;
    const bool named = oa && ld(c, oa + 4);
    const std::string key = named ? object_key(c, oa) : std::string();
    uint32_t handle, status = kStatusSuccess;
    {
        std::lock_guard lk(s().mu);
        uint32_t o = 0;
        if (named)
            if (const auto it = s().named_objects.find(key); it != s().named_objects.end()) o = it->second;
        if (o) {  // opened, not created: the caller doesn't own it, whatever it asked
            if (type_of(o) != kMutant) return ret(c, kStatusTypeMismatch, 12);
            status = kStatusObjectNameExists;
        } else {
            o = pool_alloc(0x20);
            if (!o) return ret(c, kStatusNoMemory, 12);
            init_header(o, kMutant, 8, 1);
            if (owner && t_self) acquire(o, t_self);
            s().object_references.try_emplace(o);
            if (named) name_object(key, o, ld(c, oa + 8));
        }
        handle = new_handle_locked(o);
    }
    st(c, ph, handle);
    ret(c, status, 12);
}

uint32_t release_mutant_locked(uint32_t o, int32_t& previous) {
    if (!t_self || ld(mc(), o + kMutantOwner) != t_self->kthread) return kStatusMutantNotOwned;
    previous = state_of(o);
    set_state(o, previous + 1);
    if (previous == 0) {
        st(mc(), o + kMutantOwner, 0);
        std::erase(t_self->owned_mutants, o);
        signalled_changed(1);
        delete_object_if_unused(o);  // released through a pointer after its last handle closed
    }
    return kStatusSuccess;
}

// NTSTATUS NtReleaseMutant(HANDLE, PLONG PreviousCount) (221)
void nt_release_mutant(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0)), pp = arg(c, 1);
    if (!o) return ret(c, kStatusInvalidHandle, 8);
    if (type_of(o) != kMutant) return ret(c, kStatusTypeMismatch, 8);
    int32_t previous;
    const uint32_t status = release_mutant_locked(o, previous);
    if (!status && pp) st(c, pp, uint32_t(previous));
    ret(c, status, 8);
}

// VOID KeInitializeSemaphore(PKSEMAPHORE, LONG Count, LONG Limit) (112)
void ke_initialize_semaphore(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t semaphore = arg(c, 0);
    init_header(semaphore, kSemaphore, (kSemaphoreLimit + 4) / 4, int32_t(arg(c, 1)));
    st(c, semaphore + kSemaphoreLimit, arg(c, 2));
    ret(c, c.eax, 12);
}

bool is_timer_type(uint8_t type) { return type == kNotificationTimer || type == kSynchronizationTimer; }

void remove_timer_apcs(uint32_t timer) {
    for (auto& thread : s().threads)
        std::erase_if(thread->apcs, [timer](const Thread::Apc& apc) { return apc.timer == timer; });
}

bool disarm_timer(rt::Context& c, uint32_t timer) {
    const bool was_armed = s().timers.erase(timer) != 0;
    if (s().object_references.contains(timer)) remove_timer_apcs(timer);
    rt::st8(mem(c), timer + 3, 0, 0);
    return was_armed;
}

void delete_object_if_unused(uint32_t object) {
    const auto references = s().object_references.find(object);
    if (references == s().object_references.end() || references->second.handles || references->second.pointers ||
        references->second.kept)
        return;
    if (const auto named = s().object_names.find(object); named != s().object_names.end() && named->second.permanent) return;
    // An owned mutant is in its owner's list until released or abandoned.
    if (type_of(object) == kMutant && ld(mc(), object + kMutantOwner)) return;
    for (const Thread* waiter : s().waiting) {
        const auto objects = std::span(waiter->objects).first(waiter->object_count);
        if (std::ranges::find(objects, object) != objects.end()) return;
    }
    if (is_timer_type(type_of(object))) disarm_timer(mc(), object);
    s().object_references.erase(references);
    pool_free(object);
}

bool arm_timer(rt::Context& c, uint32_t timer, int64_t due, State::Timer state) {
    state.due = time::add(interrupt_time(), time::interval_ticks(due, uint64_t(clock::system_time())));
    const bool already_armed = s().timers.contains(timer);
    if (s().object_references.contains(timer)) remove_timer_apcs(timer);
    s().timers.insert_or_assign(timer, state);
    note_due(time::deadline(s().start, state.due));
    rt::st8(mem(c), timer + 3, 1, 0);
    st(c, timer + 4, 0);
    rt::st64(mem(c), timer + 0x10, state.due, 0);
    st(c, timer + 0x20, state.dpc);
    st(c, timer + 0x24, state.period);
    wake_clock(time::deadline(s().start, state.due));
    return already_armed;
}

void nt_create_timer(rt::Context& c) {
    const uint32_t out = arg(c, 0), oa = arg(c, 1), type = arg(c, 2);
    if (!out || type > 1) return ret(c, kStatusInvalidParameter, 12);
    const bool named = oa && ld(c, oa + 4);
    const std::string key = named ? object_key(c, oa) : std::string();
    uint32_t object = 0, status = kStatusSuccess, handle;
    {
        std::lock_guard lk(s().mu);
        if (named) {
            if (const auto old = s().named_objects.find(key); old != s().named_objects.end()) {
                object = old->second;
                if (!is_timer_type(type_of(object))) return ret(c, kStatusTypeMismatch, 12);
                status = kStatusObjectNameExists;
            }
        }
        if (!object) {
            object = pool_alloc(0x28);
            if (!object) return ret(c, kStatusNoMemory, 12);
            init_header(object, uint8_t(kNotificationTimer + type), 0x28 / 4, 0);
            s().object_references.try_emplace(object);
            if (named) name_object(key, object, ld(c, oa + 8));
        }
        handle = new_handle_locked(object);
    }
    st(c, out, handle);
    ret(c, status, 12);
}

void nt_query_timer(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t object = object_of(arg(c, 0)), out = arg(c, 1);
    if (!object) return ret(c, kStatusInvalidHandle, 8);
    if (!is_timer_type(type_of(object))) return ret(c, kStatusTypeMismatch, 8);
    if (!out) return ret(c, kStatusInvalidParameter, 8);
    uint64_t ticks_left = 0;
    if (const auto timer = s().timers.find(object); timer != s().timers.end()) {
        const uint64_t now = interrupt_time();
        if (timer->second.due > now) ticks_left = std::min(timer->second.due - now, uint64_t(INT64_MAX));
    }
    rt::st64(mem(c), out, ticks_left, 0);
    rt::st8(mem(c), out + 8, state_of(object) > 0 ? 1 : 0, 0);
    ret(c, kStatusSuccess, 8);
}

void nt_set_timer_ex(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t object = object_of(arg(c, 0)), due = arg(c, 1), period = arg(c, 6), out = arg(c, 7);
    if (!object) return ret(c, kStatusInvalidHandle, 32);
    if (!is_timer_type(type_of(object))) return ret(c, kStatusTypeMismatch, 32);
    if (!due || int32_t(period) < 0) return ret(c, kStatusInvalidParameter, 32);
    const uint8_t previous_signal = state_of(object) > 0 ? 1 : 0;
    const int64_t due_ticks = int64_t(rt::ld64(mem(c), due, 0));
    arm_timer(c, object, due_ticks, State::Timer{0, period, 0, t_self, arg(c, 2), arg(c, 4)});
    if (out) rt::st8(mem(c), out, previous_signal, 0);
    // WakeTimer requests a hardware wake-up, which the host timers cannot perform.
    ret(c, (arg(c, 5) & 0xFFu) ? 0x40000025u : kStatusSuccess, 32);
}

void nt_cancel_timer(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t object = object_of(arg(c, 0)), out = arg(c, 1);
    if (!object) return ret(c, kStatusInvalidHandle, 8);
    if (!is_timer_type(type_of(object))) return ret(c, kStatusTypeMismatch, 8);
    const uint8_t previous_signal = state_of(object) > 0 ? 1 : 0;
    disarm_timer(c, object);
    if (out) rt::st8(mem(c), out, previous_signal, 0);
    ret(c, kStatusSuccess, 8);
}

// NTSTATUS NtCreateSemaphore(PHANDLE, POBJECT_ATTRIBUTES, LONG InitialCount, LONG MaximumCount) (193)
void nt_create_semaphore(rt::Context& c) {
    const uint32_t ph = arg(c, 0), oa = arg(c, 1);
    const int32_t initial = int32_t(arg(c, 2)), maximum = int32_t(arg(c, 3));
    if (maximum <= 0 || initial < 0 || initial > maximum) return ret(c, kStatusInvalidParameter, 16);
    const bool named = oa && ld(c, oa + 4);
    const std::string key = named ? object_key(c, oa) : std::string();
    uint32_t o = 0, handle;
    uint32_t status = kStatusSuccess;
    {
        std::lock_guard lk(s().mu);
        if (named) {
            if (const auto it = s().named_objects.find(key); it != s().named_objects.end()) {
                o = it->second;
                if (type_of(o) != kSemaphore) return ret(c, kStatusTypeMismatch, 16);
                status = kStatusObjectNameExists;
            }
        }
        if (!o) {
            o = pool_alloc(kSemaphoreLimit + 4);
            if (!o) return ret(c, kStatusNoMemory, 16);
            init_header(o, kSemaphore, (kSemaphoreLimit + 4) / 4, initial);
            st(c, o + kSemaphoreLimit, uint32_t(maximum));
            s().object_references.try_emplace(o);
            if (named) name_object(key, o, ld(c, oa + 8));
        }
        handle = new_handle_locked(o);
    }
    st(c, ph, handle);
    ret(c, status, 16);
}

uint32_t release_semaphore_locked(uint32_t o, int32_t count, int32_t& previous) {
    previous = state_of(o);
    const int64_t next = int64_t(previous) + count;
    if (next > int32_t(ld(mc(), o + kSemaphoreLimit))) return kStatusSemaphoreLimitExceeded;
    set_state(o, int32_t(next));
    if (!previous) signalled_changed(1);
    return kStatusSuccess;
}

// NTSTATUS NtReleaseSemaphore(HANDLE, LONG ReleaseCount, PLONG PreviousCount) (222)
void nt_release_semaphore(rt::Context& c) {
    const uint32_t h = arg(c, 0), pp = arg(c, 2);
    const int32_t count = int32_t(arg(c, 1));
    if (count <= 0) return ret(c, kStatusInvalidParameter, 12);
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(h);
    if (!o) return ret(c, kStatusInvalidHandle, 12);
    if (type_of(o) != kSemaphore) return ret(c, kStatusTypeMismatch, 12);
    int32_t previous;
    const uint32_t status = release_semaphore_locked(o, count, previous);
    if (!status && pp) st(c, pp, uint32_t(previous));
    ret(c, status, 12);
}

// LONG KeSetEvent(PRKEVENT, KPRIORITY Increment, BOOLEAN Wait) (145)
int32_t set_event_locked(uint32_t o, int increment) {
    const int32_t prev = state_of(o);
    set_state(o, 1);
    signalled_changed(increment);
    return prev;
}
void ke_set_event(rt::Context& c) {
    std::lock_guard lk(s().mu);
    ret(c, uint32_t(set_event_locked(arg(c, 0), int32_t(arg(c, 1)))), 12);
}
// NTSTATUS NtSetEvent(HANDLE, PLONG PreviousState) (225)
void nt_set_event(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0)), pp = arg(c, 1);
    if (!o) return ret(c, kStatusInvalidHandle, 8);
    const uint8_t type = type_of(o);
    if (!is_event_type(type)) return ret(c, kStatusTypeMismatch, 8);
    const int32_t prev = set_event_locked(o, 1);  // EVENT_INCREMENT
    if (pp) st(c, pp, uint32_t(prev));
    ret(c, kStatusSuccess, 8);
}

// LONG KeResetEvent(PRKEVENT) (138)
void ke_reset_event(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t event = arg(c, 0);
    const int32_t previous = state_of(event);
    set_state(event, 0);
    ret(c, uint32_t(previous), 4);
}

// NTSTATUS NtClearEvent(HANDLE) (186)
void nt_clear_event(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0));
    if (!o) return ret(c, kStatusInvalidHandle, 4);
    const uint8_t type = type_of(o);
    if (!is_event_type(type)) return ret(c, kStatusTypeMismatch, 4);
    set_state(o, 0);
    ret(c, kStatusSuccess, 4);
}

// NtPulseEvent can satisfy current waits but leaves the event reset.
void nt_pulse_event(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0)), out = arg(c, 1);
    if (!o) return ret(c, kStatusInvalidHandle, 8);
    if (!is_event_type(type_of(o))) return ret(c, kStatusTypeMismatch, 8);
    const int32_t previous = set_event_locked(o, 1);
    set_state(o, 0);
    if (out) st(c, out, uint32_t(previous));
    ret(c, kStatusSuccess, 8);
}

// These Xbox exports return the fixed-size BasicInformation records.
void nt_query_event(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0)), out = arg(c, 1);
    if (!o) return ret(c, kStatusInvalidHandle, 8);
    const uint8_t type = type_of(o);
    if (!is_event_type(type)) return ret(c, kStatusTypeMismatch, 8);
    st(c, out, type);
    st(c, out + 4, uint32_t(state_of(o)));
    ret(c, kStatusSuccess, 8);
}

void nt_query_mutant(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0)), out = arg(c, 1);
    if (!o) return ret(c, kStatusInvalidHandle, 8);
    if (type_of(o) != kMutant) return ret(c, kStatusTypeMismatch, 8);
    st(c, out, uint32_t(state_of(o)));
    rt::st8(mem(c), out + 4, t_self && ld(c, o + kMutantOwner) == t_self->kthread, 0);
    rt::st8(mem(c), out + 5, rt::ld8(mem(c), o + kMutantAbandoned, 0), 0);
    ret(c, kStatusSuccess, 8);
}

void nt_query_semaphore(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0)), out = arg(c, 1);
    if (!o) return ret(c, kStatusInvalidHandle, 8);
    if (type_of(o) != kSemaphore) return ret(c, kStatusTypeMismatch, 8);
    st(c, out, uint32_t(state_of(o)));
    st(c, out + 4, ld(c, o + kSemaphoreLimit));
    ret(c, kStatusSuccess, 8);
}

// NTSTATUS KeWaitForSingleObject(PVOID Object, KWAIT_REASON, KPROCESSOR_MODE,
//     BOOLEAN Alertable, PLARGE_INTEGER Timeout) (159). Nothing queues APCs
// (I/O completes at once), so an alertable wait is an ordinary one.
void ke_wait_for_single_object(rt::Context& c) {
    const uint32_t o = arg(c, 0), timeout = arg(c, 4);
    // KPROCESSOR_MODE and BOOLEAN are bytes: what the caller pushed above them is no part of them.
    const bool alertable = (arg(c, 2) & 0xFF) == 1 && (arg(c, 3) & 0xFF);
    const uint32_t r = deliver_apcs(c, wait_single(o, timeout_at(c, timeout), alertable));
    ret(c, r, 20);
}

// NTSTATUS KeWaitForMultipleObjects(ULONG Count, PVOID Object[], WAIT_TYPE,
//     KWAIT_REASON, KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER Timeout,
//     PKWAIT_BLOCK WaitBlockArray) (158). Without a wait block array the
// kernel's own three blocks hold at most three objects.
void ke_wait_for_multiple_objects(rt::Context& c) {
    constexpr uint32_t inline_wait_blocks = 3, wait_block_size = 24;
    const uint32_t count = arg(c, 0), array = arg(c, 1), type = arg(c, 2), mode = arg(c, 4) & 0xFF;
    const uint32_t timeout = arg(c, 6), blocks = arg(c, 7);
    if (!count || count > kMaxWaitObjects || type > 1 || mode > 1 || !array || uint64_t(array) + 4 * count > c.mem_size ||
        (timeout && uint64_t(timeout) + 8 > c.mem_size) || (!blocks && count > inline_wait_blocks) ||
        (blocks && uint64_t(blocks) + wait_block_size * count > c.mem_size))
        return ret(c, kStatusInvalidParameter, 32);

    std::array<uint32_t, kMaxWaitObjects> objects;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t object = ld(c, array + 4 * i);
        if (!object || uint64_t(object) + 8 > c.mem_size) return ret(c, kStatusInvalidParameter, 32);
        switch (type_of(object)) {
            case kMutant:
                if (uint64_t(object) + 0x1D > c.mem_size) return ret(c, kStatusInvalidParameter, 32);
                break;
            case kNotificationEvent: case kSynchronizationEvent: case kSemaphore: case kThreadObject:
            case kNotificationTimer: case kSynchronizationTimer: break;
            default: return ret(c, kStatusTypeMismatch, 32);
        }
        const auto prior = std::span(objects).first(i);
        if (type == 0 && std::ranges::find(prior, object) != prior.end()) return ret(c, kStatusInvalidParameter, 32);
        objects[i] = object;
    }
    // The scheduler holds its own wait records. Only an alertable user
    // wait can deliver the queued guest user APCs.
    const bool alertable = mode == 1 && (arg(c, 5) & 0xFF);
    const uint32_t status = deliver_apcs(c, wait(std::span(objects).first(count), type == 0, timeout_at(c, timeout), alertable));
    ret(c, status, 32);
}
// The signal and the wait are one dispatcher operation.
void nt_signal_and_wait_for_single_object_ex(rt::Context& c) {
    const uint32_t signal_handle = arg(c, 0), wait_handle = arg(c, 1), mode = arg(c, 2) & 0xFF;
    if (mode > 1) return ret(c, kStatusInvalidParameter, 20);
    const bool alertable = mode == 1 && (arg(c, 3) & 0xFF);
    const auto until = timeout_at(c, arg(c, 4));
    std::unique_lock lk(s().mu);
    const uint32_t signal_object = object_of(signal_handle), wait_object = object_of(wait_handle);
    if (!signal_object || !wait_object) return ret(c, kStatusInvalidHandle, 20);
    const uint8_t type = type_of(signal_object);
    uint32_t status = kStatusSuccess;
    int32_t previous;
    if (is_event_type(type)) set_event_locked(signal_object, 1);
    else if (type == kSemaphore) status = release_semaphore_locked(signal_object, 1, previous);
    else if (type == kMutant) status = release_mutant_locked(signal_object, previous);
    else status = kStatusTypeMismatch;
    if (status) return ret(c, status, 20);

    status = wait_locked(lk, std::span(&wait_object, 1), false, until, alertable);
    lk.unlock();
    ret(c, deliver_apcs(c, status), 20);
}

// A wait on a file, as GetOverlappedResult waits for a read without an event
// (XACT's of a sound bank, kernel_io.cpp's StreamReader). With a time given it is
// only asked about: the thread that waits keeps the guest's processor.
uint32_t wait_file(const rt::Context& c, uint32_t handle, uint32_t timeout) {
    const auto over = wait_for_file(handle, timeout_at(c, timeout) == std::nullopt);
    return !over ? kStatusInvalidHandle : *over ? kStatusSuccess : kStatusTimeout;
}

// NTSTATUS NtWaitForSingleObjectEx(HANDLE, KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER) (235)
void nt_wait_for_single_object_ex(rt::Context& c) {
    const uint32_t o = object_of(arg(c, 0));
    if (!o) return ret(c, wait_file(c, arg(c, 0), arg(c, 3)), 16);
    const bool alertable = (arg(c, 1) & 0xFF) == 1 && (arg(c, 2) & 0xFF);
    const uint32_t r = deliver_apcs(c, wait_single(o, timeout_at(c, arg(c, 3)), alertable));
    ret(c, r, 16);
}
// NTSTATUS NtWaitForSingleObject(HANDLE, BOOLEAN Alertable, PLARGE_INTEGER) (234)
void nt_wait_for_single_object(rt::Context& c) {
    const uint32_t o = object_of(arg(c, 0));
    if (!o) return ret(c, wait_file(c, arg(c, 0), arg(c, 2)), 12);
    const uint32_t r = deliver_apcs(c, wait_single(o, timeout_at(c, arg(c, 2)), (arg(c, 1) & 0xFF) != 0));  // user mode
    ret(c, r, 12);
}
// NTSTATUS NtWaitForMultipleObjectsEx(ULONG Count, HANDLE[], WAIT_TYPE (0 all,
//     1 any), KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER) (233)
void nt_wait_for_multiple_objects_ex(rt::Context& c) {
    const uint32_t n = arg(c, 0), hs = arg(c, 1), type = arg(c, 2), mode = arg(c, 3) & 0xFF;
    if (n == 0 || n > kMaxWaitObjects || type > 1 || mode > 1 || !hs || uint64_t(hs) + 4 * n > c.mem_size)
        return ret(c, kStatusInvalidParameter, 24);
    std::array<uint32_t, kMaxWaitObjects> objects;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t o = object_of(ld(c, hs + 4 * i));
        if (!o) return ret(c, kStatusInvalidHandle, 24);
        const auto prior = std::span(objects).first(i);
        if (type == 0 && std::ranges::find(prior, o) != prior.end()) return ret(c, kStatusInvalidParameter, 24);
        objects[i] = o;
    }
    const bool alertable = mode == 1 && (arg(c, 4) & 0xFF);
    const uint32_t r = deliver_apcs(c, wait(std::span(objects).first(n), type == 0, timeout_at(c, arg(c, 5)), alertable));
    ret(c, r, 24);
}

// NTSTATUS KeDelayExecutionThread(KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER Interval) (99)
uint32_t yield(bool any_priority = false);
void ke_delay_execution_thread(rt::Context& c) {
    const auto until = timeout_at(c, arg(c, 2));
    const bool alertable = (arg(c, 0) & 0xFF) == 1 && (arg(c, 1) & 0xFF);
    uint32_t r = kStatusSuccess;
    const bool elapsed = !until || *until <= clock::now();
    if (alertable) {
        r = deliver_apcs(c, wait({}, false, elapsed ? std::optional(clock::now()) : until, true));
        if (r == kStatusTimeout) {
            if (elapsed) yield();
            r = kStatusSuccess;
        }
    } else if (elapsed) {
        yield();
    } else {
        wait({}, false, until);
    }
    ret(c, r, 12);
}

// NTSTATUS NtQueueApcThread(HANDLE Thread, PIO_APC_ROUTINE, PVOID ApcRoutineContext,
//     PIO_STATUS_BLOCK, ULONG ApcReserved) (206): a user-mode APC, run with those
// three arguments the next time the thread waits alertably (XAPI's
// QueueUserAPC passes its own trampoline, the function and its argument).
// A thread already in such a wait leaves it with STATUS_USER_APC.
void nt_queue_apc_thread(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0));
    if (!o) return ret(c, kStatusInvalidHandle, 20);
    Thread* t = thread_of(o);
    if (!t) return ret(c, kStatusTypeMismatch, 20);
    if (t->terminated) return ret(c, kStatusUnsuccessful, 20);
    queue_apc_locked(t, {arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4)});
    ret(c, kStatusSuccess, 20);
}

// Another ready thread of the caller's priority or above goes first
// (KeDelayExecutionThread's zero wait). NtYieldExecution's gives way to
// any ready thread (NT's KiFindReadyThread from priority 1): a thread
// spinning on SwitchToThread for a lower one's work had NO_YIELD each time,
// and the work never ran. The caller, still ready, has the processor back
// at the next point the lower one can be preempted.
uint32_t yield(bool any_priority) {
    Thread* me = t_self;
    std::unique_lock lk(s().mu);
    Thread* r = best_ready();
    if (!me || !r || r->priority < (any_priority ? 1 : me->priority)) return kStatusNoYield;
    me->running = false;
    s().current = nullptr;
    s().ready[me->priority].push_back(me);
    me->ready = true;
    me->exception_list = ld(mc(), kpcr());
    me->irql = irql();
    if (r->priority < me->priority && !s().dpc_running) run(r);  // (dispatch would pick the caller again)
    else dispatch();
    wake_clock();
    wait_for_turn(me, lk);
    set_current(&(me == s().threads.front().get() ? mc() : me->ctx));
    return kStatusSuccess;
}
// NTSTATUS NtYieldExecution(VOID) (238)
void nt_yield_execution(rt::Context& c) { ret(c, yield(true), 0); }

// LONG KeSetBasePriorityThread(PKTHREAD, LONG Increment) (143): the old increment.
void ke_set_base_priority_thread(rt::Context& c) {
    const uint32_t kt = arg(c, 0);
    const int32_t inc = int32_t(arg(c, 1));
    std::lock_guard lk(s().mu);
    Thread* t = thread_of(kt);
    if (!t) rt::trap(kernel_addr(143), "KeSetBasePriorityThread: not a thread the runtime made");
    const int old = t->increment;
    const int p = priority_for(inc);
    t->increment = inc;
    if (p != t->priority) {
        if (t->ready) {
            auto& q = s().ready[t->priority];
            q.erase(std::find(q.begin(), q.end(), t));
            s().ready[p].push_back(t);
        }
        t->priority = p;
        rt::st8(mem(mc()), kt + kThreadPriority, uint8_t(p), 0);
        if (Thread* cur = s().current; cur && best_ready() && best_ready()->priority > cur->priority)
            request_preempt();
    }
    ret(c, uint32_t(old), 8);
}

// NTSTATUS NtSuspendThread(HANDLE, PULONG PreviousSuspendCount) (231),
// NtResumeThread (219).
void nt_suspend_thread(rt::Context& c) {
    std::unique_lock lk(s().mu);
    const uint32_t o = object_of(arg(c, 0)), pp = arg(c, 1);
    if (!o) return ret(c, kStatusInvalidHandle, 8);
    Thread* t = thread_of(o);
    if (!t) return ret(c, kStatusTypeMismatch, 8);
    if (t->terminated) return ret(c, kStatusThreadTerminating, 8);
    if (t->suspend >= 127) return ret(c, kStatusSuspendCountExceeded, 8);
    if (pp) st(c, pp, uint32_t(t->suspend));
    ++t->suspend;
    if (t->ready) {
        auto& q = s().ready[t->priority];
        q.erase(std::find(q.begin(), q.end(), t));
        t->ready = false;
    }
    if (t == t_self) {
        ret(c, kStatusSuccess, 8);
        switch_out(t, lk);
        return;
    }
    ret(c, kStatusSuccess, 8);
}
void nt_resume_thread(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0)), pp = arg(c, 1);
    if (!o) return ret(c, kStatusInvalidHandle, 8);
    Thread* t = thread_of(o);
    if (!t) return ret(c, kStatusTypeMismatch, 8);
    if (pp) st(c, pp, uint32_t(t->suspend));
    if (t->suspend && --t->suspend == 0) {
        if (t->waiting) signalled_changed();  // what was signalled while it was suspended
        else if (!t->terminated && !t->running) make_ready(t);
    }
    ret(c, kStatusSuccess, 8);
}

// NTSTATUS ObReferenceObjectByHandle(HANDLE, POBJECT_TYPE, PVOID* Object) (246)
void ob_reference_object_by_handle(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t h = arg(c, 0), type = arg(c, 1), out = arg(c, 2);
    const uint32_t o = object_of(h);
    if (!o) return ret(c, kStatusInvalidHandle, 12);
    if (type) {
        const uint8_t k = type_of(o);
        const uint32_t want = k == kThreadObject ? s().thread_type
                              : k <= kSynchronizationEvent ? s().event_type
                              : k == kMutant ? s().mutant_type
                              : k == kSemaphore ? s().semaphore_type
                                                : s().timer_type;
        if (type != want) return ret(c, kStatusTypeMismatch, 12);
    }
    if (const auto timer = s().object_references.find(o); timer != s().object_references.end())
        ++timer->second.pointers;
    st(c, out, o);
    ret(c, kStatusSuccess, 12);
}
// VOID FASTCALL ObfDereferenceObject(PVOID) (250)
void obf_dereference_object(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const auto timer = s().object_references.find(c.ecx);
    if (timer != s().object_references.end() && timer->second.pointers) {
        --timer->second.pointers;
        delete_object_if_unused(c.ecx);
    }
    ret(c, c.eax, 0);
}

// BOOLEAN KeInsertQueueDpc(PRKDPC, PVOID SystemArgument1, PVOID SystemArgument2) (119)
void ke_insert_queue_dpc(rt::Context& c) {
    const uint32_t dpc = arg(c, 0);
    std::lock_guard lk(s().mu);
    if (rt::ld8(mem(c), dpc + 2, 0)) return ret(c, 0, 12);
    rt::st8(mem(c), dpc + 2, 1, 0);
    st(c, dpc + 0x14, arg(c, 1));
    st(c, dpc + 0x18, arg(c, 2));
    s().dpcs.push_back(dpc);
    request_preempt();
    wake_clock();
    ret(c, 1, 12);
}
// BOOLEAN KeRemoveQueueDpc(PRKDPC) (137)
void ke_remove_queue_dpc(rt::Context& c) {
    const uint32_t dpc = arg(c, 0);
    std::lock_guard lk(s().mu);
    auto it = std::find(s().dpcs.begin(), s().dpcs.end(), dpc);
    if (it == s().dpcs.end()) return ret(c, 0, 4);
    s().dpcs.erase(it);
    rt::st8(mem(c), dpc + 2, 0, 0);
    ret(c, 1, 4);
}

// PVOID ExAllocatePoolWithTag(SIZE_T, ULONG Tag) (15), VOID ExFreePool(PVOID) (17),
// ULONG ExQueryPoolBlockSize(PVOID) (23)
void ex_allocate_pool_with_tag(rt::Context& c) {
    std::lock_guard lk(s().mu);
    ret(c, pool_alloc(arg(c, 0)), 8);
}
void ex_free_pool(rt::Context& c) {
    std::lock_guard lk(s().mu);
    pool_free(arg(c, 0));
    ret(c, c.eax, 4);
}
void ex_query_pool_block_size(rt::Context& c) {
    std::lock_guard lk(s().mu);
    auto it = s().pool_used.find(arg(c, 0));
    ret(c, it == s().pool_used.end() ? 0 : it->second, 4);
}

// NTSTATUS KeSaveFloatingPointState(PKFLOATING_SAVE) (139) and Restore (138):
// each host thread keeps its own x87 state.
void ke_save_fp(rt::Context& c) { ret(c, kStatusSuccess, 4); }
// VOID KeStallExecutionProcessor(ULONG MicroSeconds) (151): busy, no switch.
void ke_stall_execution_processor(rt::Context& c) {
    if (clock::is_virtual()) {
        clock::spend(std::chrono::microseconds(arg(c, 0)));
    } else {
        const auto until = clock::now() + std::chrono::microseconds(arg(c, 0));
        while (clock::now() < until) {
        }
    }
    ret(c, c.eax, 4);
}
// VOID KeBugCheck(ULONG) (95)
void ke_bug_check(rt::Context& c) {
    unsupported(95, strf("KeBugCheck %08X", arg(c, 0)));
}

struct Fn {
    const char* name;
    uint16_t arg_bytes;
    HleFn fn;
};
constexpr Fn kFns[] = {
    {"PsCreateSystemThreadEx", 40, ps_create_system_thread_ex},
    {"PsTerminateSystemThread", 4, ps_terminate_system_thread},
    {"NtCreateEvent", 16, nt_create_event},
    {"NtCreateMutant", 12, nt_create_mutant},
    {"NtReleaseMutant", 8, nt_release_mutant},
    {"NtCreateTimer", 12, nt_create_timer},
    {"NtQueryTimer", 8, nt_query_timer},
    {"NtSetTimerEx", 32, nt_set_timer_ex},
    {"NtCancelTimer", 8, nt_cancel_timer},
    {"NtCreateSemaphore", 16, nt_create_semaphore},
    {"KeInitializeSemaphore", 12, ke_initialize_semaphore},
    {"NtReleaseSemaphore", 12, nt_release_semaphore},
    {"NtSetEvent", 8, nt_set_event},
    {"NtPulseEvent", 8, nt_pulse_event},
    {"NtQueryEvent", 8, nt_query_event},
    {"NtQueryMutant", 8, nt_query_mutant},
    {"NtQuerySemaphore", 8, nt_query_semaphore},
    {"NtClearEvent", 4, nt_clear_event},
    {"KeSetEvent", 12, ke_set_event},
    {"KeResetEvent", 4, ke_reset_event},
    {"KeWaitForSingleObject", 20, ke_wait_for_single_object},
    {"KeWaitForMultipleObjects", 32, ke_wait_for_multiple_objects},
    {"NtWaitForSingleObject", 12, nt_wait_for_single_object},
    {"NtWaitForSingleObjectEx", 16, nt_wait_for_single_object_ex},
    {"NtSignalAndWaitForSingleObjectEx", 20, nt_signal_and_wait_for_single_object_ex},
    {"NtWaitForMultipleObjectsEx", 24, nt_wait_for_multiple_objects_ex},
    {"KeDelayExecutionThread", 12, ke_delay_execution_thread},
    {"NtQueueApcThread", 20, nt_queue_apc_thread},
    {"NtYieldExecution", 0, nt_yield_execution},
    {"KeSetBasePriorityThread", 8, ke_set_base_priority_thread},
    {"NtSuspendThread", 8, nt_suspend_thread},
    {"NtResumeThread", 8, nt_resume_thread},
    {"ObReferenceObjectByHandle", 12, ob_reference_object_by_handle},
    {"ObfDereferenceObject", 4, obf_dereference_object},  // fastcall: ecx, nothing popped,
    {"KeInsertQueueDpc", 12, ke_insert_queue_dpc},
    {"KeRemoveQueueDpc", 4, ke_remove_queue_dpc},
    {"ExAllocatePoolWithTag", 8, ex_allocate_pool_with_tag},
    {"ExFreePool", 4, ex_free_pool},
    {"ExQueryPoolBlockSize", 4, ex_query_pool_block_size},
    {"KeSaveFloatingPointState", 4, ke_save_fp},
    {"KeRestoreFloatingPointState", 4, ke_save_fp},
    {"KeStallExecutionProcessor", 4, ke_stall_execution_processor},
    {"KeBugCheck", 4, ke_bug_check},
};

}  // namespace

// ------------------------------------------------------------ the API
void init_main(rt::Context& c, uint32_t kthread, GuestCall call) {
    State& st_ = s();
    st_.main = &c;
    st_.call = call;
    st_.main_host = std::this_thread::get_id();
    auto t = std::make_unique<Thread>();
    t->kthread = kthread;
    t->id = st_.next_id++;
    t->running = true;
    t->stack_base = ld(c, kpcr() + 4);
    t->stack_limit = ld(c, kpcr() + 8);
    st(c, kthread + kThreadUniqueId, t->id);
    rt::st8(mem(c), kthread + kThreadPriority, 8, 0);
    init_header(kthread, kThreadObject, uint8_t(kKThreadSize / 4), 0);
    t_self = t.get();
    st_.current = t.get();
    st_.start = st_.next_ms = clock::now();
    st_.quantum_end = st_.start + kQuantum;
    // DPCs' registers and a 64 KB stack of their own; new threads start from the same state.
    st_.dpc_ctx = c;
    st_.start_ctx = c;
    const uint32_t dpc_stack = contiguous(0x10000, 0, 0xFFFFFFFFu, 0x1000, 4);
    st_.dpc_ctx.esp = dpc_stack + 0x10000 - 16;
    st_.threads.push_back(std::move(t));
    if (clock::is_virtual()) {
        rt::g_preempt.store(true);  // every preemption point counts (preempt())
        std::lock_guard lk(st_.mu);
        update_due();
        if (self_playing()) needed_thread(watch_play).detach();
    } else {
        needed_thread(clock_thread).detach();
    }
}

bool started() { return s().main != nullptr; }
void run_ends() { g_run_ends = true; }
bool on_main_thread() { return !started() || std::this_thread::get_id() == s().main_host; }

void init_main_call_for_tests(GuestCall call) { s().call = call; }

uint64_t clock_looks() { return s().clock_looks.load(std::memory_order_relaxed); }

void sleep_until(Clock::time_point t) {
    if (!t_self || !started()) {
        std::this_thread::sleep_until(t - std::chrono::duration_cast<Clock::duration>(clock::ahead()));
        return;
    }
    wait({}, false, t);
}

// Under virtual time both are the plain wait above: time moves only as the
// guest does, so there's no late wake-up to correct and no idle processor
// to hand back early, and a run stays the same frame for frame.
void pace_until(Clock::time_point t) {
    Thread* me = t_self;
    if (!me || !started() || clock::is_virtual()) {
        sleep_until(t);
        return;
    }
    {
        std::lock_guard lk(s().mu);
        me->pacing = true;
    }
    sleep_until(t);
    std::lock_guard lk(s().mu);
    me->pacing = false;
    if (s().prompt == me) s().prompt = nullptr;
}

void yield_until(Clock::time_point t) {
    Thread* me = t_self;
    if (!me || !started() || clock::is_virtual()) {
        sleep_until(t);
        return;
    }
    std::unique_lock lk(s().mu);
    if (t <= clock::now()) return;
    me->object_count = 0;
    me->wait_all = false;
    me->alertable = false;
    me->waiting = true;
    me->yielding = true;
    me->deadline = t;
    s().waiting.push_back(me);
    note_due(me->deadline);
    switch_out(me, lk);
    me->yielding = false;  // (its deadline may have ended it first)
}

void leap_to(Clock::time_point t) {
    if (clock::is_virtual()) return;
    const auto by = t - clock::now();
    if (by <= Clock::duration::zero()) return;
    if (!t_self || !started()) return clock::leap(by);
    std::unique_lock lk(s().mu);
    clock::leap(by);
    process_time(lk, clock::now());
}

void run_soon(void (*work)()) {
    std::lock_guard lk(s().mu);
    s().soon = work;
    request_preempt();
}

void set_event(uint32_t event, int increment) {
    std::lock_guard lk(s().mu);
    set_event_locked(event, increment);
}

bool signal_event_handle(uint32_t handle) {
    std::lock_guard lk(s().mu);
    const uint32_t event = object_of(handle);
    if (!event || !is_event_type(type_of(event))) return false;
    set_event_locked(event, 1);
    return true;
}

void wait_object(uint32_t object) { wait_single(object, std::nullopt); }

void call_guest(rt::Context& c, uint32_t fn, std::initializer_list<uint32_t> args) {
    if (!s().call) rt::trap(fn, "a guest call from the kernel before the scheduler started");
    s().call(c, fn, args);
}

void queue_apc_self(uint32_t routine, uint32_t context, uint32_t arg1, uint32_t arg2) {
    Thread* me = t_self;
    if (!me) rt::trap(0, "an APC queued outside a guest thread");
    std::lock_guard lk(s().mu);
    queue_apc_locked(me, {routine, context, arg1, arg2});
}

uint64_t interrupt_time() {
    // The state made before the clock is read: in one expression the two
    // could be evaluated the other way round, and the first call's start
    // come after its now (an elapsed time wrapped to centuries).
    const Clock::time_point start = s().start;
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now() - start).count() / 100);
}

void set_data_export(uint32_t ordinal, uint32_t addr) {
    switch (ordinal) {
        case 156: s().tick_count = addr; break;
        case 259: s().thread_type = addr; break;
        case 16: s().event_type = addr; break;
        case 22: s().mutant_type = addr; break;
        case 30: s().semaphore_type = addr; break;
        case 31: s().timer_type = addr; break;
        case 71: s().file_type = addr; break;
        default: break;
    }
}

uint32_t set_timer(rt::Context& c, uint32_t t, int64_t due, uint32_t period, uint32_t dpc) {
    std::lock_guard lk(s().mu);
    return arm_timer(c, t, due, State::Timer{0, period, dpc}) ? 1u : 0u;
}

bool cancel_timer(rt::Context& c, uint32_t t) {
    std::lock_guard lk(s().mu);
    return disarm_timer(c, t);
}

// The object kept: the caller may use it after the handle closes.
void keep_object(uint32_t object) {
    if (const auto references = s().object_references.find(object); references != s().object_references.end())
        references->second.kept = true;
}
uint32_t event_object(uint32_t handle, bool keep) {
    std::lock_guard lk(s().mu);
    const uint32_t event = object_of(handle);
    if (!event || !is_event_type(type_of(event))) return 0;
    if (keep) keep_object(event);
    return event;
}

uint32_t handle_object(uint32_t h, bool keep) {
    std::lock_guard lk(s().mu);
    auto it = s().handles.find(h);
    if (it == s().handles.end()) return 0;
    if (keep) keep_object(it->second);
    return it->second;
}
bool close_handle(uint32_t h) {
    std::lock_guard lk(s().mu);
    const auto handle = s().handles.find(h);
    if (handle == s().handles.end()) return false;
    const auto named = s().object_names.find(handle->second);
    if (named != s().object_names.end() && --named->second.handles == 0 && !named->second.permanent) {
        s().named_objects.erase(named->second.key);
        s().object_names.erase(named);
    }
    const uint32_t object = handle->second;
    s().handles.erase(handle);
    if (const auto timer = s().object_references.find(object); timer != s().object_references.end()) {
        --timer->second.handles;
        delete_object_if_unused(object);
    }
    return true;
}

uint32_t allocate_pool(uint32_t bytes) {
    std::lock_guard lk(s().mu);
    return pool_alloc(bytes);
}

void free_pool(uint32_t address) {
    std::lock_guard lk(s().mu);
    pool_free(address);
}

void register_kernel_sched() {
    for (const Fn& f : kFns) {
        const KernelExport* e = kernel_export(f.name);
        if (!e || e->arg_bytes != f.arg_bytes) {
            std::fprintf(stderr, "qilin: kernel export %s: argument size mismatch\n", f.name);
            std::exit(3);
        }
        register_hle(kernel_addr(e->ordinal), e->name, f.fn);
    }
}

}  // namespace qilin::host::sched

// The preemption point lifted code reaches at its backward branches (and
// QILIN_TICK's callers): DPCs first, then a higher-priority thread, or one
// of the same priority when the quantum is over. Nothing switches at
// DISPATCH_LEVEL and above; the flag stays set until the level drops.
namespace qilin::rt {
using namespace qilin::host::sched;
void preempt() {
    // (A thread of the scheduler's means it has started: init_main sets
    // main before the first; the state is looked at only past the quick
    // return, which with virtual time is nearly every call.)
    Thread* me = t_self;
    if (!me) return;
    const bool virt = host::clock::is_virtual();
    if (virt) {  // a little work done; on only when something is due
        host::clock::spend(host::clock::kPollCost);
        if (!g_switch.load(std::memory_order_relaxed) &&
            host::clock::now().time_since_epoch().count() < g_due.load(std::memory_order_relaxed))
            return;
    }
    auto& S = s();
    if (!S.main) return;
    std::unique_lock lk(S.mu);
    if (irql() >= kDispatchLevel) return;
    if (virt) {
        g_switch.store(false, std::memory_order_relaxed);
        process_time(lk, host::clock::now());
        update_due();
    } else {
        g_preempt.store(false);
    }
    if (S.soon) std::exchange(S.soon, nullptr)();
    if (!S.dpcs.empty() && !S.dpc_running) {
        S.dpc_running = true;
        run_dpcs(lk);
        S.dpc_running = false;
    }
    if (S.current == me && host::clock::now() >= S.quantum_end) decay(me);
    Thread* r = best_ready();
    if (!r || S.current != me) return;
    const bool higher = r->priority > me->priority;
    const bool turn = r->priority >= me->priority && (host::clock::now() >= S.quantum_end || r == S.prompt);
    if (!higher && !turn) return;
    me->running = false;
    S.current = nullptr;
    S.ready[me->priority].push_back(me);
    me->ready = true;
    me->exception_list = ld(mc(), kpcr());
    me->irql = irql();
    dispatch();
    wait_for_turn(me, lk);
    host::set_current(&(me == S.threads.front().get() ? mc() : me->ctx));
}
}  // namespace qilin::rt

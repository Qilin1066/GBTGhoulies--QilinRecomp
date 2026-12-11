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

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>
#if defined(QILIN_IOS)
#include <cstdlib>
#include <functional>
#include <pthread.h>
#endif

#include "clock.hpp"
#include "host.hpp"
#include "strf.hpp"
#include "time.hpp"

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
                   kStatusSuspendCountExceeded = 0xC000004A, kStatusUserApc = 0xC0;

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
// the guest's, so on iPadOS and iOS, whose threads get 512 KB, it has a
// 16 MB stack (what Windows gives every thread of the desktop game);
// elsewhere a std::thread, as before.
template <class F>
void start_host_thread(F body) {
#if defined(QILIN_IOS)
    auto* fn = new std::function<void()>(std::move(body));
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, size_t(16) << 20);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t id;
    const int r = pthread_create(&id, &attr, [](void* p) -> void* {
        std::unique_ptr<std::function<void()>> f(static_cast<std::function<void()>*>(p));
        (*f)();
        return nullptr;
    }, fn);
    pthread_attr_destroy(&attr);
    if (r != 0) {
        delete fn;
        std::fprintf(stderr, "qilin_run: can't start a thread (%s)\n", std::strerror(r));
        std::fflush(nullptr);
        std::abort();
    }
#else
    std::thread([body = std::move(body)]() mutable {
        guard_thread_stack();
        body();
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
    std::deque<std::array<uint32_t, 4>> apcs;
    bool alertable = false;  // in such a wait now
    // The NT_TIB fields the processor's KPCR holds for the running thread.
    uint32_t exception_list = 0xFFFFFFFFu, stack_base = 0, stack_limit = 0;
    uint8_t irql = 0;  // the KPCR's Irql while it runs (switches happen below DISPATCH_LEVEL)
    rt::Context ctx{};  // a created thread's registers (the main thread's are the runtime's)
};

struct State {
    std::mutex mu;
    std::condition_variable clock_cv;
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
    };
    std::map<uint32_t, Timer> timers;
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
    // Kernel objects by handle: the object's guest address.
    std::map<uint32_t, uint32_t> handles;
    uint32_t next_handle = 0x40000;
    // The kernel's pool: chunks of contiguous memory, first fit.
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
    rt::g_preempt.store(true, std::memory_order_relaxed);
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
    t->cv.notify_one();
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
    s().clock_cv.notify_one();
}

void idle_advance(std::unique_lock<std::mutex>& lk);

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
    s().clock_cv.notify_one();
    me->cv.wait(lk, [&] { return me->running; });
    set_current(&(me == s().threads.front().get() ? mc() : me->ctx));
}

// ------------------------------------------------------------ objects
uint8_t type_of(uint32_t o) { return rt::ld8(mem(mc()), o, 0); }
int32_t state_of(uint32_t o) { return int32_t(ld(mc(), o + 4)); }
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

// The calling guest thread waits (KeWaitForMultipleObjects's semantics).
// An alertable user-mode wait ends with STATUS_USER_APC when an APC is
// queued (or already is); the caller then runs them (deliver_apcs).
uint32_t wait(std::span<const uint32_t> objects, bool all, std::optional<Clock::time_point> until, bool alertable = false) {
    Thread* me = t_self;
    if (!me) rt::trap(0, "a kernel wait outside a guest thread");
    std::unique_lock lk(s().mu);
    if (alertable && !me->apcs.empty()) return kStatusUserApc;
    me->alertable = alertable;
    std::ranges::copy(objects, me->objects.begin());
    me->object_count = objects.size();
    me->wait_all = all;
    if (auto r = try_satisfy(me)) return *r;
    if (until && *until <= clock::now()) return kStatusTimeout;
    if (irql() >= kDispatchLevel) rt::trap(0, "a kernel wait at DISPATCH_LEVEL or above (a bug check on the Xbox)");
    me->waiting = true;
    me->deadline = until.value_or(Clock::time_point::max());
    s().waiting.push_back(me);
    note_due(me->deadline);
    switch_out(me, lk);
    me->alertable = false;
    return me->result;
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
            apc = me->apcs.front();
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
        s().next_ms = now;
        write_tick_count(now);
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

// Virtual time: when preempt() next has work (see g_due).
void update_due() {
    Clock::time_point t = s().next_ms + std::chrono::milliseconds(1);
    for (Thread* w : s().waiting) t = std::min(t, w->deadline);
    for (const auto& [addr, tm] : s().timers) t = std::min(t, s().start + std::chrono::nanoseconds(tm.due * 100));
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
            Clock::time_point next = Clock::time_point::max();
            for (Thread* w : s().waiting) next = std::min(next, w->deadline);
            for (const auto& [addr, tm] : s().timers) next = std::min(next, s().start + std::chrono::nanoseconds(tm.due * 100));
            if (next == Clock::time_point::max()) rt::trap(0, "every guest thread waits with nothing to wake it (virtual time)");
            clock::advance_to(next);
        }
        process_time(lk, clock::now());
    }
    s().idling = false;
    update_due();
}

void clock_thread() {
    std::unique_lock lk(s().mu);
    for (;;) {
        Clock::time_point next = s().next_ms + std::chrono::milliseconds(1);
        for (Thread* t : s().waiting) next = std::min(next, t->deadline);
        s().clock_cv.wait_until(lk, next);
        process_time(lk, clock::now());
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
    for (uint32_t mutant : me->owned_mutants) {
        // Drop every recursion level. The first subsequent waiter acquires
        // the mutant and observes its abandoned state.
        set_state(mutant, 1);
        st(mc(), mutant + kMutantOwner, 0);
        rt::st8(mem(mc()), mutant + kMutantAbandoned, 1, 0);
    }
    me->owned_mutants.clear();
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
uint32_t new_handle(uint32_t object) {
    std::lock_guard lk(s().mu);
    const uint32_t h = s().next_handle;
    s().next_handle += 4;
    s().handles[h] = object;
    return h;
}

// ------------------------------------------------------------ the pool
uint32_t pool_alloc(uint32_t bytes) {
    bytes = (std::max(bytes, 1u) + 15) & ~15u;
    for (auto it = s().pool_free.begin(); it != s().pool_free.end(); ++it) {
        if (it->second < bytes) continue;
        const uint32_t a = it->first, size = it->second;
        s().pool_free.erase(it);
        if (size > bytes) s().pool_free[a + bytes] = size - bytes;
        s().pool_used[a] = bytes;
        std::memset(mc().mem + a, 0, bytes);
        return a;
    }
    const uint32_t chunk = std::max<uint32_t>(0x10000, (bytes + 0xFFFF) & ~0xFFFFu);
    const uint32_t a = contiguous(chunk, 0, 0xFFFFFFFFu, 16, 4);
    if (!a) return 0;
    s().pool_free[a] = chunk;
    return pool_alloc(bytes);
}
void pool_free(uint32_t a) {
    auto it = s().pool_used.find(a);
    if (it == s().pool_used.end()) rt::trap(0, "ExFreePool: not a pool block");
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
    const uint32_t stack = std::max<uint32_t>((kstack + 0xFFF) & ~0xFFFu, 0x4000) + ((tls + 0xFFF) & ~0xFFFu);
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
// Objects are never freed here, so a name stays for the run.
constexpr uint32_t kStatusObjectNameExists = 0x40000000;
std::map<std::string, uint32_t>& named_objects() {  // under s().mu
    static std::map<std::string, uint32_t> m;
    return m;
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
    const uint8_t kind = uint8_t(type ? kSynchronizationEvent : kNotificationEvent);
    const bool named = oa && ld(c, oa + 4);
    const std::string key = named ? object_key(c, oa) : std::string();
    uint32_t o, existing = 0;
    {
        std::lock_guard lk(s().mu);
        if (named)
            if (const auto it = named_objects().find(key); it != named_objects().end()) existing = it->second;
        o = existing;
        if (!o) {
            o = pool_alloc(16);
            if (!o) return ret(c, kStatusNoMemory, 16);
            init_header(o, kind, 4, initial ? 1 : 0);
            if (named) named_objects()[key] = o;
        }
    }
    if (existing) {
        if (rt::ld8(rt::Mem{c.mem, c.mem_size}, existing, 0) != kind) unsupported(189, "NtCreateEvent: the name belongs to an object of another type");
        st(c, ph, new_handle(existing));
        ret(c, kStatusObjectNameExists, 16);
        return;
    }
    st(c, ph, new_handle(o));
    ret(c, kStatusSuccess, 16);
}

// NTSTATUS NtCreateMutant(PHANDLE, POBJECT_ATTRIBUTES, BOOLEAN InitialOwner) (192)
void nt_create_mutant(rt::Context& c) {
    const uint32_t ph = arg(c, 0), oa = arg(c, 1), owner = arg(c, 2) & 0xFF;
    const bool named = oa && ld(c, oa + 4);
    const std::string key = named ? object_key(c, oa) : std::string();
    uint32_t o, existing = 0;
    {
        std::lock_guard lk(s().mu);
        if (named)
            if (const auto it = named_objects().find(key); it != named_objects().end()) existing = it->second;
        o = existing;
        if (!o) {
            o = pool_alloc(0x20);
            if (!o) return ret(c, kStatusNoMemory, 12);
            init_header(o, kMutant, 8, 1);
            if (owner && t_self) acquire(o, t_self);
            if (named) named_objects()[key] = o;
        }
    }
    if (existing) {  // opened, not created: the caller doesn't own it, whatever it asked
        if (rt::ld8(rt::Mem{c.mem, c.mem_size}, existing, 0) != kMutant) unsupported(192, "NtCreateMutant: the name belongs to an object of another type");
        st(c, ph, new_handle(existing));
        ret(c, kStatusObjectNameExists, 12);
        return;
    }
    st(c, ph, new_handle(o));
    ret(c, kStatusSuccess, 12);
}

// NTSTATUS NtReleaseMutant(HANDLE, PLONG PreviousCount) (221)
void nt_release_mutant(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0)), pp = arg(c, 1);
    if (!o) return ret(c, kStatusInvalidHandle, 8);
    if (type_of(o) != kMutant) return ret(c, kStatusTypeMismatch, 8);
    if (!t_self || ld(mc(), o + kMutantOwner) != t_self->kthread) return ret(c, kStatusMutantNotOwned, 8);
    const int32_t prev = state_of(o);
    set_state(o, prev + 1);
    if (prev == 0) {
        st(mc(), o + kMutantOwner, 0);
        std::erase(t_self->owned_mutants, o);
        signalled_changed(1);  // MUTANT_INCREMENT
    }
    if (pp) st(c, pp, uint32_t(prev));
    ret(c, kStatusSuccess, 8);
}

// NTSTATUS NtCreateSemaphore(PHANDLE, POBJECT_ATTRIBUTES, LONG InitialCount, LONG MaximumCount) (193)
void nt_create_semaphore(rt::Context& c) {
    const uint32_t ph = arg(c, 0), oa = arg(c, 1);
    const int32_t initial = int32_t(arg(c, 2)), maximum = int32_t(arg(c, 3));
    if (maximum <= 0 || initial < 0 || initial > maximum) return ret(c, kStatusInvalidParameter, 16);
    const bool named = oa && ld(c, oa + 4);
    const std::string key = named ? object_key(c, oa) : std::string();
    uint32_t o = 0;
    uint32_t status = kStatusSuccess;
    {
        std::lock_guard lk(s().mu);
        if (named) {
            if (const auto it = named_objects().find(key); it != named_objects().end()) {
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
            if (named) named_objects()[key] = o;
        }
    }
    st(c, ph, new_handle(o));
    ret(c, status, 16);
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
    const int32_t previous = state_of(o);
    const int64_t next = int64_t(previous) + count;
    if (next > int32_t(ld(c, o + kSemaphoreLimit))) return ret(c, kStatusSemaphoreLimitExceeded, 12);
    set_state(o, int32_t(next));
    if (!previous) signalled_changed(1);  // SEMAPHORE_INCREMENT
    if (pp) st(c, pp, uint32_t(previous));
    ret(c, kStatusSuccess, 12);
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
    if (type != kNotificationEvent && type != kSynchronizationEvent) return ret(c, kStatusTypeMismatch, 8);
    const int32_t prev = set_event_locked(o, 1);  // EVENT_INCREMENT
    if (pp) st(c, pp, uint32_t(prev));
    ret(c, kStatusSuccess, 8);
}

// NTSTATUS NtClearEvent(HANDLE) (186)
void nt_clear_event(rt::Context& c) {
    std::lock_guard lk(s().mu);
    const uint32_t o = object_of(arg(c, 0));
    if (!o) return ret(c, kStatusInvalidHandle, 4);
    const uint8_t type = type_of(o);
    if (type != kNotificationEvent && type != kSynchronizationEvent) return ret(c, kStatusTypeMismatch, 4);
    set_state(o, 0);
    ret(c, kStatusSuccess, 4);
}

// NTSTATUS KeWaitForSingleObject(PVOID Object, KWAIT_REASON, KPROCESSOR_MODE,
//     BOOLEAN Alertable, PLARGE_INTEGER Timeout) (159). Nothing queues APCs
// (I/O completes at once), so an alertable wait is an ordinary one.
void ke_wait_for_single_object(rt::Context& c) {
    const uint32_t o = arg(c, 0), timeout = arg(c, 4);
    const bool alertable = arg(c, 2) == 1 && (arg(c, 3) & 0xFF);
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
// NTSTATUS NtWaitForSingleObjectEx(HANDLE, KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER) (235)
void nt_wait_for_single_object_ex(rt::Context& c) {
    const uint32_t o = object_of(arg(c, 0));
    if (!o) return ret(c, kStatusInvalidHandle, 16);
    const bool alertable = arg(c, 1) == 1 && (arg(c, 2) & 0xFF);
    const uint32_t r = deliver_apcs(c, wait_single(o, timeout_at(c, arg(c, 3)), alertable));
    ret(c, r, 16);
}
// NTSTATUS NtWaitForSingleObject(HANDLE, BOOLEAN Alertable, PLARGE_INTEGER) (234)
void nt_wait_for_single_object(rt::Context& c) {
    const uint32_t o = object_of(arg(c, 0));
    if (!o) return ret(c, kStatusInvalidHandle, 12);
    const uint32_t r = deliver_apcs(c, wait_single(o, timeout_at(c, arg(c, 2)), (arg(c, 1) & 0xFF) != 0));  // user mode
    ret(c, r, 12);
}
// NTSTATUS NtWaitForMultipleObjectsEx(ULONG Count, HANDLE[], WAIT_TYPE (0 all,
//     1 any), KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER) (233)
void nt_wait_for_multiple_objects_ex(rt::Context& c) {
    const uint32_t n = arg(c, 0), hs = arg(c, 1), type = arg(c, 2);
    if (n == 0 || n > kMaxWaitObjects) return ret(c, kStatusInvalidParameter, 24);
    std::array<uint32_t, kMaxWaitObjects> objects;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t o = object_of(ld(c, hs + 4 * i));
        if (!o) return ret(c, kStatusInvalidHandle, 24);
        objects[i] = o;
    }
    const bool alertable = arg(c, 3) == 1 && (arg(c, 4) & 0xFF);
    const uint32_t r = deliver_apcs(c, wait(std::span(objects).first(n), type == 0, timeout_at(c, arg(c, 5)), alertable));
    ret(c, r, 24);
}

// NTSTATUS KeDelayExecutionThread(KPROCESSOR_MODE, BOOLEAN Alertable, PLARGE_INTEGER Interval) (99)
uint32_t yield();
void ke_delay_execution_thread(rt::Context& c) {
    const auto until = timeout_at(c, arg(c, 2));
    const bool alertable = arg(c, 0) == 1 && (arg(c, 1) & 0xFF);
    uint32_t r = kStatusSuccess;
    if (alertable && (!until || *until > clock::now())) {
        r = deliver_apcs(c, wait({}, false, until, true));
        if (r == kStatusTimeout) r = kStatusSuccess;
    } else if (!until || *until <= clock::now()) {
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
    const uint32_t o = object_of(arg(c, 0));
    if (!o) return ret(c, kStatusInvalidHandle, 20);
    std::lock_guard lk(s().mu);
    Thread* t = thread_of(o);
    if (!t) return ret(c, kStatusTypeMismatch, 20);
    if (t->terminated) return ret(c, kStatusInvalidHandle, 20);
    t->apcs.push_back({arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4)});
    if (t->waiting && t->alertable) {
        std::erase(s().waiting, t);
        t->waiting = false;
        t->result = kStatusUserApc;
        make_ready(t);
    }
    ret(c, kStatusSuccess, 20);
}

// Another ready thread of the caller's priority or above goes first.
uint32_t yield() {
    Thread* me = t_self;
    std::unique_lock lk(s().mu);
    Thread* r = best_ready();
    if (!me || !r || r->priority < me->priority) return kStatusNoYield;
    me->running = false;
    s().current = nullptr;
    s().ready[me->priority].push_back(me);
    me->ready = true;
    me->exception_list = ld(mc(), kpcr());
    me->irql = irql();
    dispatch();
    s().clock_cv.notify_one();
    me->cv.wait(lk, [&] { return me->running; });
    set_current(&(me == s().threads.front().get() ? mc() : me->ctx));
    return kStatusSuccess;
}
// NTSTATUS NtYieldExecution(VOID) (238)
void nt_yield_execution(rt::Context& c) { ret(c, yield(), 0); }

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
    const uint32_t o = object_of(arg(c, 0)), pp = arg(c, 1);
    std::unique_lock lk(s().mu);
    Thread* t = thread_of(o);
    if (!t) return ret(c, kStatusInvalidHandle, 8);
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
    const uint32_t o = object_of(arg(c, 0)), pp = arg(c, 1);
    std::lock_guard lk(s().mu);
    Thread* t = thread_of(o);
    if (!t) return ret(c, kStatusInvalidHandle, 8);
    if (pp) st(c, pp, uint32_t(t->suspend));
    if (t->suspend && --t->suspend == 0 && !t->waiting && !t->terminated && !t->running) make_ready(t);
    ret(c, kStatusSuccess, 8);
}

// NTSTATUS ObReferenceObjectByHandle(HANDLE, POBJECT_TYPE, PVOID* Object) (246)
void ob_reference_object_by_handle(rt::Context& c) {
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
    st(c, out, o);
    ret(c, kStatusSuccess, 12);
}
// VOID FASTCALL ObfDereferenceObject(PVOID) (250): objects aren't freed yet.
void obf_dereference_object(rt::Context& c) { ret(c, c.eax, 0); }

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
    s().clock_cv.notify_one();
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
    {"NtCreateSemaphore", 16, nt_create_semaphore},
    {"NtReleaseSemaphore", 12, nt_release_semaphore},
    {"NtSetEvent", 8, nt_set_event},
    {"NtClearEvent", 4, nt_clear_event},
    {"KeSetEvent", 12, ke_set_event},
    {"KeWaitForSingleObject", 20, ke_wait_for_single_object},
    {"KeWaitForMultipleObjects", 32, ke_wait_for_multiple_objects},
    {"NtWaitForSingleObject", 12, nt_wait_for_single_object},
    {"NtWaitForSingleObjectEx", 16, nt_wait_for_single_object_ex},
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
    } else {
        std::thread(clock_thread).detach();
    }
}

bool started() { return s().main != nullptr; }
bool on_main_thread() { return !started() || std::this_thread::get_id() == s().main_host; }

void sleep_until(Clock::time_point t) {
    if (!t_self || !started()) {
        std::this_thread::sleep_until(t);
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

void set_event(uint32_t event, int increment) {
    std::lock_guard lk(s().mu);
    set_event_locked(event, increment);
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
    me->apcs.push_back({routine, context, arg1, arg2});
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
    const uint64_t now = interrupt_time();
    // Relative (negative), or a system time (100 ns since 1601) turned into
    // the interrupt clock's, which counts from the runtime's start.
    const uint64_t at = time::add(now, time::interval_ticks(due, uint64_t(clock::system_time())));
    std::lock_guard lk(s().mu);
    const bool was = s().timers.erase(t) != 0;
    s().timers[t] = State::Timer{at, period, dpc};
    note_due(time::deadline(s().start, at));
    rt::st8(mem(c), t + 3, 1, 0);  // Header.Inserted
    st(c, t + 4, 0);  // SignalState, through the caller's context (the same memory)
    st(c, t + 0x10, uint32_t(at));
    st(c, t + 0x14, uint32_t(at >> 32));
    st(c, t + 0x20, dpc);
    st(c, t + 0x24, period);
    s().clock_cv.notify_one();
    return was ? 1 : 0;
}

bool cancel_timer(rt::Context& c, uint32_t t) {
    std::lock_guard lk(s().mu);
    const bool was = s().timers.erase(t) != 0;
    rt::st8(mem(c), t + 3, 0, 0);
    return was;
}

uint32_t handle_object(uint32_t h) {
    std::lock_guard lk(s().mu);
    auto it = s().handles.find(h);
    return it == s().handles.end() ? 0 : it->second;
}
bool close_handle(uint32_t h) {
    std::lock_guard lk(s().mu);
    return s().handles.erase(h) != 0;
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
        g_preempt.store(false, std::memory_order_relaxed);
    }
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
    me->cv.wait(lk, [&] { return me->running; });
    host::set_current(&(me == S.threads.front().get() ? mc() : me->ctx));
}
}  // namespace qilin::rt

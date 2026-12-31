// The kernel's threads and scheduler. The Xbox has one processor: one
// guest thread runs at a time, the highest-priority ready one, preempted
// when its quantum ends with another of its priority ready, or at once by
// a higher one or a DPC (unless it runs at DISPATCH_LEVEL or above). Each
// guest thread here is a host thread with its own registers; the one that
// holds the processor runs, the others block. Switches happen where lifted
// code ticks (its backward branches, QILIN_TICK) and in the kernel's waits.
#pragma once

#include <chrono>
#include <cstdint>
#include <initializer_list>

#include "guest.hpp"

namespace qilin::host::sched {

using Clock = std::chrono::steady_clock;

// The main thread: the host thread that calls this, already holding the
// processor, with the KTHREAD init_main_thread set up. Starts the clock.
// `call` runs a guest function from the runtime (host::call_guest; passed in
// so the library doesn't need lifted code linked).
using GuestCall = void (*)(rt::Context&, uint32_t, std::initializer_list<uint32_t>);
void init_main(rt::Context& c, uint32_t kthread, GuestCall call);
// A guest function called from kernel code (an APC's routine), through the
// call init_main was given, so the kernel needs no lifted code to link.
void call_guest(rt::Context& c, uint32_t fn, std::initializer_list<uint32_t> args);
bool started();
void run_ends();        // the run is ending on purpose: no frames any more isn't a hang (--play's watch)
bool on_main_thread();  // the host thread the runtime started on (SDL's events go there)

// The calling guest thread gives up the processor until `t` (Swap's vblank
// wait, which blocks the thread on the console), letting others run.
void sleep_until(Clock::time_point t);
// The same as sleep_until, but over as soon as no other guest thread is
// ready to run (and no DPC waits): giving way to the others without idling
// the processor once they're done (frame_pacing's late frames).
void yield_until(Clock::time_point t);
// The clock moved on to `t` (clock::leap), with what is due by then: the
// waits that are over, the timers, KeTickCount. Not in virtual time.
void leap_to(Clock::time_point t);
// sleep_until for a frame's wait (frame_pacing): at `t` the thread takes the
// processor from one of its own priority at once rather than at that one's
// next wait or quantum's end (up to 20 ms), which left frames late with the
// game's work long done.
void pace_until(Clock::time_point t);
// Waits on the host until `t`, holding the processor, to within a few
// microseconds (a high-resolution timer, then a short spin): the last
// stretch of a frame's wait, after pace_until has let the others run.
// In precise_wait.cpp.
//
// Under virtual time (clock::is_virtual) none of the three changes a
// thing: yield_until and pace_until are sleep_until, and
// precise_wait_until returns at once (the clock moves only as the guest
// does, so a run stays the same frame for frame).
void precise_wait_until(Clock::time_point t);
// How long before a wait's end to stop sleeping and look at the clock, from
// how long it was and how late the last sleep ended: twice that lateness,
// `least` to 2 ms, taken at once when longer and over some 16 waits when shorter.
std::chrono::microseconds next_spin(std::chrono::microseconds was, std::chrono::microseconds late, std::chrono::microseconds least);
// Windows: that spin follows the timer's lateness, as it does elsewhere,
// rather than being 2 ms whatever happens: always but with the console's own
// frame rate (frame_pacing). A timer suddenly later than it has been ends
// that one frame late.
void spare_processor(bool spare);
// Windows: the process at above-normal priority (QILIN_PRIORITY=normal
// leaves it), so a busy machine's other programs (a build, say) don't take
// the processor from the game's threads for seconds: a ready thread at the
// same priority as theirs waited up to 2.8 s for its turn in the self test.
// Elsewhere the calling thread alone, the program's main one, as
// thread_priority.hpp has it. In precise_wait.cpp.
void run_above_background();
// Windows: the calling thread (the guest's clock, asleep but for a moment each
// millisecond) goes before the program's others when its time comes. At their
// priority it waited for its turn on a busy computer, some 20 ms, and the
// guest's timers and waits with it. Elsewhere as
// thread_priority.hpp has it for a clock. In precise_wait.cpp.
void run_on_time();

// Sets a KEVENT in guest memory from runtime code (a DirectSound packet's
// completion event, a critical section's hand-over, an I/O's completion),
// waking what waits on it, as KeSetEvent with that priority increment.
void set_event(uint32_t event, int increment);
bool signal_event_handle(uint32_t handle);

// `work` run on a guest thread at its next preemption point, as an interrupt
// comes in on the console: how a host thread's result gets into guest memory
// in order with what the game reads there (on ARM too). Under the scheduler's
// lock: it may not call the scheduler. One at a time: a second call before it
// has run stands for both. Not under virtual time, which has no host threads.
void run_soon(void (*work)());

// A user-mode APC for the calling guest thread (an I/O completion routine),
// run the next time it waits alertably: as NtQueueApcThread on itself.
void queue_apc_self(uint32_t routine, uint32_t context, uint32_t arg1, uint32_t arg2);

// How often the clock's thread has woken (tests).
uint64_t clock_looks();
// Tests: another call for the guest threads started from here on.
void init_main_call_for_tests(GuestCall call);

// The interrupt clock: 100 ns since the runtime started.
uint64_t interrupt_time();

// The objects behind data exports the scheduler keeps (by ordinal).
void set_data_export(uint32_t ordinal, uint32_t addr);

// KeSetTimer[Ex] and KeCancelTimer: armed timers fire on the clock.
uint32_t set_timer(rt::Context& c, uint32_t timer, int64_t due, uint32_t period_ms, uint32_t dpc);
bool cancel_timer(rt::Context& c, uint32_t timer);

// A wait from runtime code on behalf of the calling guest thread (a
// critical section's event): KeWaitForSingleObject with no timeout.
void wait_object(uint32_t object);

// The kernel object a handle names (an event's KEVENT), or 0: what
// ObReferenceObjectByHandle would give a library that keeps the object.
// `keep`: the caller holds on to it, so it is never freed (created objects
// are freed when their last handle closes); false for a use within the call.
uint32_t handle_object(uint32_t handle, bool keep = true);
uint32_t event_object(uint32_t handle, bool keep = true);

// NtClose on a kernel object's handle: true if it was one.
bool close_handle(uint32_t handle);

// Allocating RTL conversions use the same kernel pool as ExAllocatePoolWithTag.
uint32_t allocate_pool(uint32_t bytes);
void free_pool(uint32_t address);

void register_kernel_sched();

}  // namespace qilin::host::sched

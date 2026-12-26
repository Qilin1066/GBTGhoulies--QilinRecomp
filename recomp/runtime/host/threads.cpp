// The runtime's host threads as the system sees them (threads.hpp).
#include "threads.hpp"
#include "trouble.hpp"
#include "qilin/host/thread_priority.hpp"

#include <cstdint>
#include <string>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#if defined(__APPLE__)
#include <pthread/qos.h>
#else
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#endif

namespace qilin::host {
namespace {
#if defined(_WIN32)
// The structures as Windows documents them, and the calls looked up: older
// Windows and some toolchains' headers have neither.
struct PowerThrottling {
    ULONG version = 1, control = 0, state = 0;
};
constexpr ULONG kExecutionSpeed = 1, kIgnoreTimerResolution = 4;

template <class F>
F system_call(const char* name) {
    const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    return kernel ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(kernel, name))) : nullptr;
}
#endif
}  // namespace

void name_thread(const char* name) {
    t_thread_name = name;  // for a crash's report
#if defined(_WIN32)
    using Describe = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    static const auto describe = system_call<Describe>("SetThreadDescription");
    if (describe) describe(GetCurrentThread(), std::wstring(name, name + std::char_traits<char>::length(name)).c_str());
#elif defined(__APPLE__)
    pthread_setname_np(name);
#else
    pthread_setname_np(pthread_self(), std::string(name).substr(0, 15).c_str());  // (Linux's limit; a longer one is refused)
#endif
}

void background_thread() {
#if defined(_WIN32)
    // Not THREAD_MODE_BACKGROUND_BEGIN: what the thread reads would be the
    // first the system drops from its memory again.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    using SetInformation = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    if (const auto set = system_call<SetInformation>("SetThreadInformation")) {
        PowerThrottling eco{1, kExecutionSpeed, kExecutionSpeed};
        set(GetCurrentThread(), 3 /* ThreadPowerThrottling */, &eco, sizeof eco);
    }
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#else
    setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), 10);  // Linux: the thread's alone
#endif
}

void helper_thread() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_DEFAULT, 0);
#else
    setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), 4);
#endif
}

void game_thread() {
#if !defined(_WIN32)
    raise_this_thread(ThreadRole::game);
#endif
}

void keep_timer_resolution() {
#if defined(_WIN32)
    using SetInformation = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    if (const auto set = system_call<SetInformation>("SetProcessInformation")) {
        PowerThrottling timers{1, kIgnoreTimerResolution, 0};  // controlled, and off
        set(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &timers, sizeof timers);
    }
#endif
}

}  // namespace qilin::host

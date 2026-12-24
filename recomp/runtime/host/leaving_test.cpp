// A fall while the game closes (crash.cpp's begin_leaving): the process ends
// with the run's own exit code, 0 here, so the test passes by crashing. The
// crash is the one seen in a graphics driver, a thread calling address 0;
// with "exception", an exception nobody caught; with "abort", a library's
// own check failing.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "fatal.hpp"
#include "host.hpp"
#include "start_up.hpp"
#include "trouble.hpp"

// What crash.cpp asks of the runtime.
namespace qilin::host {
void settle_file_work() {}
size_t describe_fault(char*, size_t, uintptr_t) { return 0; }
#if !defined(_WIN32)
uintptr_t fault_pc(const void*) { return 0; }
#endif
std::string_view trouble_report() { return {}; }
std::string log_text(std::string text) { return text; }
}  // namespace qilin::host

int main(int argc, char** argv) {
    qilin::host::report_crashes();
    qilin::host::begin_leaving(0, true);
    qilin::host::begin_leaving(7, true);  // the first one's code holds
    if (qilin::g_leaving.load() != 0) return 2;
    if (argc > 1 && std::string_view(argv[1]) == "exception") {
        std::thread([] { throw std::runtime_error("the test's"); }).join();
    } else if (argc > 1 && std::string_view(argv[1]) == "abort") {
        std::thread([] { std::abort(); }).join();
    } else {
        std::thread([] {
            qilin::host::guard_thread_stack();
            void (*volatile nowhere)() = nullptr;
            nowhere();
        }).join();
    }
    std::fprintf(stderr, "the crash didn't end the process\n");
    return 1;
}

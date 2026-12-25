// When the next start is told of a crash or a freeze (kept_report.hpp), and
// when not: each end in a process of its own, then what it left.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "fatal.hpp"
#include "host.hpp"
#include "kept_report.hpp"
#include "start_up.hpp"
#include "trouble.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// What crash.cpp asks of the runtime.
namespace qilin::host {
void settle_file_work() {}
size_t describe_fault(char*, size_t, uintptr_t) { return 0; }
#if !defined(_WIN32)
uintptr_t fault_pc(const void*) { return 0; }
#endif
bool g_slowly = false;
std::string_view trouble_report() {
    if (g_slowly) std::this_thread::sleep_for(std::chrono::milliseconds(300));
    return "the events\n";
}
std::string log_text(std::string text) { return text; }
}  // namespace qilin::host

namespace {
namespace fs = std::filesystem;
namespace kept = qilin::host::kept_report;

int child(std::string_view way, const fs::path& file) {
#if defined(_WIN32)
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
#endif
    qilin::host::announce_build("The test");
    qilin::host::report_crashes();
    if (way != "unwatched") kept::keep_in(file);
    kept::fact(kept::Fact::Settings, "an earlier line, longer than the next");
    kept::fact(kept::Fact::Settings, "the settings");
    if (way.starts_with("freeze")) kept::begin_freeze(), kept::add("frozen\n");
    if (way == "stop") {  // told in a box: nothing for the next start, nor the freeze it seems while it is read
        const bool written = kept::stopped(file.parent_path() / "stop.txt", "the stop's\n");
        kept::begin_freeze(), kept::add("frozen\n"), kept::end_freeze();
        std::_Exit(written ? 0 : 1);
    }
    if (way == "freeze, drawing again") kept::end_freeze();
    if (way == "freeze, closing" || way == "closing") qilin::host::begin_leaving(0, false);
    if (way == "exception") std::thread([] { throw std::runtime_error("the test's"); }).join();
    if (way == "abort") std::abort();
#if defined(_MSC_VER)
    if (way == "bad argument") {
        FILE* volatile none = nullptr;
        (void)std::fclose(none);
    }
#endif
    if (way == "crash" || way == "closing" || way == "unwatched" || way == "freeze, crash") {
        void (*volatile nowhere)() = nullptr;
        nowhere();
    }
    if (way == "crash on two threads") {  // the second mustn't end the process before the first's report is whole
        qilin::host::g_slowly = true;
        const auto fall = [] {
            qilin::host::guard_thread_stack();
            void (*volatile nowhere)() = nullptr;
            nowhere();
        };
        std::thread first(fall);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::thread second(fall);
        first.join(), second.join();
    }
    std::_Exit(0);  // as if ended by force
}
}  // namespace

int main(int argc, char** argv) {
    const fs::path folder = fs::absolute("kept-report-test"), file = folder / "new.txt", to = folder / "report.txt";
    if (argc > 1) return child(argv[1], file);
    std::error_code ec;
    fs::remove_all(folder, ec);
    fs::create_directories(folder);
    int failures = 0;
    const struct { const char* way; const char* left; } ends[] = {
        {"by force", nullptr}, {"crash", "qilin: crashed: "}, {"crash on two threads", "the events"}, {"exception", "nobody caught: the test's"}, {"abort", "gave up (abort)"},
#if defined(_MSC_VER)
        {"bad argument", "invalid argument to the C library"},
#endif
        {"freeze", "frozen\n"}, {"freeze, crash", "qilin: crashed: "}, {"freeze, drawing again", nullptr}, {"freeze, closing", nullptr},
        {"closing", nullptr}, {"unwatched", nullptr}, {"stop", nullptr}};
    {  // iPadOS: no file of its own, the hook's
        static std::string word;
        qilin::g_keep_stop_hook = [](const char* message, size_t length) { word.assign(message, length); };
        kept::begin_freeze();
        const bool told = word == qilin::kFroze;
        kept::end_freeze();
        if (!told || !word.empty()) std::fprintf(stderr, "failed: a freeze through the hook\n"), ++failures;
        qilin::g_keep_stop_hook = nullptr;
    }
    for (const auto& end : ends) {
        std::string command = "\"" + fs::absolute(argv[0]).string() + "\" \"" + end.way + "\"";
#if defined(_WIN32)
        command = "\"" + command + "\"";  // (cmd takes the outer pair off)
#endif
        [[maybe_unused]] const int code = std::system(command.c_str());
        const auto time = kept::take(file, to);
        std::string text;
        if (time) {
            std::ifstream in(to, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), {});
        }
        const long long now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        const bool whole = !end.left || (text.starts_with("The test QilinRecomp ") && text.find("\nthe settings\n") != std::string::npos &&
                                         text.find(end.left) != std::string::npos && *time <= now + 5 && *time > now - 3600 &&
                                         (std::string_view(end.way) == "freeze" || text.find("the events\n") != std::string::npos));
        if (time.has_value() != (end.left != nullptr) || !whole || kept::take(file, to)) {  // (once)
            std::fprintf(stderr, "failed: %s: %s\n%s\n", end.way, time ? "a report is left" : "none is left", text.c_str());
            ++failures;
        }
    }
    {
        std::ifstream in(folder / "stop.txt", std::ios::binary);
        const std::string text(std::istreambuf_iterator<char>(in), {});
        if (!text.starts_with("The test QilinRecomp ") || !text.ends_with("\nthe settings\nthe stop's\n")) std::fprintf(stderr, "failed: a stop's report:\n%s\n", text.c_str()), ++failures;
    }
    fs::remove_all(folder, ec);
    if (!failures) std::printf("the next start is told of a crash or a freeze, once, and of nothing else\n");
    return failures != 0;
}

// The log on a thread of its own (log_thread.cpp), with a place for it that
// is slow: what a line costs the thread that says it, the lines' order across
// stdout and stderr, and that every way a program ends, a crash among them,
// leaves all of it written, before the crash's own report.
//
// `qilin_log_thread_test WAY` runs itself again as `WAY child` with its
// output in a file, and reads that.
#include <chrono>
#include <cstdint>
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
#include "log_thread.hpp"
#include "start_up.hpp"
#include "trouble.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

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

namespace {
constexpr int kLines = 120, kSlow = 100;  // each write to the log's place waits this long, in ms

std::string line(int k) { return "line " + std::to_string(k) + (k % 2 ? " to stderr, " : " to stdout, ") + std::string(200, char('a' + k % 26)) + "\n"; }

int child(std::string_view way) {
#if defined(_WIN32)
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#if defined(_MSC_VER)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
#endif
    qilin::host::announce_build("The test");
    qilin::host::report_crashes();
    if (!qilin::host::start_log_thread()) return 9;
    double said = 0;  // ms in which the lines were said, all of them
    for (int k = 0; k < kLines; ++k) {
        const auto began = std::chrono::steady_clock::now();
        std::fprintf(k % 2 ? stderr : stdout, "%s", line(k).c_str());
        said += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        if (k % 30 == 29) std::this_thread::sleep_for(std::chrono::milliseconds(5));  // (several writes to wait for)
    }
    // Written there and then, each line would have waited for a write of its own.
    if (said < kLines * kSlow / 4) std::fprintf(stderr, "no line waited\n");
    else std::fprintf(stderr, "the lines took %.1f ms\n", said);
    if (way == "terminate") std::thread([] { throw std::runtime_error("the test's"); }).join();
    if (way == "abort") std::abort();
    if (way == "crash") {
        void (*volatile nowhere)() = nullptr;
        nowhere();
    }
    if (way == "stop") {
        qilin::g_before_stop();
        std::_Exit(3);
    }
    if (way == "exit") std::exit(0);
    return 0;
}

// The log's place takes nothing more (a console with text marked in it, a
// program that has stopped reading): the end waits its three seconds, not more.
int stuck() {
    int ends[2];
#if defined(_WIN32)
    if (_pipe(ends, 512, _O_TEXT) != 0 || _dup2(ends[1], 1) != 0 || _dup2(ends[1], 2) != 0) return 9;
#else
    if (pipe(ends) != 0 || dup2(ends[1], 1) < 0 || dup2(ends[1], 2) < 0) return 9;
#endif
    if (!qilin::host::start_log_thread()) return 9;
    for (int k = 0; k < 400; ++k) std::fprintf(k % 2 ? stderr : stdout, "%s", line(k).c_str());
    const auto began = std::chrono::steady_clock::now();
    qilin::finish_log();
    const auto took = std::chrono::steady_clock::now() - began;
    std::_Exit(took > std::chrono::seconds(2) && took < std::chrono::seconds(6) ? 0 : 1);
}

int fail(const char* what, const std::string& text) {
    std::fprintf(stderr, "failed: %s\n%s\n", what, text.substr(text.size() > 1500 ? text.size() - 1500 : 0).c_str());
    return 1;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string way = argv[1];
    if (way == "stuck") return stuck();
    if (argc > 2) return child(way);
#if defined(_WIN32)
    SetEnvironmentVariableA("QILIN_SLOW_LOG", std::to_string(kSlow).c_str());
#else
    setenv("QILIN_SLOW_LOG", std::to_string(kSlow).c_str(), 1);
#endif
    const std::filesystem::path file = std::filesystem::absolute("log-thread-" + way + ".txt");
    const bool files = way == "files";  // stdout and stderr to a file each, as the launcher has them
    const std::filesystem::path errors = std::filesystem::path(file).replace_extension(".errors.txt");
    std::string command = "\"" + std::filesystem::absolute(argv[0]).string() + "\" " + way + " child >\"" + file.string() + "\" 2>" +
                          (files ? "\"" + errors.string() + "\"" : std::string("&1"));
#if defined(_WIN32)
    command = "\"" + command + "\"";  // (cmd takes the outer pair off)
#endif
    const int code = std::system(command.c_str());
    std::string text;
    {
        std::ifstream in(file);
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    std::filesystem::remove(file);
    if (files) {  // the errors' after the others': each has its own in order
        std::ifstream in(errors);
        text.append(std::istreambuf_iterator<char>(in), {});
        in.close();
        std::filesystem::remove(errors);
    }
    if ((way == "exit" || way == "order" || files) != (code == 0)) return fail("the exit code", text);
    size_t at = 0;
    for (int j = 0; j < kLines; ++j) {
        const int k = !files ? j : j < kLines / 2 ? 2 * j : 2 * j - kLines + 1;
        const size_t found = text.find(line(k), at);
        if (found == std::string::npos) return fail("a line is missing or out of order", text);
        at = found + 1;
    }
    at = text.find("no line waited", at);
    if (at == std::string::npos) return fail("a line waited for the log", text);
    if (way == "terminate" && text.find("nobody caught: the test's", at) == std::string::npos) return fail("the exception's line", text);
    if (way == "crash" && text.find("qilin: crashed: ", at) == std::string::npos) return fail("the crash's report", text);
    std::printf("%s: %d lines in order, the end's own after them\n", way.c_str(), kLines);
    return 0;
}

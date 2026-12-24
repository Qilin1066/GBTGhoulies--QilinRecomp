#include "speech.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sapi.h>
#elif defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#include <jni.h>
#elif defined(QILIN_IOS)
#include <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include "ios.hpp"
// The Objective-C runtime's own, which its headers leave out: what
// AVFoundation hands back on the speaking thread is let go with the pool.
extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void* pool);
#else
#define QILIN_SPEECH_PROGRAM 1
#include <SDL3/SDL.h>
#include <cstdlib>
#include <unistd.h>
#endif

namespace qilin::platform {
namespace {

struct Request {
    std::string text;
    uint32_t language = 1, rate = 100;
};

#if defined(_WIN32)

// (Named here rather than taken from sapi.lib, which not every toolchain has.)
constexpr GUID kSpVoice = {0x96749377, 0x3391, 0x11D2, {0x9E, 0xE3, 0x00, 0xC0, 0x4F, 0x79, 0x73, 0x96}};
constexpr GUID kISpVoice = {0x6C44DF74, 0x72B9, 0x4992, {0xA1, 0xEC, 0xEF, 0x99, 0x6E, 0x04, 0x22, 0xD4}};

std::wstring wide(const std::string& text) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring w(size_t(std::max(n, 0)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), w.data(), n);
    return w;
}

// Made and used on the speaking thread alone. SAPI keeps its own queue and
// speaks on a thread of its own.
class Voice {
public:
    Voice() : com_(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {}
    ~Voice() {
        drop();
        if (com_) CoUninitialize();
    }
    Voice(const Voice&) = delete;
    Voice& operator=(const Voice&) = delete;
    void begin(const Request& r) {
        const std::wstring text = wide(speech_markup(r.text, r.language));
        for (int tries = 0; tries < 2; ++tries) {  // (made again once: its sound device may be gone)
            if (!voice_ && FAILED(CoCreateInstance(kSpVoice, nullptr, CLSCTX_ALL, kISpVoice, reinterpret_cast<void**>(&voice_)))) {
                voice_ = nullptr;
                return;
            }
            voice_->SetRate(speech_rate(r.rate));
            if (SUCCEEDED(voice_->Speak(text.c_str(), SPF_ASYNC | SPF_IS_XML, nullptr))) return;
            drop();
        }
    }
    void cancel() {
        if (voice_) voice_->Speak(nullptr, SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
    }
    bool busy() { return false; }

private:
    void drop() {
        if (voice_) voice_->Release();
        voice_ = nullptr;
    }
    bool com_ = false;
    ISpVoice* voice_ = nullptr;
};
bool find_voice() { return true; }

#elif defined(QILIN_SPEECH_PROGRAM)

#ifdef __APPLE__
std::string program() { return access("/usr/bin/say", X_OK) == 0 ? "/usr/bin/say" : ""; }
#else
std::string program() {
    const char* path = std::getenv("PATH");
    std::string_view left = path ? path : "/usr/local/bin:/usr/bin:/bin";
    while (!left.empty()) {
        const std::string_view folder = left.substr(0, left.find(':'));
        left.remove_prefix(std::min(folder.size() + 1, left.size()));
        const std::string file = std::string(folder) + "/spd-say";
        if (!folder.empty() && access(file.c_str(), X_OK) == 0) return file;
    }
    return "";
}
#endif

// The system's program, run once for each text and waited for without holding anything up.
class Voice {
public:
    Voice() : program_(program()) {}
    ~Voice() { cancel(); }
    Voice(const Voice&) = delete;
    Voice& operator=(const Voice&) = delete;
    void begin(const Request& r) {
        if (program_.empty()) return;
#ifdef __APPLE__
        // (The system's own voice: which others are installed isn't known.)
        const std::string rate = std::to_string(175 * std::clamp(r.rate, 50u, 300u) / 100);
        const char* const args[] = {program_.c_str(), "-r", rate.c_str(), "--", r.text.c_str(), nullptr};
#else
        const std::string rate = std::to_string(std::clamp((int(r.rate) - 100) / 2, -100, 100));
        const char* const language = r.language == 3 ? "de" : r.language == 4 ? "fr" : r.language == 5 ? "es" : r.language == 6 ? "it" : "en";
        const char* const args[] = {program_.c_str(), "-w", "-r", rate.c_str(), "-l", language, "--", r.text.c_str(), nullptr};
#endif
        process_ = SDL_CreateProcess(args, false);
    }
    void cancel() {
        if (!process_) return;
        SDL_KillProcess(process_, true);
        SDL_WaitProcess(process_, true, nullptr);
        SDL_DestroyProcess(std::exchange(process_, nullptr));
#ifndef __APPLE__
        // (The words are the speech server's by now, and go on without the program.)
        const char* const args[] = {program_.c_str(), "-C", nullptr};
        if (SDL_Process* p = SDL_CreateProcess(args, false)) {
            // (A speech server that doesn't answer would hold the game's end for good.)
            bool ended = SDL_WaitProcess(p, false, nullptr);
            for (int tries = 0; tries < 100 && !ended; ++tries) SDL_Delay(10), ended = SDL_WaitProcess(p, false, nullptr);
            if (!ended) SDL_KillProcess(p, true), SDL_WaitProcess(p, true, nullptr);
            SDL_DestroyProcess(p);
        }
#endif
    }
    bool busy() {
        if (process_ && SDL_WaitProcess(process_, false, nullptr)) SDL_DestroyProcess(std::exchange(process_, nullptr));
        return process_ != nullptr;
    }

private:
    std::string program_;
    SDL_Process* process_ = nullptr;
};
bool find_voice() { return !program().empty(); }

#elif defined(__ANDROID__)

// GameActivity.java's say, hush, canSay and screenReader (Voice.java), called
// on whichever thread it is: SDL attaches it to Java's machine.
class Activity {
public:
    Activity() : env_(static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv())), activity_(static_cast<jobject>(SDL_GetAndroidActivity())) {}
    ~Activity() {
        if (activity_) env_->DeleteLocalRef(activity_);
    }
    Activity(const Activity&) = delete;
    Activity& operator=(const Activity&) = delete;
    bool ask(const char* name) {
        const jmethodID method = find(name, "()Z");
        return method && env_->CallBooleanMethod(activity_, method) && !failed();
    }
    void tell(const char* name) {
        if (const jmethodID method = find(name, "()V")) env_->CallVoidMethod(activity_, method), (void)failed();
    }
    void say(const Request& r) {
        const jmethodID method = find("say", "(Ljava/lang/String;II)V");
        // (By way of its bytes: NewStringUTF takes Java's own UTF-8, which
        // has other forms for some characters.)
        const jstring text = method ? java_text(r.text) : nullptr;
        if (!text) return;
        env_->CallVoidMethod(activity_, method, text, jint(r.language), jint(r.rate));
        (void)failed();
        env_->DeleteLocalRef(text);
    }

private:
    bool failed() {
        if (!env_->ExceptionCheck()) return false;
        env_->ExceptionClear();
        return true;
    }
    jmethodID find(const char* name, const char* signature) {
        if (!env_ || !activity_) return nullptr;
        const jclass type = env_->GetObjectClass(activity_);
        const jmethodID method = env_->GetMethodID(type, name, signature);
        env_->DeleteLocalRef(type);
        return failed() ? nullptr : method;
    }
    jstring java_text(const std::string& text) {
        const jclass type = env_->FindClass("java/lang/String");
        const jbyteArray bytes = env_->NewByteArray(jsize(text.size()));
        const jstring utf8 = env_->NewStringUTF("UTF-8");
        jstring made = nullptr;
        if (type && bytes && utf8) {
            env_->SetByteArrayRegion(bytes, 0, jsize(text.size()), reinterpret_cast<const jbyte*>(text.data()));
            const jmethodID make = env_->GetMethodID(type, "<init>", "([BLjava/lang/String;)V");
            if (make) made = static_cast<jstring>(env_->NewObject(type, make, bytes, utf8));
        }
        if (failed()) made = nullptr;
        if (utf8) env_->DeleteLocalRef(utf8);
        if (bytes) env_->DeleteLocalRef(bytes);
        if (type) env_->DeleteLocalRef(type);
        return made;
    }
    JNIEnv* env_;
    jobject activity_;
};

// Android's text-to-speech keeps its own queue.
class Voice {
public:
    void begin(const Request& r) { Activity().say(r); }
    void cancel() { Activity().tell("hush"); }
    bool busy() { return false; }
};
bool find_voice() { return Activity().ask("canSay"); }

#else  // QILIN_IOS

template <class Result, class... Arguments>
Result send(id to, const char* what, Arguments... with) {
    return reinterpret_cast<Result (*)(id, SEL, Arguments...)>(objc_msgSend)(to, sel_registerName(what), with...);
}
id type(const char* name) { return reinterpret_cast<id>(objc_getClass(name)); }

// iOS's own voice (AVSpeechSynthesizer), which keeps its own queue.
class Voice {
public:
    Voice() = default;
    ~Voice() {
        if (voice_) send<void>(voice_, "release");
    }
    Voice(const Voice&) = delete;
    Voice& operator=(const Voice&) = delete;
    void begin(const Request& r) {
        void* const pool = objc_autoreleasePoolPush();
        if (!voice_) voice_ = send<id>(send<id>(type("AVSpeechSynthesizer"), "alloc"), "init");
        const CFStringRef text = CFStringCreateWithBytes(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(r.text.data()), CFIndex(r.text.size()),
                                                         kCFStringEncodingUTF8, false);
        if (voice_ && text) {
            const id words = send<id>(type("AVSpeechUtterance"), "speechUtteranceWithString:", text);
            const CFStringRef language = r.language == 2   ? CFSTR("ja-JP")
                                         : r.language == 3 ? CFSTR("de-DE")
                                         : r.language == 4 ? CFSTR("fr-FR")
                                         : r.language == 5 ? CFSTR("es-ES")
                                         : r.language == 6 ? CFSTR("it-IT")
                                         : r.language == 7 ? CFSTR("ko-KR")
                                         : r.language == 8 ? CFSTR("zh-TW")
                                                           : CFSTR("en-US");
            // (None for it: the device's own voice reads.)
            if (const id voice = send<id>(type("AVSpeechSynthesisVoice"), "voiceWithLanguage:", language)) send<void>(words, "setVoice:", voice);
            // From 0 to 1, a half the usual speed; the upper half climbs faster than twice as fast.
            const float speed = float(std::clamp(r.rate, 50u, 300u)) / 100.0f;
            send<void>(words, "setRate:", speed <= 1 ? 0.5f * speed : std::min(0.5f + 0.1f * (speed - 1), 0.7f));
            send<void>(voice_, "speakUtterance:", words);
        }
        if (text) CFRelease(text);
        objc_autoreleasePoolPop(pool);
    }
    void cancel() {
        if (voice_) send<signed char>(voice_, "stopSpeakingAtBoundary:", long(0));  // AVSpeechBoundaryImmediate
    }
    bool busy() { return false; }

private:
    id voice_ = nullptr;
};
bool find_voice() { return objc_getClass("AVSpeechSynthesizer") != nullptr; }

#endif

class Speaker {
public:
    Speaker() = default;
    Speaker(const Speaker&) = delete;
    Speaker& operator=(const Speaker&) = delete;
    ~Speaker() {
        {
            const std::lock_guard lock(mutex_);
            end_ = cancel_ = true;
            waiting_.clear();
        }
        wake_.notify_one();
        if (thread_.joinable()) thread_.join();
    }
    void add(Request r, Say how) {
        {
            const std::lock_guard lock(mutex_);
            if (how == Say::Now) waiting_.clear(), cancel_ = true;
            // (More than this waiting is about what's long past.)
            if (waiting_.size() >= 8) waiting_.pop_front();
            waiting_.push_back(std::move(r));
            try {
                if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
            } catch (const std::system_error&) {  // no thread to be had: this goes unsaid
                waiting_.clear();
            }
        }
        wake_.notify_one();
    }
    void stop() {
        {
            const std::lock_guard lock(mutex_);
            waiting_.clear();
            if (!thread_.joinable()) return;
            cancel_ = true;
        }
        wake_.notify_one();
    }

private:
    void run() {
        Voice voice;
        bool speaking = false;
        std::unique_lock lock(mutex_);
        while (!end_) {
            const auto called = [&] { return end_ || cancel_ || (!speaking && !waiting_.empty()); };
            if (speaking) wake_.wait_for(lock, std::chrono::milliseconds(50), called);
            else wake_.wait(lock, called);
            const bool cancel = std::exchange(cancel_, false);
            lock.unlock();
            if (cancel) voice.cancel();
            speaking = voice.busy();
            lock.lock();
            if (speaking || cancel_ || end_ || waiting_.empty()) continue;
            const Request next = std::move(waiting_.front());
            waiting_.pop_front();
            lock.unlock();
            voice.begin(next);
            speaking = voice.busy();
            lock.lock();
        }
        lock.unlock();
        voice.cancel();
    }
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Request> waiting_;
    bool cancel_ = false, end_ = false;
    std::thread thread_;
};
Speaker& speaker() {
    static Speaker s;
    return s;
}

}  // namespace

void say(std::string text, Say how, uint32_t language, uint32_t rate) {
    if (text.empty() || !can_say()) return;
    speaker().add({std::move(text), language, rate}, how);
}
void stop_saying() {
    if (can_say()) speaker().stop();
}
bool can_say() {
    static const bool can = find_voice();
    return can;
}

bool screen_reader_runs() {
#if defined(_WIN32)
    BOOL runs = FALSE;
    return SystemParametersInfoW(SPI_GETSCREENREADER, 0, &runs, 0) && runs;
#elif defined(__ANDROID__)
    return Activity().ask("screenReader");
#elif defined(QILIN_IOS)
    return ios::voice_over_runs();
#else
    return false;
#endif
}

std::string speech_markup(std::string_view text, uint32_t language) {
    const char* const id = language == 3 ? "407" : language == 4 ? "40c" : language == 5 ? "c0a" : language == 6 ? "410" : "409";
    std::string out = std::string("<lang langid=\"") + id + "\">";
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else out += c;
    }
    return out + "</lang>";
}

long speech_rate(uint32_t percent) {
    return std::lround(10.0 * std::log(double(std::clamp(percent, 34u, 300u)) / 100.0) / std::log(3.0));
}

}  // namespace qilin::platform

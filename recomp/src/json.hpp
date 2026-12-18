// Minimal streaming JSON writer (no dependencies). Output only.
#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace qilin {

// The length of the well-formed UTF-8 sequence at the start of s (1 to 4),
// or 0 if it doesn't start with one (a stray continuation byte, a truncated
// or overlong sequence, a surrogate, or past U+10FFFF).
inline size_t utf8_sequence_length(std::string_view s) {
    const auto at = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = at(0);
    if (c < 0x80) return 1;
    size_t n = 0;
    unsigned char lo = 0x80, hi = 0xBF;  // the second byte's range
    if (c >= 0xC2 && c <= 0xDF) {
        n = 2;
    } else if (c >= 0xE0 && c <= 0xEF) {
        n = 3;
        if (c == 0xE0) lo = 0xA0;  // not overlong
        if (c == 0xED) hi = 0x9F;  // not a surrogate
    } else if (c >= 0xF0 && c <= 0xF4) {
        n = 4;
        if (c == 0xF0) lo = 0x90;  // not overlong
        if (c == 0xF4) hi = 0x8F;  // at most U+10FFFF
    } else {
        return 0;
    }
    if (s.size() < n || at(1) < lo || at(1) > hi) return 0;
    for (size_t k = 2; k < n; ++k)
        if (at(k) < 0x80 || at(k) > 0xBF) return 0;
    return n;
}

// s as a JSON string, quotes included. Text that isn't UTF-8 (a section's or
// a library's name, a debug path or a file name is bytes as they were
// written) has each stray byte replaced by U+FFFD, so the output always
// parses as JSON.
inline void append_json_string(std::string& out, std::string_view s) {
    out += '"';
    while (!s.empty()) {
        const unsigned char c = static_cast<unsigned char>(s.front());
        size_t n = 1;
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    std::format_to(std::back_inserter(out), "\\u{:04x}", c);
                } else if ((n = utf8_sequence_length(s)) != 0) {
                    out.append(s.substr(0, n));
                } else {
                    out += "\xEF\xBF\xBD";  // U+FFFD
                    n = 1;
                }
        }
        s.remove_prefix(n);
    }
    out += '"';
}

class JsonWriter {
public:
    explicit JsonWriter(bool pretty = false) : pretty_(pretty) {}

    JsonWriter& begin_object() { open('{', true); return *this; }
    JsonWriter& end_object() { close('}'); return *this; }
    JsonWriter& begin_array() { open('[', false); return *this; }
    JsonWriter& end_array() { close(']'); return *this; }

    JsonWriter& key(std::string_view k) {
        if (!first_) out_ += ',';
        newline();
        string_raw(k);
        out_ += pretty_ ? ": " : ":";
        after_key_ = true;
        return *this;
    }

    JsonWriter& value(std::string_view s) { prefix(); string_raw(s); return *this; }
    JsonWriter& value(const char* s) { return value(std::string_view(s)); }
    JsonWriter& value(const std::string& s) { return value(std::string_view(s)); }
    JsonWriter& value(bool b) { prefix(); out_ += b ? "true" : "false"; return *this; }
    // Any integer type, printed as a number (uint8_t too, never as a character).
    template <std::integral T>
        requires(!std::same_as<T, bool>)
    JsonWriter& value(T v) {
        prefix();
        std::format_to(std::back_inserter(out_), "{}", +v);
        return *this;
    }
    JsonWriter& null() { prefix(); out_ += "null"; return *this; }
    JsonWriter& hex32(uint32_t v) { return value(std::string_view(std::format("{:08X}", v))); }

    template <class T> JsonWriter& kv(std::string_view k, const T& v) { key(k); return value(v); }

    const std::string& str() const { return out_; }

private:
    void open(char c, bool object) {
        prefix();
        out_ += c;
        stack_.push_back(object);
        first_ = true;
    }
    void prefix() {
        if (after_key_) {
            after_key_ = false;
            first_ = false;
            return;
        }
        if (!stack_.empty()) {
            if (!first_) out_ += ',';
            newline();
        }
        first_ = false;
    }
    void close(char c) {
        stack_.pop_back();
        if (!first_) newline();
        out_ += c;
        first_ = false;
    }
    void newline() {
        if (!pretty_) return;
        out_ += '\n';
        out_.append(stack_.size() * 2, ' ');
    }
    void string_raw(std::string_view s) { append_json_string(out_, s); }

    bool pretty_;
    bool first_ = true;
    bool after_key_ = false;
    std::vector<bool> stack_;
    std::string out_;
};

}  // namespace qilin

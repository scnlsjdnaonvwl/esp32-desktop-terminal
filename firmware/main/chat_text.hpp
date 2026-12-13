#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace chat_text {
constexpr size_t kQuestionBytes = 48; // Observed working bound, NOT a promised official text API.
inline size_t codepoint(const char *s, size_t available) {
    if (!available) return 0;
    const auto a = static_cast<uint8_t>(*s);
    const size_t n = a < 0x80 ? 1 : a >= 0xC2 && a <= 0xDF ? 2 :
        a >= 0xE0 && a <= 0xEF ? 3 : a >= 0xF0 && a <= 0xF4 ? 4 : 0;
    if (!n || n > available) return 0;
    uint32_t value = a & (n == 1 ? 0x7F : (1U << (7 - n)) - 1);
    for (size_t i = 1; i < n; ++i) {
        const auto b = static_cast<uint8_t>(s[i]);
        if ((b & 0xC0) != 0x80) return 0;
        value = (value << 6) | (b & 0x3F);
    }
    if ((n == 2 && value < 0x80) || (n == 3 && value < 0x800) ||
        (n == 4 && value < 0x10000) || value > 0x10FFFF ||
        (value >= 0xD800 && value <= 0xDFFF)) return 0;
    return n;
}
inline bool valid_question(const char *s, size_t length) {
    if (!length || length > kQuestionBytes) return false;
    bool visible = false;
    for (size_t i = 0; i < length;) {
        const size_t n = codepoint(s + i, length - i);
        if (!n || static_cast<uint8_t>(s[i]) < 0x20 || s[i] == 0x7F) return false;
        if (n > 1 || s[i] != ' ') visible = true;
        i += n;
    }
    return visible;
}
inline size_t characters(const char *s) {
    size_t count = 0, left = strlen(s);
    while (left) {
        const size_t n = codepoint(s, left);
        if (!n) break;
        ++count; s += n; left -= n;
    }
    return count;
}
inline bool append(char *out, size_t capacity, const char *text) {
    size_t used = strlen(out), left = strlen(text);
    bool truncated = false;
    while (left) {
        const size_t n = codepoint(text, left);
        if (!n) return true;
        if (used + n >= capacity) { truncated = true; break; }
        if (n == 1 && (static_cast<uint8_t>(*text) < 0x20 || *text == 0x7F))
            out[used++] = ' ';
        else { memcpy(out + used, text, n); used += n; }
        text += n; left -= n;
    }
    out[used] = 0;
    return truncated;
}
}

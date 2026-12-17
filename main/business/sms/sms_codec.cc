#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include "sms_codec.h"

static uint32_t SmsReadUtf8(const std::string& text, size_t& pos) {
    const unsigned char first = text[pos++];
    if (first < 0x80) {
        return first == 0 ? '?' : first;
    }
    const unsigned count = first >= 0xC2 && first <= 0xDF ? 1 :
                           first >= 0xE0 && first <= 0xEF ? 2 :
                           first >= 0xF0 && first <= 0xF4 ? 3 : 0;
    if (count == 0 || count > text.size() - pos) {
        return '?';
    }
    uint32_t value = first & (0x7F >> (count + 1));
    for (unsigned i = 0; i < count; ++i) {
        const unsigned char next = text[pos + i];
        if ((next & 0xC0) != 0x80) {
            return '?';
        }
        value = (value << 6) | (next & 0x3F);
    }
    pos += count;
    if (value < (count == 1 ? 0x80u : count == 2 ? 0x800u : 0x10000u) ||
        value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
        return '?';
    }
    return value;
}

std::string SmsNormalizeNumber(const std::string& number) {
    std::string digits;
    for (unsigned char c : number) {
        if (std::isdigit(c) || c == '*' || c == '#') {
            digits.push_back(static_cast<char>(c));
        }
    }
    if (digits.size() == 13 && digits.compare(0, 3, "861") == 0) {
        digits.erase(0, 2);
    }
    return digits;
}

std::string SmsUtf8ToUcs2Hex(const std::string& text, size_t max_chars, bool* truncated) {
    std::string hex;
    hex.reserve(std::min(text.size(), max_chars) * 4);
    size_t pos = 0;
    for (size_t count = 0; pos < text.size() && count < max_chars; ++count) {
        uint32_t value = SmsReadUtf8(text, pos);
        if (value > 0xFFFF) {
            value = '?';
        }
        char unit[5];
        std::snprintf(unit, sizeof(unit), "%04X", static_cast<unsigned>(value));
        hex.append(unit);
    }
    if (truncated) {
        *truncated = pos < text.size();
    }
    return hex;
}

bool SmsDecodeUcs2(const std::string& hex, std::string& text) {
    if (hex.size() % 4 != 0 || hex.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
        return false;
    }
    std::string decoded;
    for (size_t pos = 0; pos < hex.size(); pos += 4) {
        unsigned value = 0;
        std::sscanf(hex.c_str() + pos, "%4X", &value);
        if (value == 0 || (value >= 0xD800 && value <= 0xDFFF)) {
            return false;
        }
        if (value < 0x80) {
            decoded.push_back(static_cast<char>(value));
        } else if (value < 0x800) {
            decoded.push_back(static_cast<char>(0xC0 | (value >> 6)));
            decoded.push_back(static_cast<char>(0x80 | (value & 0x3F)));
        } else {
            decoded.push_back(static_cast<char>(0xE0 | (value >> 12)));
            decoded.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3F)));
            decoded.push_back(static_cast<char>(0x80 | (value & 0x3F)));
        }
    }
    text = std::move(decoded);
    return true;
}

std::string SmsMakePreview(const std::string& text, size_t max_chars) {
    std::string out;
    size_t pos = 0;
    for (size_t count = 0; pos < text.size() && count < max_chars; ++count) {
        const size_t start = pos;
        const uint32_t value = SmsReadUtf8(text, pos);
        if (value == '\r' || value == '\n' || value == '\t') {
            if (!out.empty() && out.back() != ' ') {
                out.push_back(' ');
            }
        } else if (value == '?' && static_cast<unsigned char>(text[start]) >= 0x80) {
            out.push_back('?');
        } else {
            out.append(text, start, pos - start);
        }
    }
    return out;
}

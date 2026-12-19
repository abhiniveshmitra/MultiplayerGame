#pragma once
// ============================================================================
// Strict Non-Throwing CLI Argument Parsers (std::from_chars)
// ============================================================================
// Rejects trailing garbage ("123abc"), overflow, empty strings, and
// out-of-range values without throwing C++ exceptions.
// ============================================================================

#include <charconv>
#include <cstdint>
#include <cstring>
#include <system_error>

namespace maze::core {

inline bool parse_int_range(const char* text, int min_val, int max_val, int& out) noexcept {
    if (!text || text[0] == '\0') return false;
    const std::size_t len = std::strlen(text);
    int val = 0;
    const auto [ptr, ec] = std::from_chars(text, text + len, val);
    if (ec != std::errc{} || ptr != text + len) return false;
    if (val < min_val || val > max_val) return false;
    out = val;
    return true;
}

inline bool parse_u32_range(const char* text, uint32_t min_val, uint32_t max_val,
                            uint32_t& out) noexcept {
    if (!text || text[0] == '\0') return false;
    const std::size_t len = std::strlen(text);
    uint32_t val = 0;
    const auto [ptr, ec] = std::from_chars(text, text + len, val);
    if (ec != std::errc{} || ptr != text + len) return false;
    if (val < min_val || val > max_val) return false;
    out = val;
    return true;
}

inline bool parse_u16_range(const char* text, uint16_t min_val, uint16_t max_val,
                            uint16_t& out) noexcept {
    uint32_t tmp = 0;
    if (!parse_u32_range(text, min_val, max_val, tmp)) return false;
    out = static_cast<uint16_t>(tmp);
    return true;
}

} // namespace maze::core

#pragma once
// ============================================================================
// Hardware Primitives — Cache-line size & CPU spin-wait pause hint
// ============================================================================

#include <cstddef>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

namespace maze::core {

// Avoid std::hardware_destructive_interference_size ABI warnings across GCC
// versions; Apple Silicon uses 128-byte coherence granules, x86/most ARM use 64.
#if defined(__aarch64__) && defined(__APPLE__)
inline constexpr std::size_t CACHE_LINE_SIZE = 128;
#else
inline constexpr std::size_t CACHE_LINE_SIZE = 64;
#endif

/// Architecture-appropriate spin-wait hint. Reduces pipeline flush penalty and
/// power draw inside busy-wait loops (x86 PAUSE / ARM64 YIELD).
inline void cpu_pause() noexcept {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield" ::: "memory");
#elif defined(_M_ARM64)
    __yield();
#endif
}

} // namespace maze::core

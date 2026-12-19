#pragma once
// ============================================================================
// Console Setup — UTF-8 + Virtual Terminal on Windows
// ============================================================================
// Windows consoles default to a legacy codepage, so UTF-8 box-drawing
// characters (╔═║╚ etc.) render as garbage.  Calling setup_console()
// early in main() fixes this once for all output.
// ============================================================================

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace maze::core {

inline void setup_console() {
#ifdef _WIN32
    // Switch stdout to UTF-8 so box-drawing chars render correctly
    SetConsoleOutputCP(CP_UTF8);

    // Enable ANSI/VT100 escape sequences (needed by FTXUI on Windows 10+)
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut != INVALID_HANDLE_VALUE) {
        DWORD mode = 0;
        if (GetConsoleMode(hOut, &mode)) {
            mode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
            SetConsoleMode(hOut, mode);
        }
    }
#endif
    // No-op on Linux/macOS — terminals are UTF-8 by default.
}

} // namespace maze::core

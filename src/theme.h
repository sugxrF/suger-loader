// language: C++, file: theme.h, target: Windows 11 x64
#pragma once
#include <windows.h>

// One accent, four surfaces, no gradients. Everything the loader draws comes
// from this table so the window cannot drift out of tone.
namespace theme
{
    constexpr COLORREF bg = RGB(0x0B, 0x0C, 0x0E);
    constexpr COLORREF surface = RGB(0x11, 0x13, 0x16);
    constexpr COLORREF surface_hi = RGB(0x17, 0x1A, 0x1E);
    constexpr COLORREF surface_hover = RGB(0x1C, 0x20, 0x25);
    constexpr COLORREF line = RGB(0x22, 0x26, 0x2B);
    constexpr COLORREF line_soft = RGB(0x1A, 0x1D, 0x21);

    constexpr COLORREF text = RGB(0xE6, 0xE9, 0xED);
    constexpr COLORREF text_dim = RGB(0x7C, 0x84, 0x8D);
    constexpr COLORREF text_faint = RGB(0x4E, 0x55, 0x5E);

    constexpr COLORREF accent = RGB(0x6C, 0x8B, 0xFF);
    constexpr COLORREF accent_deep = RGB(0x2A, 0x36, 0x63);
    constexpr COLORREF accent_soft = RGB(0x1B, 0x22, 0x38);

    constexpr COLORREF ok = RGB(0x4A, 0xD2, 0x95);
    constexpr COLORREF warn = RGB(0xE8, 0xB3, 0x4C);
    constexpr COLORREF err = RGB(0xF2, 0x6D, 0x6D);
}

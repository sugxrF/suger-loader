// language: C++, file: gui.h, target: Windows 11 x64
#pragma once
#include <windows.h>
#include <string>

namespace gui
{
// preset_dll pre-fills the payload field (drag & drop onto the exe, or a path
// handed in on the command line). Empty means the field starts blank.
int run(HINSTANCE inst, int show, const std::wstring& preset_dll);
}

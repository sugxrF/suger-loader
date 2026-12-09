// language: C++, file: test/host.cpp
// Throwaway windowed host: gives the loader a deterministic "on screen"
// target with a visible top-level window, then exits on its own.
#define UNICODE
#define _UNICODE
#include <windows.h>

namespace
{
    constexpr UINT_PTR k_timer = 1;

    LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
    {
        switch (msg)
        {
        case WM_TIMER:
            if (wparam == k_timer)
                DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wparam, lparam);
        }
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show)
{
    const wchar_t* cls = L"suger.test.host";

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = cls;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, cls, L"suger test host", WS_OVERLAPPEDWINDOW, 200, 200, 320,
                                160, nullptr, nullptr, inst, nullptr);
    if (!hwnd)
        return 1;

    ShowWindow(hwnd, show);
    SetTimer(hwnd, k_timer, 45000, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

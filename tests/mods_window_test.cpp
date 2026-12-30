// Shows the Mods window beside a stand-in for the launcher's window, takes pictures of it and clicks it, for a check
// without the launcher. mods_window_test <settings.json> <mods folder> <out prefix>
// Pictures: <prefix>1.png as it comes up, 2 after a click on the first row, 3 after typing a filter, 4 after ALL OFF.
#include <Windows.h>
#include <gdiplus.h>
#include <cstdio>
#include <string>
#include "mod/mods_window.h"

#pragma comment(lib, "gdiplus.lib")

namespace {

std::wstring g_prefix;
HWND g_fake = nullptr;

bool SavePng(HWND hwnd, const std::wstring& file) {
    RECT place{};
    GetWindowRect(hwnd, &place);
    const int width = place.right - place.left, height = place.bottom - place.top;
    const HDC screen = GetDC(nullptr);
    const HDC dc = CreateCompatibleDC(screen);
    const HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    SelectObject(dc, bitmap);
    PrintWindow(hwnd, dc, 2 /* PW_RENDERFULLCONTENT */);
    Gdiplus::Bitmap image(bitmap, nullptr);
    CLSID png{0x557CF406, 0x1A04, 0x11D3, {0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};
    const bool ok = image.Save(file.c_str(), &png, nullptr) == Gdiplus::Ok;
    DeleteObject(bitmap);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return ok;
}

void Click(HWND hwnd, int x, int y) {
    const LPARAM at = MAKELPARAM(x, y);
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, at);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, at);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, at);
}

DWORD WINAPI Script(LPVOID) {
    HWND mods = nullptr;
    for (int wait = 0; wait < 300 && mods == nullptr; ++wait) {
        Sleep(100);
        mods = FindWindowW(L"XDModLoaderMods", nullptr);
    }
    if (mods == nullptr) {
        std::printf("FAIL: the Mods window did not come up in 30 s\n");
        PostMessageW(g_fake, WM_CLOSE, 0, 0);
        return 1;
    }
    Sleep(800);
    RECT fake{}, place{};
    GetWindowRect(g_fake, &fake);
    GetWindowRect(mods, &place);
    std::printf("launcher %ld,%ld-%ld,%ld  mods window %ld,%ld-%ld,%ld\n", fake.left, fake.top, fake.right, fake.bottom, place.left,
                place.top, place.right, place.bottom);
    const UINT dpi = GetDpiForWindow(mods);
    const auto s = [&](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };
    std::printf("dpi %u\n", dpi);
    SavePng(mods, g_prefix + L"1.png");
    Click(mods, s(24 + 30), s(124 + 15));
    Sleep(300);
    SavePng(mods, g_prefix + L"2.png");
    for (const wchar_t key : std::wstring(L"ult")) SendMessageW(mods, WM_CHAR, key, 0);
    Sleep(300);
    SavePng(mods, g_prefix + L"3.png");
    RECT client{};
    GetClientRect(mods, &client);
    // ALL OFF: the second button, bottom left.
    const int buttons_middle = client.bottom - s(22) - s(30) / 2;
    Click(mods, s(24) + s(110), buttons_middle);
    Sleep(300);
    SavePng(mods, g_prefix + L"4.png");
    // Moving the launcher: the window follows.
    SetWindowPos(g_fake, nullptr, fake.left + 40, fake.top + 30, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    Sleep(800);
    GetWindowRect(mods, &place);
    std::printf("after moving the launcher by 40,30: mods window %ld,%ld\n", place.left, place.top);
    PostMessageW(g_fake, WM_CLOSE, 0, 0);
    return 0;
}

LRESULT CALLBACK FakeProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

}

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) {
        std::printf("use: mods_window_test <settings.json> <mods folder> <out prefix>\n");
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartup(&token, &input, nullptr);
    g_prefix = argv[3];

    WNDCLASSW wc{};
    wc.lpfnWndProc = &FakeProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = CreateSolidBrush(RGB(0x10, 0x10, 0x12));
    wc.lpszClassName = L"FakeLauncher";
    RegisterClassW(&wc);
    g_fake = CreateWindowExW(0, L"FakeLauncher", L"Fake launcher", WS_OVERLAPPEDWINDOW, 120, 120, 1000, 640, nullptr, nullptr,
                             wc.hInstance, nullptr);
    ShowWindow(g_fake, SW_SHOWNOACTIVATE);
    bc::Mod::StartModsWindow(argv[1], argv[2]);
    if (const HANDLE thread = CreateThread(nullptr, 0, &Script, nullptr, 0, nullptr)) CloseHandle(thread);

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    Gdiplus::GdiplusShutdown(token);
    return 0;
}

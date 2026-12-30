#include "mod/progress_window.h"
#include <cstdio>

#pragma comment(lib, "gdi32.lib")

namespace bc::Mod {

namespace {

// Sizes are for a screen at 100 % scaling and are scaled with the screen's setting.
constexpr int kWidth = 500;
constexpr int kHeight = 120;
constexpr int kPadding = 24;
constexpr int kCornerCut = 14;      // the top left and bottom right corners are cut off at 45 degrees
constexpr int kTitleTop = 20;
constexpr int kTitleHeight = 26;
constexpr int kTitleSize = 19;      // letter height
constexpr int kBarTop = 58;
constexpr int kBarHeight = 8;       // the bar's ends lean by as much, 45 degrees
constexpr int kStatusTop = 76;
constexpr int kStatusHeight = 22;
constexpr int kStatusSize = 14;

constexpr COLORREF kBackground = RGB(0x18, 0x19, 0x1B);
constexpr COLORREF kAccent = RGB(0xFD, 0xDF, 0x00);     // the game's yellow, measured off its own loading spinner
constexpr COLORREF kTrack = RGB(0x2E, 0x31, 0x35);
constexpr COLORREF kTitleText = RGB(0xFF, 0xFF, 0xFF);
constexpr COLORREF kStatusText = RGB(0xA4, 0xA9, 0xB0);
constexpr COLORREF kDimText = RGB(0x74, 0x79, 0x80);
constexpr COLORREF kError = RGB(0xFF, 0x5A, 0x4A);
constexpr COLORREF kButton = RGB(0x2E, 0x31, 0x35), kButtonHover = RGB(0x40, 0x44, 0x4A), kButtonDown = RGB(0x24, 0x26, 0x29);
constexpr COLORREF kMainButtonHover = RGB(0xFF, 0xEB, 0x57), kMainButtonDown = RGB(0xD9, 0xBF, 0x00);
constexpr COLORREF kMainButtonText = RGB(0x12, 0x13, 0x14);

// The error panel: the same banner, taller, with what went wrong, what to do about it, and three buttons.
constexpr int kErrorLineHeight = 3;     // the bar's place is taken by a thin line
constexpr int kErrorTextTop = 74;
constexpr int kStrongSize = 15;
constexpr int kSmallSize = 12;
constexpr int kButtonSize = 13;
constexpr int kButtonHeight = 30;
constexpr int kButtonPadding = 20;      // left and right of a button's label
constexpr int kButtonGap = 8;
constexpr int kButtonLean = 8;
constexpr int kErrorBottom = 22;
constexpr wchar_t kErrorTitle[] = L"DOWNLOAD FAILED";
constexpr const wchar_t* kButtonLabels[3] = {L"RETRY", L"CONTINUE ANYWAY", L"QUIT GAME"};

constexpr wchar_t kClassName[] = L"XDModLoaderProgress";
constexpr wchar_t kTitle[] = L"DOWNLOADING MODS";
constexpr UINT kMessageClose = WM_APP + 1;
constexpr UINT kMessageError = WM_APP + 2;
constexpr UINT_PTR kSweepTimer = 1;
constexpr unsigned kSweepPeriod = 1500;     // ms for the sweeping bar to cross once

// Windows 10 1607 and later; looked up by name so that the DLL still loads where they are missing.
void MakeThisThreadDpiAware() {
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    using Fn = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    const auto set = user32 ? reinterpret_cast<Fn>(GetProcAddress(user32, "SetThreadDpiAwarenessContext")) : nullptr;
    if (set == nullptr) return;
    if (set(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) == nullptr) set(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
}

int DpiOf(HWND hwnd) {
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    using Fn = UINT(WINAPI*)(HWND);
    const auto get = user32 ? reinterpret_cast<Fn>(GetProcAddress(user32, "GetDpiForWindow")) : nullptr;
    if (get != nullptr) {
        const UINT dpi = get(hwnd);
        if (dpi != 0) return static_cast<int>(dpi);
    }
    const HDC dc = GetDC(hwnd);
    const int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSY) : 0;
    if (dc) ReleaseDC(hwnd, dc);
    return dpi > 0 ? dpi : 96;
}

HRGN ShapeOf(int width, int height, int cut) {
    const POINT points[6] = {{cut, 0}, {width, 0}, {width, height - cut}, {width - cut, height}, {0, height}, {0, cut}};
    return CreatePolygonRgn(points, 6, WINDING);
}

std::wstring WideOf(const char* text) {
    std::wstring wide;
    if (text == nullptr || text[0] == '\0') return wide;
    const int need = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (need <= 1) return wide;
    wide.resize(static_cast<size_t>(need));
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), need);
    wide.resize(static_cast<size_t>(need) - 1);
    return wide;
}

// A shape inside the box whose left and right ends lean to the right by `lean`.
void FillLeaning(HDC dc, const RECT& box, int lean, COLORREF colour) {
    const POINT points[4] = {{box.left + lean, box.top}, {box.right, box.top}, {box.right - lean, box.bottom}, {box.left, box.bottom}};
    const HBRUSH brush = CreateSolidBrush(colour);
    const HGDIOBJ old_brush = SelectObject(dc, brush);
    const HGDIOBJ old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
    Polygon(dc, points, 4);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(brush);
}

// A bar from `left` to `right` (at its bottom edge) whose ends lean to the right by its height.
void FillSlanted(HDC dc, int left, int right, int top, int bottom, COLORREF colour) {
    if (right <= left) return;
    const int lean = bottom - top;
    const POINT points[4] = {{left + lean, top}, {right + lean, top}, {right, bottom}, {left, bottom}};
    const HBRUSH brush = CreateSolidBrush(colour);
    const HGDIOBJ old_brush = SelectObject(dc, brush);
    const HGDIOBJ old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
    Polygon(dc, points, 4);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(brush);
}

}  // namespace

void ProgressWindow::Create(bool show) {
    if (thread_ != nullptr) return;
    closing_ = false;
    show_ = show;
    AcquireSRWLockExclusive(&lock_);
    percent_ = -1.0;
    status_.clear();
    ReleaseSRWLockExclusive(&lock_);
    ready_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    chosen_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (ready_ != nullptr && chosen_ != nullptr) thread_ = CreateThread(nullptr, 0, &ThreadMain, this, 0, nullptr);
    if (thread_ == nullptr) {
        if (ready_) CloseHandle(ready_);
        if (chosen_) CloseHandle(chosen_);
        ready_ = nullptr;
        chosen_ = nullptr;
        return;
    }
    // Without a banner the download goes on all the same.
    WaitForSingleObject(ready_, 5000);
}

void ProgressWindow::SetProgress(double percent) {
    if (percent > 100.0) percent = 100.0;
    AcquireSRWLockExclusive(&lock_);
    const bool changed = percent != percent_;
    percent_ = percent;
    ReleaseSRWLockExclusive(&lock_);
    if (!changed) return;
    if (const HWND hwnd = hwnd_.load()) InvalidateRect(hwnd, nullptr, FALSE);
}

void ProgressWindow::SetStatus(const char* text) {
    std::wstring wide = WideOf(text);
    AcquireSRWLockExclusive(&lock_);
    const bool changed = wide != status_;
    status_ = std::move(wide);
    ReleaseSRWLockExclusive(&lock_);
    if (!changed) return;
    if (const HWND hwnd = hwnd_.load()) InvalidateRect(hwnd, nullptr, FALSE);
}

ProgressWindow::Choice ProgressWindow::ShowError(const char* headline, const char* help, const char* detail) {
    Create();
    const HWND hwnd = hwnd_.load();
    if (thread_ == nullptr || hwnd == nullptr) return Choice::Continue;
    AcquireSRWLockExclusive(&lock_);
    headline_ = WideOf(headline);
    help_ = WideOf(help);
    detail_ = WideOf(detail);
    ReleaseSRWLockExclusive(&lock_);
    choice_ = static_cast<int>(Choice::Continue);
    ResetEvent(chosen_);
    if (!PostMessageW(hwnd, kMessageError, 0, 0)) return Choice::Continue;
    // Until the player picks, or the banner's thread is gone (then nobody can pick).
    const HANDLE either[2] = {chosen_, thread_};
    WaitForMultipleObjects(2, either, FALSE, INFINITE);
    return static_cast<Choice>(choice_.load());
}

void ProgressWindow::Close() {
    if (thread_ == nullptr) return;
    closing_ = true;
    if (WaitForSingleObject(ready_, 2000) != WAIT_OBJECT_0) {
        // The banner's thread never got going. It makes no window once it sees closing_, so there is nothing to wait
        // for; its handles stay as they are, which also keeps a later Create from starting a second thread.
        return;
    }
    // The window is destroyed on its own thread; asked again until that thread has ended, so that no message can be lost.
    for (;;) {
        if (const HWND hwnd = hwnd_.load()) PostMessageW(hwnd, kMessageClose, 0, 0);
        if (WaitForSingleObject(thread_, 100) != WAIT_TIMEOUT) break;
    }
    CloseHandle(thread_);
    CloseHandle(ready_);
    CloseHandle(chosen_);
    thread_ = nullptr;
    ready_ = nullptr;
    chosen_ = nullptr;
}

DWORD WINAPI ProgressWindow::ThreadMain(LPVOID self) {
    static_cast<ProgressWindow*>(self)->Run();
    return 0;
}

void ProgressWindow::Run() {
    if (closing_.load()) {
        SetEvent(ready_);
        return;
    }
    error_ = false;
    hover_ = pressed_ = -1;
    // This thread's windows only: sharp text on a scaled screen, whatever the game sets for its own windows.
    MakeThisThreadDpiAware();

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));     // IDC_ARROW (the macro is the narrow one in this build)
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    // (0, 0) is on the main screen, so the window takes that screen's scaling.
    const HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_APPWINDOW, kClassName, L"XDefiant Mod Loader", WS_POPUP,
                                      0, 0, kWidth, kHeight, nullptr, nullptr, instance, this);
    if (hwnd != nullptr) {
        dpi_ = DpiOf(hwnd);
        MakeFonts();
        MONITORINFO screen{};
        screen.cbSize = sizeof(screen);
        GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &screen);
        const int width = Scale(kWidth), height = Scale(kHeight);
        SetWindowPos(hwnd, HWND_TOPMOST,
                     screen.rcMonitor.left + (screen.rcMonitor.right - screen.rcMonitor.left - width) / 2,
                     screen.rcMonitor.top + (screen.rcMonitor.bottom - screen.rcMonitor.top - height) / 2,
                     width, height, SWP_NOACTIVATE);
        ApplyShape(hwnd);
        SetTimer(hwnd, kSweepTimer, 30, nullptr);
        if (closing_.load()) {
            DestroyWindow(hwnd);
        } else {
            hwnd_ = hwnd;
            if (show_) {
                ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                UpdateWindow(hwnd);
            }
        }
    }
    SetEvent(ready_);

    MSG message;
    while (hwnd != nullptr && GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    hwnd_ = nullptr;
    DropFonts();
    UnregisterClassW(kClassName, instance);
}

void ProgressWindow::MakeFonts() {
    DropFonts();
    title_font_ = CreateFontW(-Scale(kTitleSize), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI Semibold");
    status_font_ = CreateFontW(-Scale(kStatusSize), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    strong_font_ = CreateFontW(-Scale(kStrongSize), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI Semibold");
    small_font_ = CreateFontW(-Scale(kSmallSize), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    button_font_ = CreateFontW(-Scale(kButtonSize), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI Semibold");
}

void ProgressWindow::DropFonts() {
    if (title_font_) DeleteObject(title_font_);
    if (status_font_) DeleteObject(status_font_);
    if (strong_font_) DeleteObject(strong_font_);
    if (small_font_) DeleteObject(small_font_);
    if (button_font_) DeleteObject(button_font_);
    title_font_ = status_font_ = strong_font_ = small_font_ = button_font_ = nullptr;
}

void ProgressWindow::ApplyShape(HWND hwnd) {
    RECT client{};
    GetClientRect(hwnd, &client);
    // The window owns the region from here on.
    SetWindowRgn(hwnd, ShapeOf(client.right, client.bottom, Scale(kCornerCut)), TRUE);
}

// Keeps the banner where it is (it may have been dragged) and grows or shrinks it about its middle.
void ProgressWindow::SetHeight(HWND hwnd, int height) {
    RECT place{};
    GetWindowRect(hwnd, &place);
    SetWindowPos(hwnd, nullptr, place.left, (place.top + place.bottom) / 2 - height / 2, Scale(kWidth), height, SWP_NOZORDER | SWP_NOACTIVATE);
    ApplyShape(hwnd);
    InvalidateRect(hwnd, nullptr, FALSE);
}

// Where the error panel's texts and buttons go, and how tall that makes it: the texts wrap, so it depends on them.
void ProgressWindow::LayoutError(HWND hwnd) {
    const HDC dc = GetDC(hwnd);
    if (dc == nullptr) return;
    const HGDIOBJ old_font = SelectObject(dc, strong_font_ ? strong_font_ : GetStockObject(DEFAULT_GUI_FONT));
    const int left = Scale(kPadding), right = Scale(kWidth) - Scale(kPadding);
    int y = Scale(kErrorTextTop);

    const auto wrapped = [&](HFONT font, const std::wstring& text, int gap_after) {
        RECT box{left, y, right, y};
        if (!text.empty()) {
            if (font) SelectObject(dc, font);
            RECT measure{left, 0, right, 0};
            DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &measure, DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
            box.bottom = y + measure.bottom;
            y = box.bottom + gap_after;
        }
        return box;
    };
    headline_rect_ = wrapped(strong_font_, shown_headline_, Scale(6));
    help_rect_ = wrapped(status_font_, shown_help_, Scale(10));
    detail_rect_ = RECT{left, y, right, y};
    if (!shown_detail_.empty()) {
        detail_rect_.bottom = y + Scale(18);
        y = detail_rect_.bottom;
    }
    y += Scale(14);

    if (button_font_) SelectObject(dc, button_font_);
    SetTextCharacterExtra(dc, Scale(1));
    int x = left;
    for (int at = 0; at < 3; ++at) {
        SIZE size{};
        GetTextExtentPoint32W(dc, kButtonLabels[at], lstrlenW(kButtonLabels[at]), &size);
        const int width = size.cx + 2 * Scale(kButtonPadding);
        button_rects_[at] = RECT{x, y, x + width, y + Scale(kButtonHeight)};
        x += width + Scale(kButtonGap);
    }
    SetTextCharacterExtra(dc, 0);
    error_height_ = y + Scale(kButtonHeight) + Scale(kErrorBottom);

    SelectObject(dc, old_font);
    ReleaseDC(hwnd, dc);
}

void ProgressWindow::EnterError(HWND hwnd) {
    AcquireSRWLockShared(&lock_);
    shown_headline_ = headline_;
    shown_help_ = help_;
    shown_detail_ = detail_;
    ReleaseSRWLockShared(&lock_);
    error_ = true;
    hover_ = pressed_ = -1;
    LayoutError(hwnd);
    SetHeight(hwnd, error_height_);
    // To the front, so that Enter (Retry) reaches it; Windows may refuse, and the mouse works all the same.
    SetForegroundWindow(hwnd);
}

void ProgressWindow::Choose(HWND hwnd, int button) {
    if (!error_ || button < 0 || button > 2) return;
    error_ = false;
    hover_ = pressed_ = -1;
    SetHeight(hwnd, Scale(kHeight));
    choice_ = button;
    SetEvent(chosen_);
}

int ProgressWindow::ButtonAt(POINT client) const {
    if (!error_) return -1;
    for (int at = 0; at < 3; ++at) {
        if (PtInRect(&button_rects_[at], client)) return at;
    }
    return -1;
}

void ProgressWindow::PaintError(HDC dc, int left, int right) {
    const int line_top = Scale(kBarTop);
    FillSlanted(dc, left, right - Scale(kErrorLineHeight), line_top, line_top + Scale(kErrorLineHeight), kError);

    if (!shown_headline_.empty()) {
        SelectObject(dc, strong_font_ ? strong_font_ : GetStockObject(DEFAULT_GUI_FONT));
        SetTextColor(dc, kTitleText);
        RECT box = headline_rect_;
        DrawTextW(dc, shown_headline_.c_str(), static_cast<int>(shown_headline_.size()), &box, DT_WORDBREAK | DT_NOPREFIX);
    }
    if (!shown_help_.empty()) {
        SelectObject(dc, status_font_ ? status_font_ : GetStockObject(DEFAULT_GUI_FONT));
        SetTextColor(dc, kStatusText);
        RECT box = help_rect_;
        DrawTextW(dc, shown_help_.c_str(), static_cast<int>(shown_help_.size()), &box, DT_WORDBREAK | DT_NOPREFIX);
    }
    if (!shown_detail_.empty()) {
        SelectObject(dc, small_font_ ? small_font_ : GetStockObject(DEFAULT_GUI_FONT));
        SetTextColor(dc, kDimText);
        RECT box = detail_rect_;
        DrawTextW(dc, shown_detail_.c_str(), static_cast<int>(shown_detail_.size()), &box, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    }

    // Retry is the one to press: it has the accent. The other two are quiet.
    SelectObject(dc, button_font_ ? button_font_ : GetStockObject(DEFAULT_GUI_FONT));
    SetTextCharacterExtra(dc, Scale(1));
    for (int at = 0; at < 3; ++at) {
        const bool down = pressed_ == at && hover_ == at, over = hover_ == at && pressed_ < 0;
        const COLORREF fill = at == 0 ? (down ? kMainButtonDown : over ? kMainButtonHover : kAccent)
                                      : (down ? kButtonDown : over ? kButtonHover : kButton);
        FillLeaning(dc, button_rects_[at], Scale(kButtonLean), fill);
        SetTextColor(dc, at == 0 ? kMainButtonText : kTitleText);
        RECT box = button_rects_[at];
        box.left += Scale(1);     // the letter spacing trails the last letter: this puts the label back in the middle
        DrawTextW(dc, kButtonLabels[at], -1, &box, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    }
    SetTextCharacterExtra(dc, 0);
}

void ProgressWindow::Paint(HWND hwnd, HDC target) {
    RECT client{};
    GetClientRect(hwnd, &client);
    const int width = client.right, height = client.bottom;
    if (width <= 0 || height <= 0) return;

    AcquireSRWLockShared(&lock_);
    const double percent = percent_;
    const std::wstring status = status_;
    ReleaseSRWLockShared(&lock_);

    // Drawn off screen and copied over in one go: no flicker while the bar moves.
    const HDC dc = CreateCompatibleDC(target);
    const HBITMAP bitmap = CreateCompatibleBitmap(target, width, height);
    if (dc == nullptr || bitmap == nullptr) {
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        return;
    }
    const HGDIOBJ old_bitmap = SelectObject(dc, bitmap);

    const HBRUSH background = CreateSolidBrush(kBackground);
    FillRect(dc, &client, background);
    DeleteObject(background);

    // The outline follows the window's cut corners.
    const int line = Scale(1) > 0 ? Scale(1) : 1;
    const HRGN shape = ShapeOf(width, height, Scale(kCornerCut));
    const COLORREF mood = error_ ? kError : kAccent;
    const HBRUSH accent = CreateSolidBrush(mood);
    FrameRgn(dc, shape, accent, line, line);
    DeleteObject(accent);
    DeleteObject(shape);

    SetBkMode(dc, TRANSPARENT);
    const int left = Scale(kPadding), right = width - Scale(kPadding);

    // Title row: a slanted mark, the title, and the percentage at the right.
    const HGDIOBJ old_font = SelectObject(dc, title_font_ ? title_font_ : GetStockObject(DEFAULT_GUI_FONT));
    const int mark_height = Scale(14), mark_width = Scale(5);
    const int mark_top = Scale(kTitleTop) + (Scale(kTitleHeight) - mark_height) / 2 + Scale(1);
    {
        const POINT mark[4] = {{left + mark_width, mark_top}, {left + 2 * mark_width, mark_top},
                               {left + mark_width, mark_top + mark_height}, {left, mark_top + mark_height}};
        const HBRUSH brush = CreateSolidBrush(mood);
        const HGDIOBJ old_brush = SelectObject(dc, brush);
        const HGDIOBJ old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
        Polygon(dc, mark, 4);
        SelectObject(dc, old_pen);
        SelectObject(dc, old_brush);
        DeleteObject(brush);
    }
    RECT title{left + 2 * mark_width + Scale(10), Scale(kTitleTop), right, Scale(kTitleTop) + Scale(kTitleHeight)};
    SetTextColor(dc, kTitleText);
    SetTextCharacterExtra(dc, Scale(2));
    DrawTextW(dc, error_ ? kErrorTitle : kTitle, -1, &title, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    SetTextCharacterExtra(dc, 0);
    if (error_) {
        PaintError(dc, left, right);
        BitBlt(target, 0, 0, width, height, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old_font);
        SelectObject(dc, old_bitmap);
        DeleteObject(bitmap);
        DeleteDC(dc);
        return;
    }
    if (percent >= 0.0) {
        wchar_t text[16];
        swprintf_s(text, L"%d%%", static_cast<int>(percent));
        RECT area{left, Scale(kTitleTop), right, Scale(kTitleTop) + Scale(kTitleHeight)};
        SetTextColor(dc, kAccent);
        DrawTextW(dc, text, -1, &area, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
    }

    // The bar.
    const int bar_top = Scale(kBarTop), bar_bottom = bar_top + Scale(kBarHeight);
    const int span = right - left - (bar_bottom - bar_top);
    FillSlanted(dc, left, left + span, bar_top, bar_bottom, kTrack);
    if (percent >= 0.0) {
        FillSlanted(dc, left, left + static_cast<int>(span * percent / 100.0 + 0.5), bar_top, bar_bottom, kAccent);
    } else {
        const int piece = span / 4;
        const double phase = static_cast<double>(GetTickCount64() % kSweepPeriod) / kSweepPeriod;
        const int from = static_cast<int>(phase * (span + piece)) - piece;
        const int a = from < 0 ? 0 : from, b = from + piece > span ? span : from + piece;
        FillSlanted(dc, left + a, left + b, bar_top, bar_bottom, kAccent);
    }

    // The status line.
    if (!status.empty()) {
        SelectObject(dc, status_font_ ? status_font_ : GetStockObject(DEFAULT_GUI_FONT));
        RECT area{left, Scale(kStatusTop), right, Scale(kStatusTop) + Scale(kStatusHeight)};
        SetTextColor(dc, kStatusText);
        DrawTextW(dc, status.c_str(), static_cast<int>(status.size()), &area,
                  DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
    }

    BitBlt(target, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_font);
    SelectObject(dc, old_bitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

LRESULT CALLBACK ProgressWindow::WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW*>(lparam)->lpCreateParams));
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    const auto self = reinterpret_cast<ProgressWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self == nullptr) return DefWindowProcW(hwnd, message, wparam, lparam);

    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(hwnd, &paint);
        if (dc) self->Paint(hwnd, dc);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        self->Paint(hwnd, reinterpret_cast<HDC>(wparam));
        return 0;
    case WM_TIMER: {
        AcquireSRWLockShared(&self->lock_);
        const bool sweeping = self->percent_ < 0.0;
        ReleaseSRWLockShared(&self->lock_);
        if (sweeping && !self->error_) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_NCHITTEST: {
        // No title bar: the whole banner drags, but for the error panel's buttons.
        POINT at{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))};
        ScreenToClient(hwnd, &at);
        return self->ButtonAt(at) >= 0 ? HTCLIENT : HTCAPTION;
    }
    case WM_NCMOUSEMOVE:
        if (self->hover_ != -1) {
            self->hover_ = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    case WM_MOUSEMOVE: {
        const int over = self->ButtonAt(POINT{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))});
        if (over != self->hover_) {
            self->hover_ = over;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&track);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (self->hover_ != -1) {
            self->hover_ = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
        self->pressed_ = self->hover_ = self->ButtonAt(POINT{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))});
        if (self->pressed_ >= 0) SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        const int was = self->pressed_;
        self->pressed_ = -1;
        if (GetCapture() == hwnd) ReleaseCapture();
        InvalidateRect(hwnd, nullptr, FALSE);
        // A click counts where it began and ended on the same button.
        if (was >= 0 && was == self->ButtonAt(POINT{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))})) self->Choose(hwnd, was);
        return 0;
    }
    case WM_KEYDOWN:
        if (wparam == VK_RETURN && self->error_) self->Choose(hwnd, 0);
        return 0;
    case WM_SETCURSOR:
        if (self->error_ && LOWORD(lparam) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32649)));       // IDC_HAND
            return TRUE;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    case kMessageError:
        self->EnterError(hwnd);
        return 0;
    case WM_DPICHANGED: {
        // Dragged to a screen with another scaling.
        self->dpi_ = HIWORD(wparam);
        self->MakeFonts();
        const RECT* place = reinterpret_cast<const RECT*>(lparam);
        if (self->error_) self->LayoutError(hwnd);
        SetWindowPos(hwnd, nullptr, place->left, place->top, self->Scale(kWidth), self->error_ ? self->error_height_ : self->Scale(kHeight),
                     SWP_NOZORDER | SWP_NOACTIVATE);
        self->ApplyShape(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CLOSE:
        // Alt+F4 does not take the banner down: only Close() does, when the download has ended. On the error panel
        // the way out is one of its buttons.
        return 0;
    case kMessageClose:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kSweepTimer);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
}

}

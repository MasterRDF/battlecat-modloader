#pragma once

#include <Windows.h>
#include <atomic>
#include <string>

// The banner shown while mod packs are downloaded: borderless, dark, with an accent outline and a slanted bar, drawn
// with GDI alone. It lives on a thread of its own, so it repaints and can be dragged while the download thread is busy
// in a network read or waits for the unpacking. When a download fails the same banner grows into an error panel that
// says what went wrong and asks the player what to do.
namespace bc::Mod {

class ProgressWindow {
public:
    // What the player picked on the error panel. The numbers are the buttons' places, left to right.
    enum class Choice { Retry = 0, Continue = 1, Quit = 2 };

    // Puts the banner up, centred on the main screen. Does nothing if it is up already. `show` is false only in
    // tests, which draw the banner into a bitmap without putting it on the screen.
    void Create(bool show = true);
    // 0 to 100. A negative value means "busy, amount unknown": the bar sweeps and no percentage is shown.
    void SetProgress(double percent);
    // The line under the bar (UTF-8).
    void SetStatus(const char* text);
    // Turns the banner into the error panel (putting it up if it is not) and waits for the player's choice, for as
    // long as that takes. `headline` says what went wrong, `help` what to do about it, `detail` is one small line
    // for whoever is asked for help (all UTF-8; help and headline wrap). Afterwards the banner is the progress
    // banner again. Without a window there is nobody to ask: the answer is Continue.
    Choice ShowError(const char* headline, const char* help, const char* detail);
    // Takes the banner down and returns only when its window is destroyed and its thread has ended.
    void Close();

    HWND Handle() const { return hwnd_.load(); }

private:
    static DWORD WINAPI ThreadMain(LPVOID self);
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    void Run();
    void Paint(HWND hwnd, HDC target);
    void PaintError(HDC dc, int left, int right);
    void MakeFonts();
    void DropFonts();
    void ApplyShape(HWND hwnd);
    void LayoutError(HWND hwnd);
    void SetHeight(HWND hwnd, int height);
    void EnterError(HWND hwnd);
    void Choose(HWND hwnd, int button);
    int ButtonAt(POINT client) const;
    int Scale(int value) const { return MulDiv(value, dpi_, 96); }

    // Shared between the caller's thread and the banner's.
    HANDLE thread_ = nullptr;
    HANDLE ready_ = nullptr;
    HANDLE chosen_ = nullptr;
    std::atomic<HWND> hwnd_{nullptr};
    std::atomic<bool> closing_{false};
    std::atomic<int> choice_{1};
    bool show_ = true;
    SRWLOCK lock_ = SRWLOCK_INIT;
    double percent_ = -1.0;
    std::wstring status_;
    std::wstring headline_, help_, detail_;

    // The banner's thread alone.
    int dpi_ = 96;
    HFONT title_font_ = nullptr;
    HFONT status_font_ = nullptr;
    HFONT strong_font_ = nullptr;
    HFONT small_font_ = nullptr;
    HFONT button_font_ = nullptr;
    bool error_ = false;
    std::wstring shown_headline_, shown_help_, shown_detail_;
    RECT headline_rect_{}, help_rect_{}, detail_rect_{}, button_rects_[3]{};
    int error_height_ = 0;
    int hover_ = -1, pressed_ = -1;
};

}

#define NOMINMAX
#include "mod/mods_window.h"
#include <windows.h>
#include <winhttp.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")

namespace bc::Mod {

namespace {

// Sizes are for a screen at 100 % scaling and are scaled with the screen's setting. The look is the download
// banner's (progress_window.cpp): the same colours, cut corners, slanted shapes and fonts.
constexpr int kWidth = 440;
constexpr int kHeight = 600;
constexpr int kPadding = 24;
constexpr int kCornerCut = 14;
constexpr int kTitleTop = 20;
constexpr int kTitleHeight = 26;
constexpr int kTitleSize = 19;
constexpr int kStatusTop = 50;
constexpr int kStatusHeight = 20;
constexpr int kStatusSize = 13;
constexpr int kFilterTop = 82;
constexpr int kFilterHeight = 30;
constexpr int kListTop = 124;
constexpr int kRowHeight = 30;
constexpr int kNameSize = 14;
constexpr int kTagSize = 11;
constexpr int kSwitchWidth = 34;
constexpr int kSwitchHeight = 14;
constexpr int kScrollWidth = 4;
constexpr int kNoteHeight = 36;
constexpr int kButtonSize = 13;
constexpr int kButtonHeight = 30;
constexpr int kButtonPadding = 18;
constexpr int kButtonGap = 8;
constexpr int kButtonLean = 8;
constexpr int kBottom = 22;
constexpr int kGapToLauncher = 10;

constexpr COLORREF kBackground = RGB(0x18, 0x19, 0x1B);
constexpr COLORREF kRowHover = RGB(0x21, 0x23, 0x26);
constexpr COLORREF kAccent = RGB(0xFD, 0xDF, 0x00);
constexpr COLORREF kTrack = RGB(0x2E, 0x31, 0x35);
constexpr COLORREF kTitleText = RGB(0xFF, 0xFF, 0xFF);
constexpr COLORREF kStatusText = RGB(0xA4, 0xA9, 0xB0);
constexpr COLORREF kDimText = RGB(0x74, 0x79, 0x80);
constexpr COLORREF kButton = RGB(0x2E, 0x31, 0x35), kButtonHover = RGB(0x40, 0x44, 0x4A), kButtonDown = RGB(0x24, 0x26, 0x29);
constexpr COLORREF kKnobOff = RGB(0x74, 0x79, 0x80), kKnobOn = RGB(0x12, 0x13, 0x14);

constexpr wchar_t kClassName[] = L"XDModLoaderMods";
constexpr wchar_t kControllerClass[] = L"XDModLoaderModsController";
constexpr wchar_t kTitle[] = L"LOCAL SERVER MODS";
constexpr wchar_t kListFile[] = L"local_list.txt";
constexpr int kButtonCount = 3;
constexpr const wchar_t* kButtonLabels[kButtonCount] = {L"ALL ON", L"ALL OFF", L"OPEN FOLDER"};
constexpr UINT_PTR kTickTimer = 1;
constexpr unsigned kTickPeriod = 250;           // ms: following the launcher, showing and hiding
constexpr unsigned kReloadEvery = 8;            // ticks between looks at the mods folder (2 s)
constexpr DWORD kPollPeriod = 3000;             // ms between questions to the selected server
constexpr DWORD kPollPeriodLocal = 10000;       // the same once it is a local server: only to see it go
constexpr DWORD kAskTimeout = 2000;             // ms: a server on this PC answers at once or is not running

// The first lines of local_list.txt, as the server writes them (modloader_route.js LIST_HEAD). The file is written
// here the same way to the byte, so that the server, which writes it back whenever it differs from what it would
// write, leaves it alone.
constexpr const char* kListHead[] = {
    "# The mods of your local server, one line each: \"on <mod folder>\" or \"off <mod folder>\".",
    "# Only the mods that are on are loaded when you play on your local server, in the game and in the server's data.",
    "# A mod you install later is added here as on. The mod loader's Mods window edits this file; you can too.",
};

// Where the mouse is: one of these, or a row of the list (0 and up: the row's place in the shown list).
constexpr int kHitNone = -1;
constexpr int kHitClose = -2;
constexpr int kHitFilter = -3;
constexpr int kHitScroll = -4;
constexpr int kHitButton = -100;                // kHitButton - n: button n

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

void FillPolygon(HDC dc, const POINT* points, int count, COLORREF colour) {
    const HBRUSH brush = CreateSolidBrush(colour);
    const HGDIOBJ old_brush = SelectObject(dc, brush);
    const HGDIOBJ old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
    Polygon(dc, points, count);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(brush);
}

// A shape inside the box whose left and right ends lean to the right by `lean`.
void FillLeaning(HDC dc, const RECT& box, int lean, COLORREF colour) {
    const POINT points[4] = {{box.left + lean, box.top}, {box.right, box.top}, {box.right - lean, box.bottom}, {box.left, box.bottom}};
    FillPolygon(dc, points, 4, colour);
}

void FillBox(HDC dc, const RECT& box, COLORREF colour) {
    const HBRUSH brush = CreateSolidBrush(colour);
    FillRect(dc, &box, brush);
    DeleteObject(brush);
}

std::wstring Widen(const std::string& text) {
    if (text.empty()) return {};
    const int need = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(need), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), need);
    return wide;
}

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int need = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string narrow(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), narrow.data(), need, nullptr, nullptr);
    return narrow;
}

std::wstring Lower(std::wstring text) {
    if (!text.empty()) CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    return text;
}

bool ReadWhole(const std::wstring& path, std::string& out, DWORD limit) {
    out.clear();
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const DWORD size = GetFileSize(file, nullptr);
    bool ok = size != INVALID_FILE_SIZE && size <= limit;
    if (ok) {
        out.resize(size);
        DWORD read = 0;
        ok = size == 0 || (ReadFile(file, out.data(), size, &read, nullptr) && read == size);
    }
    CloseHandle(file);
    if (!ok) out.clear();
    return ok;
}

std::wstring GameDirectory() {
    wchar_t exe[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return {};
    std::wstring path(exe, length);
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

// "selected" of the launcher's settings.json: the server the launcher starts the game for.
std::wstring SelectedServer(const std::wstring& settings_file) {
    std::string text;
    if (!ReadWhole(settings_file, text, 1 << 20)) return {};
    const size_t key = text.find("\"selected\"");
    if (key == std::string::npos) return {};
    const size_t colon = text.find(':', key + 10);
    if (colon == std::string::npos) return {};
    size_t at = colon + 1;
    while (at < text.size() && (text[at] == ' ' || text[at] == '\t' || text[at] == '\r' || text[at] == '\n')) ++at;
    if (at >= text.size() || text[at] != '"') return {};
    const size_t end = text.find('"', at + 1);
    if (end == std::string::npos) return {};
    return Widen(text.substr(at + 1, end - at - 1));
}

// Whether `server` is a local server: on this PC (the loader takes a local list from nowhere else, mod_download.cpp
// IsThisPc) and answering /modloader/index.txt with one.
bool IsLocalServer(const std::wstring& server) {
    if (server.empty()) return false;
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    if (!WinHttpCrackUrl(server.c_str(), 0, 0, &parts)) return false;
    if (_wcsicmp(host, L"127.0.0.1") != 0 && _wcsicmp(host, L"localhost") != 0 && _wcsicmp(host, L"::1") != 0 &&
        _wcsicmp(host, L"[::1]") != 0) {
        return false;
    }
    const bool https = parts.nScheme == INTERNET_SCHEME_HTTPS;

    const HINTERNET session = WinHttpOpen(L"XDefiantModLoader/1.1", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                                          WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;
    WinHttpSetTimeouts(session, kAskTimeout, kAskTimeout, kAskTimeout, kAskTimeout);
    std::string body;
    bool answered = false;
    if (const HINTERNET connection = WinHttpConnect(session, host, parts.nPort, 0)) {
        if (const HINTERNET request = WinHttpOpenRequest(connection, L"GET", L"/modloader/index.txt", nullptr, WINHTTP_NO_REFERER,
                                                         WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0)) {
            if (https) {
                // A server on this PC has a certificate of its own making.
                DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                              SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
                WinHttpSetOption(request, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
            }
            if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(request, nullptr)) {
                DWORD status = 0, size = sizeof(status);
                WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
                answered = status == 200;
                // Only its first line matters.
                char buffer[4096];
                DWORD read = 0;
                while (answered && body.size() < 4096 && WinHttpReadData(request, buffer, sizeof(buffer), &read) && read > 0) body.append(buffer, read);
            }
            WinHttpCloseHandle(request);
        }
        WinHttpCloseHandle(connection);
    }
    WinHttpCloseHandle(session);
    if (!answered) return false;

    // The first line that is not empty or a comment is "local 1" (mod_download.cpp IsLocalList).
    size_t at = 0;
    while (at < body.size()) {
        size_t end = body.find('\n', at);
        if (end == std::string::npos) end = body.size();
        std::string line = body.substr(at, end - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        at = end + 1;
        if (line.empty() || line[0] == '#') continue;
        return line == "local 1";
    }
    return false;
}

struct ModEntry {
    std::wstring name;
    bool on = true;
    bool server = false;        // it has a server/ folder: the local server takes it only when it starts
    bool shown_on = true;       // how it was when the window came up, for the restart note
};

bool Exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

// The mod folders of the mods folder, as the server counts them (modloader_route.js modFolders): folders, not the
// loader's own (a dot first), with a mod's game files (data, add), server files (server) or a blocklist.txt (a mod
// that only hides game files). Sorted as the server
// sorts them, by UTF-16 code unit.
std::vector<ModEntry> ScanMods(const std::wstring& folder) {
    std::vector<ModEntry> mods;
    WIN32_FIND_DATAW found{};
    const HANDLE search = FindFirstFileW((folder + L"\\*").c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return mods;
    do {
        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || found.cFileName[0] == L'.') continue;
        const std::wstring base = folder + L"\\" + found.cFileName + L"\\";
        ModEntry mod;
        mod.name = found.cFileName;
        mod.server = Exists(base + L"server");
        if (mod.server || Exists(base + L"data") || Exists(base + L"add") || Exists(base + L"blocklist.txt")) mods.push_back(std::move(mod));
    } while (FindNextFileW(search, &found));
    FindClose(search);
    std::sort(mods.begin(), mods.end(), [](const ModEntry& a, const ModEntry& b) { return a.name < b.name; });
    return mods;
}

// The list's say about each mod ("on <folder>" / "off <folder>", any case, any spacing); a mod it does not name is on.
void ApplyList(const std::string& text, std::vector<ModEntry>& mods) {
    std::vector<std::pair<std::wstring, bool>> said;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::wstring line = Widen(text.substr(at, end - at));
        at = end + 1;
        size_t a = 0, b = line.size();
        while (a < b && iswspace(line[a])) ++a;
        while (b > a && iswspace(line[b - 1])) --b;
        line = line.substr(a, b - a);
        size_t space = 0;
        while (space < line.size() && !iswspace(line[space])) ++space;
        if (space == line.size()) continue;
        const std::wstring word = Lower(line.substr(0, space));
        if (word != L"on" && word != L"off") continue;
        size_t name = space;
        while (name < line.size() && iswspace(line[name])) ++name;
        if (name < line.size()) said.emplace_back(Lower(line.substr(name)), word == L"on");
    }
    for (ModEntry& mod : mods) {
        const std::wstring key = Lower(mod.name);
        mod.on = true;
        for (const auto& [name, on] : said) {
            if (name == key) mod.on = on;      // the last line about a mod wins, as in the server
        }
    }
}

std::string ListText(const std::vector<ModEntry>& mods) {
    std::string text;
    for (const char* line : kListHead) text += std::string(line) + "\r\n";
    for (const ModEntry& mod : mods) text += (mod.on ? "on " : "off ") + Narrow(mod.name) + "\r\n";
    return text;
}

// Written beside and moved over the old one, so that the server never reads half a list (it would take the mods
// missing from it for new ones, turn them on and write that back).
bool WriteList(const std::wstring& folder, const std::string& text) {
    const std::wstring file = folder + L"\\" + kListFile, temporary = file + L".writing";
    const HANDLE handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size();
    CloseHandle(handle);
    if (ok) {
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
            Sleep(25);      // the server has it open for a moment
        }
    }
    DeleteFileW(temporary.c_str());
    return false;
}

// The launcher's own window: the biggest visible top-level window of this process that has no owner.
struct LauncherSearch {
    DWORD process;
    HWND best;
    long long area;
};

BOOL CALLBACK ConsiderWindow(HWND hwnd, LPARAM data) {
    auto& search = *reinterpret_cast<LauncherSearch*>(data);
    DWORD process = 0;
    GetWindowThreadProcessId(hwnd, &process);
    if (process != search.process || !IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
    wchar_t name[64]{};
    GetClassNameW(hwnd, name, 64);
    if (wcscmp(name, kClassName) == 0 || wcscmp(name, kControllerClass) == 0) return TRUE;
    RECT place{};
    GetWindowRect(hwnd, &place);
    const long long area = static_cast<long long>(place.right - place.left) * (place.bottom - place.top);
    if (place.right - place.left >= 300 && place.bottom - place.top >= 200 && area > search.area) {
        search.best = hwnd;
        search.area = area;
    }
    return TRUE;
}

HWND FindLauncher() {
    LauncherSearch search{GetCurrentProcessId(), nullptr, 0};
    EnumWindows(&ConsiderWindow, reinterpret_cast<LPARAM>(&search));
    return search.best;
}

// The window as it is seen: without the invisible frame Windows puts around it for resizing.
RECT SeenBounds(HWND hwnd) {
    RECT place{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &place, sizeof(place)))) GetWindowRect(hwnd, &place);
    return place;
}

class ModsWindow {
public:
    void Start(const wchar_t* settings_file, const wchar_t* mods_folder) {
        const std::wstring game = GameDirectory();
        settings_file_ = settings_file ? settings_file : std::wstring();
        if (settings_file_.empty()) {
            wchar_t local[MAX_PATH]{};
            if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) settings_file_ = std::wstring(local) + L"\\BattleCat\\settings.json";
        }
        mods_folder_ = mods_folder ? mods_folder : game + L"\\mods";
        if (settings_file_.empty() || mods_folder_.empty()) return;
        if (const HANDLE thread = CreateThread(nullptr, 0, &UiMain, this, 0, nullptr)) CloseHandle(thread);
        if (const HANDLE thread = CreateThread(nullptr, 0, &PollMain, this, 0, nullptr)) CloseHandle(thread);
    }

private:
    static DWORD WINAPI PollMain(LPVOID self) {
        static_cast<ModsWindow*>(self)->Poll();
        return 0;
    }
    static DWORD WINAPI UiMain(LPVOID self) {
        static_cast<ModsWindow*>(self)->Run();
        return 0;
    }

    // Asks the selected server what it is, every few seconds: the player may pick another server, or start or stop
    // the local server, at any time.
    void Poll() {
        std::wstring last;
        for (;;) {
            const std::wstring server = SelectedServer(settings_file_);
            if (server != last) {
                last = server;
                ++selection_;
            }
            const bool local = IsLocalServer(server);
            local_ = local;
            // A pick in the launcher is seen within a second; the server is asked again only every few seconds.
            const DWORD wait = local ? kPollPeriodLocal : kPollPeriod;
            for (DWORD waited = 0; waited < wait && SelectedServer(settings_file_) == last; waited += 1000) Sleep(1000);
        }
    }

    void Run() {
        MakeThisThreadDpiAware();
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &WndProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));     // IDC_ARROW
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);
        WNDCLASSEXW controller{};
        controller.cbSize = sizeof(controller);
        controller.lpfnWndProc = &ControllerProc;
        controller.hInstance = instance;
        controller.lpszClassName = kControllerClass;
        RegisterClassExW(&controller);
        // The timer lives on a window of its own that is never seen, so that it outlasts the Mods window, which comes
        // and goes (and goes with the launcher's window, its owner, when that is closed).
        controller_ = CreateWindowExW(0, kControllerClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, this);
        if (controller_ == nullptr) return;
        SetTimer(controller_, kTickTimer, kTickPeriod, nullptr);
        MSG message;
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    void Tick() {
        if (launcher_ != nullptr && !IsWindow(launcher_)) launcher_ = nullptr;
        if (launcher_ == nullptr && ++launcher_search_ % 4 == 0) launcher_ = FindLauncher();

        const int selection = selection_.load();
        const bool local = local_.load();
        if (selection != seen_selection_ || local != seen_local_) {
            // Another server, or the local server came or went: a window put away by the player comes back.
            seen_selection_ = selection;
            seen_local_ = local;
            put_away_ = false;
        }
        const bool wanted = local && launcher_ != nullptr && !put_away_;
        if (wanted && hwnd_ == nullptr) Open();
        if (!wanted && hwnd_ != nullptr) DestroyWindow(hwnd_);
        if (hwnd_ == nullptr) return;

        if (!moved_by_player_) Follow();
        if (++reload_tick_ % kReloadEvery == 0) Reload(false);
    }

    void Open() {
        const RECT launcher = SeenBounds(launcher_);
        // Made over the launcher first, so that it takes the scaling of the launcher's screen.
        const HWND hwnd = CreateWindowExW(0, kClassName, L"Local server mods", WS_POPUP, launcher.left, launcher.top, kWidth, kHeight,
                                          launcher_, nullptr, GetModuleHandleW(nullptr), this);
        if (hwnd == nullptr) return;
        hwnd_ = hwnd;
        dpi_ = DpiOf(hwnd);
        MakeFonts();
        moved_by_player_ = false;
        filter_.clear();
        scroll_ = 0;
        hover_ = pressed_ = kHitNone;
        Reload(true);
        last_launcher_ = RECT{};
        Follow();
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        UpdateWindow(hwnd);
    }

    // Beside the launcher, at its right, or at its left where the screen has no room at the right.
    void Follow() {
        // A minimized launcher hides its owned windows; it has no place to follow until it is back.
        if (IsIconic(launcher_)) return;
        const RECT launcher = SeenBounds(launcher_);
        if (EqualRect(&launcher, &last_launcher_)) return;
        last_launcher_ = launcher;
        MONITORINFO screen{};
        screen.cbSize = sizeof(screen);
        GetMonitorInfoW(MonitorFromRect(&launcher, MONITOR_DEFAULTTONEAREST), &screen);
        const RECT work = screen.rcWork;
        const int width = Scale(kWidth);
        const int height = std::min<int>(Scale(kHeight), work.bottom - work.top);
        int x = launcher.right + Scale(kGapToLauncher);
        if (x + width > work.right) {
            x = launcher.left - Scale(kGapToLauncher) - width;
            if (x < work.left) x = work.right - width;
        }
        int y = launcher.top;
        if (y + height > work.bottom) y = work.bottom - height;
        if (y < work.top) y = work.top;
        RECT now{};
        GetWindowRect(hwnd_, &now);
        if (now.left == x && now.top == y && now.right - now.left == width && now.bottom - now.top == height) return;
        SetWindowPos(hwnd_, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        ApplyShape();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    // The mods folder and its list as they are now. `fresh`: the window has just come up, so what is on now is
    // what the restart note compares with.
    void Reload(bool fresh) {
        std::vector<ModEntry> mods = ScanMods(mods_folder_);
        std::string text;
        ReadWhole(mods_folder_ + L"\\" + kListFile, text, 4 << 20);
        ApplyList(text, mods);
        for (ModEntry& mod : mods) {
            mod.shown_on = mod.on;
            if (fresh) continue;
            for (const ModEntry& before : mods_) {
                if (before.name == mod.name) mod.shown_on = before.shown_on;
            }
        }
        bool same = mods.size() == mods_.size();
        for (size_t at = 0; same && at < mods.size(); ++at) {
            same = mods[at].name == mods_[at].name && mods[at].on == mods_[at].on && mods[at].server == mods_[at].server;
        }
        if (same && !fresh) return;
        mods_ = std::move(mods);
        Refilter();
    }

    void Refilter() {
        view_.clear();
        const std::wstring needle = Lower(filter_);
        for (size_t at = 0; at < mods_.size(); ++at) {
            if (needle.empty() || Lower(mods_[at].name).find(needle) != std::wstring::npos) view_.push_back(static_cast<int>(at));
        }
        ClampScroll();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void Save() {
        failed_ = !WriteList(mods_folder_, ListText(mods_));
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void Toggle(int row) {
        if (row < 0 || row >= static_cast<int>(view_.size())) return;
        ModEntry& mod = mods_[static_cast<size_t>(view_[static_cast<size_t>(row)])];
        mod.on = !mod.on;
        Save();
    }

    // The buttons work on the mods shown: all of them, or those the filter lets through.
    void Press(int button) {
        if (button == 0 || button == 1) {
            for (const int at : view_) mods_[static_cast<size_t>(at)].on = button == 0;
            Save();
        } else if (button == 2) {
            ShellExecuteW(hwnd_, L"open", mods_folder_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }

    // --- Layout ---

    int Scale(int value) const { return MulDiv(value, dpi_, 96); }
    int Width() const { RECT client{}; GetClientRect(hwnd_, &client); return client.right; }
    int Height() const { RECT client{}; GetClientRect(hwnd_, &client); return client.bottom; }
    int Left() const { return Scale(kPadding); }
    int Right() const { return Width() - Scale(kPadding); }
    int ButtonsTop() const { return Height() - Scale(kBottom) - Scale(kButtonHeight); }
    int NoteTop() const { return ButtonsTop() - Scale(10) - Scale(kNoteHeight); }
    int ListTop() const { return Scale(kListTop); }
    int ListBottom() const { return NoteTop() - Scale(8); }
    int VisibleRows() const { return std::max(1, (ListBottom() - ListTop()) / Scale(kRowHeight)); }
    void ClampScroll() {
        const int most = std::max(0, static_cast<int>(view_.size()) - VisibleRows());
        scroll_ = std::clamp(scroll_, 0, most);
    }
    RECT CloseRect() const {
        const int size = Scale(kTitleHeight);
        return RECT{Right() - size, Scale(kTitleTop), Right(), Scale(kTitleTop) + size};
    }
    RECT FilterRect() const { return RECT{Left(), Scale(kFilterTop), Right(), Scale(kFilterTop) + Scale(kFilterHeight)}; }
    RECT RowRect(int row) const {
        const int top = ListTop() + (row - scroll_) * Scale(kRowHeight);
        return RECT{Left(), top, Right() - Scale(kScrollWidth) - Scale(8), top + Scale(kRowHeight)};
    }
    RECT ScrollRect() const { return RECT{Right() - Scale(kScrollWidth), ListTop(), Right(), ListTop() + VisibleRows() * Scale(kRowHeight)}; }
    bool Scrolls() const { return static_cast<int>(view_.size()) > VisibleRows(); }
    RECT ButtonRect(int button) const { return button_rects_[button]; }

    void LayoutButtons(HDC dc) {
        SelectObject(dc, button_font_);
        SetTextCharacterExtra(dc, Scale(1));
        int x = Left();
        const int top = ButtonsTop();
        for (int at = 0; at < kButtonCount; ++at) {
            SIZE size{};
            GetTextExtentPoint32W(dc, kButtonLabels[at], lstrlenW(kButtonLabels[at]), &size);
            const int width = size.cx + 2 * Scale(kButtonPadding);
            button_rects_[at] = RECT{x, top, x + width, top + Scale(kButtonHeight)};
            x += width + Scale(kButtonGap);
        }
        // The folder button goes to the right edge, away from the two that change the list.
        const int width = button_rects_[2].right - button_rects_[2].left;
        button_rects_[2].right = Right();
        button_rects_[2].left = Right() - width;
        SetTextCharacterExtra(dc, 0);
    }

    int HitAt(POINT at) const {
        if (PtInRect(&button_rects_[0], at)) return kHitButton - 0;
        if (PtInRect(&button_rects_[1], at)) return kHitButton - 1;
        if (PtInRect(&button_rects_[2], at)) return kHitButton - 2;
        const RECT close = CloseRect();
        if (PtInRect(&close, at)) return kHitClose;
        const RECT filter = FilterRect();
        if (PtInRect(&filter, at)) return kHitFilter;
        const RECT scroll = ScrollRect();
        RECT scroll_hit = scroll;
        scroll_hit.left -= Scale(6);
        if (Scrolls() && PtInRect(&scroll_hit, at)) return kHitScroll;
        const int rows = VisibleRows();
        for (int row = scroll_; row < scroll_ + rows && row < static_cast<int>(view_.size()); ++row) {
            const RECT box = RowRect(row);
            if (PtInRect(&box, at)) return row;
        }
        return kHitNone;
    }

    // --- Drawing ---

    void MakeFonts() {
        DropFonts();
        const auto font = [&](int size, int weight, const wchar_t* face) {
            return CreateFontW(-Scale(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, face);
        };
        title_font_ = font(kTitleSize, FW_SEMIBOLD, L"Segoe UI Semibold");
        status_font_ = font(kStatusSize, FW_NORMAL, L"Segoe UI");
        name_font_ = font(kNameSize, FW_NORMAL, L"Segoe UI");
        tag_font_ = font(kTagSize, FW_SEMIBOLD, L"Segoe UI Semibold");
        button_font_ = font(kButtonSize, FW_SEMIBOLD, L"Segoe UI Semibold");
        close_font_ = font(22, FW_NORMAL, L"Segoe UI");
    }

    void DropFonts() {
        for (HFONT* font : {&title_font_, &status_font_, &name_font_, &tag_font_, &button_font_, &close_font_}) {
            if (*font) DeleteObject(*font);
            *font = nullptr;
        }
    }

    void ApplyShape() {
        RECT client{};
        GetClientRect(hwnd_, &client);
        SetWindowRgn(hwnd_, ShapeOf(client.right, client.bottom, Scale(kCornerCut)), TRUE);
    }

    void DrawSwitch(HDC dc, int left, int middle, bool on) {
        const int width = Scale(kSwitchWidth), height = Scale(kSwitchHeight), lean = height / 2;
        const RECT track{left, middle - height / 2, left + width, middle - height / 2 + height};
        FillLeaning(dc, track, lean, on ? kAccent : kTrack);
        const int inset = Scale(3), knob = width / 2 - Scale(2);
        RECT box{0, track.top + inset, 0, track.bottom - inset};
        box.left = on ? track.right - inset - knob - lean / 2 : track.left + inset + lean / 2;
        box.right = box.left + knob;
        FillLeaning(dc, box, lean / 2, on ? kKnobOn : kKnobOff);
    }

    void Paint(HDC target) {
        const int width = Width(), height = Height();
        if (width <= 0 || height <= 0) return;
        const HDC dc = CreateCompatibleDC(target);
        const HBITMAP bitmap = CreateCompatibleBitmap(target, width, height);
        if (dc == nullptr || bitmap == nullptr) {
            if (bitmap) DeleteObject(bitmap);
            if (dc) DeleteDC(dc);
            return;
        }
        const HGDIOBJ old_bitmap = SelectObject(dc, bitmap);
        const HGDIOBJ old_font = SelectObject(dc, title_font_);
        LayoutButtons(dc);
        const RECT client{0, 0, width, height};
        FillBox(dc, client, kBackground);
        const int line = std::max(1, Scale(1));
        const HRGN shape = ShapeOf(width, height, Scale(kCornerCut));
        const HBRUSH accent = CreateSolidBrush(kAccent);
        FrameRgn(dc, shape, accent, line, line);
        DeleteObject(accent);
        DeleteObject(shape);
        SetBkMode(dc, TRANSPARENT);
        const int left = Left(), right = Right();

        // Title row: the slanted mark, the title, and the close mark at the right.
        const int mark_height = Scale(14), mark_width = Scale(5);
        const int mark_top = Scale(kTitleTop) + (Scale(kTitleHeight) - mark_height) / 2 + Scale(1);
        const POINT mark[4] = {{left + mark_width, mark_top}, {left + 2 * mark_width, mark_top}, {left + mark_width, mark_top + mark_height},
                               {left, mark_top + mark_height}};
        FillPolygon(dc, mark, 4, kAccent);
        RECT title{left + 2 * mark_width + Scale(10), Scale(kTitleTop), right, Scale(kTitleTop) + Scale(kTitleHeight)};
        SetTextColor(dc, kTitleText);
        SetTextCharacterExtra(dc, Scale(2));
        DrawTextW(dc, kTitle, -1, &title, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
        SetTextCharacterExtra(dc, 0);
        RECT close = CloseRect();
        SelectObject(dc, close_font_);
        SetTextColor(dc, hover_ == kHitClose ? kTitleText : kDimText);
        DrawTextW(dc, L"\x00D7", -1, &close, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);

        // The count.
        int on = 0;
        for (const ModEntry& mod : mods_) on += mod.on ? 1 : 0;
        wchar_t status[160];
        if (failed_) {
            swprintf_s(status, L"Could not save local_list.txt in the mods folder");
        } else {
            swprintf_s(status, L"%d of %d mods on  \x00B7  only these load on your local server", on, static_cast<int>(mods_.size()));
        }
        SelectObject(dc, status_font_);
        RECT status_box{left, Scale(kStatusTop), right, Scale(kStatusTop) + Scale(kStatusHeight)};
        SetTextColor(dc, failed_ ? RGB(0xFF, 0x5A, 0x4A) : kStatusText);
        DrawTextW(dc, status, -1, &status_box, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);

        // The filter: whatever is typed while the window has the keyboard.
        RECT filter = FilterRect();
        FillLeaning(dc, filter, Scale(kButtonLean), kTrack);
        RECT filter_text{filter.left + Scale(16), filter.top, filter.right - Scale(16), filter.bottom};
        SelectObject(dc, name_font_);
        if (filter_.empty()) {
            SetTextColor(dc, kDimText);
            DrawTextW(dc, L"Type to filter", -1, &filter_text, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
        } else {
            SetTextColor(dc, kTitleText);
            const std::wstring shown = filter_ + (focused_ ? L"|" : L"");
            DrawTextW(dc, shown.c_str(), -1, &filter_text, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
            wchar_t count[48];
            swprintf_s(count, L"%d shown", static_cast<int>(view_.size()));
            SetTextColor(dc, kDimText);
            DrawTextW(dc, count, -1, &filter_text, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
        }

        // The rows.
        const int rows = VisibleRows();
        if (view_.empty()) {
            RECT empty{left, ListTop(), right, ListTop() + Scale(kRowHeight)};
            SetTextColor(dc, kDimText);
            DrawTextW(dc, mods_.empty() ? L"No mods in the mods folder" : L"No mod matches", -1, &empty,
                      DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
        }
        for (int row = scroll_; row < scroll_ + rows && row < static_cast<int>(view_.size()); ++row) {
            const ModEntry& mod = mods_[static_cast<size_t>(view_[static_cast<size_t>(row)])];
            const RECT box = RowRect(row);
            if (hover_ == row) FillLeaning(dc, box, Scale(kButtonLean), pressed_ == row ? kButtonDown : kRowHover);
            const int middle = (box.top + box.bottom) / 2;
            DrawSwitch(dc, box.left + Scale(10), middle, mod.on);
            RECT name{box.left + Scale(10) + Scale(kSwitchWidth) + Scale(14), box.top, box.right - Scale(8), box.bottom};
            if (mod.server) {
                SelectObject(dc, tag_font_);
                SetTextCharacterExtra(dc, Scale(1));
                RECT tag = name;
                SetTextColor(dc, mod.on != mod.shown_on ? kAccent : kDimText);
                DrawTextW(dc, L"SERVER", -1, &tag, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX | DT_NOCLIP);
                SIZE size{};
                GetTextExtentPoint32W(dc, L"SERVER", 6, &size);
                name.right -= size.cx + Scale(12);
                SetTextCharacterExtra(dc, 0);
            }
            SelectObject(dc, name_font_);
            SetTextColor(dc, mod.on ? kTitleText : kDimText);
            DrawTextW(dc, mod.name.c_str(), -1, &name, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
        }

        // The scroll bar, when there are more mods than rows.
        if (Scrolls()) {
            const RECT track = ScrollRect();
            FillBox(dc, track, kTrack);
            const int span = track.bottom - track.top, total = static_cast<int>(view_.size());
            const int thumb = std::max(Scale(24), span * rows / total);
            const int most = total - rows;
            const int top = track.top + (span - thumb) * scroll_ / std::max(1, most);
            const RECT bar{track.left, top, track.right, top + thumb};
            FillBox(dc, bar, hover_ == kHitScroll ? kTitleText : kStatusText);
        }

        // The note: when the change is taken, and that mods with server parts need the server restarted.
        int restart = 0;
        for (const ModEntry& mod : mods_) restart += mod.server && mod.on != mod.shown_on ? 1 : 0;
        wchar_t note[256];
        if (restart > 0) {
            swprintf_s(note, L"Restart your local server: %d changed mod%s with SERVER parts. The game takes the rest the next time it starts.",
                       restart, restart == 1 ? L"" : L"s");
        } else {
            swprintf_s(note, L"Changes apply the next time the game starts. Mods marked SERVER also need your local server restarted.");
        }
        SelectObject(dc, status_font_);
        RECT note_box{left, NoteTop(), right, NoteTop() + Scale(kNoteHeight)};
        SetTextColor(dc, restart > 0 ? kAccent : kDimText);
        DrawTextW(dc, note, -1, &note_box, DT_WORDBREAK | DT_NOPREFIX);

        // The buttons.
        SelectObject(dc, button_font_);
        SetTextCharacterExtra(dc, Scale(1));
        for (int at = 0; at < kButtonCount; ++at) {
            const int hit = kHitButton - at;
            const bool down = pressed_ == hit && hover_ == hit, over = hover_ == hit && pressed_ == kHitNone;
            FillLeaning(dc, button_rects_[at], Scale(kButtonLean), down ? kButtonDown : over ? kButtonHover : kButton);
            SetTextColor(dc, kTitleText);
            RECT box = button_rects_[at];
            box.left += Scale(1);
            DrawTextW(dc, kButtonLabels[at], -1, &box, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        }
        SetTextCharacterExtra(dc, 0);

        BitBlt(target, 0, 0, width, height, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old_font);
        SelectObject(dc, old_bitmap);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }

    // --- Messages ---

    void SetHover(int hit) {
        if (hit == hover_) return;
        hover_ = hit;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void ScrollTo(int row) {
        const int before = scroll_;
        scroll_ = row;
        ClampScroll();
        if (scroll_ != before) InvalidateRect(hwnd_, nullptr, FALSE);
    }

    // The scroll bar: the thumb follows the mouse.
    void DragScroll(int y) {
        const RECT track = ScrollRect();
        const int total = static_cast<int>(view_.size()), rows = VisibleRows();
        if (total <= rows) return;
        const double share = static_cast<double>(y - track.top) / std::max<LONG>(1, track.bottom - track.top);
        ScrollTo(static_cast<int>(share * total - rows / 2.0 + 0.5));
    }

    static LRESULT CALLBACK ControllerProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW*>(lparam)->lpCreateParams));
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        const auto self = reinterpret_cast<ModsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self != nullptr && message == WM_TIMER && wparam == kTickTimer) {
            self->Tick();
            return 0;
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW*>(lparam)->lpCreateParams));
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        const auto self = reinterpret_cast<ModsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self == nullptr || self->hwnd_ != hwnd) return DefWindowProcW(hwnd, message, wparam, lparam);
        const auto point = [&] { return POINT{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))}; };

        switch (message) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(hwnd, &paint);
            if (dc) self->Paint(dc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_PRINTCLIENT:
            self->Paint(reinterpret_cast<HDC>(wparam));
            return 0;
        case WM_NCHITTEST: {
            // No title bar: the space around the controls drags the window.
            POINT at{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))};
            ScreenToClient(hwnd, &at);
            if (self->HitAt(at) != kHitNone) return HTCLIENT;
            return at.y < self->ListTop() || at.y > self->ListBottom() ? HTCAPTION : HTCLIENT;
        }
        case WM_EXITSIZEMOVE:
            self->moved_by_player_ = true;
            return 0;
        case WM_MOUSEMOVE: {
            if (self->pressed_ == kHitScroll) {
                self->DragScroll(point().y);
                return 0;
            }
            self->SetHover(self->HitAt(point()));
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
            return 0;
        }
        case WM_NCMOUSEMOVE:
            self->SetHover(kHitNone);
            return DefWindowProcW(hwnd, message, wparam, lparam);
        case WM_MOUSELEAVE:
            if (self->pressed_ == kHitNone) self->SetHover(kHitNone);
            return 0;
        case WM_LBUTTONDOWN: {
            const int hit = self->HitAt(point());
            self->pressed_ = self->hover_ = hit;
            if (hit != kHitNone) SetCapture(hwnd);
            if (hit == kHitScroll) self->DragScroll(point().y);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONUP: {
            const int was = self->pressed_;
            self->pressed_ = kHitNone;
            if (GetCapture() == hwnd) ReleaseCapture();
            const int now = self->HitAt(point());
            self->hover_ = now;
            InvalidateRect(hwnd, nullptr, FALSE);
            // A click counts where it began and ended on the same thing.
            if (was == kHitNone || was != now) return 0;
            if (was >= 0) {
                self->Toggle(was);
            } else if (was == kHitClose) {
                // Put away until another server is picked, or the local server goes and comes back.
                self->put_away_ = true;
                DestroyWindow(hwnd);
            } else if (was <= kHitButton) {
                self->Press(kHitButton - was);
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (self->pressed_ != kHitNone && reinterpret_cast<HWND>(lparam) != hwnd) {
                self->pressed_ = kHitNone;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEWHEEL: {
            const int notches = GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
            self->ScrollTo(self->scroll_ - 3 * (notches == 0 ? (GET_WHEEL_DELTA_WPARAM(wparam) > 0 ? 1 : -1) : notches));
            return 0;
        }
        case WM_CHAR: {
            const wchar_t key = static_cast<wchar_t>(wparam);
            if (key == 8) {
                if (!self->filter_.empty()) self->filter_.pop_back();
            } else if (key == 27) {
                self->filter_.clear();
            } else if (key >= 32 && self->filter_.size() < 64) {
                self->filter_ += key;
            } else {
                return 0;
            }
            self->scroll_ = 0;
            self->Refilter();
            return 0;
        }
        case WM_KEYDOWN:
            if (wparam == VK_DOWN) self->ScrollTo(self->scroll_ + 1);
            if (wparam == VK_UP) self->ScrollTo(self->scroll_ - 1);
            if (wparam == VK_NEXT) self->ScrollTo(self->scroll_ + self->VisibleRows());
            if (wparam == VK_PRIOR) self->ScrollTo(self->scroll_ - self->VisibleRows());
            if (wparam == VK_HOME) self->ScrollTo(0);
            if (wparam == VK_END) self->ScrollTo(static_cast<int>(self->view_.size()));
            return 0;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            self->focused_ = message == WM_SETFOCUS;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT && self->hover_ != kHitNone && self->hover_ != kHitFilter) {
                SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32649)));       // IDC_HAND
                return TRUE;
            }
            return DefWindowProcW(hwnd, message, wparam, lparam);
        case WM_DPICHANGED: {
            self->dpi_ = HIWORD(wparam);
            self->MakeFonts();
            const RECT* place = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(hwnd, nullptr, place->left, place->top, place->right - place->left, place->bottom - place->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            self->ApplyShape();
            self->ClampScroll();
            self->last_launcher_ = RECT{};
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_CLOSE:
            self->put_away_ = true;
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            // Also when the launcher's window, its owner, is closed: the next tick finds the launcher's new one.
            self->hwnd_ = nullptr;
            self->DropFonts();
            return 0;
        default:
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
    }

    std::wstring settings_file_, mods_folder_;
    std::atomic<int> selection_{0};
    std::atomic<bool> local_{false};

    // The window's thread alone.
    HWND controller_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND launcher_ = nullptr;
    unsigned launcher_search_ = 0, reload_tick_ = 0;
    int seen_selection_ = -1;
    bool seen_local_ = false;
    bool put_away_ = false;
    bool moved_by_player_ = false;
    bool focused_ = false;
    bool failed_ = false;
    RECT last_launcher_{};
    int dpi_ = 96;
    HFONT title_font_ = nullptr, status_font_ = nullptr, name_font_ = nullptr, tag_font_ = nullptr, button_font_ = nullptr,
          close_font_ = nullptr;
    std::vector<ModEntry> mods_;
    std::vector<int> view_;
    std::wstring filter_;
    int scroll_ = 0;
    int hover_ = kHitNone, pressed_ = kHitNone;
    RECT button_rects_[kButtonCount]{};
};

ModsWindow g_mods_window;

}  // namespace

void StartModsWindow(const wchar_t* settings_file, const wchar_t* mods_folder) {
    static bool started = false;
    if (started) return;
    started = true;
    g_mods_window.Start(settings_file, mods_folder);
}

}

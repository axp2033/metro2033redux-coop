// MetroCoopLauncher.exe: host / join / two-copies-on-one-PC test, with a live status line. Lives in
// <game dir>\metro_coop\ next to metro_coop.dll. It writes the mode into metro_coop.ini and starts metro.exe.
//   - dinput8.dll in the game folder (the loader): the game loads the mod by itself, any metro.exe works.
//   - no dinput8.dll: the old way, patched start + DLL injection (needs the unpacked metro.exe, see README).
// A folder with metro_coop\test_user.cfg is a test copy: the game is started with METRO_COOP_TEST=1, which keeps it
// from writing to the player's own Steam Cloud saves.
// Command line (used by the mod's own restart and by tests): --host | --join <address>  [--second]   (exit 0 = started)
//   --selftest prints checks to metro_coop\launcher_selftest.txt without starting the game.
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <ws2tcpip.h>

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "inject.h"

namespace fs = std::filesystem;

static fs::path g_dir;  // folder of this exe
static bool g_ru = false;
static const wchar_t* T(const wchar_t* en, const wchar_t* ru) { return g_ru ? ru : en; }

// metro.exe one folder up (the normal place: <game dir>\metro_coop\MetroCoopLauncher.exe) or next to us
static fs::path find_game() {
    for (fs::path p : {g_dir.parent_path() / L"metro.exe", g_dir / L"metro.exe"})
        if (fs::exists(p)) return p;
    return {};
}
static fs::path second_dir() { return g_dir.parent_path() / L"metro_coop2"; }
static bool is_test_copy() { return fs::exists(g_dir / L"test_user.cfg"); }

// Hostname / IPv4 characters only: the address ends up in the DLL's ';'-separated command list.
static bool valid_address(const std::wstring& a) {
    if (a.empty() || a.size() > 253) return false;
    for (wchar_t c : a)
        if (!(c < 128 && iswalnum(c)) && c != L'.' && c != L'-') return false;
    return true;
}
static std::wstring trim(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    while (!s.empty() && iswspace(s.front())) s.erase(0, 1);
    return s;
}

// FNV-1a of metro_coop.dll: both players can compare it and see whether they run the same mod build.
static std::wstring mod_version(const fs::path& dll) {
    std::ifstream in(dll, std::ios::binary);
    if (!in) return L"-";
    uint32_t h = 2166136261u;
    std::vector<char> b(1 << 16);
    while (in.read(b.data(), b.size()) || in.gcount())
        for (std::streamsize i = 0; i < in.gcount(); ++i) h = (h ^ (uint8_t)b[i]) * 16777619u;
    wchar_t s[16];
    swprintf_s(s, L"%08X", h);
    return s;
}

// This PC's IPv4 addresses, one per adapter that is up. VPN adapters (Radmin, Hamachi, ...) are listed by name too.
struct Addr { std::wstring ip, name; };
static std::vector<Addr> my_addresses() {
    std::vector<Addr> out;
    ULONG size = 32 * 1024;
    std::vector<uint8_t> buf(size);
    auto* a = (IP_ADAPTER_ADDRESSES*)buf.data();
    ULONG fl = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG r = GetAdaptersAddresses(AF_INET, fl, nullptr, a, &size);
    if (r == ERROR_BUFFER_OVERFLOW) { buf.resize(size); a = (IP_ADAPTER_ADDRESSES*)buf.data(); r = GetAdaptersAddresses(AF_INET, fl, nullptr, a, &size); }
    if (r != NO_ERROR) return out;
    for (; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            wchar_t s[64] = {};
            InetNtopW(AF_INET, &((sockaddr_in*)u->Address.lpSockaddr)->sin_addr, s, 64);
            if (wcsncmp(s, L"169.254.", 8)) out.push_back({s, a->FriendlyName});  // 169.254 = no real address
        }
    }
    return out;
}

static bool write_ini(const fs::path& dir, bool host, const std::wstring& address, bool second) {
    std::wstring ini = (dir / L"metro_coop.ini").wstring();
    auto set = [&](const wchar_t* k, const wchar_t* v) { return WritePrivateProfileStringW(L"coop", k, v, ini.c_str()) != 0; };
    // joiner: not the default port 1000, so the mod varies it per start (a fast rejoin from the same port crashed)
    return set(L"mode", host ? L"host" : L"join") && set(L"engine_bind_port", host && !second ? L"0" : L"1001") &&
           set(L"mode_until", std::to_wstring(time(nullptr) + 600).c_str()) && set(L"exec_on_start", L"") && (host || set(L"join_address", address.c_str()));
}

// Starts the game for one copy (1 = metro_coop, 2 = metro_coop2). Returns an error message, or empty on success.
static std::wstring start(bool host, const std::wstring& address, bool second, int copy, HANDLE* proc) {
    fs::path exe = find_game(), dir = copy == 2 ? second_dir() : g_dir, dll = dir / L"metro_coop.dll";
    if (exe.empty()) return T(L"metro.exe not found. Put the metro_coop folder into the game folder.",
                              L"Не нашёл metro.exe. Папка metro_coop должна лежать в папке с игрой.");
    if (!fs::exists(dll)) return T(L"metro_coop.dll not found: ", L"Не нашёл файл мода: ") + dll.wstring();
    if (!host && !valid_address(address)) return T(L"Enter the host's IP address, for example 192.168.1.20.",
                                                   L"Введи IP-адрес друга, например 192.168.1.20.");
    if (!write_ini(dir, host, address, second))
        return T(L"Cannot write metro_coop.ini. Is the game folder read-only?",
                 L"Не могу записать metro_coop.ini. Возможно, папка с игрой закрыта для записи.");
    if (is_test_copy()) SetEnvironmentVariableW(L"METRO_COOP_TEST", L"1");
    if (!fs::exists(exe.parent_path() / L"dinput8.dll")) {
        DWORD pid = launch_patched(exe.wstring(), L"");
        if (!pid) return T(L"Could not start metro.exe.", L"Не получилось запустить metro.exe.");
        Sleep(3000);  // as run_test.ps1: let the process initialise before LoadLibrary
        if (!inject_dll(pid, dll.wstring())) return T(L"The game started, but loading the mod failed.",
                                                      L"Игра запустилась, но мод не загрузился.");
        if (proc) *proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
        return L"";
    }
    SetEnvironmentVariableW(L"METRO_COOP_COPY", copy == 2 ? L"2" : L"1");  // tells the loader which mod folder to use
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, exe.parent_path().c_str(), &si, &pi);
    SetEnvironmentVariableW(L"METRO_COOP_COPY", nullptr);
    if (!ok) return T(L"Could not start metro.exe, error ", L"Не получилось запустить metro.exe, ошибка ") + std::to_wstring(GetLastError());
    CloseHandle(pi.hThread);
    if (proc) *proc = pi.hProcess; else CloseHandle(pi.hProcess);
    return L"";
}

static int count_processes(const wchar_t* name) {
    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) n += _wcsicmp(pe.szExeFile, name) == 0;
    CloseHandle(snap);
    return n;
}
static int count_games() { return count_processes(L"metro.exe"); }

// Copies the player's Steam Cloud saves of this game (read only there) to metro_coop\save_backups\<date>, once a day.
static void backup_saves() {
    wchar_t steam[MAX_PATH] = {};
    DWORD size = sizeof(steam);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, steam, &size)) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t day[32];
    swprintf_s(day, L"%04d-%02d-%02d", t.wYear, t.wMonth, t.wDay);
    std::error_code ec;
    for (auto& u : fs::directory_iterator(fs::path(steam) / L"userdata", ec)) {
        fs::path from = u.path() / L"286690" / L"remote", to = g_dir / L"save_backups" / day / u.path().filename();
        if (!fs::exists(from, ec) || fs::exists(to, ec)) continue;
        fs::create_directories(to, ec);
        fs::copy(from, to, fs::copy_options::recursive, ec);
    }
}

// Follows a copy's engine.log. The mod starts a new file with each game start, so the file seen at launch is skipped.
struct LogTail {
    fs::path path;
    uint64_t old_id = 0, old_size = 0, id = 0, pos = 0;
    std::string rest;
    static bool info(HANDLE h, uint64_t* id, uint64_t* size) {
        BY_HANDLE_FILE_INFORMATION i;
        if (!GetFileInformationByHandle(h, &i)) return false;
        *id = ((uint64_t)i.nFileIndexHigh << 32) | i.nFileIndexLow;
        *size = ((uint64_t)i.nFileSizeHigh << 32) | i.nFileSizeLow;
        return true;
    }
    HANDLE open() const {
        return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    void begin(const fs::path& p) {
        *this = LogTail{};
        path = p;
        HANDLE h = open();
        if (h != INVALID_HANDLE_VALUE) { info(h, &old_id, &old_size); CloseHandle(h); }
    }
    template <class F> void poll(F on_line) {
        HANDLE h = open();
        if (h == INVALID_HANDLE_VALUE) return;
        uint64_t now_id, size;
        if (info(h, &now_id, &size) && (now_id != old_id || size < old_size)) {
            old_id = 0; old_size = 0;  // the new game's file from here on
            if (now_id != id || size < pos) { id = now_id; pos = 0; rest.clear(); }
            LARGE_INTEGER li; li.QuadPart = (LONGLONG)pos;
            SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
            char b[65536]; DWORD got = 0;
            while (ReadFile(h, b, sizeof(b), &got, nullptr) && got) { pos += got; rest.append(b, got); }
            for (size_t n; (n = rest.find('\n')) != std::string::npos; rest.erase(0, n + 1)) on_line(rest.substr(0, n));
        }
        CloseHandle(h);
    }
};

enum { ID_ADDR = 101, ID_HOST, ID_JOIN, ID_TEST, ID_COPYIP, ID_STATUS, ID_IPS, ID_FOLDER };
enum class Role { none, host, join };
static HWND g_wnd;
static Role g_role = Role::none;
static bool g_test = false, g_hosting = false, g_partner = false, g_client_started = false;
static HANDLE g_proc = nullptr;
static uint64_t g_started = 0, g_client_at = 0;
static LogTail g_log;
static HBRUSH g_bg, g_edit_bg;
static HFONT g_font, g_big, g_title;
static double g_scale = 1;
static const COLORREF kBg = RGB(24, 26, 29), kText = RGB(220, 220, 215), kDim = RGB(150, 150, 145), kAccent = RGB(196, 110, 40);

static void status(const std::wstring& s) { SetDlgItemTextW(g_wnd, ID_STATUS, s.c_str()); }
static void enable_start(bool on) { for (int id : {ID_HOST, ID_JOIN, ID_TEST}) if (HWND c = GetDlgItem(g_wnd, id)) { EnableWindow(c, on); InvalidateRect(c, nullptr, TRUE); } }

static void launch(Role role, bool test) {
    wchar_t addr[256] = {};
    GetDlgItemTextW(g_wnd, ID_ADDR, addr, 256);
    std::wstring a = trim(addr), err;
    if (count_games()) {
        status(T(L"The game is already running. Close it first.", L"Игра уже запущена. Сначала закрой её."));
        return;
    }
    if (!count_processes(L"steam.exe")) { status(T(L"Start Steam first.", L"Сначала запусти Steam.")); return; }
    if (!is_test_copy()) backup_saves();
    g_log.begin(g_dir / L"engine.log");
    if (g_proc) { CloseHandle(g_proc); g_proc = nullptr; }
    err = start(role == Role::host, a, false, 1, &g_proc);
    if (!err.empty()) { status(err); return; }
    g_role = role; g_test = test; g_hosting = g_partner = g_client_started = false;
    g_started = GetTickCount64(); g_client_at = 0;
    enable_start(false);
    status(role == Role::host ? T(L"The game is starting. Load a save or pick a chapter.", L"Игра запускается. Загрузи сохранение или выбери главу.")
                              : T(L"The game is starting. Press a key at the title screen; it joins by itself.",
                                  L"Игра запускается. Нажми любую клавишу на заставке, дальше она подключится сама."));
    SetTimer(g_wnd, 1, 1000, nullptr);
}

static void on_log_line(const std::string& l) {
    auto has = [&](const char* s) { return l.find(s) != std::string::npos; };
    if (!has("[net] ")) return;
    if (g_role == Role::host) {
        if (has("starting host on")) {
            if (g_test && !g_hosting) { g_client_at = GetTickCount64() + 5000; status(T(L"Hosting. Starting player 2...", L"Игра создана. Запускаю игрока 2...")); }
            else if (!g_hosting) status(T(L"Hosting. Your friend can join now.", L"Игра создана. Друг может подключаться."));
            g_hosting = true;
        } else if (has("incoming connection")) status(T(L"Friend is connecting...", L"Друг подключается..."));
        else if (has("pid==")) { g_partner = true; status(T(L"Playing together!", L"Вы играете вдвоём!")); }
        else if (has("disconnect")) { g_partner = false; status(T(L"Friend left. The game is still open for joining.", L"Друг вышел. Игра открыта, он может вернуться.")); }
    } else {
        if (has("connected to")) status(T(L"Connected. Loading the level...", L"Подключился. Загружаю уровень..."));
        else if (has("pid==")) { g_partner = true; status(T(L"Playing together!", L"Вы играете вдвоём!")); }
        else if (has("disconnect")) { g_partner = false; status(T(L"Connection lost.", L"Связь с другом прервалась.")); }
    }
}

static void tick() {
    g_log.poll(on_log_line);
    if (g_client_at && GetTickCount64() >= g_client_at) {
        g_client_at = 0;
        std::wstring err = start(false, L"127.0.0.1", true, 2, nullptr);
        status(err.empty() ? T(L"Player 2 is starting (about a minute).", L"Игрок 2 запускается (около минуты).") : err);
    }
    // the mod can restart the game in a new process, so count processes instead of waiting for our own handle
    static int none = 0;
    none = count_games() || GetTickCount64() - g_started < 15000 ? 0 : none + 1;
    if (none >= 5) {
        none = 0;
        KillTimer(g_wnd, 1);
        g_role = Role::none;
        enable_start(true);
        status(T(L"The game is closed.", L"Игра закрыта."));
    }
}

static void draw_button(const DRAWITEMSTRUCT* d) {
    bool off = d->itemState & ODS_DISABLED, down = d->itemState & ODS_SELECTED, main = d->CtlID == ID_HOST || d->CtlID == ID_JOIN;
    HBRUSH b = CreateSolidBrush(off ? RGB(45, 47, 50) : main ? (down ? RGB(150, 82, 28) : kAccent) : (down ? RGB(45, 48, 53) : RGB(58, 62, 68)));
    FillRect(d->hDC, &d->rcItem, b);
    DeleteObject(b);
    wchar_t t[128] = {};
    GetWindowTextW(d->hwndItem, t, 128);
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, off ? RGB(110, 110, 110) : RGB(250, 250, 248));
    SelectObject(d->hDC, d->CtlID == ID_HOST ? g_big : g_font);
    RECT r = d->rcItem;
    DrawTextW(d->hDC, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (d->itemState & ODS_FOCUS) { InflateRect(&r, -3, -3); DrawFocusRect(d->hDC, &r); }
}

static LRESULT CALLBACK wnd_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_HOST: launch(Role::host, false); return 0;
        case ID_JOIN: launch(Role::join, false); return 0;
        case ID_TEST: launch(Role::host, true); return 0;
        case ID_FOLDER: ShellExecuteW(w, L"open", g_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); return 0;
        case ID_COPYIP: {
            int sel = (int)SendDlgItemMessageW(w, ID_IPS, CB_GETCURSEL, 0, 0);
            wchar_t line[256] = {};
            if (sel < 0 || SendDlgItemMessageW(w, ID_IPS, CB_GETLBTEXTLEN, sel, 0) >= 256) return 0;
            SendDlgItemMessageW(w, ID_IPS, CB_GETLBTEXT, sel, (LPARAM)line);
            std::wstring ip = std::wstring(line).substr(0, std::wstring(line).find(L' '));
            if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (ip.size() + 1) * 2)) {
                memcpy(GlobalLock(g), ip.c_str(), (ip.size() + 1) * 2);
                GlobalUnlock(g);
                if (OpenClipboard(w)) { EmptyClipboard(); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); CloseClipboard(); status(T(L"Address copied: ", L"Адрес скопирован: ") + ip); }
                else GlobalFree(g);
            }
            return 0;
        }
        }
        break;
    case WM_TIMER: tick(); return 0;
    case WM_DRAWITEM: draw_button((DRAWITEMSTRUCT*)lp); return TRUE;
    case WM_CTLCOLORSTATIC:
        SetBkColor((HDC)wp, kBg);
        SetTextColor((HDC)wp, GetDlgCtrlID((HWND)lp) == ID_STATUS ? RGB(240, 190, 120) : GetWindowLongPtrW((HWND)lp, GWLP_USERDATA) ? kDim : kText);
        return (LRESULT)g_bg;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        SetBkColor((HDC)wp, RGB(40, 43, 47));
        SetTextColor((HDC)wp, RGB(240, 240, 235));
        return (LRESULT)g_edit_bg;
    case WM_DESTROY: PostQuitMessage(0); return 0;  // the game keeps running
    }
    return DefWindowProcW(w, m, wp, lp);
}

static int S(int v) { return (int)(v * g_scale + 0.5); }

static int selftest() {
    std::wofstream o(g_dir / L"launcher_selftest.txt");
    int bad = 0;
    auto check = [&](const wchar_t* n, bool ok) { o << (ok ? L"ok   " : L"FAIL ") << n << L"\n"; bad += !ok; };
    check(L"valid ip", valid_address(L"192.168.1.20"));
    check(L"valid host name", valid_address(L"my-pc.local"));
    check(L"reject ;", !valid_address(L"1.1.1.1;quit"));
    check(L"reject space", !valid_address(L"1.1.1.1 x"));
    check(L"reject empty", !valid_address(L""));
    check(L"trim", trim(L"  10.0.0.1\r\n") == L"10.0.0.1");
    check(L"has an address", !my_addresses().empty());
    check(L"mod version", mod_version(g_dir / L"metro_coop.dll").size() == 8);
    check(L"game found", !find_game().empty());
    // LogTail: old file skipped, new file read from the start, split lines joined
    fs::path p = g_dir / L"launcher_selftest.log";
    auto put = [&](const char* s, bool app) { std::ofstream f(p, app ? std::ios::app | std::ios::binary : std::ios::binary); f << s; };
    std::string got;
    auto add = [&](const std::string& l) { got += l + "|"; };
    put("old line one\nold line two\n", false);
    LogTail t; t.begin(p);
    t.poll(add); check(L"tail skips the old file", got.empty());
    put("new\nha", false); t.poll(add); check(L"tail reads the new file", got == "new|");
    put("lf\n", true); t.poll(add); check(L"tail joins a split line", got == "new|half|");
    fs::remove(p);
    o << L"test copy: " << is_test_copy() << L", loader: " << fs::exists(find_game().parent_path() / L"dinput8.dll") << L"\n";
    return bad;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    g_dir = fs::path(self).parent_path();
    g_ru = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN || PRIMARYLANGID(GetUserDefaultLangID()) == LANG_RUSSIAN;

    bool lang_ru = false;
    if (__argc >= 2) {  // command line mode
        std::wstring a1 = __wargv[1], addr;
        if (a1 == L"--selftest") return selftest();
        if (a1 == L"--ru") lang_ru = true;  // force the Russian window
        else {
            bool second = false;
            for (int i = 2; i < __argc; ++i) {
                if (std::wstring(__wargv[i]) == L"--second") second = true;
                else addr = __wargv[i];
            }
            if (a1 != L"--host" && a1 != L"--join") return 2;
            return start(a1 == L"--host", addr, second, 1, nullptr).empty() ? 0 : 1;
        }
    }
    if (lang_ru) g_ru = true;

    SetProcessDPIAware();
    HDC dc = GetDC(nullptr);
    g_scale = GetDeviceCaps(dc, LOGPIXELSX) / 96.0;
    ReleaseDC(nullptr, dc);
    auto font = [&](int px, int weight) { return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"); };
    g_font = font(14, FW_NORMAL); g_big = font(18, FW_SEMIBOLD); g_title = font(24, FW_SEMIBOLD);
    g_bg = CreateSolidBrush(kBg); g_edit_bg = CreateSolidBrush(RGB(40, 43, 47));

    wchar_t last[256] = {};  // last address used
    GetPrivateProfileStringW(L"coop", L"join_address", L"", last, 256, (g_dir / L"metro_coop.ini").c_str());
    if (!wcscmp(last, L"127.0.0.1")) last[0] = 0;  // the default / test value, not a friend

    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = g_bg;
    wc.lpszClassName = L"MetroCoopLauncher";
    RegisterClassW(&wc);
    const bool two = fs::exists(second_dir() / L"metro_coop.dll") && fs::exists(g_dir.parent_path() / L"dinput8.dll");
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r{0, 0, S(460), S(two ? 452 : 404)};
    AdjustWindowRect(&r, style, FALSE);
    HWND w = g_wnd = CreateWindowW(wc.lpszClassName, L"Metro 2033 Redux co-op", style, CW_USEDEFAULT, CW_USEDEFAULT,
                                   r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    auto add = [&](const wchar_t* cls, const std::wstring& text, DWORD st, int x, int y, int cx, int cy, int id, HFONT f, bool dim = false) {
        HWND c = CreateWindowW(cls, text.c_str(), WS_CHILD | WS_VISIBLE | st, S(x), S(y), S(cx), S(cy), w, (HMENU)(INT_PTR)id, inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
        SetWindowLongPtrW(c, GWLP_USERDATA, dim);
        return c;
    };
    const DWORD btn = BS_OWNERDRAW | WS_TABSTOP;
    add(L"STATIC", L"Metro 2033 Redux co-op", 0, 20, 14, 420, 34, 0, g_title);
    add(L"BUTTON", T(L"Host a game", L"Создать игру"), btn, 20, 58, 420, 46, ID_HOST, g_big);
    add(L"STATIC", T(L"Your address (give it to your friend):", L"Твой адрес (скажи его другу):"), 0, 20, 116, 420, 20, 0, g_font, true);
    HWND ips = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 20, 138, 290, 200, ID_IPS, g_font);
    for (auto& a : my_addresses()) SendMessageW(ips, CB_ADDSTRING, 0, (LPARAM)(a.ip + L"  (" + a.name + L")").c_str());
    SendMessageW(ips, CB_SETCURSEL, 0, 0);
    add(L"BUTTON", T(L"Copy", L"Скопировать"), btn, 320, 138, 120, 27, ID_COPYIP, g_font);
    add(L"STATIC", T(L"Friend's address:", L"Адрес друга:"), 0, 20, 188, 420, 20, 0, g_font, true);
    add(L"EDIT", last, ES_AUTOHSCROLL | WS_TABSTOP | WS_BORDER, 20, 210, 290, 28, ID_ADDR, g_font);
    add(L"BUTTON", T(L"Join", L"Подключиться"), btn, 320, 210, 120, 28, ID_JOIN, g_font);
    int y = 256;
    if (two) { add(L"BUTTON", T(L"Test: two copies on this PC", L"Тест: две копии на этом ПК"), btn, 20, y, 420, 32, ID_TEST, g_font); y += 48; }
    add(L"STATIC", T(L"Ready.", L"Готов."), 0, 20, y, 420, 44, ID_STATUS, g_font);
    y += 50;
    add(L"STATIC", T(L"Host: allow metro.exe in Windows Firewall when Windows asks (UDP port 1000).",
                     L"Создателю игры: если Windows спросит про доступ к сети, разреши (UDP-порт 1000)."), 0, 20, y, 420, 40, 0, g_font, true);
    y += 48;
    add(L"STATIC", std::wstring(T(L"Mod build: ", L"Версия мода: ")) + mod_version(g_dir / L"metro_coop.dll") +
        (is_test_copy() ? T(L"  test copy", L"  тестовая копия") : L""), 0, 20, y + 5, 280, 20, 0, g_font, true);
    add(L"BUTTON", T(L"Mod folder", L"Папка мода"), btn, 320, y, 120, 27, ID_FOLDER, g_font);
    if (find_game().empty()) { enable_start(false); status(T(L"metro.exe not found. Put the metro_coop folder into the game folder.", L"Не нашёл metro.exe. Папка metro_coop должна лежать в папке с игрой.")); }
    else if (count_games()) status(T(L"The game is already running.", L"Игра уже запущена."));
    ShowWindow(w, show);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        if (!IsDialogMessageW(w, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}

// MetroCoopSetup.exe: one file that puts the mod into the game folder and takes it out again. The mod files are
// resources (setup.rc). No game files are included or changed; files of the same name that were there before go to
// metro_coop\before_install and come back on removal.
// A copy of this file is installed as metro_coop\Uninstall.exe; Windows' list of apps starts it too. It runs itself
// from %TEMP% (/remove <game dir>), because a running file cannot be deleted.
// Command line (tests): /install <game dir> | /uninstall <game dir>   (no shortcut, no registry, no questions; exit 0 = ok)
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// metro.exe of the Steam build the mod was made for
static const wchar_t* kGameSha = L"7c35095f27beab83b31914029eca0da07991bba8630ec12ba97eec43ffc60c38";
struct Item { int id; const wchar_t* rel; };
static const Item kItems[] = {{101, L"dinput8.dll"}, {102, L"metro_coop\\metro_coop.dll"}, {103, L"metro_coop\\MetroCoopLauncher.exe"},
                              {104, L"metro_coop\\LICENSE.txt"}, {105, L"metro_coop\\Как играть.txt"}, {106, L"metro_coop\\Uninstall.exe"}};
static const wchar_t* kRegKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MetroCoop2033";
static bool g_ru = false;
static const wchar_t* T(const wchar_t* en, const wchar_t* ru) { return g_ru ? ru : en; }

static std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
static fs::path self_path() {
    wchar_t p[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return p;
}
static std::string resource(int id) {
    if (id == 106) return read_file(self_path());  // the uninstaller is this very file
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL h = r ? LoadResource(nullptr, r) : nullptr;
    return h ? std::string((const char*)LockResource(h), SizeofResource(nullptr, r)) : std::string();
}
static std::wstring sha256(const std::string& d) {
    uint8_t out[32] = {};
    BCRYPT_ALG_HANDLE a = nullptr;
    if (BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) return L"";
    NTSTATUS st = BCryptHash(a, nullptr, 0, (PUCHAR)d.data(), (ULONG)d.size(), out, 32);
    BCryptCloseAlgorithmProvider(a, 0);
    std::wstring s;
    wchar_t b[4];
    for (uint8_t c : out) { swprintf_s(b, L"%02x", c); s += b; }
    return st ? L"" : s;
}
// Write next to the target, then swap in: a failed write never leaves half a file.
static bool write_file(const fs::path& p, const std::string& d) {
    fs::path tmp = p.wstring() + L".new";
    { std::ofstream o(tmp, std::ios::binary); o << d; o.flush(); if (!o) { o.close(); DeleteFileW(tmp.c_str()); return false; } }
    if (MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(tmp.c_str());
    return false;
}
// Is <exe> running from this very path? (another copy of the game elsewhere does not matter)
static bool running(const fs::path& exe) {
    bool found = false;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(s, &pe); ok; ok = Process32NextW(s, &pe)) {
        if (_wcsicmp(pe.szExeFile, exe.filename().c_str())) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        wchar_t path[1024] = {};
        DWORD n = 1024;
        std::error_code ec;
        // a process we may not ask about counts as running
        found |= !p || !QueryFullProcessImageNameW(p, 0, path, &n) || fs::equivalent(path, exe, ec);
        if (p) CloseHandle(p);
    }
    CloseHandle(s);
    return found;
}

// Steam's library folders (libraryfolders.vdf) -> the game folder, or empty.
static fs::path find_game() {
    wchar_t steam[MAX_PATH] = {};
    DWORD size = sizeof(steam);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, steam, &size)) return {};
    std::vector<fs::path> libs{fs::path(steam).make_preferred()};
    std::string v = read_file(libs[0] / L"steamapps" / L"libraryfolders.vdf");
    for (size_t p = 0; (p = v.find("\"path\"", p)) != std::string::npos;) {
        size_t a = v.find('"', p + 6), b = a == std::string::npos ? a : v.find('"', a + 1);
        if (b == std::string::npos) break;
        std::string s = v.substr(a + 1, b - a - 1), u;
        for (size_t i = 0; i < s.size(); ++i) { if (s[i] == '\\' && i + 1 < s.size()) ++i; u += s[i]; }
        libs.push_back(fs::path(std::u8string(u.begin(), u.end())));
        p = b + 1;
    }
    std::error_code ec;
    for (auto& l : libs) {
        fs::path g = l / L"steamapps" / L"common" / L"Metro 2033 Redux";
        if (fs::exists(g / L"metro.exe", ec)) return g;
    }
    return {};
}

static fs::path shortcut_path() {
    PWSTR d = nullptr;
    fs::path p;
    if (SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &d) == S_OK) p = fs::path(d) / L"Metro Co-op.lnk";
    CoTaskMemFree(d);
    return p;
}
static bool make_shortcut(const fs::path& game) {
    IShellLinkW* l = nullptr;
    IPersistFile* f = nullptr;
    fs::path exe = game / kItems[2].rel;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&l)));
    if (ok) {
        l->SetPath(exe.c_str());
        l->SetWorkingDirectory(exe.parent_path().c_str());
        l->SetIconLocation((game / L"metro.exe").c_str(), 0);
        ok = SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&f))) && SUCCEEDED(f->Save(shortcut_path().c_str(), TRUE));
    }
    if (f) f->Release();
    if (l) l->Release();
    return ok;
}

// Entry in Windows' list of apps (current user only, needs no administrator).
static void register_app(const fs::path& game) {
    auto str = [&](const wchar_t* k, const std::wstring& v) { RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, k, REG_SZ, v.c_str(), (DWORD)(v.size() + 1) * 2); };
    auto num = [&](const wchar_t* k, DWORD v) { RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, k, REG_DWORD, &v, 4); };
    str(L"DisplayName", L"Metro 2033 Redux co-op (mod)");
    str(L"UninstallString", L"\"" + (game / L"metro_coop" / L"Uninstall.exe").wstring() + L"\"");
    str(L"InstallLocation", game.wstring());
    str(L"DisplayIcon", (game / L"metro.exe").wstring());
    num(L"NoModify", 1); num(L"NoRepair", 1); num(L"EstimatedSize", 4400);
}
// Takes the app entry and the desktop shortcut away if they belong to this game folder (not to another install).
static void unregister_app(const fs::path& game) {
    wchar_t at[1024] = {};
    DWORD size = sizeof(at);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, L"InstallLocation", RRF_RT_REG_SZ, nullptr, at, &size) || _wcsicmp(at, game.c_str())) return;
    RegDeleteKeyW(HKEY_CURRENT_USER, kRegKey);
    DeleteFileW(shortcut_path().c_str());
}

static std::wstring busy(const fs::path& game) {
    if (running(game / L"metro.exe")) return T(L"Close the game first.", L"Сначала закрой игру.");
    if (running(game / kItems[2].rel)) return T(L"Close the co-op launcher first.", L"Сначала закрой лаунчер.");
    return L"";
}

// Both return an error message, or empty on success. <game>\metro_coop\installed.ini records what we did.
static std::wstring install(const fs::path& game) {
    std::wstring b = busy(game);
    if (!b.empty()) return b;
    std::error_code ec;
    if (!fs::exists(game / L"metro.exe", ec)) return T(L"There is no metro.exe in this folder.", L"В этой папке нет metro.exe.");
    const fs::path mod = game / L"metro_coop", keep = mod / L"before_install", rec = mod / L"installed.ini";
    const std::wstring denied = T(L"Cannot write to the game folder. Run the setup as administrator.",
                                  L"Нет доступа к папке игры. Запусти установщик от имени администратора.");
    fs::create_directories(mod, ec);
    if (ec) return denied;
    if (!fs::exists(rec, ec)) {  // first install: keep files that are already there
        for (auto& i : kItems) {
            fs::path to = game / i.rel, old = keep / fs::path(i.rel).filename();
            if (!fs::exists(to, ec) || fs::exists(old, ec)) continue;
            fs::create_directories(keep, ec);
            if (!CopyFileW(to.c_str(), old.c_str(), TRUE)) return denied;
        }
        if (!WritePrivateProfileStringW(L"setup", L"complete", L"0", rec.c_str())) return denied;
    }
    for (auto& i : kItems) {
        std::string d = resource(i.id);
        if (d.empty()) return T(L"This setup file is damaged. Download it again.", L"Файл установщика повреждён. Скачай его заново.");
        if (!write_file(game / i.rel, d)) return denied;
        WritePrivateProfileStringW(L"files", std::to_wstring(i.id).c_str(), sha256(d).c_str(), rec.c_str());
    }
    // lets metro.exe start directly instead of being restarted by Steam (Steam must still run and own the game)
    if (!fs::exists(game / L"steam_appid.txt", ec) && write_file(game / L"steam_appid.txt", "286690"))
        WritePrivateProfileStringW(L"setup", L"appid", L"1", rec.c_str());
    // co-op only when the launcher starts the game (see mode_until in dllmain.cpp)
    WritePrivateProfileStringW(L"coop", L"mode_until", L"1", (mod / L"metro_coop.ini").c_str());
    WritePrivateProfileStringW(L"setup", L"complete", L"1", rec.c_str());
    return L"";
}

// The uninstaller that started us may need a moment to exit.
static bool delete_file(const fs::path& p) {
    for (int i = 0; i < 30; ++i, Sleep(100))
        if (DeleteFileW(p.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) return true;
    return false;
}

static std::wstring uninstall(const fs::path& game) {
    std::wstring b = busy(game);
    if (!b.empty()) return b;
    std::error_code ec;
    const fs::path mod = game / L"metro_coop", keep = mod / L"before_install", rec = mod / L"installed.ini";
    if (!fs::exists(rec, ec)) return T(L"This setup has not installed the mod in this folder.", L"В этой папке нет мода, поставленного этим установщиком.");
    for (auto& i : kItems) {
        fs::path to = game / i.rel, old = keep / fs::path(i.rel).filename();
        wchar_t want[80] = {};
        GetPrivateProfileStringW(L"files", std::to_wstring(i.id).c_str(), L"", want, 80, rec.c_str());
        // a file changed since then is not ours to delete, unless an older one has to come back
        if (fs::exists(to, ec) && sha256(read_file(to)) == want && !delete_file(to))
            return T(L"Cannot delete ", L"Не могу удалить ") + to.wstring();
        if (fs::exists(old, ec) && !fs::exists(to, ec) && !MoveFileW(old.c_str(), to.c_str()))
            return T(L"Cannot restore ", L"Не могу вернуть ") + to.wstring();
    }
    if (GetPrivateProfileIntW(L"setup", L"appid", 0, rec.c_str())) DeleteFileW((game / L"steam_appid.txt").c_str());
    WritePrivateProfileStringW(L"coop", L"mode_until", nullptr, (mod / L"metro_coop.ini").c_str());
    DeleteFileW(rec.c_str());
    RemoveDirectoryW(keep.c_str());  // these two only go when empty: logs, settings and save backups stay
    RemoveDirectoryW(mod.c_str());
    return L"";
}

enum { ID_PATH = 101, ID_FIND, ID_BROWSE, ID_INSTALL, ID_REMOVE, ID_LINK, ID_STATUS };
static HWND g_wnd;
static double g_scale = 1;
static int S(int v) { return (int)(v * g_scale + 0.5); }
static void status(const std::wstring& s) { SetDlgItemTextW(g_wnd, ID_STATUS, s.c_str()); UpdateWindow(g_wnd); }
static fs::path chosen() {
    wchar_t p[1024] = {};
    GetDlgItemTextW(g_wnd, ID_PATH, p, 1024);
    std::wstring s = p;
    while (!s.empty() && (iswspace(s.back()) || s.back() == L'\\' || s.back() == L'"')) s.pop_back();
    while (!s.empty() && (iswspace(s.front()) || s.front() == L'"')) s.erase(0, 1);
    return s;
}
static void browse() {
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return;
    d->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    d->SetTitle(T(L"Folder with metro.exe", L"Папка, где лежит metro.exe"));
    IShellItem* i = nullptr;
    PWSTR p = nullptr;
    if (d->Show(g_wnd) == S_OK && d->GetResult(&i) == S_OK && i->GetDisplayName(SIGDN_FILESYSPATH, &p) == S_OK) SetDlgItemTextW(g_wnd, ID_PATH, p);
    CoTaskMemFree(p);
    if (i) i->Release();
    d->Release();
}
static void do_install() {
    fs::path g = chosen();
    std::error_code ec;
    if (g.empty() || !fs::exists(g / L"metro.exe", ec)) { status(T(L"Choose the folder with metro.exe.", L"Выбери папку, где лежит metro.exe.")); return; }
    status(T(L"Checking the game...", L"Проверяю игру..."));
    if (sha256(read_file(g / L"metro.exe")) != kGameSha &&
        MessageBoxW(g_wnd, T(L"This is another version of metro.exe than the mod was made for. The game will probably crash or the mod will not work.\n\nInstall anyway?",
                             L"Мод сделан для другой версии metro.exe. Скорее всего, игра будет вылетать или мод не заработает.\n\nВсё равно установить?"),
                    L"Metro co-op", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) { status(T(L"Not installed.", L"Не установлено.")); return; }
    std::wstring e = install(g);
    if (!e.empty()) { status(e); return; }
    bool link = IsDlgButtonChecked(g_wnd, ID_LINK) == BST_CHECKED;
    if (link) link = make_shortcut(g);
    register_app(g);
    status(link ? T(L"Done. Start the game with \"Metro Co-op\" on the desktop.", L"Готово. Запускай игру ярлыком «Metro Co-op» на рабочем столе.")
                : T(L"Done. Start metro_coop\\MetroCoopLauncher.exe in the game folder.", L"Готово. Запускай metro_coop\\MetroCoopLauncher.exe в папке игры."));
}
static bool ask_remove(const fs::path& game) {
    return MessageBoxW(g_wnd, (T(L"Remove the co-op mod from this folder? Saves are not touched.\n\n", L"Удалить мод из этой папки? Сохранения не затрагиваются.\n\n") + game.wstring()).c_str(),
                       L"Metro co-op", MB_ICONQUESTION | MB_YESNO) == IDYES;
}
static std::wstring remove_mod(const fs::path& game) {
    std::wstring e = uninstall(game);
    if (!e.empty()) return e;
    unregister_app(game);
    return L"";
}
static const wchar_t* removed_text() { return T(L"Removed. Files that were there before are back.", L"Мод удалён. Файлы, которые были до установки, вернул на место."); }
static void do_remove() {
    fs::path g = chosen();
    if (g.empty()) { status(T(L"Choose the game folder first.", L"Сначала выбери папку с игрой.")); return; }
    if (!ask_remove(g)) return;
    std::wstring e = remove_mod(g);
    status(e.empty() ? removed_text() : e);
}
static void do_find() {
    fs::path g = find_game();
    if (!g.empty()) SetDlgItemTextW(g_wnd, ID_PATH, g.c_str());
    status(g.empty() ? T(L"Game not found in Steam. Choose the folder with \"Browse\".", L"Не нашёл игру в Steam. Выбери папку кнопкой «Обзор».")
                     : T(L"Found in Steam. Check the folder and click Install.", L"Нашёл в Steam. Проверь папку и нажми «Установить»."));
}
// Uninstall.exe: ask in a copy started from %TEMP%, so the installed file is free to go.
static int run_uninstaller(const fs::path& self) {
    std::error_code ec;
    fs::path game = self.parent_path().parent_path(), tmp = fs::temp_directory_path(ec) / L"MetroCoopUninstall.exe";
    if (!CopyFileW(self.c_str(), tmp.c_str(), FALSE)) return 1;
    std::wstring cmd = L"\"" + tmp.wstring() + L"\" /remove \"" + game.wstring() + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(tmp.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, tmp.parent_path().c_str(), &si, &pi)) return 1;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return 0;
}
static LRESULT CALLBACK wnd_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_COMMAND) switch (LOWORD(wp)) {
        case ID_BROWSE: browse(); return 0;
        case ID_FIND: do_find(); return 0;
        case ID_INSTALL: do_install(); return 0;
        case ID_REMOVE: do_remove(); return 0;
    }
    if (m == WM_CTLCOLORSTATIC) { SetBkMode((HDC)wp, TRANSPARENT); return (LRESULT)GetSysColorBrush(COLOR_WINDOW); }
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(w, m, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g_ru = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN || PRIMARYLANGID(GetUserDefaultLangID()) == LANG_RUSSIAN;
    if (__argc == 3) {
        std::wstring c = __wargv[1];
        if (c == L"/install") return install(__wargv[2]).empty() ? 0 : 1;
        if (c == L"/remove") {
            fs::path g = __wargv[2];
            if (!ask_remove(g)) return 1;
            std::wstring e = remove_mod(g);
            MessageBoxW(nullptr, e.empty() ? removed_text() : e.c_str(), L"Metro co-op", e.empty() ? MB_ICONINFORMATION : MB_ICONERROR);
            return e.empty() ? 0 : 1;
        }
        if (c == L"/uninstall") return uninstall(__wargv[2]).empty() ? 0 : 1;
        return 2;
    }
    if (__argc == 1 && !_wcsicmp(self_path().filename().c_str(), L"Uninstall.exe")) return run_uninstaller(self_path());
    if (__argc == 2 && !wcscmp(__wargv[1], L"--ru")) g_ru = true;
    (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetProcessDPIAware();
    HDC dc = GetDC(nullptr);
    g_scale = GetDeviceCaps(dc, LOGPIXELSX) / 96.0;
    ReleaseDC(nullptr, dc);
    auto font = [&](int px, int weight) { return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"); };
    HFONT f = font(14, FW_NORMAL), title = font(22, FW_SEMIBOLD);
    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc; wc.hInstance = inst; wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW); wc.lpszClassName = L"MetroCoopSetup";
    RegisterClassW(&wc);
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r{0, 0, S(520), S(268)};
    AdjustWindowRect(&r, style, FALSE);
    HWND w = g_wnd = CreateWindowW(wc.lpszClassName, T(L"Metro co-op setup", L"Установка Metro co-op"), style, CW_USEDEFAULT, CW_USEDEFAULT,
                                   r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    auto add = [&](const wchar_t* cls, const std::wstring& t, DWORD st, int x, int y, int cx, int cy, int id, HFONT fn) {
        HWND c = CreateWindowW(cls, t.c_str(), WS_CHILD | WS_VISIBLE | st, S(x), S(y), S(cx), S(cy), w, (HMENU)(INT_PTR)id, inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)fn, TRUE);
        return c;
    };
    add(L"STATIC", T(L"Co-op mod for Metro 2033 Redux", L"Мод на двоих для Metro 2033 Redux"), 0, 20, 14, 480, 32, 0, title);
    add(L"STATIC", T(L"Game folder (with metro.exe):", L"Папка с игрой (где лежит metro.exe):"), 0, 20, 58, 480, 20, 0, f);
    add(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 20, 80, 370, 26, ID_PATH, f);
    add(L"BUTTON", T(L"Browse...", L"Обзор..."), WS_TABSTOP, 400, 79, 100, 28, ID_BROWSE, f);
    add(L"BUTTON", T(L"Desktop shortcut", L"Ярлык на рабочем столе"), BS_AUTOCHECKBOX | WS_TABSTOP, 20, 118, 300, 22, ID_LINK, f);
    add(L"BUTTON", T(L"Find in Steam", L"Найти в Steam"), WS_TABSTOP, 330, 115, 170, 28, ID_FIND, f);
    CheckDlgButton(w, ID_LINK, BST_CHECKED);
    add(L"BUTTON", T(L"Install", L"Установить"), BS_DEFPUSHBUTTON | WS_TABSTOP, 20, 152, 300, 38, ID_INSTALL, f);
    add(L"BUTTON", T(L"Remove the mod", L"Удалить мод"), WS_TABSTOP, 330, 152, 170, 38, ID_REMOVE, f);
    add(L"STATIC", T(L"Choose the game folder: \"Browse\" or \"Find in Steam\".", L"Укажи папку с игрой: «Обзор» или «Найти в Steam»."), 0, 20, 206, 480, 44, ID_STATUS, f);
    ShowWindow(w, show);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        if (!IsDialogMessageW(w, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}

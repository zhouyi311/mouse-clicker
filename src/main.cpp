// Minimal Win32 auto-clicker (mouse group + keyboard group) with tray icon.
#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>
#include <timeapi.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

constexpr int ID_BTN_ADMIN = 900;
constexpr int ID_TRAY_SHOW = 901;
constexpr int ID_TRAY_EXIT = 902;
constexpr int ID_BTN_GITHUB = 903;
constexpr const wchar_t* kRepoUrl = L"https://github.com/zhouyi311/mouse-clicker";
constexpr UINT_PTR ID_TIMER_STATUS = 1;
constexpr UINT WM_TRAY = WM_APP + 1;

// Per-group control ids: base + offset.
enum : int { OFF_ENABLE = 1, OFF_HOTKEY = 2, OFF_KEY = 3, OFF_INTERVAL = 4 };
int GroupBase(int g) { return 100 + g * 10; }

constexpr int G_MOUSE = 0;
constexpr int G_KEYBOARD = 1;

struct Group {
    const wchar_t* section;
    std::atomic<bool> enabled{false};
    std::atomic<bool> running{false};
    std::atomic<int> hotkey{0};    // virtual-key code
    std::atomic<int> key{0};       // mouse: action index 0..6, keyboard: virtual-key code
    std::atomic<int> interval{100};
    bool hotkeyOk = false;
    HWND hEnable = nullptr, hHotkey = nullptr, hKey = nullptr, hInterval = nullptr;
};
Group g_groups[2];
std::atomic<bool> g_quit{false};

const wchar_t* kMouseActions[] = {L"Left button", L"Right button", L"Middle button", L"Side button 1", L"Side button 2", L"Wheel up", L"Wheel down"};

HWND g_hwnd = nullptr, g_status = nullptr;
bool g_loading = true;
std::wstring g_iniPath;
NOTIFYICONDATAW g_nid{};
HWND g_capWnd = nullptr;  // control currently capturing a key, if any
std::wstring g_notice;
ULONGLONG g_noticeUntil = 0;

void Notice(const wchar_t* text) {
    g_notice = text;
    g_noticeUntil = GetTickCount64() + 3000;
}

// ---------- input injection ----------
bool IsExtendedKey(int vk) {
    switch (vk) {
    case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
    case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
    case VK_RCONTROL: case VK_RMENU: case VK_DIVIDE: case VK_NUMLOCK: case VK_SNAPSHOT:
        return true;
    }
    return false;
}

void MouseAction(int a) {
    INPUT in[2] = {};
    in[0].type = in[1].type = INPUT_MOUSE;
    UINT n = 2;
    switch (a) {
    case 0: in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;   in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP; break;
    case 1: in[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;  in[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP; break;
    case 2: in[0].mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN; in[1].mi.dwFlags = MOUSEEVENTF_MIDDLEUP; break;
    case 3: case 4:
        in[0].mi.dwFlags = MOUSEEVENTF_XDOWN; in[1].mi.dwFlags = MOUSEEVENTF_XUP;
        in[0].mi.mouseData = in[1].mi.mouseData = (a == 3) ? XBUTTON1 : XBUTTON2;
        break;
    case 5: case 6:
        in[0].mi.dwFlags = MOUSEEVENTF_WHEEL;
        in[0].mi.mouseData = static_cast<DWORD>(a == 5 ? WHEEL_DELTA : -WHEEL_DELTA);
        n = 1;
        break;
    default: return;
    }
    SendInput(n, in, sizeof(INPUT));
}

void KeyAction(int vk) {
    INPUT in[2] = {};
    WORD sc = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    DWORD ext = IsExtendedKey(vk) ? KEYEVENTF_EXTENDEDKEY : 0;
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = static_cast<WORD>(vk);
    in[0].ki.wScan = in[1].ki.wScan = sc;
    in[0].ki.dwFlags = ext;
    in[1].ki.dwFlags = ext | KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

void Worker(int g) {
    using clk = std::chrono::steady_clock;
    Group& grp = g_groups[g];
    auto next = clk::now();
    while (!g_quit) {
        if (!(grp.enabled && grp.running)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            next = clk::now();
            continue;
        }
        if (g == G_MOUSE) MouseAction(grp.key);
        else KeyAction(grp.key);
        next += std::chrono::milliseconds(grp.interval.load());
        auto now = clk::now();
        if (next < now) next = now;  // don't burst to catch up
        std::this_thread::sleep_until(next);
    }
}

// ---------- misc helpers ----------
bool IsElevated() {
    HANDLE token = nullptr;
    TOKEN_ELEVATION elev{};
    DWORD size = 0;
    bool result = false;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &size))
            result = elev.TokenIsElevated != 0;
        CloseHandle(token);
    }
    return result;
}

// Icon embedded from app.rc (resource id 1), loaded at the requested size.
HICON AppIcon(int size) {
    return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
}

std::wstring KeyName(int vk) {
    LONG lp = static_cast<LONG>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)) << 16;
    if (IsExtendedKey(vk)) lp |= 1 << 24;
    wchar_t buf[64];
    if (GetKeyNameTextW(lp, buf, 64) > 0) return buf;
    wchar_t fb[16];
    swprintf_s(fb, L"VK 0x%02X", vk);
    return fb;
}

bool IsModifierVk(int vk) {
    return vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN;
}

// ---------- settings ----------
void LoadSettings() {
    const wchar_t* ini = g_iniPath.c_str();
    for (int g = 0; g < 2; ++g) {
        Group& grp = g_groups[g];
        bool mouse = g == G_MOUSE;
        grp.enabled = GetPrivateProfileIntW(grp.section, L"enabled", mouse ? 1 : 0, ini) != 0;
        grp.hotkey = GetPrivateProfileIntW(grp.section, L"hotkey", mouse ? VK_F6 : VK_F7, ini);
        grp.key = GetPrivateProfileIntW(grp.section, L"key", mouse ? 0 : 'A', ini);
        grp.interval = GetPrivateProfileIntW(grp.section, L"interval", 100, ini);
        if (grp.interval < 1 || grp.interval > 3600000) grp.interval = 100;
        if (mouse && (grp.key < 0 || grp.key > 6)) grp.key = 0;
        if (!mouse && (grp.key < 1 || grp.key > 254)) grp.key = 'A';
        if (grp.hotkey < 1 || grp.hotkey > 254) grp.hotkey = mouse ? VK_F6 : VK_F7;
    }
    // Hotkeys must be distinct and must not equal the keyboard output key.
    if (g_groups[0].hotkey == g_groups[1].hotkey) g_groups[1].hotkey = (g_groups[0].hotkey == VK_F7) ? VK_F8 : VK_F7;
    if (g_groups[G_KEYBOARD].key == g_groups[0].hotkey || g_groups[G_KEYBOARD].key == g_groups[1].hotkey)
        g_groups[G_KEYBOARD].key = 'A';
}

void SaveSettings() {
    for (auto& grp : g_groups) {
        auto put = [&](const wchar_t* k, int v) {
            WritePrivateProfileStringW(grp.section, k, std::to_wstring(v).c_str(), g_iniPath.c_str());
        };
        put(L"enabled", grp.enabled ? 1 : 0);
        put(L"hotkey", grp.hotkey);
        put(L"key", grp.key);
        put(L"interval", grp.interval);
    }
}

// ---------- hotkeys ----------
void RegisterHotkeys() {
    for (int g = 0; g < 2; ++g) {
        Group& grp = g_groups[g];
        UnregisterHotKey(g_hwnd, g + 1);
        grp.hotkeyOk = false;
        if (grp.enabled && !g_capWnd)
            grp.hotkeyOk = RegisterHotKey(g_hwnd, g + 1, MOD_NOREPEAT, grp.hotkey) != 0;
    }
}

void UnregisterHotkeys() {
    for (int g = 0; g < 2; ++g) UnregisterHotKey(g_hwnd, g + 1);
}

// ---------- key capture ----------
void RefreshCaptureTexts() {
    for (int g = 0; g < 2; ++g) {
        Group& grp = g_groups[g];
        if (grp.hHotkey != g_capWnd) SetWindowTextW(grp.hHotkey, KeyName(grp.hotkey).c_str());
        if (g == G_KEYBOARD && grp.hKey != g_capWnd) SetWindowTextW(grp.hKey, KeyName(grp.key).c_str());
    }
}

void EndCapture() {
    g_capWnd = nullptr;
    RefreshCaptureTexts();
    RegisterHotkeys();
}

void BeginCapture(HWND h) {
    if (g_capWnd && g_capWnd != h) EndCapture();
    g_capWnd = h;
    UnregisterHotkeys();  // so the key reaches the control instead of triggering a hotkey
    RefreshCaptureTexts();
    SetWindowTextW(h, L"Press a key... (Esc to cancel)");
    SetFocus(h);
}

void FinishCapture(HWND h, int vk) {
    int id = GetDlgCtrlID(h);
    int g = (id - 100) / 10, off = (id - 100) % 10;
    Group& grp = g_groups[g];
    if (vk != VK_ESCAPE) {
        if (off == OFF_HOTKEY) {
            if (IsModifierVk(vk)) Notice(L"Hotkey cannot be a modifier key (Shift/Ctrl/Alt/Win)");
            else if (vk == g_groups[1 - g].hotkey) Notice(L"Hotkey conflicts with the other group");
            else if (vk == g_groups[G_KEYBOARD].key) Notice(L"Hotkey cannot be the same as the keyboard key");
            else { grp.hotkey = vk; SaveSettings(); }
        } else if (off == OFF_KEY) {
            if (vk == g_groups[0].hotkey || vk == g_groups[1].hotkey) Notice(L"That key is already used as a hotkey");
            else { grp.key = vk; SaveSettings(); }
        }
    }
    EndCapture();
}

LRESULT CALLBACK CaptureProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (g_capWnd == h) {
        switch (m) {
        case WM_GETDLGCODE: return DLGC_WANTALLKEYS;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: FinishCapture(h, static_cast<int>(w)); return 0;
        case WM_KEYUP:
        case WM_SYSKEYUP:
        case WM_CHAR:
        case WM_SYSCHAR: return 0;
        case WM_KILLFOCUS: EndCapture(); break;
        }
    }
    return DefSubclassProc(h, m, w, l);
}

// ---------- UI ----------
void UpdateStatus() {
    std::wstring s;
    if (GetTickCount64() < g_noticeUntil) {
        s = g_notice;
    } else {
        auto st = [](const Group& g) -> const wchar_t* {
            if (!g.enabled) return L"Disabled";
            if (!g.hotkeyOk && !g_capWnd) return L"Hotkey unavailable";
            return g.running ? L"Running" : L"Stopped";
        };
        s = std::wstring(L"Mouse: ") + st(g_groups[0]) + L"    Keyboard: " + st(g_groups[1]);
    }
    wchar_t cur[160];
    GetWindowTextW(g_status, cur, 160);
    if (s != cur) SetWindowTextW(g_status, s.c_str());
}

HWND MakeChild(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id,
               HFONT font, DWORD exStyle = 0) {
    HWND c = CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, g_hwnd,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    return c;
}

void ShowMainWindow() {
    ShowWindow(g_hwnd, SW_SHOW);
    ShowWindow(g_hwnd, SW_RESTORE);
    SetForegroundWindow(g_hwnd);
}

void RelaunchAsAdmin() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    UnregisterHotkeys();  // let the new instance take the hotkeys
    auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(g_hwnd, L"runas", path, nullptr, nullptr, SW_SHOWNORMAL));
    if (r > 32) DestroyWindow(g_hwnd);
    else RegisterHotkeys();  // user cancelled UAC or it failed
}

void OnCommand(WPARAM wp) {
    int id = LOWORD(wp), code = HIWORD(wp);
    if (g_loading) return;
    if (id == ID_BTN_ADMIN) { RelaunchAsAdmin(); return; }
    if (id == ID_BTN_GITHUB) { ShellExecuteW(g_hwnd, L"open", kRepoUrl, nullptr, nullptr, SW_SHOWNORMAL); return; }
    if (id == ID_TRAY_SHOW) { ShowMainWindow(); return; }
    if (id == ID_TRAY_EXIT) { DestroyWindow(g_hwnd); return; }
    if (id < 100 || id >= 120) return;

    int g = (id - 100) / 10, off = (id - 100) % 10;
    Group& grp = g_groups[g];
    switch (off) {
    case OFF_ENABLE:
        if (code == BN_CLICKED) {
            grp.enabled = SendMessageW(grp.hEnable, BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (!grp.enabled) grp.running = false;
            RegisterHotkeys();
            SaveSettings();
        }
        break;
    case OFF_HOTKEY:
        if (code == BN_CLICKED) BeginCapture(grp.hHotkey);
        break;
    case OFF_KEY:
        if (g == G_KEYBOARD) {
            if (code == BN_CLICKED) BeginCapture(grp.hKey);
        } else if (code == CBN_SELCHANGE) {
            grp.key = static_cast<int>(SendMessageW(grp.hKey, CB_GETCURSEL, 0, 0));
            SaveSettings();
        }
        break;
    case OFF_INTERVAL:
        if (code == EN_CHANGE) {
            wchar_t buf[32];
            GetWindowTextW(grp.hInterval, buf, 32);
            int v = _wtoi(buf);
            if (v >= 1 && v <= 3600000) { grp.interval = v; SaveSettings(); }
        }
        break;
    }
}

void CreateGroupUi(int g, int top, HFONT font) {
    Group& grp = g_groups[g];
    int base = GroupBase(g);
    MakeChild(L"BUTTON", g == G_MOUSE ? L"Mouse" : L"Keyboard", BS_GROUPBOX, 10, top, 300, 135, -1, font);
    grp.hEnable = MakeChild(L"BUTTON", L"Enable", BS_AUTOCHECKBOX | WS_TABSTOP, 22, top + 20, 80, 22, base + OFF_ENABLE, font);
    SendMessageW(grp.hEnable, BM_SETCHECK, grp.enabled ? BST_CHECKED : BST_UNCHECKED, 0);

    MakeChild(L"STATIC", L"Hotkey:", SS_LEFT, 22, top + 53, 80, 20, -1, font);
    grp.hHotkey = MakeChild(L"BUTTON", KeyName(grp.hotkey).c_str(), BS_PUSHBUTTON | WS_TABSTOP, 110, top + 48, 190, 26,
                            base + OFF_HOTKEY, font);
    SetWindowSubclass(grp.hHotkey, CaptureProc, 1, 0);

    MakeChild(L"STATIC", g == G_MOUSE ? L"Mouse button:" : L"Keyboard key:", SS_LEFT, 22, top + 85, 85, 20, -1, font);
    if (g == G_MOUSE) {
        grp.hKey = MakeChild(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 110, top + 81, 190, 200, base + OFF_KEY, font);
        for (auto* a : kMouseActions) SendMessageW(grp.hKey, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(a));
        SendMessageW(grp.hKey, CB_SETCURSEL, grp.key, 0);
    } else {
        grp.hKey = MakeChild(L"BUTTON", KeyName(grp.key).c_str(), BS_PUSHBUTTON | WS_TABSTOP, 110, top + 79, 190, 26,
                             base + OFF_KEY, font);
        SetWindowSubclass(grp.hKey, CaptureProc, 2, 0);
    }

    MakeChild(L"STATIC", L"Interval (ms):", SS_LEFT, 22, top + 112, 85, 20, -1, font);
    grp.hInterval = MakeChild(L"EDIT", std::to_wstring(grp.interval.load()).c_str(), ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP,
                              110, top + 108, 190, 22, base + OFF_INTERVAL, font, WS_EX_CLIENTEDGE);
}

void OnCreate(HWND hwnd) {
    g_hwnd = hwnd;
    NONCLIENTMETRICSW ncm{sizeof(ncm)};
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    static HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);

    CreateGroupUi(G_MOUSE, 8, font);
    CreateGroupUi(G_KEYBOARD, 150, font);

    g_status = MakeChild(L"STATIC", L"", SS_LEFT, 12, 296, 298, 20, -1, font);

    bool elevated = IsElevated();
    MakeChild(L"STATIC", elevated ? L"Admin: Yes" : L"Admin: No", SS_LEFT, 12, 327, 120, 20, -1, font);
    HWND btn = MakeChild(L"BUTTON", L"Get Administrator Rights", BS_PUSHBUTTON | WS_TABSTOP, 140, 321, 170, 28, ID_BTN_ADMIN, font);
    if (elevated) EnableWindow(btn, FALSE);

    MakeChild(L"BUTTON", L"GitHub: zhouyi311/mouse-clicker", BS_PUSHBUTTON | WS_TABSTOP, 12, 357, 298, 26, ID_BTN_GITHUB, font);

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = AppIcon(GetSystemMetrics(SM_CXSMICON));
    wcscpy_s(g_nid.szTip, L"Auto Clicker");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    RegisterHotkeys();
    UpdateStatus();
    SetTimer(hwnd, ID_TIMER_STATUS, 150, nullptr);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        OnCreate(hwnd);
        return 0;
    case WM_COMMAND:
        OnCommand(wp);
        return 0;
    case WM_HOTKEY:
        if (wp >= 1 && wp <= 2) {
            Group& grp = g_groups[wp - 1];
            if (grp.enabled) grp.running = !grp.running.load();
        }
        return 0;
    case WM_TIMER:
        UpdateStatus();
        return 0;
    case WM_TRAY:
        if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP) {
            ShowMainWindow();
        } else if (lp == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"Show");
            AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"Exit");
            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
            PostMessageW(hwnd, WM_NULL, 0, 0);
            DestroyMenu(menu);
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_MINIMIZE) { ShowWindow(hwnd, SW_HIDE); return 0; }
        break;
    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);  // keep running in tray; exit from tray menu
        return 0;
    case WM_DESTROY:
        g_quit = true;
        KillTimer(hwnd, ID_TIMER_STATUS);
        UnregisterHotkeys();
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    g_iniPath = exe;
    g_iniPath = g_iniPath.substr(0, g_iniPath.find_last_of(L'\\') + 1) + L"mouse_clicker.ini";
    g_groups[0].section = L"mouse";
    g_groups[1].section = L"keyboard";
    LoadSettings();

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    timeBeginPeriod(1);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.hIcon = AppIcon(GetSystemMetrics(SM_CXICON));
    wc.hIconSm = AppIcon(GetSystemMetrics(SM_CXSMICON));
    wc.lpszClassName = L"MouseClickerWnd";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, 320, 395};
    AdjustWindowRect(&rc, style, FALSE);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Auto Clicker", style, CW_USEDEFAULT, CW_USEDEFAULT,
                                rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 1;
    g_loading = false;

    std::thread workers[2] = {std::thread(Worker, 0), std::thread(Worker, 1)};
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    g_quit = true;
    for (auto& w : workers) w.join();
    timeEndPeriod(1);
    return static_cast<int>(msg.wParam);
}

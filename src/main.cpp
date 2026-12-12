// Minimal Win32 mouse auto-clicker with tray icon.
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

enum : int {
    ID_EDIT_INTERVAL = 101,
    ID_COMBO_HOTKEY,
    ID_COMBO_BUTTON,
    ID_COMBO_MODE,
    ID_BTN_ADMIN,
    ID_STATUS,
    ID_ADMIN_LABEL,
    ID_TIMER_STATUS = 1,
    ID_HOTKEY = 1,
    ID_TRAY_SHOW = 201,
    ID_TRAY_EXIT,
};
constexpr UINT WM_TRAY = WM_APP + 1;

// Shared with the worker thread.
std::atomic<int> g_interval{100};
std::atomic<int> g_hotkeyIdx{0};  // F6 + idx
std::atomic<int> g_button{0};     // 0 left, 1 right, 2 middle
std::atomic<int> g_mode{0};       // 0 toggle, 1 hold
std::atomic<bool> g_toggled{false};
std::atomic<bool> g_quit{false};

HWND g_hwnd, g_editInterval, g_comboHotkey, g_comboButton, g_comboMode, g_status;
bool g_loading = true;
bool g_hotkeyOk = false;
std::wstring g_iniPath;
NOTIFYICONDATAW g_nid{};

int HotkeyVk() { return VK_F6 + g_hotkeyIdx.load(); }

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

void DoClick(int button) {
    DWORD down = MOUSEEVENTF_LEFTDOWN, up = MOUSEEVENTF_LEFTUP;
    if (button == 1) { down = MOUSEEVENTF_RIGHTDOWN; up = MOUSEEVENTF_RIGHTUP; }
    if (button == 2) { down = MOUSEEVENTF_MIDDLEDOWN; up = MOUSEEVENTF_MIDDLEUP; }
    INPUT in[2] = {};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dwFlags = down;
    in[1].type = INPUT_MOUSE;
    in[1].mi.dwFlags = up;
    SendInput(2, in, sizeof(INPUT));
}

bool IsActive() {
    if (g_mode == 1) return (GetAsyncKeyState(HotkeyVk()) & 0x8000) != 0;
    return g_toggled.load();
}

void Worker() {
    using clk = std::chrono::steady_clock;
    auto next = clk::now();
    while (!g_quit) {
        if (!IsActive()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            next = clk::now();
            continue;
        }
        DoClick(g_button);
        next += std::chrono::milliseconds(g_interval.load());
        auto now = clk::now();
        if (next < now) next = now;  // don't burst to catch up
        std::this_thread::sleep_until(next);
    }
}

// ---- settings (ini next to the exe) ----
void LoadSettings() {
    g_interval = GetPrivateProfileIntW(L"clicker", L"interval", 100, g_iniPath.c_str());
    g_hotkeyIdx = GetPrivateProfileIntW(L"clicker", L"hotkey", 0, g_iniPath.c_str());
    g_button = GetPrivateProfileIntW(L"clicker", L"button", 0, g_iniPath.c_str());
    g_mode = GetPrivateProfileIntW(L"clicker", L"mode", 0, g_iniPath.c_str());
    if (g_interval < 1 || g_interval > 3600000) g_interval = 100;
    if (g_hotkeyIdx < 0 || g_hotkeyIdx > 6) g_hotkeyIdx = 0;
    if (g_button < 0 || g_button > 2) g_button = 0;
    if (g_mode < 0 || g_mode > 1) g_mode = 0;
}

void SaveSettings() {
    auto put = [](const wchar_t* key, int v) {
        WritePrivateProfileStringW(L"clicker", key, std::to_wstring(v).c_str(), g_iniPath.c_str());
    };
    put(L"interval", g_interval);
    put(L"hotkey", g_hotkeyIdx);
    put(L"button", g_button);
    put(L"mode", g_mode);
}

// ---- hotkey / ui helpers ----
void RegisterHotkey() {
    UnregisterHotKey(g_hwnd, ID_HOTKEY);
    g_hotkeyOk = RegisterHotKey(g_hwnd, ID_HOTKEY, MOD_NOREPEAT, HotkeyVk()) != 0;
}

void UpdateStatus() {
    std::wstring s;
    if (!g_hotkeyOk) s = L"状态：热键注册失败（被占用？）";
    else s = IsActive() ? L"状态：运行中" : L"状态：已停止";
    wchar_t cur[128];
    GetWindowTextW(g_status, cur, 128);
    if (s != cur) SetWindowTextW(g_status, s.c_str());
}

HWND MakeChild(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id,
               HFONT font, DWORD exStyle = 0) {
    HWND h2 = CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, g_hwnd,
                              reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(h2, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    return h2;
}

void AddItems(HWND combo, std::initializer_list<const wchar_t*> items, int sel) {
    for (auto* it : items) SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(it));
    SendMessageW(combo, CB_SETCURSEL, sel, 0);
}

void ShowMainWindow() {
    ShowWindow(g_hwnd, SW_SHOW);
    ShowWindow(g_hwnd, SW_RESTORE);
    SetForegroundWindow(g_hwnd);
}

void RelaunchAsAdmin() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    UnregisterHotKey(g_hwnd, ID_HOTKEY);  // let the new instance take the hotkey
    auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(g_hwnd, L"runas", path, nullptr, nullptr, SW_SHOWNORMAL));
    if (r > 32) DestroyWindow(g_hwnd);
    else RegisterHotkey();  // user cancelled UAC or it failed
}

void OnCommand(WPARAM wp) {
    int id = LOWORD(wp), code = HIWORD(wp);
    if (g_loading) return;
    switch (id) {
    case ID_EDIT_INTERVAL:
        if (code == EN_CHANGE) {
            wchar_t buf[32];
            GetWindowTextW(g_editInterval, buf, 32);
            int v = _wtoi(buf);
            if (v >= 1 && v <= 3600000) { g_interval = v; SaveSettings(); }
        }
        break;
    case ID_COMBO_HOTKEY:
        if (code == CBN_SELCHANGE) {
            g_hotkeyIdx = static_cast<int>(SendMessageW(g_comboHotkey, CB_GETCURSEL, 0, 0));
            g_toggled = false;
            RegisterHotkey();
            SaveSettings();
        }
        break;
    case ID_COMBO_BUTTON:
        if (code == CBN_SELCHANGE) {
            g_button = static_cast<int>(SendMessageW(g_comboButton, CB_GETCURSEL, 0, 0));
            SaveSettings();
        }
        break;
    case ID_COMBO_MODE:
        if (code == CBN_SELCHANGE) {
            g_mode = static_cast<int>(SendMessageW(g_comboMode, CB_GETCURSEL, 0, 0));
            g_toggled = false;
            SaveSettings();
        }
        break;
    case ID_BTN_ADMIN:
        RelaunchAsAdmin();
        break;
    case ID_TRAY_SHOW:
        ShowMainWindow();
        break;
    case ID_TRAY_EXIT:
        DestroyWindow(g_hwnd);
        break;
    }
}

void OnCreate(HWND hwnd) {
    g_hwnd = hwnd;
    NONCLIENTMETRICSW ncm{sizeof(ncm)};
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    static HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);

    MakeChild(L"STATIC", L"点击间隔 (毫秒)：", SS_LEFT, 15, 18, 120, 20, -1, font);
    g_editInterval = MakeChild(L"EDIT", std::to_wstring(g_interval.load()).c_str(), ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP,
                               145, 15, 160, 24, ID_EDIT_INTERVAL, font, WS_EX_CLIENTEDGE);

    MakeChild(L"STATIC", L"快捷键：", SS_LEFT, 15, 53, 120, 20, -1, font);
    g_comboHotkey = MakeChild(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 145, 50, 160, 200, ID_COMBO_HOTKEY, font);
    AddItems(g_comboHotkey, {L"F6", L"F7", L"F8", L"F9", L"F10", L"F11", L"F12"}, g_hotkeyIdx);

    MakeChild(L"STATIC", L"鼠标按键：", SS_LEFT, 15, 88, 120, 20, -1, font);
    g_comboButton = MakeChild(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 145, 85, 160, 200, ID_COMBO_BUTTON, font);
    AddItems(g_comboButton, {L"左键", L"右键", L"中键"}, g_button);

    MakeChild(L"STATIC", L"控制方式：", SS_LEFT, 15, 123, 120, 20, -1, font);
    g_comboMode = MakeChild(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 145, 120, 160, 200, ID_COMBO_MODE, font);
    AddItems(g_comboMode, {L"切换（按一下开始/停止）", L"按住（按住才点击）"}, g_mode);

    g_status = MakeChild(L"STATIC", L"", SS_LEFT, 15, 160, 290, 20, ID_STATUS, font);

    bool elevated = IsElevated();
    MakeChild(L"STATIC", elevated ? L"权限：管理员" : L"权限：普通用户", SS_LEFT, 15, 193, 120, 20, ID_ADMIN_LABEL, font);
    HWND btn = MakeChild(L"BUTTON", L"以管理员身份重启", BS_PUSHBUTTON | WS_TABSTOP, 145, 187, 160, 28, ID_BTN_ADMIN, font);
    if (elevated) EnableWindow(btn, FALSE);

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(g_nid.szTip, L"鼠标连点器");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    RegisterHotkey();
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
        if (wp == ID_HOTKEY && g_mode == 0) g_toggled = !g_toggled.load();
        return 0;
    case WM_TIMER:
        UpdateStatus();
        return 0;
    case WM_TRAY:
        if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP) {
            ShowMainWindow();
        } else if (lp == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"显示");
            AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"退出");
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
        UnregisterHotKey(hwnd, ID_HOTKEY);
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
    LoadSettings();

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    timeBeginPeriod(1);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"MouseClickerWnd";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, 320, 230};
    AdjustWindowRect(&rc, style, FALSE);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"鼠标连点器", style, CW_USEDEFAULT, CW_USEDEFAULT,
                                rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 1;
    g_loading = false;

    std::thread worker(Worker);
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
    worker.join();
    timeEndPeriod(1);
    return static_cast<int>(msg.wParam);
}

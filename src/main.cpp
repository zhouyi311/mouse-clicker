// Minimal Win32 auto-clicker (mouse group + keyboard group) with tray icon.
#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>
#include <mmsystem.h>
#include <timeapi.h>
#include <winhttp.h>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <chrono>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include "version.h"

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

constexpr int ID_BTN_ADMIN = 900;
constexpr int ID_TRAY_SHOW = 901;
constexpr int ID_TRAY_EXIT = 902;
constexpr int ID_BTN_UPDATE = 903;
constexpr int ID_BTN_ABOUT = 904;
constexpr int ID_CHK_SOUND = 905;
constexpr int ID_BTN_REMOVE = 906;
constexpr int ID_CHK_PORTABLE = 907;
constexpr UINT WM_UPDATE_DONE = WM_APP + 2;
constexpr const wchar_t* kWebsiteUrl = L"https://ez2run.com";
constexpr const wchar_t* kRepoUrl = L"https://github.com/zhouyi311/mouse-clicker";
constexpr const wchar_t* kMutexName = L"Local\\AutoClicker.SingleInstance";
constexpr const wchar_t* kReleasesUrl = L"https://github.com/zhouyi311/mouse-clicker/releases/latest";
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
std::atomic<bool> g_sound{true};

const wchar_t* kMouseActions[] = {L"Left button", L"Right button", L"Middle button", L"Side button 1", L"Side button 2", L"Wheel up", L"Wheel down"};

HWND g_hwnd = nullptr, g_status = nullptr, g_btnUpdate = nullptr, g_chkSound = nullptr, g_chkPortable = nullptr;
bool g_loading = true;
std::wstring g_iniPath;
bool g_noSave = false;     // set by "Remove settings": nothing may be written any more
HANDLE g_mutex = nullptr;  // single-instance guard
enum class UpdUi { Idle, Checking, Latest, None, Failed, Available };
UpdUi g_updUi = UpdUi::Idle;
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

std::wstring VersionW() {
    return std::to_wstring(APP_VER_MAJOR) + L"." + std::to_wstring(APP_VER_MINOR) + L"." + std::to_wstring(APP_VER_PATCH);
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

// ---------- start/stop beeps ----------
// Mouse group: start = "1 2" (rising), stop = "2 1" (falling).
// Keyboard group: one octave higher and three notes, start = "1 2 3", stop = "3 2 1", so it stands out.
// The notes are synthesized into ONE continuous waveform (phase carries over, so no gap and no click)
// and played in a single call. A single audio thread plays the newest request, so mashing never queues up.
std::mutex g_sndMutex;
std::condition_variable g_sndCv;
int g_sndRequest = -1;  // group * 2 + (start ? 1 : 0), or -1 for none

void RequestTone(int group, bool start) {
    if (!g_sound) return;
    {
        std::lock_guard<std::mutex> lk(g_sndMutex);
        g_sndRequest = group * 2 + (start ? 1 : 0);
    }
    g_sndCv.notify_one();
}

// In-memory 16-bit mono WAV: the given notes played back to back.
std::vector<unsigned char> MakeNoteWav(const std::vector<double>& notes) {
    constexpr int kRate = 44100;
    constexpr int kNoteMs = 45;
    constexpr int kFadeMs = 4;
    const int perNote = kRate * kNoteMs / 1000;
    const int total = perNote * static_cast<int>(notes.size());
    const int fade = kRate * kFadeMs / 1000;
    std::vector<short> pcm(total);
    double phase = 0;
    for (int i = 0; i < total; ++i) {
        double f = notes[i / perNote];
        phase += 2.0 * 3.14159265358979323846 * f / kRate;
        double env = 1.0;
        if (i < fade) env = static_cast<double>(i) / fade;
        else if (i >= total - fade) env = static_cast<double>(total - 1 - i) / fade;
        pcm[i] = static_cast<short>(std::sin(phase) * env * 0.35 * 32767);
    }
    std::vector<unsigned char> wav(44 + pcm.size() * 2);
    auto put32 = [&](size_t at, unsigned v) { for (int k = 0; k < 4; ++k) wav[at + k] = static_cast<unsigned char>(v >> (8 * k)); };
    auto put16 = [&](size_t at, unsigned v) { for (int k = 0; k < 2; ++k) wav[at + k] = static_cast<unsigned char>(v >> (8 * k)); };
    memcpy(&wav[0], "RIFF", 4);
    put32(4, static_cast<unsigned>(36 + pcm.size() * 2));
    memcpy(&wav[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1);  // PCM
    put16(22, 1);  // mono
    put32(24, kRate);
    put32(28, kRate * 2);
    put16(32, 2);
    put16(34, 16);
    memcpy(&wav[36], "data", 4);
    put32(40, static_cast<unsigned>(pcm.size() * 2));
    memcpy(&wav[44], pcm.data(), pcm.size() * 2);
    return wav;
}

void SoundWorker() {
    constexpr double kC5 = 523.25, kD5 = 587.33, kE5 = 659.25;
    std::vector<unsigned char> wav[4];  // index = group * 2 + (start ? 1 : 0)
    {
        std::vector<double> up = {kC5, kD5}, down = {kD5, kC5};
        wav[G_MOUSE * 2 + 1] = MakeNoteWav(up);
        wav[G_MOUSE * 2] = MakeNoteWav(down);
        std::vector<double> kup = {kC5 * 2, kD5 * 2, kE5 * 2}, kdown = {kE5 * 2, kD5 * 2, kC5 * 2};
        wav[G_KEYBOARD * 2 + 1] = MakeNoteWav(kup);
        wav[G_KEYBOARD * 2] = MakeNoteWav(kdown);
    }
    std::unique_lock<std::mutex> lk(g_sndMutex);
    while (true) {
        g_sndCv.wait(lk, [] { return g_quit.load() || g_sndRequest >= 0; });
        if (g_quit) return;
        int req = g_sndRequest;
        g_sndRequest = -1;
        lk.unlock();
        PlaySoundW(reinterpret_cast<LPCWSTR>(wav[req].data()), nullptr, SND_MEMORY | SND_SYNC | SND_NODEFAULT);
        lk.lock();
    }
}

// ---------- update check ----------
enum UpdateResult : int { UPD_ERROR = 0, UPD_LATEST, UPD_AVAILABLE, UPD_NONE };

// Parses "v1.2.3" / "1.2.3" (missing parts = 0).
bool ParseVersion(const std::string& s, int v[3]) {
    size_t i = (!s.empty() && (s[0] == 'v' || s[0] == 'V')) ? 1 : 0;
    for (int k = 0; k < 3; ++k) {
        v[k] = 0;
        bool any = false;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            v[k] = v[k] * 10 + (s[i] - '0');
            if (v[k] > 1000000) return false;
            ++i;
            any = true;
        }
        if (k == 0 && !any) return false;
        if (i < s.size() && s[i] == '.') ++i;
        else break;
    }
    return true;
}

// Runs on a worker thread; reports back with WM_UPDATE_DONE (wParam = UpdateResult, lParam = new std::wstring* tag).
void CheckUpdateThread(HWND hwnd) {
    int result = UPD_ERROR;
    std::string body;
    int status = 0;
    if (HINTERNET ses = WinHttpOpen(L"AutoClicker-UpdateCheck", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)) {
        WinHttpSetTimeouts(ses, 5000, 5000, 5000, 8000);
        if (HINTERNET con = WinHttpConnect(ses, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0)) {
            if (HINTERNET req = WinHttpOpenRequest(con, L"GET", L"/repos/zhouyi311/mouse-clicker/releases/latest", nullptr,
                                                   WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)) {
                if (WinHttpSendRequest(req, L"Accept: application/vnd.github+json", static_cast<DWORD>(-1L),
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(req, nullptr)) {
                    DWORD sz = sizeof(status);
                    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
                    DWORD avail = 0;
                    while (body.size() < 262144 && WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
                        std::string chunk(avail, '\0');
                        DWORD got = 0;
                        if (!WinHttpReadData(req, chunk.data(), avail, &got) || got == 0) break;
                        body.append(chunk, 0, got);
                    }
                }
                WinHttpCloseHandle(req);
            }
            WinHttpCloseHandle(con);
        }
        WinHttpCloseHandle(ses);
    }

    auto* tag = new std::wstring;
    if (status == 404) {
        result = UPD_NONE;
    } else if (status == 200) {
        size_t k = body.find("\"tag_name\"");
        size_t q1 = (k == std::string::npos) ? k : body.find('"', body.find(':', k) + 1);
        size_t q2 = (q1 == std::string::npos) ? q1 : body.find('"', q1 + 1);
        if (q2 != std::string::npos) {
            std::string t = body.substr(q1 + 1, q2 - q1 - 1);
            int latest[3], cur[3] = {APP_VER_MAJOR, APP_VER_MINOR, APP_VER_PATCH};
            if (ParseVersion(t, latest)) {
                bool newer = false;
                for (int i = 0; i < 3; ++i) {
                    if (latest[i] != cur[i]) { newer = latest[i] > cur[i]; break; }
                }
                result = newer ? UPD_AVAILABLE : UPD_LATEST;
                tag->assign(t.begin(), t.end());
            }
        }
    }
    if (!PostMessageW(hwnd, WM_UPDATE_DONE, static_cast<WPARAM>(result), reinterpret_cast<LPARAM>(tag))) delete tag;
}

void StartUpdateCheck() {
    g_updUi = UpdUi::Checking;
    EnableWindow(g_btnUpdate, FALSE);
    SetWindowTextW(g_btnUpdate, L"Checking...");
    std::thread(CheckUpdateThread, g_hwnd).detach();
}

// The result is shown on the button itself: "Up to date", "No release yet", "Check failed"
// (click to retry) or "Download X" (click to open the release page).
void OnUpdateDone(WPARAM result, const std::wstring& tag) {
    EnableWindow(g_btnUpdate, TRUE);
    switch (result) {
    case UPD_LATEST:
        g_updUi = UpdUi::Latest;
        SetWindowTextW(g_btnUpdate, L"Up to date");
        break;
    case UPD_AVAILABLE: {
        g_updUi = UpdUi::Available;
        std::wstring v = tag.substr(0, 24);
        if (!v.empty() && (v[0] == L'v' || v[0] == L'V')) v.erase(0, 1);
        SetWindowTextW(g_btnUpdate, (L"Download " + v).c_str());
        break;
    }
    case UPD_NONE:
        g_updUi = UpdUi::None;
        SetWindowTextW(g_btnUpdate, L"No release yet");
        break;
    default:
        g_updUi = UpdUi::Failed;
        SetWindowTextW(g_btnUpdate, L"Check failed");
        break;
    }
}

void OnUpdateClick() {
    if (g_updUi == UpdUi::Checking) return;
    if (g_updUi == UpdUi::Available) {
        ShellExecuteW(g_hwnd, L"open", kReleasesUrl, nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    StartUpdateCheck();
}

// ---------- about ----------
HRESULT CALLBACK AboutCallback(HWND h, UINT msg, WPARAM, LPARAM lp, LONG_PTR) {
    if (msg == TDN_CREATED) {
        static HICON small = AppIcon(GetSystemMetrics(SM_CXSMICON));
        SendMessageW(h, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small));
    } else if (msg == TDN_HYPERLINK_CLICKED) {
        ShellExecuteW(h, L"open", reinterpret_cast<const wchar_t*>(lp), nullptr, nullptr, SW_SHOWNORMAL);
    }
    return S_OK;
}

void ShowAbout() {
    std::wstring title = L"Auto Clicker " + VersionW();
    std::wstring body = std::wstring(L"A tiny auto-clicker for mouse and keyboard.\n\n") + L"<a href=\"" + kWebsiteUrl +
                        L"\">ez2run.com</a>      <a href=\"" + kRepoUrl + L"\">GitHub</a>";
    TASKDIALOGCONFIG c{sizeof(c)};
    c.hwndParent = g_hwnd;
    c.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_ALLOW_DIALOG_CANCELLATION;
    if (IsWindowVisible(g_hwnd)) c.dwFlags |= TDF_POSITION_RELATIVE_TO_WINDOW;
    c.dwCommonButtons = TDCBF_OK_BUTTON;
    c.pszWindowTitle = L"About";
    c.pszMainInstruction = title.c_str();
    c.pszContent = body.c_str();
    c.pfCallback = AboutCallback;
    TaskDialogIndirect(&c, nullptr, nullptr, nullptr);
}

// ---------- settings ----------
// The INI lives next to the exe when one is already there ("portable"), otherwise in
// %APPDATA%\\AutoClicker. The "Keep settings next to the exe" checkbox moves it between the two.
std::wstring ExeDir() {
    wchar_t p[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p, n);
    return s.substr(0, s.find_last_of(L'\\') + 1);
}
std::wstring ExeIniPath() { return ExeDir() + L"mouse_clicker.ini"; }
std::wstring AppDataDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"";
    return std::wstring(buf) + L"\\AutoClicker\\";
}
std::wstring AppDataIniPath() {
    std::wstring d = AppDataDir();
    return d.empty() ? ExeIniPath() : d + L"mouse_clicker.ini";
}
bool FileExists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
bool IsPortable() { return _wcsicmp(g_iniPath.c_str(), ExeIniPath().c_str()) == 0; }
void ChooseIniPath() { g_iniPath = FileExists(ExeIniPath()) ? ExeIniPath() : AppDataIniPath(); }

void LoadSettings() {
    const wchar_t* ini = g_iniPath.c_str();
    g_sound = GetPrivateProfileIntW(L"general", L"sound", 1, ini) != 0;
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
    if (g_noSave) return;
    if (!IsPortable()) CreateDirectoryW(AppDataDir().c_str(), nullptr);
    WritePrivateProfileStringW(L"general", L"sound", g_sound ? L"1" : L"0", g_iniPath.c_str());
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

bool DirWritable(const std::wstring& dir) {
    HANDLE h = CreateFileW((dir + L"mouse_clicker.tmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

void SetPortable(bool want) {
    if (g_noSave || want == IsPortable()) return;
    auto revert = [&](const wchar_t* why) {
        MessageBoxW(g_hwnd, why, L"Auto Clicker", MB_OK | MB_ICONINFORMATION);
        SendMessageW(g_chkPortable, BM_SETCHECK, want ? BST_UNCHECKED : BST_CHECKED, 0);
    };
    if (want && !DirWritable(ExeDir())) {
        revert(L"The folder of the exe is not writable, so the settings stay in %APPDATA%.");
        return;
    }
    std::wstring old = g_iniPath;
    g_iniPath = want ? ExeIniPath() : AppDataIniPath();
    SaveSettings();
    if (!FileExists(g_iniPath)) {  // write failed: stay where we were
        g_iniPath = old;
        revert(L"Could not write the settings file.");
        return;
    }
    DeleteFileW(old.c_str());
    if (want) RemoveDirectoryW(AppDataDir().c_str());  // only succeeds when empty
}

void RemoveSettings() {
    if (MessageBoxW(g_hwnd,
                    L"Delete the saved settings and exit?\n\nThe next start uses the default settings. "
                    L"To uninstall completely, delete the exe afterwards.",
                    L"Auto Clicker", MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) != IDOK)
        return;
    g_noSave = true;
    DeleteFileW(ExeIniPath().c_str());
    DeleteFileW(AppDataIniPath().c_str());
    RemoveDirectoryW(AppDataDir().c_str());
    DestroyWindow(g_hwnd);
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
    UnregisterHotkeys();  // let the new instance take the hotkeys...
    if (g_mutex) { CloseHandle(g_mutex); g_mutex = nullptr; }  // ...and the single-instance slot
    auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(g_hwnd, L"runas", path, nullptr, nullptr, SW_SHOWNORMAL));
    if (r > 32) {
        DestroyWindow(g_hwnd);
    } else {  // user cancelled UAC or it failed: take everything back
        g_mutex = CreateMutexW(nullptr, FALSE, kMutexName);
        RegisterHotkeys();
    }
}

void OnCommand(WPARAM wp) {
    int id = LOWORD(wp), code = HIWORD(wp);
    if (g_loading) return;
    if (id == ID_BTN_ADMIN) { RelaunchAsAdmin(); return; }
    if (id == ID_CHK_SOUND) {
        if (code == BN_CLICKED) {
            g_sound = SendMessageW(g_chkSound, BM_GETCHECK, 0, 0) == BST_CHECKED;
            SaveSettings();
        }
        return;
    }
    if (id == ID_CHK_PORTABLE) {
        if (code == BN_CLICKED) SetPortable(SendMessageW(g_chkPortable, BM_GETCHECK, 0, 0) == BST_CHECKED);
        return;
    }
    if (id == ID_BTN_UPDATE) { OnUpdateClick(); return; }
    if (id == ID_BTN_REMOVE) { RemoveSettings(); return; }
    if (id == ID_BTN_ABOUT) { ShowAbout(); return; }
    if (id == IDOK || id == IDCANCEL) { ShowWindow(g_hwnd, SW_HIDE); return; }  // Enter / Esc: hide to tray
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
    // WS_CLIPSIBLINGS keeps the group box from painting its border over the Enable checkbox,
    // which sits on the title line at the right edge.
    MakeChild(L"BUTTON", g == G_MOUSE ? L"Mouse" : L"Keyboard", BS_GROUPBOX | WS_CLIPSIBLINGS, 10, top, 300, 114, -1, font);
    grp.hEnable = MakeChild(L"BUTTON", L"Enable", BS_AUTOCHECKBOX | WS_TABSTOP, 232, top - 3, 68, 20, base + OFF_ENABLE, font);
    SendMessageW(grp.hEnable, BM_SETCHECK, grp.enabled ? BST_CHECKED : BST_UNCHECKED, 0);

    MakeChild(L"STATIC", L"Hotkey:", SS_LEFT, 22, top + 27, 80, 20, -1, font);
    grp.hHotkey = MakeChild(L"BUTTON", KeyName(grp.hotkey).c_str(), BS_PUSHBUTTON | WS_TABSTOP, 110, top + 22, 190, 26,
                            base + OFF_HOTKEY, font);
    SetWindowSubclass(grp.hHotkey, CaptureProc, 1, 0);

    MakeChild(L"STATIC", g == G_MOUSE ? L"Mouse button:" : L"Keyboard key:", SS_LEFT, 22, top + 59, 85, 20, -1, font);
    if (g == G_MOUSE) {
        grp.hKey = MakeChild(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 110, top + 55, 190, 200, base + OFF_KEY, font);
        for (auto* a : kMouseActions) SendMessageW(grp.hKey, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(a));
        SendMessageW(grp.hKey, CB_SETCURSEL, grp.key, 0);
    } else {
        grp.hKey = MakeChild(L"BUTTON", KeyName(grp.key).c_str(), BS_PUSHBUTTON | WS_TABSTOP, 110, top + 53, 190, 26,
                             base + OFF_KEY, font);
        SetWindowSubclass(grp.hKey, CaptureProc, 2, 0);
    }

    MakeChild(L"STATIC", L"Interval (ms):", SS_LEFT, 22, top + 86, 85, 20, -1, font);
    grp.hInterval = MakeChild(L"EDIT", std::to_wstring(grp.interval.load()).c_str(), ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP,
                              110, top + 82, 190, 22, base + OFF_INTERVAL, font, WS_EX_CLIENTEDGE);
}

void OnCreate(HWND hwnd) {
    g_hwnd = hwnd;
    NONCLIENTMETRICSW ncm{sizeof(ncm)};
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    static HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);

    CreateGroupUi(G_MOUSE, 8, font);
    CreateGroupUi(G_KEYBOARD, 132, font);

    g_status = MakeChild(L"STATIC", L"", SS_LEFT, 12, 257, 298, 20, -1, font);

    g_chkSound = MakeChild(L"BUTTON", L"Sound", BS_AUTOCHECKBOX | WS_TABSTOP, 12, 283, 62, 22, ID_CHK_SOUND, font);
    SendMessageW(g_chkSound, BM_SETCHECK, g_sound ? BST_CHECKED : BST_UNCHECKED, 0);
    g_chkPortable = MakeChild(L"BUTTON", L"Keep settings next to the exe", BS_AUTOCHECKBOX | WS_TABSTOP, 84, 283, 226, 22,
                              ID_CHK_PORTABLE, font);
    SendMessageW(g_chkPortable, BM_SETCHECK, IsPortable() ? BST_CHECKED : BST_UNCHECKED, 0);

    bool elevated = IsElevated();
    MakeChild(L"STATIC", elevated ? L"Admin: Yes" : L"Admin: No", SS_LEFT, 12, 319, 75, 20, -1, font);
    HWND btn = MakeChild(L"BUTTON", L"Get Administrator Rights", BS_PUSHBUTTON | WS_TABSTOP, 90, 313, 220, 28, ID_BTN_ADMIN, font);
    if (elevated) EnableWindow(btn, FALSE);

    g_btnUpdate = MakeChild(L"BUTTON", L"Check Update", BS_PUSHBUTTON | WS_TABSTOP, 12, 353, 143, 26, ID_BTN_UPDATE, font);
    MakeChild(L"BUTTON", L"Remove settings...", BS_PUSHBUTTON | WS_TABSTOP, 167, 353, 143, 26, ID_BTN_REMOVE, font);
    MakeChild(L"BUTTON", L"About", BS_PUSHBUTTON | WS_TABSTOP, 12, 387, 143, 26, ID_BTN_ABOUT, font);
    MakeChild(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 167, 387, 143, 26, IDOK, font);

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
    case DM_GETDEFID:
        return MAKELONG(IDOK, DC_HASDEFID);
    case WM_HOTKEY:
        if (wp >= 1 && wp <= 2) {
            Group& grp = g_groups[wp - 1];
            if (grp.enabled) {
                bool now = !grp.running.load();
                grp.running = now;
                RequestTone(static_cast<int>(wp - 1), now);
            }
        }
        return 0;
    case WM_UPDATE_DONE: {
        std::unique_ptr<std::wstring> tag(reinterpret_cast<std::wstring*>(lp));
        OnUpdateDone(wp, *tag);
        return 0;
    }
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
    // Single instance: a second start just brings the first one forward.
    g_mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    DWORD mutexErr = GetLastError();
    if (mutexErr == ERROR_ALREADY_EXISTS || mutexErr == ERROR_ACCESS_DENIED) {  // denied = owned by an elevated instance
        if (HWND other = FindWindowW(L"MouseClickerWnd", nullptr)) {
            ShowWindow(other, SW_SHOW);
            ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        return 0;
    }

    ChooseIniPath();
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
    RECT rc{0, 0, 320, 425};
    AdjustWindowRect(&rc, style, FALSE);
    std::wstring title = L"Auto Clicker " + VersionW();
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT,
                                rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 1;
    g_loading = false;

    std::thread workers[2] = {std::thread(Worker, 0), std::thread(Worker, 1)};
    std::thread sound(SoundWorker);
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
    g_sndCv.notify_all();
    for (auto& w : workers) w.join();
    sound.join();
    timeEndPeriod(1);
    return static_cast<int>(msg.wParam);
}

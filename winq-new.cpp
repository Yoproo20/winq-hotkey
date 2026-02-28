#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>

#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <tlhelp32.h>
#include <vector>

namespace {

const char* kLogFilePath = "winq.log";
const char* kStateFilePath = "winq-state.txt";

std::ofstream g_logFile;
int g_todayHotkeyCount = 0;
int g_totalHotkeyCount = 0;
std::string g_stateDate;
bool g_hotkeyLatched = false;

bool GetLocalTime(std::tm& outTm, const std::time_t& value) {
#if defined(_MSC_VER)
    return localtime_s(&outTm, &value) == 0;
#else
    const std::tm* p = std::localtime(&value);
    if (!p) {
        return false;
    }
    outTm = *p;
    return true;
#endif
}

std::string NowDateTime() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t nowC = std::chrono::system_clock::to_time_t(now);
    std::tm localTm{};
    if (!GetLocalTime(localTm, nowC)) {
        return "1970-01-01 00:00:00";
    }

    std::ostringstream oss;
    oss << std::put_time(&localTm, "%Y-%m-%d %H:%M:%S");
    return oss.str();
}

std::string TodayDate() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t nowC = std::chrono::system_clock::to_time_t(now);
    std::tm localTm{};
    if (!GetLocalTime(localTm, nowC)) {
        return "1970-01-01";
    }

    std::ostringstream oss;
    oss << std::put_time(&localTm, "%Y-%m-%d");
    return oss.str();
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }

    const int bytesNeeded = WideCharToMultiByte(
        CP_UTF8,
        0,
        wide.c_str(),
        static_cast<int>(wide.size()),
        nullptr,
        0,
        nullptr,
        nullptr
    );
    if (bytesNeeded <= 0) {
        return {};
    }

    std::string out(bytesNeeded, '\0');
    WideCharToMultiByte(
        CP_UTF8,
        0,
        wide.c_str(),
        static_cast<int>(wide.size()),
        &out[0],
        bytesNeeded,
        nullptr,
        nullptr
    );
    return out;
}

void Log(const std::string& message) {
    const std::string line = "[" + NowDateTime() + "] " + message;
    std::cout << line << std::endl;

    if (g_logFile.is_open()) {
        g_logFile << line << '\n';
        g_logFile.flush();
    }
}

void InitLogging() {
    g_logFile.open(kLogFilePath, std::ios::app);
    if (!g_logFile.is_open()) {
        std::cerr << "[" << NowDateTime() << "] ERROR: Cannot open log file: " << kLogFilePath << std::endl;
    }
}

void SaveState() {
    std::ofstream out(kStateFilePath, std::ios::trunc);
    if (!out.is_open()) {
        Log("ERROR: Cannot save state file.");
        return;
    }

    out << "date " << g_stateDate << '\n';
    out << "today_count " << g_todayHotkeyCount << '\n';
    out << "total_count " << g_totalHotkeyCount << '\n';
}

void LoadState() {
    g_stateDate = TodayDate();
    g_todayHotkeyCount = 0;
    g_totalHotkeyCount = 0;

    std::ifstream in(kStateFilePath);
    if (!in.is_open()) {
        Log("State file not found. Starting fresh.");
        SaveState();
        return;
    }

    std::string key;
    while (in >> key) {
        if (key == "date") {
            in >> g_stateDate;
        } else if (key == "today_count") {
            in >> g_todayHotkeyCount;
        } else if (key == "total_count") {
            in >> g_totalHotkeyCount;
        } else {
            std::string ignoreLine;
            std::getline(in, ignoreLine);
        }
    }

    const std::string today = TodayDate();
    if (g_stateDate != today) {
        g_stateDate = today;
        g_todayHotkeyCount = 0;
        SaveState();
        Log("New day detected. Daily hotkey counter reset.");
    }
}

bool IsProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }

    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(token);

    return ok && elevation.TokenIsElevated;
}

std::wstring GetProcessExeName(DWORD pid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return L"";
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);

    std::wstring result;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == pid) {
                result = entry.szExeFile;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return result;
}

std::string GetWindowTitleUtf8(HWND hwnd) {
    wchar_t title[512] = {};
    const int len = GetWindowTextW(hwnd, title, static_cast<int>(sizeof(title) / sizeof(title[0])));
    if (len <= 0) {
        return "(untitled)";
    }
    return WideToUtf8(std::wstring(title, title + len));
}

void SendAltF4() {
    INPUT inputs[4] = {};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_MENU;

    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = VK_F4;

    inputs[2].type = INPUT_KEYBOARD;
    inputs[2].ki.wVk = VK_F4;
    inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;

    inputs[3].type = INPUT_KEYBOARD;
    inputs[3].ki.wVk = VK_MENU;
    inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;

    SendInput(4, inputs, sizeof(INPUT));
}

void TryCloseForegroundWindow() {
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) {
        Log("No foreground window found.");
        return;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    const std::string title = GetWindowTitleUtf8(hwnd);
    const std::string processPath = WideToUtf8(GetProcessExeName(pid));

    Log("Target window: \"" + title + "\" | pid=" + std::to_string(pid) + " | process=" + processPath);

    SetForegroundWindow(hwnd);
    PostMessage(hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
    PostMessage(hwnd, WM_CLOSE, 0, 0);
    SendAltF4();
}

bool ForceTerminateForegroundProcess() {
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) {
        Log("No foreground window found to force-close.");
        return false;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        Log("Skipping force-close for current or invalid process.");
        return false;
    }

    const std::wstring processName = GetProcessExeName(pid);
    const std::string processUtf8 = WideToUtf8(processName);
    const std::vector<std::string> protectedNames = {
        "explorer.exe", "dwm.exe", "csrss.exe", "winlogon.exe", "lsass.exe", "services.exe", "smss.exe", "sihost.exe"
    };

    for (const std::string& name : protectedNames) {
        if (processUtf8.size() >= name.size()) {
            const std::string tail = processUtf8.substr(processUtf8.size() - name.size());
            if (_stricmp(tail.c_str(), name.c_str()) == 0) {
                Log("Refusing to terminate protected process: " + processUtf8);
                return false;
            }
        }
    }

    HANDLE process = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        Log("Force-close failed. OpenProcess error=" + std::to_string(GetLastError()) + ". Try running as Administrator.");
        return false;
    }

    const BOOL ok = TerminateProcess(process, 1);
    const DWORD err = ok ? 0 : GetLastError();
    CloseHandle(process);

    if (!ok) {
        Log("Force-close failed. TerminateProcess error=" + std::to_string(err));
        return false;
    }

    Log("Force-closed process pid=" + std::to_string(pid) + " (" + processUtf8 + ").");
    return true;
}

void RecordHotkeyUse(const std::string& mode) {
    const std::string today = TodayDate();
    if (g_stateDate != today) {
        g_stateDate = today;
        g_todayHotkeyCount = 0;
    }

    ++g_todayHotkeyCount;
    ++g_totalHotkeyCount;
    SaveState();

    Log(mode + " | today_count=" + std::to_string(g_todayHotkeyCount) + " total_count=" + std::to_string(g_totalHotkeyCount));
}

LRESULT CALLBACK KeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode < 0) {
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }

    const auto* key = reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam);
    const bool keyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    const bool keyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
    const bool winPressed = (GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000);
    const bool shiftPressed = (GetAsyncKeyState(VK_SHIFT) & 0x8000);

    if (keyUp && key->vkCode == 'Q') {
        g_hotkeyLatched = false;
    }
    if (keyUp && (key->vkCode == VK_LWIN || key->vkCode == VK_RWIN)) {
        g_hotkeyLatched = false;
    }

    if (keyDown && key->vkCode == 'Q' && winPressed && !g_hotkeyLatched) {
        g_hotkeyLatched = true;

        if (shiftPressed) {
            Log("Win+Shift+Q detected. Force-closing foreground process.");
            const bool ok = ForceTerminateForegroundProcess();
            RecordHotkeyUse(ok ? "forced_close_success" : "forced_close_failed");
        } else {
            Log("Win+Q detected. Sending close requests to foreground window.");
            TryCloseForegroundWindow();
            RecordHotkeyUse("soft_close");
        }
        return 1;
    }

    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

}  // namespace

int main() {
    InitLogging();
    Log("WinQ v2 started.");

    LoadState();
    Log("Loaded counters: today_count=" + std::to_string(g_todayHotkeyCount) +
        " total_count=" + std::to_string(g_totalHotkeyCount));
    Log("Hotkeys: Win+Q = normal close, Win+Shift+Q = force-close process.");
    Log(std::string("Running elevated: ") + (IsProcessElevated() ? "yes" : "no"));

    HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProc, GetModuleHandleW(nullptr), 0);
    if (!hook) {
        Log("Failed to install keyboard hook. error=" + std::to_string(GetLastError()));
        return 1;
    }

    Log("Listening... close the console window to stop.");

    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    UnhookWindowsHookEx(hook);
    Log("WinQ v2 exited.");
    if (g_logFile.is_open()) {
        g_logFile.close();
    }
    return 0;
}

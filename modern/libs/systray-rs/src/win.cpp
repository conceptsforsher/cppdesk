// SPDX-License-Identifier: AGPL-3.0-only
// win.cpp — Win32 implementation of the system tray (libs/systray-rs/src/api/win32/mod.rs).
#include <systray/systray.hpp>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace systray {
namespace {

std::wstring to_wide(const std::string& s) {
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 1), L'\0');
    if (n > 0) {
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    }
    return w;
}

struct WinLoopData {
    HWND hwnd = nullptr;
    HINSTANCE hinstance = nullptr;
    HMENU hmenu = nullptr;
    std::shared_ptr<EventQueue> queue;
};

thread_local WinLoopData* g_win_stash = nullptr;

LRESULT CALLBACK tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_MENUCOMMAND && g_win_stash) {
        const UINT id = GetMenuItemID(g_win_stash->hmenu, static_cast<int>(wparam));
        if (id != static_cast<UINT>(-1)) {
            g_win_stash->queue->push(SystrayEvent{static_cast<uint32_t>(id)});
        }
    } else if (msg == WM_USER + 1 && g_win_stash) {
        if (static_cast<UINT>(lparam) == WM_LBUTTONUP ||
            static_cast<UINT>(lparam) == WM_RBUTTONUP) {
            POINT p{};
            if (GetCursorPos(&p)) {
                SetForegroundWindow(hwnd);
                TrackPopupMenu(g_win_stash->hmenu, 0, p.x, p.y,
                               TPM_BOTTOMALIGN | TPM_LEFTALIGN, hwnd, nullptr);
            }
        }
    } else if (msg == WM_DESTROY) {
        PostQuitMessage(0);
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

NOTIFYICONDATAW make_nid(HWND hwnd) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = 0x1;
    return nid;
}

class WinWindow : public PlatformWindow {
public:
    explicit WinWindow(std::shared_ptr<EventQueue> queue) : queue_(std::move(queue)) {
        std::mutex mu;
        std::condition_variable cv;
        bool ready = false;
        std::string err;

        thread_ = std::thread([this, &mu, &cv, &ready, &err]() {
            const wchar_t* cls = L"cppdesk_systray_window";
            HINSTANCE hinst = GetModuleHandleW(nullptr);
            WNDCLASSW wc{};
            wc.lpfnWndProc = tray_wnd_proc;
            wc.hInstance = hinst;
            wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = cls;
            RegisterClassW(&wc);

            HWND hwnd = CreateWindowExW(0, cls, L"cppdesk_systray", WS_OVERLAPPEDWINDOW,
                                        CW_USEDEFAULT, 0, CW_USEDEFAULT, 0, nullptr, nullptr,
                                        hinst, nullptr);
            if (!hwnd) {
                std::lock_guard<std::mutex> lock(mu);
                err = "Error creating systray window";
                ready = true;
                cv.notify_one();
                return;
            }
            NOTIFYICONDATAW nid = make_nid(hwnd);
            nid.uFlags = NIF_MESSAGE;
            nid.uCallbackMessage = WM_USER + 1;
            if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
                DestroyWindow(hwnd);
                std::lock_guard<std::mutex> lock(mu);
                err = "Error adding tray icon";
                ready = true;
                cv.notify_one();
                return;
            }
            HMENU hmenu = CreatePopupMenu();
            MENUINFO mi{};
            mi.cbSize = sizeof(MENUINFO);
            mi.fMask = MIM_APPLYTOSUBMENUS | MIM_STYLE;
            mi.dwStyle = MNS_NOTIFYBYPOS;
            SetMenuInfo(hmenu, &mi);

            WinLoopData data{hwnd, hinst, hmenu, queue_};
            g_win_stash = &data;
            {
                std::lock_guard<std::mutex> lock(mu);
                hwnd_ = hwnd;
                hmenu_ = hmenu;
                hinst_ = hinst;
                ready = true;
            }
            cv.notify_one();

            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            g_win_stash = nullptr;
            DestroyMenu(hmenu);
        });

        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [&]() { return ready; });
        if (!err.empty()) {
            if (thread_.joinable()) thread_.join();
            throw Error(ErrorKind::OsError, err);
        }
    }

    ~WinWindow() override { shutdown(); }

    void add_menu_entry(uint32_t item_idx, const std::string& item_name) override {
        std::wstring w = to_wide(item_name);
        MENUITEMINFOW item{};
        item.cbSize = sizeof(MENUITEMINFOW);
        item.fMask = MIIM_FTYPE | MIIM_STRING | MIIM_ID | MIIM_STATE;
        item.fType = MFT_STRING;
        item.wID = item_idx;
        item.dwTypeData = w.data();
        item.cch = static_cast<UINT>(w.size());
        InsertMenuItemW(hmenu_, item_idx, TRUE, &item);
    }

    void remove_menu_entry(uint32_t item_idx) override {
        DeleteMenu(hmenu_, item_idx, MF_BYCOMMAND);
    }

    void add_menu_separator(uint32_t item_idx) override {
        MENUITEMINFOW item{};
        item.cbSize = sizeof(MENUITEMINFOW);
        item.fMask = MIIM_FTYPE | MIIM_ID;
        item.fType = MFT_SEPARATOR;
        item.wID = item_idx;
        InsertMenuItemW(hmenu_, item_idx, TRUE, &item);
    }

    void set_icon_from_file(const std::string& file) override {
        std::wstring w = to_wide(file);
        HICON hicon = static_cast<HICON>(
            LoadImageW(nullptr, w.c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTCOLOR));
        if (hicon) {
            NOTIFYICONDATAW nid = make_nid(hwnd_);
            nid.uFlags = NIF_ICON;
            nid.hIcon = hicon;
            Shell_NotifyIconW(NIM_MODIFY, &nid);
        }
    }

    void set_icon_from_resource(const std::string& resource) override {
        std::wstring w = to_wide(resource);
        HICON hicon = LoadIconW(hinst_, w.c_str());
        if (hicon) {
            NOTIFYICONDATAW nid = make_nid(hwnd_);
            nid.uFlags = NIF_ICON;
            nid.hIcon = hicon;
            Shell_NotifyIconW(NIM_MODIFY, &nid);
        }
    }

    void set_icon_from_buffer(const uint8_t* buffer, size_t len, uint32_t width,
                              uint32_t height) override {
        const int offset = LookupIconIdFromDirectoryEx(
            const_cast<PBYTE>(buffer), TRUE, static_cast<int>(width), static_cast<int>(height),
            LR_DEFAULTCOLOR);
        if (offset > 0 && static_cast<size_t>(offset) < len) {
            HICON hicon = CreateIconFromResourceEx(
                const_cast<PBYTE>(buffer + offset), static_cast<DWORD>(len - offset), TRUE,
                0x00030000, static_cast<int>(width), static_cast<int>(height), LR_DEFAULTCOLOR);
            if (hicon) {
                NOTIFYICONDATAW nid = make_nid(hwnd_);
                nid.uFlags = NIF_ICON;
                nid.hIcon = hicon;
                Shell_NotifyIconW(NIM_MODIFY, &nid);
            }
        }
    }

    void set_tooltip(const std::string& tooltip) override {
        std::wstring w = to_wide(tooltip);
        NOTIFYICONDATAW nid = make_nid(hwnd_);
        nid.uFlags = NIF_TIP;
        wcsncpy(nid.szTip, w.c_str(), 127);
        nid.szTip[127] = L'\0';
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    void shutdown() override {
        if (!stopped_.exchange(true)) {
            if (hwnd_) {
                NOTIFYICONDATAW nid = make_nid(hwnd_);
                Shell_NotifyIconW(NIM_DELETE, &nid);
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            }
            if (thread_.joinable()) thread_.join();
        }
    }

    void quit() override {
        if (hwnd_) {
            PostMessageW(hwnd_, WM_DESTROY, 0, 0);
        }
    }

private:
    std::shared_ptr<EventQueue> queue_;
    HWND hwnd_ = nullptr;
    HMENU hmenu_ = nullptr;
    HINSTANCE hinst_ = nullptr;
    std::thread thread_;
    std::atomic<bool> stopped_{false};
};

}  // namespace

std::unique_ptr<PlatformWindow> PlatformWindow::create(std::shared_ptr<EventQueue> queue) {
    return std::make_unique<WinWindow>(std::move(queue));
}

}  // namespace systray
#endif

// SPDX-License-Identifier: AGPL-3.0-only
// platform_windows.cpp — translation of modern libs/base/src/platform/windows.rs
// (PDH CPU usage monitor, RAII handle/query guards, Windows version check).
#include <base/platform.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <winbase.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <stdexcept>
#include <thread>
#endif

namespace base::platform {

#if defined(_WIN32)

namespace {

std::mutex g_cpu_usage_mutex;
std::optional<std::pair<double, std::chrono::steady_clock::time_point>> g_cpu_usage_one_minute;

class RAIIHandle {
public:
    explicit RAIIHandle(HANDLE h) : handle_(h) {}
    ~RAIIHandle() {
        if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(handle_);
        }
    }
    RAIIHandle(const RAIIHandle&) = delete;
    RAIIHandle& operator=(const RAIIHandle&) = delete;
    HANDLE get() const { return handle_; }

private:
    HANDLE handle_ = nullptr;
};

class RAIIPDHQuery {
public:
    explicit RAIIPDHQuery(PDH_HQUERY q) : query_(q) {}
    ~RAIIPDHQuery() {
        if (query_ != nullptr) {
            ::PdhCloseQuery(query_);
        }
    }
    RAIIPDHQuery(const RAIIPDHQuery&) = delete;
    RAIIPDHQuery& operator=(const RAIIPDHQuery&) = delete;
    PDH_HQUERY get() const { return query_; }

private:
    PDH_HQUERY query_ = nullptr;
};

void cpu_monitor_loop() {
    constexpr const char* kCounterPath = "\\Processor(_total)\\% Processor Time";
    constexpr DWORD kSampleIntervalSec = 2;

    PDH_HQUERY query = nullptr;
    PDH_STATUS status = ::PdhOpenQueryA(nullptr, 0, &query);
    if (status != ERROR_SUCCESS) {
        return;
    }
    RAIIPDHQuery query_guard(query);

    PDH_HCOUNTER counter = nullptr;
    status = ::PdhAddEnglishCounterA(query, kCounterPath, 0, &counter);
    if (status != ERROR_SUCCESS) {
        return;
    }
    status = ::PdhCollectQueryData(query);
    if (status != ERROR_SUCCESS) {
        return;
    }

    DWORD counter_type = 0;
    PDH_FMT_COUNTERVALUE counter_value{};
    HANDLE event = ::CreateEventA(nullptr, FALSE, FALSE, nullptr);
    if (event == nullptr) {
        return;
    }
    RAIIHandle event_guard(event);

    status = ::PdhCollectQueryDataEx(query, kSampleIntervalSec, event);
    if (status != ERROR_SUCCESS) {
        return;
    }

    std::deque<double> queue;
    std::deque<bool> recent_valid;
    while (true) {
        if (queue.size() == 31) queue.pop_front();
        if (recent_valid.size() == 31) recent_valid.pop_front();

        size_t valid_count = 0;
        for (bool v : recent_valid) {
            if (v) ++valid_count;
        }
        {
            std::lock_guard<std::mutex> lock(g_cpu_usage_mutex);
            if (!queue.empty() && valid_count > queue.size() / 2) {
                double sum = 0.0;
                for (double v : queue) sum += v;
                const double avg = sum / static_cast<double>(queue.size());
                g_cpu_usage_one_minute =
                    std::make_pair(avg, std::chrono::steady_clock::now());
            } else {
                g_cpu_usage_one_minute.reset();
            }
        }

        if (::WaitForSingleObject(event, INFINITE) != WAIT_OBJECT_0) {
            recent_valid.push_back(false);
            continue;
        }
        counter_type = 0;
        counter_value = PDH_FMT_COUNTERVALUE{};
        if (::PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE, &counter_type,
                                          &counter_value) != ERROR_SUCCESS ||
            counter_value.CStatus != ERROR_SUCCESS) {
            recent_valid.push_back(false);
            continue;
        }
        queue.push_back(counter_value.doubleValue);
        recent_valid.push_back(true);
    }
}

}  // namespace

void start_cpu_performance_monitor() {
    static std::once_flag once;
    std::call_once(once, []() {
        std::thread(cpu_monitor_loop).detach();
    });
}

std::optional<double> cpu_usage_one_minute() {
    std::lock_guard<std::mutex> lock(g_cpu_usage_mutex);
    if (!g_cpu_usage_one_minute.has_value()) return std::nullopt;
    const auto elapsed = std::chrono::steady_clock::now() - g_cpu_usage_one_minute->second;
    if (std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() < 30) {
        return g_cpu_usage_one_minute->first;
    }
    return std::nullopt;
}

void sync_cpu_usage(std::optional<double> cpu_usage) {
    std::lock_guard<std::mutex> lock(g_cpu_usage_mutex);
    if (cpu_usage.has_value()) {
        g_cpu_usage_one_minute = std::make_pair(*cpu_usage, std::chrono::steady_clock::now());
    } else {
        g_cpu_usage_one_minute.reset();
    }
}

bool is_windows_version_or_greater(uint32_t os_major, uint32_t os_minor, uint32_t build_number,
                                   uint32_t service_pack_major, uint32_t service_pack_minor) {
    OSVERSIONINFOEXW osvi{};
    osvi.dwOSVersionInfoSize = sizeof(OSVERSIONINFOEXW);
    osvi.dwMajorVersion = static_cast<DWORD>(os_major);
    osvi.dwMinorVersion = static_cast<DWORD>(os_minor);
    osvi.dwBuildNumber = static_cast<DWORD>(build_number);
    osvi.wServicePackMajor = static_cast<WORD>(service_pack_major);
    osvi.wServicePackMinor = static_cast<WORD>(service_pack_minor);

    DWORDLONG condition_mask = 0;
    const BYTE op = VER_GREATER_EQUAL;
    condition_mask = ::VerSetConditionMask(condition_mask, VER_MAJORVERSION, op);
    condition_mask = ::VerSetConditionMask(condition_mask, VER_MINORVERSION, op);
    condition_mask = ::VerSetConditionMask(condition_mask, VER_BUILDNUMBER, op);
    condition_mask = ::VerSetConditionMask(condition_mask, VER_SERVICEPACKMAJOR, op);
    condition_mask = ::VerSetConditionMask(condition_mask, VER_SERVICEPACKMINOR, op);

    const BOOL result = ::VerifyVersionInfoW(
        &osvi,
        VER_MAJORVERSION | VER_MINORVERSION | VER_BUILDNUMBER | VER_SERVICEPACKMAJOR |
            VER_SERVICEPACKMINOR,
        condition_mask);
    return result == TRUE;
}

#else  // !_WIN32

void start_cpu_performance_monitor() {}
std::optional<double> cpu_usage_one_minute() { return std::nullopt; }
void sync_cpu_usage(std::optional<double> cpu_usage) { (void)cpu_usage; }
bool is_windows_version_or_greater(uint32_t os_major, uint32_t os_minor, uint32_t build_number,
                                   uint32_t service_pack_major, uint32_t service_pack_minor) {
    (void)os_major;
    (void)os_minor;
    (void)build_number;
    (void)service_pack_major;
    (void)service_pack_minor;
    return false;
}

#endif  // _WIN32

}  // namespace base::platform

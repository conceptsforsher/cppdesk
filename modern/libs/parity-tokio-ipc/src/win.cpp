// SPDX-License-Identifier: AGPL-3.0-only
// win.cpp — port of libs/parity-tokio-ipc/src/win.rs (Windows Named Pipes IPC).
#include <parity_tokio_ipc/parity_tokio_ipc.hpp>

#if defined(_WIN32)
#include <windows.h>
#include <accctrl.h>
#include <aclapi.h>

#include <random>
#include <stdexcept>
#include <system_error>

namespace parity_tokio_ipc {
namespace {

constexpr DWORD kPipeAvailabilityTimeoutMs = 5000;
constexpr DWORD kPipeBufferSize = 65536;

std::wstring to_wide(const std::string& s) {
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 1), L'\0');
    if (n > 0) {
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    }
    return w;
}

[[noreturn]] void throw_win32(const char* what) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), what);
}

struct OwnedSecurityAttributes {
    PSID sid = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa{};

    explicit OwnedSecurityAttributes(DWORD permissions) {
        SID_IDENTIFIER_AUTHORITY world_auth = SECURITY_WORLD_SID_AUTHORITY;
        if (!AllocateAndInitializeSid(&world_auth, 1, SECURITY_WORLD_RID, 0, 0, 0, 0, 0, 0, 0,
                                      &sid)) {
            throw_win32("AllocateAndInitializeSid");
        }
        EXPLICIT_ACCESSW ea{};
        ea.grfAccessPermissions = permissions;
        ea.grfAccessMode = SET_ACCESS;
        ea.grfInheritance = NO_INHERITANCE;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = static_cast<LPWSTR>(sid);
        if (SetEntriesInAclW(1, &ea, nullptr, &acl) != ERROR_SUCCESS) {
            FreeSid(sid);
            sid = nullptr;
            throw_win32("SetEntriesInAclW");
        }
        sd = LocalAlloc(LPTR, SECURITY_DESCRIPTOR_MIN_LENGTH);
        if (!sd || !InitializeSecurityDescriptor(sd, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(sd, TRUE, acl, FALSE)) {
            if (sd) LocalFree(sd);
            LocalFree(acl);
            FreeSid(sid);
            throw_win32("InitializeSecurityDescriptor");
        }
        sa.nLength = sizeof(SECURITY_ATTRIBUTES);
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
    }

    ~OwnedSecurityAttributes() {
        if (sd) LocalFree(sd);
        if (acl) LocalFree(acl);
        if (sid) FreeSid(sid);
    }
};

HANDLE create_named_pipe(const std::string& path, bool first,
                         const SecurityAttributes& attrs) {
    std::wstring wpath = to_wide(path);
    DWORD open_mode = PIPE_ACCESS_DUPLEX;
    if (first) {
        open_mode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
    }
    std::unique_ptr<OwnedSecurityAttributes> osa;
    LPSECURITY_ATTRIBUTES psa = nullptr;
    if (attrs.mode().has_value()) {
        osa = std::make_unique<OwnedSecurityAttributes>(GENERIC_READ | GENERIC_WRITE);
        psa = &osa->sa;
    }
    HANDLE h = CreateNamedPipeW(wpath.c_str(), open_mode,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                PIPE_UNLIMITED_INSTANCES, kPipeBufferSize, kPipeBufferSize, 0,
                                psa);
    if (h == INVALID_HANDLE_VALUE) {
        throw_win32("CreateNamedPipeW");
    }
    return h;
}

}  // namespace

SecurityAttributes SecurityAttributes::empty() { return SecurityAttributes{}; }

SecurityAttributes SecurityAttributes::allow_everyone_connect() const {
    SecurityAttributes a;
    a.mode_ = 0777;
    return a;
}

SecurityAttributes SecurityAttributes::set_mode(uint16_t mode) const {
    SecurityAttributes a;
    a.mode_ = mode;
    return a;
}

SecurityAttributes SecurityAttributes::allow_everyone_create() {
    SecurityAttributes a;
    a.mode_ = 0777;
    return a;
}

void SecurityAttributes::apply_permissions(const std::string& /*path*/) const {}

Connection::Connection(int fd) : fd_(fd) {}

Connection::~Connection() {
    if (fd_ != -1) {
        CloseHandle(reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd_)));
        fd_ = -1;
    }
}

Connection::Connection(Connection&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }

Connection& Connection::operator=(Connection&& other) noexcept {
    if (this != &other) {
        if (fd_ != -1) CloseHandle(reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd_)));
        fd_ = other.fd_;
        other.fd_ = -1;
    }
    return *this;
}

size_t Connection::read(uint8_t* buf, size_t len) {
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd_));
    DWORD got = 0;
    if (!ReadFile(h, buf, static_cast<DWORD>(len), &got, nullptr)) {
        const DWORD err = GetLastError();
        if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED) {
            return 0;
        }
        throw_win32("ReadFile");
    }
    return static_cast<size_t>(got);
}

void Connection::write_all(const uint8_t* buf, size_t len) {
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd_));
    size_t off = 0;
    while (off < len) {
        DWORD written = 0;
        if (!WriteFile(h, buf + off, static_cast<DWORD>(len - off), &written, nullptr)) {
            throw_win32("WriteFile");
        }
        off += static_cast<size_t>(written);
    }
}

void Connection::shutdown() {
    if (fd_ != -1) {
        FlushFileBuffers(reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd_)));
    }
}

bool Connection::wait_readable(int timeout_ms) const {
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd_));
    const DWORD start = GetTickCount();
    while (true) {
        DWORD avail = 0;
        if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) {
            return true;  // broken pipe -> read() will return 0
        }
        if (avail > 0) {
            return true;
        }
        if (timeout_ms == 0) {
            return false;
        }
        if (timeout_ms > 0 && static_cast<int>(GetTickCount() - start) >= timeout_ms) {
            return false;
        }
        Sleep(5);
    }
}

Incoming::Incoming(Incoming&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }

Incoming& Incoming::operator=(Incoming&& other) noexcept {
    if (this != &other) {
        if (fd_ != -1) CloseHandle(reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd_)));
        fd_ = other.fd_;
        other.fd_ = -1;
    }
    return *this;
}

Incoming::~Incoming() {
    if (fd_ != -1) {
        CloseHandle(reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd_)));
        fd_ = -1;
    }
}

Connection Incoming::next() {
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd_));
    if (!ConnectNamedPipe(h, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
        throw_win32("ConnectNamedPipe");
    }
    const int accepted = fd_;
    fd_ = -1;
    return Connection(accepted);
}

Endpoint::Endpoint(std::string path) : path_(std::move(path)) {}

void Endpoint::set_security_attributes(SecurityAttributes security_attributes) {
    security_attributes_ = security_attributes;
}

int Endpoint::inner() const {
    HANDLE h = create_named_pipe(path_, true, security_attributes_);
    return static_cast<int>(reinterpret_cast<intptr_t>(h));
}

Incoming Endpoint::incoming() { return Incoming(inner()); }

Connection Endpoint::connect(const std::string& path, uint64_t timeout_ms) {
    std::wstring wpath = to_wide(path);
    const DWORD wait_ms =
        timeout_ms > 0 ? static_cast<DWORD>(timeout_ms) : kPipeAvailabilityTimeoutMs;
    if (!WaitNamedPipeW(wpath.c_str(), wait_ms)) {
        throw_win32("WaitNamedPipeW");
    }
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        throw_win32("CreateFileW");
    }
    return Connection(static_cast<int>(reinterpret_cast<intptr_t>(h)));
}

std::string dummy_endpoint() {
    std::random_device rd;
    return "\\\\.\\pipe\\my-pipe-" + std::to_string(rd());
}

}  // namespace parity_tokio_ipc
#endif

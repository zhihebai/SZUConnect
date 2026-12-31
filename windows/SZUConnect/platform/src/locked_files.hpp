#pragma once

#include <windows.h>
#include <aclapi.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace szu::win::locked_files {
namespace fs = std::filesystem;

struct SecurityDescriptor {
    PSECURITY_DESCRIPTOR value = nullptr;
    ~SecurityDescriptor() { if (value) LocalFree(value); }
};
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE handle) : value(handle) {}
    ~Handle() { close(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& other) noexcept { close(); value = std::exchange(other.value, INVALID_HANDLE_VALUE); return *this; }
    void close() { if (value != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(value, INVALID_HANDLE_VALUE)); }
    explicit operator bool() const { return value != INVALID_HANDLE_VALUE; }
};
struct Identity {
    DWORD volume = 0, high = 0, low = 0;
    bool operator==(const Identity&) const = default;
};
inline bool equal_path(const fs::path& a, const fs::path& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}
inline bool valid_utf16(std::wstring_view text) {
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto value = static_cast<unsigned>(text[i]);
        if (value >= 0xdc00 && value <= 0xdfff) return false;
        if (value >= 0xd800 && value <= 0xdbff) {
            if (++i == text.size() || text[i] < 0xdc00 || text[i] > 0xdfff) return false;
        }
    }
    return true;
}
inline std::optional<fs::path> local_path(const std::wstring& input, bool allow_root = false) {
    if (input.size() < 3 || input.size() > 32760 || !valid_utf16(input) || input.find(L'\0') != std::wstring::npos ||
        !((input[0] >= L'A' && input[0] <= L'Z') || (input[0] >= L'a' && input[0] <= L'z')) ||
        input[1] != L':' || (input[2] != L'\\' && input[2] != L'/') || input.find(L':', 2) != std::wstring::npos) return {};
    std::wstring normal = input;
    std::replace(normal.begin(), normal.end(), L'/', L'\\');
    const fs::path path(normal);
    if (!path.is_absolute() || (!allow_root && path.filename().empty())) return {};
    for (const auto& component : path.relative_path()) {
        const auto part = component.native();
        if (part.empty() || part == L"." || part == L".." || part.back() == L'.' || part.back() == L' ') return {};
        if (std::any_of(part.begin(), part.end(), [](wchar_t c) { return c < 32 || c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|'; })) return {};
        auto device = part.substr(0, part.find(L'.'));
        while (!device.empty() && device.back() == L' ') device.pop_back();
        for (auto& c : device) if (c >= L'a' && c <= L'z') c -= L'a' - L'A';
        if (device == L"CON" || device == L"PRN" || device == L"AUX" || device == L"NUL" ||
            device == L"CONIN$" || device == L"CONOUT$" || device == L"CLOCK$" ||
            (device.size() == 4 && (device.starts_with(L"COM") || device.starts_with(L"LPT")) &&
                ((device[3] >= L'0' && device[3] <= L'9') || device[3] == L'\u00b9' || device[3] == L'\u00b2' || device[3] == L'\u00b3'))) return {};
    }
    const auto drive = path.root_path().native();
    const auto type = GetDriveTypeW(drive.c_str());
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) return {};
    return path;
}
inline std::optional<fs::path> final_path(HANDLE file) {
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const auto size = GetFinalPathNameByHandleW(file, buffer.data(), static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (!size || size > 32760) return {};
        if (size >= buffer.size()) { buffer.resize(size + 1); continue; }
        std::wstring path(buffer.data(), size);
        if (!path.starts_with(L"\\\\?\\") || path.starts_with(L"\\\\?\\UNC\\")) return {};
        return local_path(path.substr(4), true);
    }
}
class Pins {
    std::vector<Handle> handles_;
public:
    bool pin(const fs::path& directory) {
        fs::path path;
        for (const auto& component : directory) {
            path /= component;
            if (!path.is_absolute()) continue;
            Handle handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
            BY_HANDLE_FILE_INFORMATION info{};
            const auto resolved = handle ? final_path(handle.value) : std::nullopt;
            // Admit canonical long names only. Expanding a selected alias here
            // must not accidentally hide an ancestor's reparse-point mapping.
            if (!handle || !GetFileInformationByHandle(handle.value, &info) ||
                !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                !resolved || !equal_path(path, *resolved)) return false;
            handles_.push_back(std::move(handle));
        }
        return true;
    }
};
inline bool ordinary(HANDLE file, const fs::path& path, Identity* id = nullptr, bool writable = true) {
    BY_HANDLE_FILE_INFORMATION info{};
    const auto resolved = final_path(file);
    constexpr DWORD rejected = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE |
        FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_SPARSE_FILE | FILE_ATTRIBUTE_OFFLINE;
    if (!GetFileInformationByHandle(file, &info) || (info.dwFileAttributes & rejected) || info.nNumberOfLinks != 1 ||
        (writable && (info.dwFileAttributes & FILE_ATTRIBUTE_READONLY)) || !resolved || !equal_path(path, *resolved)) return false;
    if (id) *id = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow};
    return true;
}
inline Handle open_file(const fs::path& path, bool deleting = false, bool replacing = false) {
    return Handle(CreateFileW(path.c_str(), GENERIC_READ | READ_CONTROL | (deleting ? DELETE : 0), FILE_SHARE_READ | (replacing ? FILE_SHARE_DELETE : 0),
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
}
inline bool read_all(HANDLE file, std::string& out, std::size_t limit) {
    LARGE_INTEGER size{}, zero{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || static_cast<unsigned long long>(size.QuadPart) > limit ||
        !SetFilePointerEx(file, zero, nullptr, FILE_BEGIN)) return false;
    out.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD count = 0;
    return (out.empty() || ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &count, nullptr)) && count == out.size();
}
inline bool write_all(HANDLE file, std::string_view data) {
    DWORD count = 0;
    return (data.empty() || WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &count, nullptr)) &&
        count == data.size() && FlushFileBuffers(file);
}
inline fs::path backup_temporary_path(const fs::path& target) {
    static std::atomic<unsigned long long> counter{GetTickCount64()};
    return fs::path(target.native() + L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(counter.fetch_add(1, std::memory_order_relaxed)));
}
inline bool rename_from_handle(HANDLE source, const fs::path& target, bool replace) {
    const auto name = target.native();
    const auto bytes = name.size() * sizeof(wchar_t);
    std::vector<BYTE> buffer(sizeof(FILE_RENAME_INFO) + bytes);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
    // Keep the target deny-write handle open throughout the atomic replacement.
    info->Flags = FILE_RENAME_FLAG_POSIX_SEMANTICS | (replace ? FILE_RENAME_FLAG_REPLACE_IF_EXISTS : 0);
    info->RootDirectory = nullptr;
    info->FileNameLength = static_cast<DWORD>(bytes);
    std::memcpy(info->FileName, name.data(), bytes);
    return SetFileInformationByHandle(source, FileRenameInfoEx, info, static_cast<DWORD>(buffer.size())) != FALSE;
}
inline bool remove_handle(HANDLE file) {
    FILE_DISPOSITION_INFO info{TRUE};
    return SetFileInformationByHandle(file, FileDispositionInfo, &info, sizeof info) != FALSE;
}
struct PendingRemoval {
    HANDLE file;
    bool committed = false;
    ~PendingRemoval() { if (!committed) remove_handle(file); }
};

// Create a new file with the original owner's permissions. It is the caller's
// responsibility to retain it as a backup or atomically publish it.
inline Handle create_like(HANDLE original, const fs::path& temp, DWORD sharing) {
    constexpr auto security = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    SecurityDescriptor descriptor;
    PSID owner = nullptr, group = nullptr;
    PACL dacl = nullptr;
    if (GetSecurityInfo(original, SE_FILE_OBJECT, security, &owner, &group, &dacl, nullptr, &descriptor.value) != ERROR_SUCCESS) return {};
    SECURITY_ATTRIBUTES attributes{sizeof attributes, descriptor.value, FALSE};
    Handle file(CreateFileW(temp.c_str(), GENERIC_WRITE | GENERIC_READ | DELETE | READ_CONTROL | WRITE_DAC | WRITE_OWNER, sharing, &attributes,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return {};
    PendingRemoval cleanup{file.value};
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    BY_HANDLE_FILE_INFORMATION old_info{};
    bool metadata = GetSecurityDescriptorControl(descriptor.value, &control, &revision) &&
        SetSecurityInfo(file.value, SE_FILE_OBJECT,
            security | (control & SE_DACL_PROTECTED ? PROTECTED_DACL_SECURITY_INFORMATION : UNPROTECTED_DACL_SECURITY_INFORMATION),
            owner, group, dacl, nullptr) == ERROR_SUCCESS && GetFileInformationByHandle(original, &old_info);
    if (metadata) {
        SecurityDescriptor copied;
        PSID copied_owner = nullptr, copied_group = nullptr;
        PACL copied_dacl = nullptr;
        SECURITY_DESCRIPTOR_CONTROL copied_control{};
        metadata = GetSecurityInfo(file.value, SE_FILE_OBJECT, security, &copied_owner, &copied_group, &copied_dacl, nullptr, &copied.value) == ERROR_SUCCESS &&
            GetSecurityDescriptorControl(copied.value, &copied_control, &revision) && owner && copied_owner && group && copied_group &&
            EqualSid(owner, copied_owner) && EqualSid(group, copied_group) &&
            static_cast<bool>(control & SE_DACL_PROTECTED) == static_cast<bool>(copied_control & SE_DACL_PROTECTED) &&
            ((!dacl && !copied_dacl) || (dacl && copied_dacl && dacl->AclSize == copied_dacl->AclSize &&
                std::memcmp(dacl, copied_dacl, dacl->AclSize) == 0));
    }
    if (metadata) {
        const auto attrs = old_info.dwFileAttributes &
            (FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED);
        FILE_BASIC_INFO basic{};
        basic.FileAttributes = attrs ? attrs : FILE_ATTRIBUTE_NORMAL;
        metadata = SetFileInformationByHandle(file.value, FileBasicInfo, &basic, sizeof basic) != FALSE;
    }
    if (!metadata) return {};
    cleanup.committed = true;
    return file;
}

}  // namespace szu::win::locked_files

#pragma once

#include <windows.h>
#include <cstring>
#include <string>
#include <string_view>
#include "../resources/resource.h"

namespace szu::app::tray_snapshot {

struct Key {
    HKEY handle{};
    Key() = default;
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    ~Key() { if (handle) RegCloseKey(handle); }
};

inline bool matches(HKEY key, const wchar_t* path) {
    DWORD uid{}, bytes = sizeof(uid);
    if (RegGetValueW(key, nullptr, L"UID", RRF_RT_REG_DWORD, nullptr, &uid, &bytes) != ERROR_SUCCESS || uid != 1)
        return false;
    wchar_t saved[1024]{};
    bytes = sizeof(saved);
    return RegGetValueW(key, nullptr, L"ExecutablePath", RRF_RT_REG_SZ, nullptr, saved, &bytes) == ERROR_SUCCESS &&
           CompareStringOrdinal(saved, -1, path, -1, TRUE) == CSTR_EQUAL;
}

inline std::wstring find(HKEY list, const wchar_t* path) {
    std::wstring match;
    for (DWORD i = 0; i < 4096; ++i) {
        wchar_t name[64]{};
        DWORD length = ARRAYSIZE(name);
        const auto rc = RegEnumKeyExW(list, i, name, &length, nullptr, nullptr, nullptr, nullptr);
        if (rc == ERROR_NO_MORE_ITEMS) return match;
        if (rc != ERROR_SUCCESS) return {};
        if (!length || std::wstring_view(name).find_first_not_of(L"0123456789") != std::wstring_view::npos) continue;
        Key item;
        if (RegOpenKeyExW(list, name, 0, KEY_QUERY_VALUE, &item.handle) != ERROR_SUCCESS ||
            !matches(item.handle, path)) continue;
        if (!match.empty()) return {};
        match = name;
    }
    return {};
}

inline bool png(const BYTE* data, DWORD bytes) {
    constexpr BYTE signature[]{137, 80, 78, 71, 13, 10, 26, 10};
    return data && bytes >= 24 && std::memcmp(data, signature, sizeof(signature)) == 0;
}

// Settings can keep the first tray image across upgrades. Use the static app
// icon there, independent of the animated connection state in Explorer.
inline bool refresh(HKEY list, const wchar_t* name, const wchar_t* path, HMODULE module) {
    Key item;
    if (RegOpenKeyExW(list, name, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &item.handle) != ERROR_SUCCESS ||
        !matches(item.handle, path)) return false;
    BYTE previous[16384]{};
    DWORD bytes = sizeof(previous);
    if (RegGetValueW(item.handle, nullptr, L"IconSnapshot", RRF_RT_REG_BINARY, nullptr, previous, &bytes)
        != ERROR_SUCCESS || !png(previous, bytes)) return false;

    const auto group = FindResourceW(module, MAKEINTRESOURCEW(IDI_APP), RT_GROUP_ICON);
    const auto dir = group ? static_cast<BYTE*>(LockResource(LoadResource(module, group))) : nullptr;
    if (!dir) return false;
    const auto id = LookupIconIdFromDirectoryEx(dir, TRUE, 32, 32, LR_DEFAULTCOLOR);
    const auto icon = id ? FindResourceW(module, MAKEINTRESOURCEW(id), RT_ICON) : nullptr;
    if (!icon) return false;
    const auto size = SizeofResource(module, icon);
    const auto data = static_cast<const BYTE*>(LockResource(LoadResource(module, icon)));
    if (!png(data, size) || size > sizeof(previous) || (bytes == size && !std::memcmp(previous, data, size))) return false;
    return RegSetValueExW(item.handle, L"IconSnapshot", 0, REG_BINARY, data, size) == ERROR_SUCCESS;
}

} // namespace szu::app::tray_snapshot

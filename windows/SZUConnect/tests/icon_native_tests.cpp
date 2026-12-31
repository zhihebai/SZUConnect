#include <windows.h>
#include <commctrl.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../app/tray_snapshot.hpp"

namespace {
namespace cache = szu::app::tray_snapshot;

bool migration(HKEY root, HMODULE module) {
    constexpr wchar_t path[] = L"C:\\Test\\SZUConnect.exe";
    const auto add = [&](const wchar_t* name, DWORD uid, cache::Key& child) {
        return RegCreateKeyExW(root, name, 0, nullptr, REG_OPTION_VOLATILE, KEY_READ | KEY_WRITE,
                               nullptr, &child.handle, nullptr) == ERROR_SUCCESS &&
               RegSetValueExW(child.handle, L"UID", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&uid),
                              sizeof(uid)) == ERROR_SUCCESS &&
               RegSetValueExW(child.handle, L"ExecutablePath", 0, REG_SZ, reinterpret_cast<const BYTE*>(path),
                              sizeof(path)) == ERROR_SUCCESS;
    };
    cache::Key item, other, duplicate;
    if (!cache::find(root, path).empty() || !add(L"21", 1, item) || !add(L"22", 2, other) ||
        cache::find(root, path) != L"21") return false;
    const auto refresh = [&] { return cache::refresh(root, L"21", path, module); };
    if (refresh()) return false;
    const DWORD pinned = 1;
    const auto stale = FindResourceW(module, MAKEINTRESOURCEW(IDR_ABOUT_ICON), RT_RCDATA);
    const auto data = stale ? static_cast<const BYTE*>(LockResource(LoadResource(module, stale))) : nullptr;
    if (!data || RegSetValueExW(item.handle, L"IsPromoted", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&pinned),
                               sizeof(pinned)) != ERROR_SUCCESS ||
        RegSetValueExW(item.handle, L"IconSnapshot", 0, REG_BINARY, data, 24) != ERROR_SUCCESS ||
        cache::refresh(root, L"21", L"other.exe", module) || !refresh() || refresh()) return false;
    BYTE image[16384]{};
    DWORD bytes = sizeof(image), value{}, length = sizeof(value);
    if (RegGetValueW(item.handle, nullptr, L"IconSnapshot", RRF_RT_REG_BINARY, nullptr, image, &bytes) != ERROR_SUCCESS ||
        !cache::png(image, bytes) || bytes <= 24 || image[19] != 32 || image[23] != 32 ||
        RegGetValueW(item.handle, nullptr, L"IsPromoted", RRF_RT_REG_DWORD, nullptr, &value, &length) != ERROR_SUCCESS ||
        value != pinned) return false;
    if (RegSetValueExW(item.handle, L"IconSnapshot", 0, REG_BINARY, data, 4) != ERROR_SUCCESS || refresh()) return false;
    return add(L"23", 1, duplicate) && cache::find(root, path).empty();
}

bool test_snapshot(HMODULE module) {
    const auto path = L"Software\\SZUConnectIconTest-" + std::to_wstring(GetCurrentProcessId()) +
                      L"-" + std::to_wstring(GetTickCount64());
    cache::Key root;
    DWORD disposition{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, REG_OPTION_VOLATILE,
                        KEY_READ | KEY_WRITE, nullptr, &root.handle, &disposition) != ERROR_SUCCESS ||
        disposition != REG_CREATED_NEW_KEY) return false;
    const bool result = migration(root.handle, module);
    for (const auto* name : {L"21", L"22", L"23"}) RegDeleteKeyW(root.handle, name);
    return RegDeleteKeyW(HKEY_CURRENT_USER, path.c_str()) == ERROR_SUCCESS && result;
}
} // namespace

int main() {
    const auto module = GetModuleHandleW(nullptr);
    int checks = 1, failures = test_snapshot(module) ? 0 : 1;
    constexpr BYTE about_header[] = {
        0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R',
        0, 0, 1, 0, 0, 0, 1, 0
    };
    const auto about = FindResourceW(module, MAKEINTRESOURCEW(IDR_ABOUT_ICON), RT_RCDATA);
    const auto data = about ? LoadResource(module, about) : nullptr;
    const auto bytes = data ? LockResource(data) : nullptr;
    ++checks;
    if (!bytes || SizeofResource(module, about) <= sizeof(about_header) ||
        std::memcmp(bytes, about_header, sizeof(about_header)) != 0) ++failures;
    for (int id : {IDI_APP, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109}) {
        for (int size : {16, 20, 24, 32, 40, 48, 64, 128, 256}) {
            if (id != IDI_APP && size > 64) continue;
            ++checks;
            HICON icon = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(id), IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
            ICONINFO info{};
            if (!icon || !GetIconInfo(icon, &info) || !info.hbmColor) { ++failures; if (icon) DestroyIcon(icon); continue; }
            BITMAP bitmap{};
            if (!GetObjectW(info.hbmColor, sizeof bitmap, &bitmap) || bitmap.bmWidth != size || bitmap.bmHeight != size) ++failures;
            BITMAPINFO pixels_info{};
            pixels_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            pixels_info.bmiHeader.biWidth = size; pixels_info.bmiHeader.biHeight = -size;
            pixels_info.bmiHeader.biPlanes = 1; pixels_info.bmiHeader.biBitCount = 32;
            pixels_info.bmiHeader.biCompression = BI_RGB;
            std::vector<DWORD> pixels(static_cast<std::size_t>(size * size));
            HDC dc = GetDC(nullptr);
            const int rows = GetDIBits(dc, info.hbmColor, 0, size, pixels.data(), &pixels_info, DIB_RGB_COLORS);
            ReleaseDC(nullptr, dc);
            bool visible = false;
            for (const auto pixel : pixels) visible = visible || ((pixel >> 24) != 0);
            if (rows != size || !visible) ++failures;
            DeleteObject(info.hbmColor); if (info.hbmMask) DeleteObject(info.hbmMask); DestroyIcon(icon);
        }
        HICON metric = nullptr;
        ++checks;
        if (FAILED(LoadIconMetric(module, MAKEINTRESOURCEW(id), LIM_SMALL, &metric)) || !metric) ++failures;
        if (metric) DestroyIcon(metric);
    }
    std::printf("Native icon resources: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

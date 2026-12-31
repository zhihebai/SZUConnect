#include "update_install.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "../platform/src/locked_files.hpp"
#include "szu/win/release_http.hpp"
#include "update_signature.hpp"

namespace szu::app {
namespace {

namespace fs = std::filesystem;
namespace files = win::locked_files;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::uint64_t max_bytes = 256ULL * 1024 * 1024;
constexpr std::wstring_view prefix = L"SZUConnect-Update-";
constexpr wchar_t image_name[] = L"SZUConnect.exe";
constexpr char hex[] = "0123456789abcdef";

bool valid_version(std::string_view text) {
    for (int i = 0; i < 3; ++i) {
        const auto dot = text.find('.');
        const auto part = text.substr(0, dot);
        if ((dot == text.npos) != (i == 2) || part.empty() || part.size() > 5 ||
            (part.size() == 5 && part > "65535") || (part.size() > 1 && part.front() == '0') ||
            part.find_first_not_of("0123456789") != part.npos) return false;
        if (dot != text.npos) text.remove_prefix(dot + 1);
    }
    return true;
}

bool release_asset(std::string_view url) {
    constexpr std::string_view origin =
        "https://release-assets.githubusercontent.com/github-production-release-asset/";
    if (url.size() > 4096 || !url.starts_with(origin) ||
        std::any_of(url.begin(), url.end(), [](unsigned char c) { return c < 33 || c > 126 || c == '\\' || c == '#'; }))
        return false;
    url.remove_prefix(origin.size());
    const auto path = url.substr(0, url.find('?'));
    const auto slash = path.find('/');
    if (!slash || slash == path.npos || slash + 1 == path.size()) return false;
    return path.substr(0, slash).find_first_not_of("0123456789") == path.npos &&
        path.substr(slash + 1).find_first_not_of("0123456789abcdefABCDEF-") == path.npos;
}

// release_get uses an isolated TLS session with authentication, cookies and
// redirects disabled. Only this one GitHub asset hop is admitted. The signed
// redirect is intentionally kept inside this function and never persisted.
std::string fetch(const auto& get, const std::string& url, std::size_t limit,
                  const CancelToken& cancel, Clock::time_point deadline) {
    auto read = [&](const std::string& target) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (ms <= 0 || cancel.cancelled()) return win::ReleaseResponse{};
        auto result = get(win::HttpRequest{target, win::ProxyMode::system, static_cast<int>(ms), limit, false, false}, cancel);
        if (!result.ok() || cancel.cancelled() || Clock::now() >= deadline || result.body.size() > limit ||
            !std::isfinite(result.elapsed) || result.elapsed < 0 || result.elapsed * 1000 >= static_cast<double>(ms))
            return win::ReleaseResponse{};
        return result;
    };
    auto result = read(url);
    if (result.status == 302 && release_asset(result.location)) result = read(result.location);
    if (result.status != 200) return {};
    return std::move(result.body);
}

// Explicit, protected user-only ACL on both objects. Reject filesystems which
// discard it, foreign objects, elevated callers and inherited write access.
struct PrivateAccess {
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    alignas(ACL) BYTE acl[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]{};
    SECURITY_DESCRIPTOR descriptor{};
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
    PSID sid{};

    bool init(bool require_standard_user) {
        HANDLE raw{};
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
        files::Handle token(raw);
        DWORD used{};
        TOKEN_ELEVATION elevation{};
        if (!GetTokenInformation(raw, TokenElevation, &elevation, sizeof elevation, &used) ||
            (require_standard_user && elevation.TokenIsElevated) ||
            !GetTokenInformation(raw, TokenUser, user, sizeof user, &used)) return false;
        sid = reinterpret_cast<TOKEN_USER*>(user)->User.Sid;
        auto* list = reinterpret_cast<ACL*>(acl);
        return InitializeAcl(list, sizeof acl, ACL_REVISION) &&
            AddAccessAllowedAce(list, ACL_REVISION, FILE_ALL_ACCESS, sid) &&
            InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) &&
            SetSecurityDescriptorOwner(&descriptor, sid, FALSE) &&
            SetSecurityDescriptorDacl(&descriptor, TRUE, list, FALSE) &&
            SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED);
    }

    bool owns(HANDLE object) const {
        files::SecurityDescriptor security;
        PSID owner{};
        PACL list{};
        SECURITY_DESCRIPTOR_CONTROL flags{};
        DWORD revision{};
        void* raw{};
        if (GetSecurityInfo(object, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                            &owner, nullptr, &list, nullptr, &security.value) != ERROR_SUCCESS ||
            !owner || !EqualSid(owner, sid) || !list || list->AceCount != 1 ||
            !GetSecurityDescriptorControl(security.value, &flags, &revision) || !(flags & SE_DACL_PROTECTED) ||
            !GetAce(list, 0, &raw)) return false;
        auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
        return ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && !ace->Header.AceFlags &&
            ace->Mask == FILE_ALL_ACCESS && EqualSid(&ace->SidStart, sid);
    }
};

fs::path private_temp() {
    PWSTR raw{};
    const auto status = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> release(raw, CoTaskMemFree);
    if (FAILED(status) || !raw) return {};
    const auto local = files::local_path(raw);
    if (!local || GetDriveTypeW(local->root_path().c_str()) != DRIVE_FIXED) return {};
    return *local / L"Temp";
}

files::Handle lock_folder(const fs::path& path, const PrivateAccess& access) {
    files::Handle handle(CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | READ_CONTROL | DELETE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!handle || !GetFileInformationByHandle(handle.value, &info) ||
        !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return {};
    const auto resolved = files::final_path(handle.value);
    if (!resolved || !files::equal_path(*resolved, path) || !access.owns(handle.value)) return {};
    return handle;
}

bool only_image(const fs::path& folder) {
    std::error_code ec;
    fs::directory_iterator it(folder, ec), end;
    if (ec || it == end || it->path().filename() != image_name) return false;
    it.increment(ec);
    return !ec && it == end;
}

using Digest = std::array<UCHAR, 32>;

bool matches(const Digest& result, std::string_view expected) {
    for (std::size_t i = 0; i < result.size(); ++i)
        if (hex[result[i] >> 4] != expected[2 * i] || hex[result[i] & 15] != expected[2 * i + 1]) return false;
    return true;
}

bool verify_image(HANDLE image, std::string_view expected, std::uint64_t size, const CancelToken* cancel) {
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(image, &length) || length.QuadPart <= 0 ||
        static_cast<std::uint64_t>(length.QuadPart) > max_bytes ||
        (size && static_cast<std::uint64_t>(length.QuadPart) != size)) return false;
    BCRYPT_HASH_HANDLE hash{};
    if (!BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0))) return false;
    const std::unique_ptr<void, decltype(&BCryptDestroyHash)> release(hash, BCryptDestroyHash);
    std::array<UCHAR, 65536> block{};
    DWORD count{};
    for (;;) {
        if ((cancel && cancel->cancelled()) || !ReadFile(image, block.data(), static_cast<DWORD>(block.size()), &count, nullptr))
            return false;
        if (!count) break;
        if (!BCRYPT_SUCCESS(BCryptHashData(hash, block.data(), count, 0))) return false;
    }
    Digest result{};
    return BCRYPT_SUCCESS(BCryptFinishHash(hash, result.data(), static_cast<ULONG>(result.size()), 0)) &&
        matches(result, expected);
}

void cleanup(const fs::path& parent, bool require_standard_user) {
    PrivateAccess access;
    files::Pins pins;
    if (parent.empty() || !access.init(require_standard_user) || !pins.pin(parent)) return;

    WIN32_FIND_DATAW entry{};
    const auto pattern = parent / (std::wstring(prefix) + L"*");
    const HANDLE scan = FindFirstFileW(pattern.c_str(), &entry);
    if (scan == INVALID_HANDLE_VALUE) return;
    const std::unique_ptr<void, decltype(&FindClose)> release(scan, FindClose);
    unsigned left = 16;
    do {
        const std::wstring_view name(entry.cFileName);
        if (!name.starts_with(prefix) || name.size() != prefix.size() + 32 + 1 + 64 ||
            name[prefix.size() + 32] != L'-' ||
            name.substr(prefix.size(), 32).find_first_not_of(L"0123456789abcdef") != name.npos) continue;
        const auto digest = name.substr(name.size() - 64);
        if (digest.find_first_not_of(L"0123456789abcdef") != digest.npos) continue;
        std::string expected;
        for (wchar_t c : digest) expected += static_cast<char>(c);
        const fs::path folder = parent / name;
        auto directory = lock_folder(folder, access);
        if (!directory || !only_image(folder)) continue;
        const auto path = folder / image_name;
        auto image = files::open_file(path, true);
        if (!image || !files::ordinary(image.value, path) || !access.owns(image.value) ||
            !verify_image(image.value, expected, 0, nullptr) ||
            !files::remove_handle(image.value)) continue;
        image.close();
        files::remove_handle(directory.value);
    } while (--left && FindNextFileW(scan, &entry));
}

// The installer reopens its own executable to populate the rollback-capable
// transaction. Keep the read/rename guards alive even when this process exits.
// No shell, elevation verb, command payload or ambient inheritable handles.
bool start_installer(const fs::path& path, HANDLE image, HANDLE directory, const CancelToken& cancel) {
    std::array<wchar_t, MAX_PATH> system{};
    const auto length = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
    if (!length || length >= system.size()) return false;
    auto duplicate = [](HANDLE original, DWORD rights) {
        HANDLE copy{};
        if (!DuplicateHandle(GetCurrentProcess(), original, GetCurrentProcess(), &copy, rights, TRUE, 0))
            return files::Handle{};
        return files::Handle(copy);
    };
    auto file_guard = duplicate(image, FILE_READ_ATTRIBUTES);
    auto dir_guard = duplicate(directory, FILE_READ_ATTRIBUTES);
    if (!file_guard || !dir_guard) return false;
    HANDLE handles[]{file_guard.value, dir_guard.value};
    SIZE_T bytes{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    if (!bytes) return false;
    std::vector<BYTE> buffer(bytes);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes)) return false;
    struct DeleteAttributes {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~DeleteAttributes() { DeleteProcThreadAttributeList(list); }
    } release{startup.lpAttributeList};
    if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   handles, sizeof handles, nullptr, nullptr)) return false;
    auto command = L"\"" + path.native() + L"\"";
    PROCESS_INFORMATION process{};
    if (cancel.cancelled() || !CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, TRUE,
        EXTENDED_STARTUPINFO_PRESENT, nullptr, system.data(), &startup.StartupInfo, &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

bool stage(const fs::path& parent, std::string_view data, const std::string& digest, const CancelToken& cancel,
           PrivateAccess& access, const auto& after_write, const auto& launch) {
    files::Pins pins;
    std::array<UCHAR, 16> random{};
    if (!pins.pin(parent) || !BCRYPT_SUCCESS(BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
                                                           BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return false;
    std::wstring name(prefix);
    for (auto byte : random) { name += hex[byte >> 4]; name += hex[byte & 15]; }
    name += L'-';
    name.append(digest.begin(), digest.end());
    const auto folder = parent / name;
    const auto path = folder / image_name;
    if (cancel.cancelled() || !CreateDirectoryW(folder.c_str(), &access.attributes)) return false;
    auto directory = lock_folder(folder, access);
    if (!directory) return false;
    files::PendingRemoval discard_folder{directory.value};
    files::Identity created;
    {
        files::Handle output(CreateFileW(path.c_str(), GENERIC_WRITE | GENERIC_READ | DELETE | READ_CONTROL, 0,
            &access.attributes, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!output) return false;
        files::PendingRemoval discard{output.value};
        if (!files::ordinary(output.value, path, &created) || !access.owns(output.value)) return false;
        for (auto remaining = data; !remaining.empty();) {
            const auto n = static_cast<DWORD>(std::min<std::size_t>(remaining.size(), 65536));
            DWORD written{};
            if (cancel.cancelled() || !WriteFile(output.value, remaining.data(), n, &written, nullptr) || written != n)
                return false;
            remaining.remove_prefix(n);
        }
        if (!FlushFileBuffers(output.value)) return false;
        discard.committed = true;
    }

    // A writer cannot be kept open while Windows creates the image section.
    // Re-open with deny-write/deny-delete, then check identity AND actual bytes.
    after_write(path);
    auto image = files::open_file(path);
    files::Identity id;
    if (image && files::ordinary(image.value, path, &id) && id == created && access.owns(image.value) &&
        verify_image(image.value, digest, data.size(), &cancel) && only_image(folder) && !cancel.cancelled() &&
        launch(path, image.value, directory.value, cancel)) {
        discard_folder.committed = true;
        return true;
    }
    image.close();
    auto old = files::open_file(path, true);
    if (old && files::ordinary(old.value, path, &id) && id == created && access.owns(old.value))
        files::remove_handle(old.value);
    return false;
}

bool install(const std::string& version, const std::string& digest, std::uint64_t size, const CancelToken& cancel,
             const fs::path& parent, bool require_standard_user, const auto& get, const auto& verify,
             const auto& after_write, const auto& launch) {
    PrivateAccess access;
    if (cancel.cancelled() || !valid_version(version) || !size || size > max_bytes || digest.size() != 64 ||
        digest.find_first_not_of(hex) != digest.npos || digest.find_first_not_of('0') == digest.npos ||
        parent.empty() || !access.init(require_standard_user)) return false;

    const auto url = "https://github.com/zhihebai/SZUConnect/releases/download/v" + version +
        "/SZUConnect-" + version + "-win-x64.exe";
    const auto deadline = Clock::now() + 180s;
    auto signature = fetch(get, url + ".sig", 129, cancel, Clock::now() + 20s);
    if (signature.ends_with('\n')) signature.pop_back();
    if (signature.size() != 128 || signature.find_first_not_of("0123456789abcdefABCDEF") != signature.npos ||
        !verify(version, digest, size, signature) || cancel.cancelled()) return false;

    auto data = fetch(get, url, static_cast<std::size_t>(size), cancel, deadline);
    Digest result{};
    if (data.size() != size || cancel.cancelled() ||
        !BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(data.data()),
            static_cast<ULONG>(data.size()), result.data(), static_cast<ULONG>(result.size()))) ||
        !matches(result, digest) || cancel.cancelled()) return false;
    return stage(parent, data, digest, cancel, access, after_write, launch);
}

}  // namespace

bool download_and_install(const std::string& version, const std::string& digest, std::uint64_t size,
                          const CancelToken& cancel) {
    try {
        return !cancel.cancelled() && install(version, digest, size, cancel, private_temp(), true,
            win::release_get, verify_update_signature, [](const fs::path&) {}, start_installer);
    } catch (...) { return false; }
}

void cleanup_update_downloads() noexcept {
    try { cleanup(private_temp(), true); } catch (...) {}
}

#ifdef SZU_UPDATE_INSTALL_TESTING
namespace update_install_testing {

bool run(const Hooks& hooks, const std::string& version, const std::string& digest,
         std::uint64_t size, const CancelToken& cancel) {
    return install(version, digest, size, cancel, hooks.parent, false, hooks.get, hooks.verify,
        [&](const fs::path& path) { if (hooks.after_write) hooks.after_write(path); },
        [&](const fs::path& path, HANDLE, HANDLE, const CancelToken&) { return hooks.launch(path); });
}
void cleanup(const fs::path& parent) { szu::app::cleanup(parent, false); }

}  // namespace update_install_testing
#endif

}  // namespace szu::app

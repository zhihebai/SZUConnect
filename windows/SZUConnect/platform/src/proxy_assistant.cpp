#include "szu/win/proxy_assistant.hpp"
#include "locked_files.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <aclapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "szu/json.hpp"
#include "szu/win/text.hpp"

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "advapi32.lib")

namespace szu::win {
namespace {
namespace fs = std::filesystem;
using namespace locked_files;
constexpr wchar_t kBackupName[] = L"proxy-assistant.backup";
constexpr std::string_view kBackupMagic = "SZUConnect.ProxyBackup.v1\n";
constexpr std::size_t kBackupLimit = 4 * 1024 * 1024;
constexpr char kEntropy[] = "local.SZUConnect.ProxyAssistant.v1";

struct Secret {
    std::vector<BYTE> bytes;
    ~Secret() { if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size()); }
};
struct LocalBlob {
    DATA_BLOB value{};
    ~LocalBlob() { if (value.pbData) { SecureZeroMemory(value.pbData, value.cbData); LocalFree(value.pbData); } }
};
struct WipeOnExit {
    std::string& value;
    ~WipeOnExit() { wipe(value); }
};
std::string digest(std::string_view text) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string result;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    DWORD object_size = 0, received = 0;
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&object_size), sizeof object_size, &received, 0) >= 0) {
        std::vector<BYTE> object(object_size);
        std::array<BYTE, 32> bytes{};
        if (BCryptCreateHash(algorithm, &hash, object.data(), object_size, nullptr, 0, 0) >= 0 &&
            BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())), static_cast<ULONG>(text.size()), 0) >= 0 &&
            BCryptFinishHash(hash, bytes.data(), static_cast<ULONG>(bytes.size()), 0) >= 0) {
            constexpr char hex[] = "0123456789abcdef";
            for (const auto byte : bytes) { result += hex[byte >> 4]; result += hex[byte & 15]; }
        }
        if (hash) BCryptDestroyHash(hash);
        if (!object.empty()) SecureZeroMemory(object.data(), object.size());
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return result;
}
bool text_encoding(std::string_view value) {
    return json::valid_utf8(value) && std::none_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 && c != '\n' && c != '\r' && c != '\t'; });
}
fs::path temporary_path(const fs::path& parent) {
    std::array<BYTE, 16> random{};
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return {};
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring name = L".szu-proxy-";
    for (auto byte : random) { name += hex[byte >> 4]; name += hex[byte & 15]; }
    return parent / (name + L".tmp");
}
struct Backup {
    fs::path path;
    proxyassist::Format format{};
    std::string original, before, after;
    ~Backup() { wipe(original); }
};
void append_u32(std::vector<BYTE>& out, std::size_t value) {
    const auto n = static_cast<std::uint32_t>(value);
    for (unsigned i = 0; i != 4; ++i) out.push_back(static_cast<BYTE>(n >> (i * 8)));
}
void append(std::vector<BYTE>& out, std::string_view value) {
    append_u32(out, value.size());
    out.insert(out.end(), value.begin(), value.end());
}
std::optional<std::string> next(std::string_view data, std::size_t& offset) {
    if (offset > data.size() || data.size() - offset < 4) return {};
    std::uint32_t size = 0;
    for (unsigned i = 0; i != 4; ++i) size |= static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset++])) << (i * 8);
    if (size > data.size() - offset) return {};
    std::string value(data.substr(offset, size)); offset += size; return value;
}
DATA_BLOB entropy() {
    return {static_cast<DWORD>(sizeof kEntropy), reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy))};
}
std::string encrypt(const Backup& backup) {
    Secret plain;
    plain.bytes.insert(plain.bytes.end(), kBackupMagic.begin(), kBackupMagic.end());
    plain.bytes.push_back(static_cast<BYTE>(backup.format));
    append(plain.bytes, narrow(backup.path.native())); append(plain.bytes, backup.before);
    append(plain.bytes, backup.after); append(plain.bytes, backup.original);
    DATA_BLOB input{static_cast<DWORD>(plain.bytes.size()), plain.bytes.data()}, extra = entropy();
    LocalBlob output;
    if (!CryptProtectData(&input, L"SZUConnect proxy configuration backup", &extra, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.value)) return {};
    std::string result(reinterpret_cast<char*>(output.value.pbData), output.value.cbData);
    return result;
}
bool decrypt(std::string_view encrypted, Backup& backup) {
    if (encrypted.empty() || encrypted.size() > kBackupLimit) return false;
    DATA_BLOB input{static_cast<DWORD>(encrypted.size()), reinterpret_cast<BYTE*>(const_cast<char*>(encrypted.data()))}, extra = entropy();
    LocalBlob output;
    if (!CryptUnprotectData(&input, nullptr, &extra, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.value)) return false;
    const std::string_view plain(reinterpret_cast<char*>(output.value.pbData), output.value.cbData);
    if (!plain.starts_with(kBackupMagic) || plain.size() <= kBackupMagic.size()) return false;
    std::size_t offset = kBackupMagic.size();
    const auto format = static_cast<unsigned char>(plain[offset++]);
    auto path = next(plain, offset), before = next(plain, offset), after = next(plain, offset), original = next(plain, offset);
    const auto digest_text = [](const std::string& value) { return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }); };
    const auto selected = path && json::valid_utf8(*path) ? local_path(widen(*path)) : std::nullopt;
    const bool ok = format <= static_cast<unsigned char>(proxyassist::Format::singBoxJson) && selected && before && after && original &&
        offset == plain.size() && original->size() <= proxyassist::kMaxConfigBytes && text_encoding(*original) &&
        digest_text(*before) && digest_text(*after) && digest(*original) == *before;
    if (ok) { backup.path = *selected; backup.format = static_cast<proxyassist::Format>(format); backup.before = std::move(*before); backup.after = std::move(*after); backup.original = std::move(*original); }
    if (original) wipe(*original);
    if (path) wipe(*path);
    return ok;
}
bool extension_matches(const fs::path& path, proxyassist::Format format) {
    auto ext = path.extension().native();
    for (auto& c : ext) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
    return format == proxyassist::Format::clashVergeScript ? ext == L".js" :
        format == proxyassist::Format::mihomoYaml ? ext == L".yaml" || ext == L".yml" :
        format == proxyassist::Format::singBoxJson && ext == L".json";
}
bool replace_locked(HANDLE original, const fs::path& path, std::string_view text,
                    const Identity& expected_identity, std::string_view expected_digest) {
    const auto temp = temporary_path(path.parent_path());
    if (temp.empty()) return false;
    auto file = create_like(original, temp, FILE_SHARE_READ);
    if (!file) return false;
    PendingRemoval cleanup{file.value};
    Identity current_identity;
    std::string current;
    WipeOnExit clear_current{current};
    const bool unchanged = write_all(file.value, text) && ordinary(original, path, &current_identity) &&
        current_identity == expected_identity &&
        read_all(original, current, proxyassist::kMaxConfigBytes) && digest(current) == expected_digest;
    const bool replaced = unchanged && rename_from_handle(file.value, path, true);
    cleanup.committed = replaced;
    return replaced;
}
proxyassist::Result error(std::string token, bool changed = false) { return {std::move(token), false, changed}; }
}  // namespace

struct ProxyConfigTransaction::Impl {
    fs::path root, backup;
    fs::path selected;
    proxyassist::Format format{};
    Identity identity;
    std::string original, patched, before, after;
    bool ready = false;
    Hooks hooks;
    mutable std::mutex mutex;
    explicit Impl(std::wstring directory, Hooks injected) : hooks(std::move(injected)) {
        const auto valid = local_path(directory);
        if (valid) { root = *valid; backup = root / kBackupName; }
    }
    ~Impl() { clear(); }
    void clear() { wipe(original); wipe(patched); selected.clear(); before.clear(); after.clear(); ready = false; }
    bool backup_exists() const {
        Pins pins;
        return !backup.empty() && pins.pin(root) && GetFileAttributesW(backup.c_str()) != INVALID_FILE_ATTRIBUTES;
    }
    std::string read_backup(Backup& record, Handle& file, Pins& pins, bool deleting = false) const {
        if (root.empty() || !pins.pin(root)) return "backupFailed";
        file = open_file(backup, deleting);
        if (!file) return GetLastError() == ERROR_FILE_NOT_FOUND ? "backupMissing" : "backupFailed";
        if (!ordinary(file.value, backup)) return "backupCorrupt";
        std::string encrypted;
        if (!read_all(file.value, encrypted, kBackupLimit) || !decrypt(encrypted, record)) return "backupCorrupt";
        return {};
    }
    bool publish_backup(const Backup& record) const {
        const auto bytes = encrypt(record);
        if (bytes.empty()) return false;
        if (hooks.before_backup_create) hooks.before_backup_create();
        const auto temp = backup_temporary_path(backup);
        if (temp.empty()) return false;
        Handle file(CreateFileW(temp.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN, nullptr));
        if (!file) return false;
        PendingRemoval cleanup{file.value};
        // Validate the created object, before writing, rather than trusting a
        // second path lookup. Its entry keeps the pinned root nonempty until the
        // backup is published, so that root cannot become a new junction.
        if (!ordinary(file.value, temp)) return false;
        const bool published = write_all(file.value, bytes) && rename_from_handle(file.value, backup, false);
        cleanup.committed = published;
        return published;
    }
};

ProxyConfigTransaction::ProxyConfigTransaction(std::wstring data_root, Hooks hooks) : impl_(std::make_unique<Impl>(std::move(data_root), std::move(hooks))) {}
ProxyConfigTransaction::~ProxyConfigTransaction() = default;

proxyassist::Preview ProxyConfigTransaction::prepare(const std::wstring& input, proxyassist::Format format, const Transform& transform) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->clear();
    proxyassist::Preview preview; preview.format = format;
    const auto fail = [&](const char* token) { preview.error = token; impl_->clear(); return preview; };
    try {
        const auto path = local_path(input);
        if (!path || impl_->root.empty()) return fail("invalidPath");
        preview.filename = narrow(path->filename().native());
        if (!extension_matches(*path, format) || equal_path(*path, impl_->backup)) return fail("unsupportedFile");
        Pins pins;
        if (!pins.pin(path->parent_path()) || !pins.pin(impl_->root)) return fail("invalidPath");
        const auto attrs = GetFileAttributesW(path->c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) return fail("unsupportedFile");
        auto file = open_file(*path);
        if (!file) return fail("readFailed");
        if (!ordinary(file.value, *path, &impl_->identity)) return fail("unsupportedFile");
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file.value, &size)) return fail("readFailed");
        if (size.QuadPart > proxyassist::kMaxConfigBytes) return fail("tooLarge");
        if (!read_all(file.value, impl_->original, proxyassist::kMaxConfigBytes)) return fail("readFailed");
        if (!text_encoding(impl_->original)) return fail("encoding");
        const bool bom = impl_->original.starts_with("\xef\xbb\xbf");
        const std::string_view text(impl_->original);
        auto patch = transform(bom ? text.substr(3) : text);
        WipeOnExit clear_patch{patch.text};
        if (!patch.ok()) { preview.error = patch.error; impl_->clear(); return preview; }
        if (!text_encoding(patch.text)) return fail("invalidConfig");
        if (patch.text.starts_with("\xef\xbb\xbf")) patch.text.erase(0, 3);
        impl_->patched = bom ? std::string("\xef\xbb\xbf") + patch.text : patch.text;
        if (impl_->patched.size() > proxyassist::kMaxConfigBytes) return fail("tooLarge");
        impl_->before = digest(impl_->original); impl_->after = digest(impl_->patched);
        if (impl_->before.empty() || impl_->after.empty()) return fail("unavailable");
        if (impl_->backup_exists()) {
            Backup previous; Handle prior; Pins backup_pins;
            const auto status = impl_->read_backup(previous, prior, backup_pins);
            if (!status.empty()) return fail(status.c_str());
            if (!equal_path(previous.path, *path) || previous.after != impl_->before || impl_->before != impl_->after) return fail("backupExists");
        }
        impl_->selected = *path; impl_->format = format; impl_->ready = true;
        preview.changes = std::move(patch.changes); preview.changed = impl_->before != impl_->after; preview.ready = true;
        return preview;
    } catch (...) { return fail("invalidConfig"); }
}

proxyassist::Result ProxyConfigTransaction::apply() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->ready) return error("unavailable");
    try {
        Pins pins;
        if (!pins.pin(impl_->selected.parent_path()) || !pins.pin(impl_->root)) return error("invalidPath");
        auto file = open_file(impl_->selected, true, true);
        Identity identity;
        std::string current;
        WipeOnExit clear_current{current};
        if (!file || !ordinary(file.value, impl_->selected, &identity) || !read_all(file.value, current, proxyassist::kMaxConfigBytes)) return error("changed");
        const bool matches = identity == impl_->identity && digest(current) == impl_->before;
        wipe(current);
        if (!matches) return error("changed");
        if (impl_->before == impl_->after) { impl_->clear(); return {{}, true, false}; }
        if (impl_->backup_exists()) return error("backupExists");
        Backup backup; backup.path = impl_->selected; backup.format = impl_->format;
        backup.original = impl_->original; backup.before = impl_->before; backup.after = impl_->after;
        if (!impl_->publish_backup(backup)) return error("backupFailed");
        if (!replace_locked(file.value, impl_->selected, impl_->patched, impl_->identity, impl_->before)) return error("writeFailed");
        impl_->clear(); return {{}, true, true};
    } catch (...) { return error("writeFailed"); }
}

proxyassist::Result ProxyConfigTransaction::restore() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->clear();
    try {
        Backup backup; Handle backup_file; Pins pins;
        const auto status = impl_->read_backup(backup, backup_file, pins, true);
        if (!status.empty()) return error(status);
        if (!pins.pin(backup.path.parent_path())) return error("invalidPath");
        auto target = open_file(backup.path, true, true);
        Identity identity;
        std::string current;
        WipeOnExit clear_current{current};
        if (!target || !ordinary(target.value, backup.path, &identity) || !read_all(target.value, current, proxyassist::kMaxConfigBytes)) return error("restoreConflict");
        const auto hash = digest(current); wipe(current);
        if (hash != backup.after && hash != backup.before) return error("restoreConflict");
        const bool changed = hash != backup.before;
        if (changed && !replace_locked(target.value, backup.path, backup.original, identity, hash)) return error("writeFailed");
        if (!remove_handle(backup_file.value)) return error("cleanupPending", changed);
        return {{}, true, changed};
    } catch (...) { return error("backupCorrupt"); }
}

proxyassist::Result ProxyConfigTransaction::discard_backup() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->clear();
    try {
        Backup backup; Handle file; Pins pins;
        const auto status = impl_->read_backup(backup, file, pins, true);
        if (!status.empty()) return error(status);
        if (!remove_handle(file.value)) return error("backupFailed");
        return {{}, true, true};
    } catch (...) { return error("backupCorrupt"); }
}

void ProxyConfigTransaction::clear_preview() { std::lock_guard<std::mutex> lock(impl_->mutex); impl_->clear(); }
bool ProxyConfigTransaction::has_backup() const { std::lock_guard<std::mutex> lock(impl_->mutex); return impl_->backup_exists(); }

}  // namespace szu::win

#include "updates.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

#include "controller.hpp"
#include "shared_copy.hpp"
#include "szu/json.hpp"
#include "update_install.hpp"

namespace szu::app {
namespace {

using namespace std::chrono_literals;
using Version = std::array<unsigned, 3>;
constexpr wchar_t preferences_file[] = L"update-preferences.json";
constexpr char feed_url[] = "https://api.github.com/repos/zhihebai/SZUConnect/releases?per_page=30";
constexpr int request_timeout_ms = 8000;
constexpr std::size_t max_feed_bytes = 1024 * 1024;
constexpr std::size_t max_preferences_bytes = 1024;
static_assert(links::kProjectUrl == "https://github.com/zhihebai/SZUConnect");

std::optional<Version> parse_version(std::string_view text) {
    Version parts{};
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto dot = text.find('.');
        const auto part = text.substr(0, dot);
        if (part.empty() || part.size() > 5 || (part.size() > 1 && part.front() == '0')) return {};
        const auto end = part.data() + part.size();
        const auto parsed = std::from_chars(part.data(), end, parts[i]);
        if (parsed.ec != std::errc{} || parsed.ptr != end || parts[i] > 65535) return {};
        if ((dot == text.npos) != (i == parts.size() - 1)) return {};
        if (dot != text.npos) text.remove_prefix(dot + 1);
    }
    return parts;
}

bool digest_valid(std::string_view digest) {
    return digest.size() == 71 && digest.starts_with("sha256:") &&
        digest.find_first_not_of("0123456789abcdef", 7) == digest.npos &&
        digest.find_first_not_of('0', 7) != digest.npos;
}

bool newer_than_marker(std::string_view version, std::string_view marker) {
    const auto candidate = parse_version(version);
    if (!candidate) return false;
    if (marker.empty()) return true;
    const auto saved = parse_version(marker);
    return saved && *candidate > *saved;
}

std::string release_page(const std::string& version) {
    return std::string(links::kProjectUrl) + "/releases/tag/v" + version;
}

enum class Outcome { failed, unavailable, current, newer };

struct Package {
    std::string digest;
    std::uint64_t size;
};

struct Result {
    Outcome outcome = Outcome::failed;
    std::string version;
    std::wstring notes{};
    std::optional<Package> package{};
};

constexpr std::size_t max_notes_units = 320;

bool starts_ascii(std::wstring_view text, std::wstring_view lower) {
    return text.size() >= lower.size() && std::equal(lower.begin(), lower.end(), text.begin(),
        [](wchar_t a, wchar_t b) { return a == (b >= L'A' && b <= L'Z' ? b + 32 : b); });
}

// Release prose is display-only. Keep link labels, not destinations, markup,
// embedded controls, or lines from a different platform's section.
std::wstring plain_line(std::wstring_view line) {
    std::wstring text;
    bool space = false;
    while (!line.empty() && text.size() <= max_notes_units) {
        const auto c = line.front();
        if (c == L'<' || line.starts_with(L"](")) {
            const auto end = line.find(c == L'<' ? L'>' : L')');
            if (end == line.npos) break;
            line.remove_prefix(end + 1);
            continue;
        }
        if (starts_ascii(line, L"https:") || starts_ascii(line, L"http:") || starts_ascii(line, L"www.") ||
            starts_ascii(line, L"mailto:") || starts_ascii(line, L"ftp:") || starts_ascii(line, L"javascript:")) {
            const auto end = line.find_first_of(L" \t");
            if (end == line.npos) break;
            line.remove_prefix(end);
            continue;
        }
        line.remove_prefix(1);
        if (c <= L' ' || (c >= 0x7f && c <= 0x9f) || c == 0x00ad || c == 0x061c ||
            (c >= 0x200b && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e) ||
            (c >= 0x2060 && c <= 0x206f) || c == 0xfeff) {
            space = !text.empty();
            continue;
        }
        if (c == L'[' || c == L']' || c == L'*' || c == L'`' || (c == L'!' && line.starts_with(L'[')) ||
            (text.empty() && (c == L'-' || c == L'+' || c == L'>' || c == 0x2022))) continue;
        if (space) text += L' ';
        space = false;
        text += c;
    }
    return text;
}

std::wstring release_notes(const json::Value& release) {
    const auto* body = release.find("body");
    if (!body || !body->is_string()) return {};
    const auto source = win::widen(body->as_string());
    std::wstring_view rest = source;
    std::wstring notes;
    unsigned count = 0;
    std::size_t section_level = 0;
    bool platform_sections = false;
    bool visible = true;
    bool fenced = false;
    while (!rest.empty()) {
        auto line = rest.substr(0, rest.find_first_of(L"\r\n"));
        rest.remove_prefix(std::min(rest.size(), line.size() + 1));
        const auto first = line.find_first_not_of(L" \t\ufeff");
        if (first == line.npos) continue;
        line.remove_prefix(first);
        if (line.starts_with(L"```") || line.starts_with(L"~~~")) {
            fenced = !fenced;
            continue;
        }
        if (fenced) continue;
        if (line.starts_with(L'#')) {
            const auto level = line.find_first_not_of(L'#');
            const auto title = line.find_first_not_of(L" \t*", level);
            if (title == line.npos) continue;
            line.remove_prefix(title);
            // Nested headings such as "### Windows" under "## 下载" are
            // download instructions, not a new platform section.
            if (!visible && level > section_level) continue;
            const bool relevant = starts_ascii(line, L"windows") || line.starts_with(L"通用");
            if (relevant || starts_ascii(line, L"macos")) {
                if (!platform_sections) { notes.clear(); count = 0; }
                platform_sections = true;
                visible = relevant;
                section_level = level;
            } else if (level <= section_level || line.starts_with(L"下载") || line.starts_with(L"安装") ||
                       starts_ascii(line, L"download") || starts_ascii(line, L"install")) {
                visible = false;
                section_level = level;
            }
            continue;
        }
        if (!visible || count >= 4 || notes.size() >= max_notes_units) continue;
        const auto text = plain_line(line);
        if (text.empty()) continue;
        if (count++) notes += L'\n';
        notes += text;
        if (notes.size() > max_notes_units) {
            notes.resize(max_notes_units - 1);
            if ((notes.back() >= 0xd800 && notes.back() <= 0xdbff) || notes.back() == L'\n') notes.pop_back();
            notes += L'\u2026';
        }
    }
    return notes;
}

Result newest(const win::HttpResponse& response, const Version& current) {
    if (!response.ok() || response.status != 200 || response.body.size() > max_feed_bytes ||
        !std::isfinite(response.elapsed) || response.elapsed < 0 || response.elapsed >= request_timeout_ms / 1000.0) return {};
    const auto feed = json::parse(response.body, {.max_depth = 24, .max_bytes = max_feed_bytes,
        .reject_duplicate_keys = true, .max_object_members = 128, .max_values = 32768});
    if (!feed || !feed->is_array() || feed->size() > 30) return {};
    std::map<Version, const json::Value*, std::greater<>> candidates;
    for (const auto& release : feed->items()) {
        if (!release.is_object()) return {};
        if (release.bool_at("draft") != false || release.bool_at("prerelease") != false) continue;
        const auto tag = release.string_at("tag_name");
        if (!tag || !tag->starts_with('v')) continue;
        if (tag->size() > 18) continue;
        const auto number = parse_version(std::string_view(*tag).substr(1));
        if (!number || *number <= current) continue;
        // A release page names a tag, not one row in the feed. Reject ambiguous tags in either order.
        const auto [entry, unique] = candidates.emplace(*number, &release);
        if (!unique) entry->second = nullptr;
    }
    Result answer{Outcome::current, {}};
    for (const auto& entry : candidates) {
        const auto* release = entry.second;
        const auto* assets = release ? release->find("assets") : nullptr;
        if (!assets || !assets->is_array()) {
            answer.outcome = Outcome::unavailable;
            continue;
        }
        const auto tag = release->string_at("tag_name");
        const auto version = tag->substr(1);
        const auto name = "SZUConnect-" + version + "-win-x64.exe";
        const auto signature_name = name + ".sig";
        const json::Value* candidate = nullptr;
        const json::Value* signature = nullptr;
        bool duplicate = false;
        bool duplicate_signature = false;
        for (const auto& asset : assets->items()) {
            const auto filename = asset.string_at("name");
            if (filename == signature_name) {
                if (signature) duplicate_signature = true;
                signature = &asset;
            }
            if (filename != name) continue;
            if (candidate) { duplicate = true; break; }
            candidate = &asset;
        }
        if (!candidate) continue;
        const auto expected = std::string(links::kProjectUrl) + "/releases/download/" + *tag + "/" + name;
        const auto bytes = candidate->number_at("size").value_or(0);
        const auto digest = candidate->string_at("digest");
        if (duplicate || candidate->string_at("state") != "uploaded" ||
            candidate->string_at("browser_download_url") != expected ||
            bytes <= 0 || bytes > 256 * 1024 * 1024 || std::trunc(bytes) != bytes ||
            !digest || !digest_valid(*digest)) {
            answer.outcome = Outcome::unavailable;
            continue;
        }
        Result offer{Outcome::newer, version, release_notes(*release)};
        // An unsigned release remains accessible on its official page. The
        // installer separately verifies the detached signature before launch.
        if (signature && !duplicate_signature && signature->string_at("state") == "uploaded" &&
            signature->string_at("browser_download_url") == expected + ".sig") {
            const auto length = signature->number_at("size").value_or(0);
            if (length == 128 || length == 129)
                offer.package = Package{digest->substr(7), static_cast<std::uint64_t>(bytes)};
        }
        return offer;
    }
    return answer;
}

std::optional<std::int64_t> decimal(std::string_view text) {
    if (text.empty() || text.find_first_not_of("0123456789") != text.npos) return {};
    std::int64_t value{};
    const auto end = text.data() + text.size();
    if (std::from_chars(text.data(), end, value).ec != std::errc{}) return {};
    return value;
}

std::chrono::seconds api_wait(const win::ReleaseResponse& response, std::int64_t now) {
    const bool empty = response.remaining == "0";
    if (response.status != 429 && !(response.status == 403 && (empty || !response.retry_after.empty())) &&
        !(response.status == 200 && empty)) return 0s;
    const auto until = empty ? decimal(response.reset).value_or(0) : 0;
    const auto wait = std::max(until - now, decimal(response.retry_after).value_or(0));
    return wait <= 0 ? 900s : std::chrono::seconds(std::min<std::int64_t>(wait, 86399) + 1);
}

bool listed(const std::string& body, const std::string& name) {
    if (body.size() > 65536 || body.find('\0') != body.npos) return false;
    std::string_view rest = body;
    bool found = false;
    while (!rest.empty()) {
        auto line = rest.substr(0, rest.find('\n'));
        rest.remove_prefix(std::min(rest.size(), line.size() + 1));
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (!line.ends_with(name)) continue;
        if (found || line.size() != 66 + name.size() || line.substr(64, 2) != "  ") return false;
        std::string hex(line.substr(0, 64));
        for (auto& c : hex) if (c >= 'A' && c <= 'F') c = static_cast<char>(c + ('a' - 'A'));
        if (!digest_valid("sha256:" + hex)) return false;
        found = true;
    }
    return found;
}

// A stable tag alone can be a Mac-only release. Check the Windows entry and file
// metadata at that same tag. Only the checksum list is downloaded.
Result latest(const UpdateServices& io, const CancelToken& token, const Version& current) {
    const auto deadline = io.now() + 15s;
    auto read = [&](const std::string& url, bool head) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - io.now()).count();
        if (token.cancelled() || left <= 0) return win::ReleaseResponse{};
        const int timeout = static_cast<int>(std::min<std::int64_t>(left, request_timeout_ms));
        auto response = io.get({url, win::ProxyMode::system, timeout, 65536, head, false}, token);
        if (token.cancelled() || !response.ok() || io.now() >= deadline || !std::isfinite(response.elapsed) ||
            response.elapsed < 0 || response.elapsed * 1000 >= timeout) return win::ReleaseResponse{};
        return response;
    };
    const auto redirect = read(std::string(links::kProjectUrl) + "/releases/latest", true);
    const auto prefix = release_page("");
    if (redirect.status != 302 || !redirect.location.starts_with(prefix)) return {};
    const auto version = redirect.location.substr(prefix.size());
    const auto number = parse_version(version);
    if (!number) return {};
    if (*number <= current) return {Outcome::current, {}};
    const auto base = std::string(links::kProjectUrl) + "/releases/download/v" + version + "/";
    const auto name = "SZUConnect-" + version + "-win-x64.exe";
    auto asset = [&](const std::string& file, bool head) {
        auto response = read(base + file, head);
        if (response.status == 302) {
            const auto& url = response.location;
            if (!url.starts_with("https://release-assets.githubusercontent.com/github-production-release-asset/") ||
                url.size() > 4096 || url.find_first_of("\\#\r\n\t ") != url.npos) return win::ReleaseResponse{};
            return read(url, head);
        }
        return response;
    };
    const auto sums = asset("SHA256SUMS.txt", false);
    if (sums.status != 200 || !listed(sums.body, name)) return {Outcome::unavailable, {}};
    const auto info = asset(name, true);
    const auto size = decimal(info.length).value_or(0);
    if (info.status != 200 || size <= 0 || size > 256 * 1024 * 1024) return {Outcome::unavailable, {}};
    return {Outcome::newer, version};
}

struct Preferences {
    bool automatic = true;
    bool notifications = false;
    std::string dismissed;
    std::string notified;

    std::string encode() const {
        auto data = json::Value::object();
        data.set("schema", json::Value::number(1));
        data.set("automatic", json::Value::boolean(automatic));
        data.set("notifications", json::Value::boolean(notifications));
        data.set("dismissed", json::Value::string(dismissed));
        data.set("notified", json::Value::string(notified));
        return json::serialize(data);
    }

    bool read(const UpdateServices& services) {
        std::string bytes;
        const auto status = services.read(bytes);
        if (status == win::Storage::ReadStatus::missing) return true;
        if (status != win::Storage::ReadStatus::ok) return false;
        const auto data = json::parse(bytes, {.max_depth = 2, .max_bytes = max_preferences_bytes,
            .reject_duplicate_keys = true, .max_object_members = 5, .max_values = 6});
        if (!data || !data->is_object() || data->size() != 5 || data->number_at("schema") != 1) return false;
        const auto enabled = data->bool_at("automatic");
        const auto alerts = data->bool_at("notifications");
        const auto hidden = data->string_at("dismissed");
        const auto shown = data->string_at("notified");
        if (!enabled || !alerts || !hidden || !shown ||
            (!hidden->empty() && !parse_version(*hidden)) || (!shown->empty() && !parse_version(*shown))) return false;
        *this = {*enabled, *alerts, *hidden, *shown};
        return true;
    }
};

UpdateServices native_services(HWND owner, bool isolated) {
    if (isolated) return {};
    auto storage = std::make_shared<win::Storage>();
    UpdateServices services{
        [] { return UpdateServices::Clock::now(); },
        [storage](std::string& data) { return storage->read(preferences_file, data); },
        [storage](const std::string& data) { return storage->write(preferences_file, data); },
        win::release_get,
        win::open_official_link,
        [owner] { PostMessageW(owner, kMsgUpdates, 0, 0); }
    };
    services.install = download_and_install;
    services.cleanup = cleanup_update_downloads;
    return services;
}

}  // namespace

struct UpdateService::Impl {
    UpdateServices services;
    const std::optional<Version> current;
    UpdateState state;
    Preferences prefs;
    std::wstring status;
    std::wstring storage_notice;
    bool unsaved = false;
    UpdateServices::Clock::time_point due{}, resume_api{}, reuse_until{};
    std::chrono::seconds retry{};
    std::thread worker;
    CancelToken token;
    Result result;
    std::optional<Package> package;
    std::string launched_version;
    bool install_success = false;
    std::atomic<bool> ready = false;
    bool background = false;
    bool announcement_eligible = false;

    Impl(UpdateServices io, bool isolated, const std::string& version)
        : services(std::move(io)), current(isolated ? std::nullopt : parse_version(version)) {
        if (!current) return;
        state.writable = prefs.read(services);
        if (!state.writable) {
            prefs.automatic = false;
            storage_notice = win::widen(copy::text("update.storageUnavailable"));
        }
        due = services.now() + 10s;
        sync();
    }

    ~Impl() {
        if (worker.joinable()) {
            token.cancel();
            worker.join();
        }
    }

    void sync() {
        state.notifications_enabled = prefs.notifications;
        state.updates_enabled = prefs.automatic;
        state.available = !state.version.empty();
        const bool offered = state.available && !state.installing && state.version != launched_version;
        state.can_install = offered && !state.checking && package.has_value() && services.install;
        state.announce = offered && announcement_eligible && prefs.automatic &&
            newer_than_marker(state.version, prefs.dismissed);
        state.notify = state.announce && !state.checking && newer_than_marker(state.version, prefs.notified);
        state.message = status;
        if (!storage_notice.empty()) {
            if (!state.message.empty()) state.message += L"\n";
            state.message += storage_notice;
        }
    }

    bool save(Preferences next, bool apply_on_failure, const char* failure = "update.storageFailed") {
        if (!state.writable) return false;
        if (!services.write(next.encode())) {
            if (apply_on_failure) {
                prefs = std::move(next);
                unsaved = true;
            }
            storage_notice = win::widen(copy::text(failure));
            sync();
            return false;
        }
        storage_notice.clear();
        unsaved = false;
        prefs = std::move(next);
        sync();
        return true;
    }

    bool begin(bool automatic) {
        if (!current) return false;
        if (worker.joinable()) {
            if (automatic || !state.background_checking || token.cancelled()) return false;
            background = state.background_checking = false;
            status.clear();
            sync();
            return true;
        }
        if (!automatic && services.now() < reuse_until) {
            sync();
            return true;
        }
        background = automatic;
        due = services.now() + 900s;
        token = CancelToken{};
        state.checking = true;
        state.background_checking = automatic;
        if (!automatic) status.clear();
        sync();
        try {
            worker = std::thread([this] {
                Result answer;
                try {
                    if (services.cleanup && !token.cancelled()) services.cleanup();
                    if (services.now() < resume_api) {
                        answer = latest(services, token, *current);
                    } else {
                        const win::HttpRequest request{feed_url, win::ProxyMode::system, request_timeout_ms, max_feed_bytes, false, false};
                        const auto response = services.get(request, token);
                        if (!token.cancelled() && response.ok()) {
                            const auto delay = api_wait(response, services.unix_seconds());
                            if (delay > 0s) resume_api = services.now() + delay;
                            answer = delay > 0s && response.status != 200
                                ? latest(services, token, *current) : newest(response, *current);
                        }
                    }
                } catch (...) {}
                result = std::move(answer);
                ready.store(true, std::memory_order_release);
                services.ready();
            });
        } catch (...) {
            state.checking = state.background_checking = false;
            state.version.clear();
            state.notes.clear();
            package.reset();
            ++state.offer_id;
            status = win::widen(copy::text("update.failed"));
            sync();
        }
        return true;
    }

    void installation_result(bool started) {
        state.installing = false;
        ++state.offer_id;
        if (started) launched_version = state.version;
        status = win::widen(copy::text(started ? "update.installStarted" : "update.installFailed"));
        sync();
    }

    bool install(const std::string& expected_version) {
        if (!state.can_install || expected_version != state.version || worker.joinable()) return false;
        if (state.notify) remember_version(false);
        token = CancelToken{};
        state.installing = true;
        status = win::widen(copy::text("update.installing"));
        sync();
        try {
            worker = std::thread([this, version = state.version, asset = *package] {
                bool started = false;
                try {
                    if (!token.cancelled()) started = services.install(version, asset.digest, asset.size, token);
                } catch (...) {}
                install_success = started;
                ready.store(true, std::memory_order_release);
                services.ready();
            });
        } catch (...) {
            installation_result(false);
            return false;
        }
        return true;
    }

    bool collect() {
        if (!ready.load(std::memory_order_acquire)) return false;
        worker.join();
        ready.store(false, std::memory_order_relaxed);
        if (state.installing) {
            installation_result(install_success);
            return true;
        }
        state.checking = state.background_checking = false;
        if (token.cancelled() || (background && !prefs.automatic)) {
            sync();
            return true;
        }
        const auto now = services.now();
        const bool failed = result.outcome == Outcome::failed || result.outcome == Outcome::unavailable;
        reuse_until = now + (failed ? 10s : 60s);
        retry = failed ? (retry == 0s ? 60s : std::min(retry * 2, 900s)) : 0s;
        due = now + (failed ? retry : 900s);
        ++state.offer_id;
        state.version = std::move(result.version);
        state.notes = std::move(result.notes);
        package = std::move(result.package);
        announcement_eligible = prefs.automatic;
        switch (result.outcome) {
        case Outcome::failed: status = win::widen(copy::text("update.failed")); break;
        case Outcome::unavailable: status = win::widen(copy::text("update.unverified")); break;
        case Outcome::current: status = win::widen(copy::text("update.latest")); break;
        case Outcome::newer:
            status = win::widen(copy::format("update.available", {{"version", state.version}}));
            break;
        }
        sync();
        if (!background && state.writable && state.available && newer_than_marker(state.version, prefs.dismissed))
            remember_version(false);
        return true;
    }

    bool remember_version(bool dismiss) {
        // A withdrawn release may reappear. Manual checks must not lower either saved version.
        if (!newer_than_marker(state.version, dismiss ? prefs.dismissed : prefs.notified)) return false;
        auto next = prefs;
        (dismiss ? next.dismissed : next.notified) = state.version;
        // Do not repeat the same notification during this run if storage becomes unavailable.
        return save(std::move(next), true, dismiss ? "update.dismissSessionOnly" : "update.storageFailed");
    }
};

UpdateService::UpdateService(HWND owner, bool isolated)
    : UpdateService(native_services(owner, isolated), isolated, kVersion) {}

UpdateService::UpdateService(UpdateServices services, bool isolated, std::string current_version)
    : impl_(std::make_unique<Impl>(std::move(services), isolated, current_version)) {}

UpdateService::~UpdateService() = default;

const UpdateState& UpdateService::state() const { return impl_->state; }

std::optional<unsigned> UpdateService::seconds_until_check() const {
    if (!state().updates_enabled || state().checking || state().installing) return std::nullopt;
    const auto remaining = impl_->due - impl_->services.now();
    return static_cast<unsigned>(std::max(1s, std::chrono::ceil<std::chrono::seconds>(remaining)).count());
}

bool UpdateService::tick(bool online) {
    if (collect()) return true;
    return online && impl_->state.updates_enabled && !impl_->state.checking && !impl_->state.installing &&
        impl_->services.now() >= impl_->due && impl_->begin(true);
}

bool UpdateService::check() { return impl_->begin(false); }
bool UpdateService::install(const std::string& expected_version) { return impl_->install(expected_version); }
bool UpdateService::collect() { return impl_->collect(); }

bool UpdateService::set_notifications(bool enabled) {
    if (!state().writable) return false;
    if (enabled == impl_->prefs.notifications && !impl_->unsaved) return true;
    auto next = impl_->prefs;
    next.notifications = enabled;
    return impl_->save(std::move(next), !enabled, enabled ? "update.storageFailed" : "update.sessionOnly");
}

bool UpdateService::set_updates(bool enabled) {
    if (!state().writable) return false;
    if (enabled == impl_->prefs.automatic && !impl_->unsaved) return true;
    auto next = impl_->prefs;
    next.automatic = enabled;
    // Retain manual access, but an opt-in must wait for a new response before announcing.
    if (!enabled) impl_->announcement_eligible = false;
    const bool saved = impl_->save(std::move(next), !enabled, enabled ? "update.storageFailed" : "update.sessionOnly");
    if (saved && enabled) impl_->due = std::max(impl_->due, impl_->services.now() + 10s);
    if (!enabled && state().background_checking) {
        impl_->state.background_checking = false;
        impl_->token.cancel();
    }
    return saved;
}

bool UpdateService::mark_notified() { return state().notify && impl_->remember_version(false); }
bool UpdateService::dismiss() { return state().announce && !state().checking && impl_->remember_version(true); }

bool UpdateService::open_release() {
    if (!state().available || state().checking || state().installing || !parse_version(state().version)) return false;
    const auto version = state().version;
    bool opened = false;
    try { opened = impl_->services.open(release_page(version)); }
    catch (...) {}
    if (state().version != version || state().checking || state().installing) return opened;
    impl_->status = opened ? win::widen(copy::format("update.available", {{"version", version}}))
                           : win::widen(copy::text("update.openFailed"));
    impl_->sync();
    if (opened) mark_notified();
    return opened;
}

}  // namespace szu::app

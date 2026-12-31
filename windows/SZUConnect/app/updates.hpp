#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "szu/win/release_http.hpp"
#include "szu/win/system.hpp"

namespace szu::app {

inline constexpr UINT kMsgUpdates = WM_APP + 24;

struct UpdateState {
    bool notifications_enabled = false;
    bool updates_enabled = false;
    bool checking = false;
    bool background_checking = false;
    bool available = false;
    bool announce = false;
    bool notify = false;
    bool writable = false;
    std::wstring message;
    std::string version;
    std::wstring notes;
    bool installing = false;
    bool can_install = false;
    std::uint64_t offer_id = 0;
};

struct UpdateServices {
    using Clock = std::chrono::steady_clock;
    std::function<Clock::time_point()> now;
    std::function<win::Storage::ReadStatus(std::string&)> read;
    std::function<bool(const std::string&)> write;
    std::function<win::ReleaseResponse(const win::HttpRequest&, const CancelToken&)> get;
    std::function<bool(const std::string&)> open;
    std::function<void()> ready;
    std::function<std::int64_t()> unix_seconds = [] {
        return std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    };
    std::function<bool(const std::string&, const std::string&, std::uint64_t, const CancelToken&)> install{};
    std::function<void()> cleanup{};
};

// The main window owns the service. Checks and explicitly requested installs
// share a single background worker, with completion delivered through collect().
class UpdateService {
public:
    UpdateService(HWND owner, bool isolated);
    UpdateService(UpdateServices services, bool isolated, std::string current_version);
    ~UpdateService();
    UpdateService(const UpdateService&) = delete;
    UpdateService& operator=(const UpdateService&) = delete;

    const UpdateState& state() const;
    std::optional<unsigned> seconds_until_check() const;
    bool tick(bool online);
    bool check();
    bool install(const std::string& expected_version);
    bool collect();
    bool set_notifications(bool enabled);
    bool set_updates(bool enabled);
    bool mark_notified();
    bool dismiss();
    bool open_release();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace szu::app

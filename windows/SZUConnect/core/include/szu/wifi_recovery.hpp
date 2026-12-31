// Optional association only. SSIDs are local candidate names, never authentication evidence.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include "szu/engine.hpp"
#include "szu/netlabels.hpp"

namespace szu::wifi {
struct Network {
    std::string id, ssid, display_name;
    std::optional<double> valid_until = std::nullopt;
    // Per-selection, never serialized. A worker can only raise this restriction.
    std::shared_ptr<std::atomic_bool> protected_seen = {};
    // The scheduler may shorten a running request, never renew it in place.
    std::shared_ptr<std::atomic<double>> live_until = {};
    bool authorized(double now) const {
        return (!valid_until || now <= *valid_until) && (!live_until || now <= live_until->load());
    }
    bool valid() const;
    bool operator==(const Network& other) const {
        return id == other.id && ssid == other.ssid && display_name == other.display_name && valid_until == other.valid_until;
    }
};
struct Preferences {
    bool auto_join = false, power_on = false;
    std::set<std::string> excluded;
    // Mac schema-1 legacy allowlist is honored until a complete remembered context is available.
    std::optional<std::map<std::string, std::string>> legacy_selections;
    std::map<std::string, std::string> manual_names;
    static std::optional<Preferences> decode(const std::string&);
    std::optional<std::string> encode() const;
    bool selected(const Network&) const;
    bool migrate(const std::vector<Network>&);
};
std::vector<Network> candidates(const std::vector<MemoryRecord>&, const NetworkLabels&, const Preferences&, double now);
// An unsaved OPEN/NONE profile. The display name exactly matches the original SSID.
std::optional<std::string> temporary_open_profile(const std::string& ssid);
enum class PhysicalState { connected, disconnected, unknown, busy };
enum class Result { cancelled, alreadyConnected, notFound, wifiOff, poweredOn, joined,
                    systemConnectionRequired, permissionRequired, noSelection, unavailable, connectionUnclear, failed, busy };
std::string_view status_key(Result);
struct ScanCandidate {
    std::string ssid, interface_key;
    int signal = 0;
    bool open = false;
    bool saved_profile = false, protected_network = false;
    std::optional<double> valid_until = std::nullopt;
    std::shared_ptr<std::atomic<double>> live_until = {};
};
struct ScanResult { Result result = Result::notFound; std::vector<ScanCandidate> networks; };
class Radio {
public:
    virtual ~Radio() = default;
    virtual double wall_now() const;
    virtual PhysicalState physical_state() = 0;
    virtual std::optional<bool> power_state() = 0;
    virtual Result power_on(const CancelToken&) = 0;
    virtual void set_protection_targets(const std::vector<Network>&) {}
    virtual ScanResult scan(const std::string&, const CancelToken&) = 0;
    virtual Result associate_open(const ScanCandidate&, const CancelToken&) = 0;
    virtual bool protected_at_recheck() const { return false; }
    virtual Result associate_profile(const ScanCandidate&, const CancelToken&) { return Result::systemConnectionRequired; }
};
Result recover(Radio&, const std::vector<Network>&, bool allow_power_on, const CancelToken&);
// Thread-confined scheduling state. Cancellation is a separate shared token, so a UI opt-out
// remains visible to a blocking platform scan immediately.
class Schedule {
public:
    struct Request { std::vector<Network> networks; bool power_on; CancelToken token; };
    struct Admission {
        std::optional<Request> request;
        std::optional<std::uint64_t> power_check;
    };
    void update(std::vector<Network> selected, bool enabled, bool power_on,
                bool allow_recovery, bool has_physical, bool sleeping);
    bool ready(double now) const;
    bool power_check_due(double now) const;
    Admission begin_queued(std::uint64_t revision, double now, bool manual_retry);
    std::optional<std::uint64_t> begin_power_check(double now);
    bool observe_power_on(std::uint64_t revision, double now);
    std::optional<Request> begin(double now, bool manual_retry = false);
    void finish(Result, double now);
    void cancel();
    bool cancel_search(double now);
    bool can_retry() const;
    bool can_search_once() const;
    std::optional<Request> begin_once(std::uint64_t revision);
    std::string status() const;
    std::uint64_t revision() const { return revision_; }
    bool active() const { return active_; }
private:
    bool eligible() const;
    std::optional<Request> claim();
    std::vector<Network> selected_;
    struct Selection {
        std::shared_ptr<std::atomic_bool> seen;
        std::shared_ptr<std::atomic<double>> until;
    };
    std::map<std::pair<std::string, std::string>, Selection> protection_;
    bool enabled_ = false, power_on_ = false, allowed_ = false, physical_ = true, sleeping_ = false, active_ = false;
    unsigned failures_ = 0, busy_count_ = 0;
    std::uint64_t revision_ = 0;
    double next_ = 0;
    std::optional<double> retry_after_cancel_;
    double power_check_at_ = 0;
    CancelToken token_;
    std::optional<Result> result_;
};
} // namespace szu::wifi

#pragma once

#include "controller.hpp"
#include "link_motion.hpp"

namespace szu::app {

struct CompactAction {
    std::string action;
    std::string action_label;
};

struct CompactRevision {
    std::uint64_t epoch = 0, report = 0, system = 0, context = 0, discovery = 0, wifi = 0, credentials = 0, check = 0, trust = 0;
    bool operator==(const CompactRevision&) const = default;
};

struct CompactStatus {
    std::string headline, tone, detail, action, action_label, tray_state;
    std::wstring network, subtitle;
    std::wstring question, explanation, secondary, elapsed;
    std::vector<CompactAction> actions;
    std::optional<double> checked_at;
    std::optional<double> subtitle_refresh;
    motion::LineInput line;
    CompactRevision revision;
    bool auto_checked = false, auto_enabled = false, auto_needs_account = false;
    bool refresh_enabled = false, cancel = false, system_only = false;
    bool dual = false, asking = false, protected_online = false, auto_paused = false;

    bool offers(std::string_view command) const;
};

inline bool compact_user_pause(const EngineSnapshot& s) {
    if (s.holds.size() != 1) return false;
    const auto& hold = s.holds.front();
    return hold.reason == HoldReason::userPaused && hold.origin == HoldOrigin::user &&
        !hold.area && !hold.generation && !hold.epoch;
}

bool compact_fresh(std::optional<double> stamp, double now = AppController::wall_now());
std::wstring compact_elapsed(std::optional<double> stamp, double now = AppController::wall_now());
std::optional<double> compact_minute_boundary(std::optional<double> stamp, double now = AppController::wall_now());
bool compact_can_preflight(const AppController& app, const EngineSnapshot& snapshot,
                           double now = AppController::wall_now());
bool compact_can_force(const AppController& app, const EngineSnapshot& snapshot);
std::optional<double> compact_next_expiry(const AppController& app, double now = AppController::wall_now());
CompactStatus compact_status(const AppController& app, const EngineSnapshot& snapshot,
                             const status::Presentation& presentation, double now = AppController::wall_now(),
                             std::optional<std::uint64_t> declined = std::nullopt);

}  // namespace szu::app

#include "szu/engine.hpp"

#include <algorithm>
#include <utility>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include "szu/json.hpp"

#include "../generated/shared_copy.hpp"

namespace szu {

// ---------------- CancelToken ----------------
struct CancelToken::State {
    std::mutex mutex;
    std::condition_variable changed;
    bool cancelled = false;
    std::uint64_t next = 1;
    std::vector<std::pair<std::uint64_t, std::function<void()>>> callbacks;
};

CancelToken::CancelToken() : state_(std::make_shared<State>()) {}

void CancelToken::cancel() const {
    std::vector<std::pair<std::uint64_t, std::function<void()>>> callbacks;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->cancelled) return;
        state_->cancelled = true;
        callbacks.swap(state_->callbacks);
    }
    state_->changed.notify_all();
    for (auto& entry : callbacks) entry.second();
}

bool CancelToken::cancelled() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->cancelled;
}

bool CancelToken::wait_for(double seconds) const {
    std::unique_lock<std::mutex> lock(state_->mutex);
    return state_->changed.wait_for(lock, std::chrono::duration<double>(seconds), [this] { return state_->cancelled; });
}

std::uint64_t CancelToken::on_cancel(std::function<void()> fn) const {
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (!state_->cancelled) {
            const std::uint64_t id = state_->next++;
            state_->callbacks.emplace_back(id, std::move(fn));
            return id;
        }
    }
    fn();
    return 0;
}

void CancelToken::remove(std::uint64_t id) const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    auto& cbs = state_->callbacks;
    cbs.erase(std::remove_if(cbs.begin(), cbs.end(), [&](const auto& e) { return e.first == id; }), cbs.end());
}

// ---------------- names ----------------
std::string_view to_string(EngineStatus value) {
    switch (value) {
        case EngineStatus::idle: return "idle";
        case EngineStatus::checking: return "checking";
        case EngineStatus::discovering: return "discovering";
        case EngineStatus::loggingIn: return "loggingIn";
        case EngineStatus::verifying: return "verifying";
        case EngineStatus::online: return "online";
        case EngineStatus::offline: return "offline";
        case EngineStatus::confirming: return "confirming";
        case EngineStatus::paused: return "paused";
        case EngineStatus::coolingDown: return "coolingDown";
        case EngineStatus::unconfirmed: return "unconfirmed";
        case EngineStatus::needsTrust: return "needsTrust";
        case EngineStatus::needsAccount: return "needsAccount";
        case EngineStatus::accepted: return "accepted";
        case EngineStatus::rejected: return "rejected";
        case EngineStatus::uncertain: return "uncertain";
        case EngineStatus::security: return "security";
        case EngineStatus::unavailable: return "unavailable";
        case EngineStatus::cancelled: return "cancelled";
        case EngineStatus::noNetwork: return "noNetwork";
        case EngineStatus::sleeping: return "sleeping";
    }
    return "idle";
}

std::string_view to_string(AutoLoginState value) {
    switch (value) {
        case AutoLoginState::off: return "off";
        case AutoLoginState::needsAccount: return "needsAccount";
        case AutoLoginState::paused: return "paused";
        case AutoLoginState::needsTrust: return "needsTrust";
        case AutoLoginState::coolingDown: return "coolingDown";
        case AutoLoginState::limited: return "limited";
        case AutoLoginState::ready: return "ready";
        case AutoLoginState::awaitingProof: return "awaitingProof";
    }
    return "off";
}

std::string mask_account(const std::string& account) {
    const bool ascii = std::all_of(account.begin(), account.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
    if (!ascii || account.size() <= 4) return "••••";
    return account.substr(0, 2) + "••••" + account.substr(account.size() - 2);
}

namespace {
std::optional<CampusPortalHint> physical_hint(const EndpointResult& endpoint) {
    return endpoint.state == EndpointState::redirect ? endpoint.campus_area_hint : std::nullopt;
}
bool needs_fast_recheck(const ConnectivityReport& report) {
    if (report.complete_result == CompleteCheckResult::cancelled ||
        report.apple.state == EndpointState::cancelled || report.microsoft.state == EndpointState::cancelled) return false;
    return (physical_hint(report.apple) && report.apple.authentication_required) ||
           (physical_hint(report.microsoft) && report.microsoft.authentication_required) ||
           (!report.online() && (report.apple.state == EndpointState::unexpectedResponse ||
                                 report.microsoft.state == EndpointState::unexpectedResponse) &&
            report.apple.state != EndpointState::notCompleted && report.microsoft.state != EndpointState::notCompleted);
}

bool matches_lost_session(const ConnectivityReport& report, CampusArea target) {
    if (!needs_fast_recheck(report)) return false;
    const auto hint = target == CampusArea::teaching ? CampusPortalHint::teaching : CampusPortalHint::dormitory;
    bool requires_login = false;
    for (const auto* endpoint : {&report.apple, &report.microsoft}) {
        if (endpoint->state != EndpointState::redirect) continue;
        if (physical_hint(*endpoint) != hint || !endpoint->authentication_required) return false;
        requires_login = true;
    }
    if (requires_login) return true;
    return !report.apple.campus_area_hint && !report.microsoft.campus_area_hint &&
           (report.apple.state == EndpointState::tls || report.apple.state == EndpointState::timeout) &&
           report.microsoft.state == EndpointState::unexpectedResponse && !report.microsoft.unexpected_http_error;
}

CampusArea discovery_scope(CampusArea choice, const ConnectivityReport& report, bool bound, bool prefer_teaching) {
    if (choice == CampusArea::teaching) return CampusArea::teaching;
    if (choice == CampusArea::dormitory) return CampusArea::dormitory;
    const bool teaching = bound && (physical_hint(report.apple) == CampusPortalHint::teaching ||
        physical_hint(report.microsoft) == CampusPortalHint::teaching);
    const bool dormitory = bound && (physical_hint(report.apple) == CampusPortalHint::dormitory ||
        physical_hint(report.microsoft) == CampusPortalHint::dormitory);
    // A current teaching-only candidate needs HTTPS identity, not an unrelated
    // dormitory timeout. Explicit dormitory and conflicting hints still read both.
    if (dormitory) return CampusArea::dormitory;
    return teaching || prefer_teaching ? CampusArea::teaching : CampusArea::automatic;
}
bool refresh_selection_hints(CampusArea area, const ConnectivityReport& report) {
    return area == CampusArea::automatic && (physical_hint(report.apple) || physical_hint(report.microsoft));
}
std::string area_text(std::optional<CampusArea> area) {
    if (!area) return std::string(copy::text("hold.area.all"));
    return std::string(copy::text(*area == CampusArea::dormitory ? "hold.area.dormitory" : "hold.area.teaching"));
}
}  // namespace

// ---------------- engine ----------------
ConnectionEngine::ConnectionEngine(ConnectionService& service, Hooks hooks, bool read_only_session)
    : service_(service), hooks_(std::move(hooks)), read_only_(read_only_session) {
    if (!hooks_.now) hooks_.now = [] { return 0.0; };
    if (!hooks_.wall_now) hooks_.wall_now = hooks_.now;
    if (!hooks_.sleep) hooks_.sleep = [](double) {};
}

void ConnectionEngine::emit(std::string text) {
    pending_events_.push_back(std::move(text));
    pending_change_ = true;
}

void ConnectionEngine::flush() {
    std::vector<std::string> events;
    bool changed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (recovery_initialized_ && !persist_recovery_locked()) {
            pending_change_ = true;
        }
        events.swap(pending_events_);
        changed = pending_change_ || !events.empty();
        pending_change_ = false;
    }
    if (hooks_.event)
        for (const auto& e : events) hooks_.event(e);
    if (changed && hooks_.changed) hooks_.changed();
}

void ConnectionEngine::configure(MonitoringMode mode, CampusArea area, ProbeMode probe, std::optional<Credentials> saved) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if ((area_ != area && policy_.busy()) || policy_.active_kind() == OperationKind::automatic ||
            (mode != MonitoringMode::recover && automatic_campus_verification_operation_)) cancel_locked(false);
        if (area_ != area || (mode_ == MonitoringMode::recover && mode != MonitoringMode::recover))
            invalidate_campus_service_locked();
        completed_automatic_id_ = 0;
        mode_ = mode;
        area_ = area;
        probe_mode_ = probe;
        session_audit_after_.reset();
        saved_ = std::move(saved);
        if (saved_ && !saved_->complete()) saved_.reset();
        draft_ = saved_.value_or(Credentials{});
        ++draft_revision_;
        generation_ = saved_ ? 1 : 0;
        reset_partial_episode_locked();
        policy_.automatic_enabled = mode_ != MonitoringMode::manual;
        pending_change_ = true;
    }
    flush();
}

// Durable holds never store network identity or credentials. Candidate epoch holds expire at restart.
bool ConnectionEngine::restore_recovery(const std::optional<std::string>& journal) {
    std::lock_guard<std::mutex> lock(mutex_);
    recovery_initialized_ = true;
    recovery_repairable_ = false;
    invalidate_early_locked();
    tls_hold_.reset();
    last_recovery_journal_.reset();
    last_recovery_json_.clear();
    if (!journal) return true;
    auto fail = [&] {
        recovery_write_blocked_ = true; pending_change_ = true;
        return false;
    };
    json::ParseError error;
    const auto value = json::parse(*journal, {.max_depth = 12, .max_bytes = 65536, .reject_duplicate_keys = true}, error);
    if (!value) {
        recovery_repairable_ = error == json::ParseError::syntax;
        return fail();
    }
    if (!value->is_object() || value->number_at("schema") != 1) return fail();
    for (const auto& key : value->keys())
        if (key != "schema" && key != "generation" && key != "holds" && key != "teachingTLS" &&
            key != "notBefore" && key != "repairPending") return fail();
    const auto generation = value->number_at("generation");
    const auto* entries = value->find("holds");
    if (!generation || *generation < 0 || *generation > 9007199254740991.0 || std::floor(*generation) != *generation ||
        !entries || !entries->is_array() || entries->size() > 32) return fail();
    std::vector<Hold> loaded;
    for (const auto& entry : entries->items()) {
        if (!entry.is_object()) return fail();
        for (const auto& key : entry.keys())
            if (key != "reason" && key != "origin" && key != "area" && key != "generation") return fail();
        const auto reason = entry.number_at("reason"), origin = entry.number_at("origin");
        if (!reason || *reason < 0 || *reason > 3 || std::floor(*reason) != *reason ||
            !origin || *origin < 0 || *origin > 3 || std::floor(*origin) != *origin) return fail();
        Hold hold; hold.reason = static_cast<HoldReason>(static_cast<int>(*reason));
        hold.origin = static_cast<HoldOrigin>(static_cast<int>(*origin));
        if (const auto* area = entry.find("area")) {
            if (!area->is_string() || (area->as_string() != "teaching" && area->as_string() != "dormitory")) return fail();
            hold.area = area->as_string() == "teaching" ? CampusArea::teaching : CampusArea::dormitory;
        }
        if (const auto* gen = entry.find("generation")) {
            if (!gen->is_number() || gen->as_number() < 0 || gen->as_number() > 9007199254740991.0 ||
                std::floor(gen->as_number()) != gen->as_number()) return fail();
            hold.generation = static_cast<std::uint64_t>(gen->as_number());
        }
        if ((hold.generation && *hold.generation != static_cast<std::uint64_t>(*generation)) ||
            (hold.reason != HoldReason::credentials && (hold.area || hold.generation))) return fail();
        loaded.push_back(hold);
    }
    std::optional<double> deadline;
    if (const auto* date = value->find("notBefore")) {
        if (!date->is_number() || !std::isfinite(date->as_number())) return fail();
        deadline = std::min(date->as_number(), hooks_.wall_now() + 90);
    }
    if (value->find("repairPending")) {
        if (value->bool_at("repairPending") != true || !deadline || value->find("teachingTLS") ||
            std::none_of(loaded.begin(), loaded.end(), [](const Hold& h) {
                return h.reason == HoldReason::security && h.origin == HoldOrigin::global;
            })) return fail();
        recovery_repaired_ = true;
    }
    if (const auto* source = value->find("teachingTLS")) {
        if (!source->is_object() || source->keys().size() != 3 || source->number_at("schema") != 1 ||
            source->number_at("generation") != generation || *generation < 1 || loaded.size() != 1 ||
            loaded.front().reason != HoldReason::security || loaded.front().origin != HoldOrigin::global ||
            loaded.front().area || loaded.front().generation) return fail();
        const auto memory = source->string_at("memory");
        if (!memory || memory->size() != 64 || memory->find_first_not_of("0123456789abcdef") != std::string::npos)
            return fail();
        tls_hold_ = TlsHold{*memory, static_cast<std::uint64_t>(*generation)};
    }
    generation_ = static_cast<std::uint64_t>(*generation);
    for (const auto& hold : loaded) policy_.add(hold);
    if (deadline) {
        policy_.restore_cooldown(*deadline - hooks_.wall_now(), now());
        recovery_deadline_wall_ = deadline;
    }
    last_recovery_json_ = *journal;
    return true;
}

bool ConnectionEngine::repair_recovery(const std::function<bool(const std::string&)>& replace) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!replace || !hooks_.persist_recovery || read_only_ || sleeping_ || policy_.busy() || !recovery_initialized_ ||
        !recovery_write_blocked_ || !recovery_repairable_ || recovery_submission_pending_ ||
        !policy_.holds().empty() || tls_hold_ || recovery_deadline_wall_) return false;
    const double wall = hooks_.wall_now();
    if (!std::isfinite(wall)) return false;
    policy_.add({HoldReason::security, std::nullopt, std::nullopt, std::nullopt, HoldOrigin::global, {}});
    recovery_repaired_ = true;
    recovery_deadline_wall_ = wall + ConnectionPolicy::kCooldownSeconds;
    if (!persist_recovery_locked(true, replace)) {
        policy_.remove_sole_security_hold();
        recovery_repaired_ = false;
        recovery_deadline_wall_.reset();
        return false;
    }
    policy_.restore_cooldown(ConnectionPolicy::kCooldownSeconds, now());
    recovery_write_blocked_ = recovery_repairable_ = false;
    offer_forced_login_ = false;
    ++draft_revision_;
    pending_change_ = true;
    return true;
}

bool ConnectionEngine::persist_recovery_locked(bool require_write,
        const std::function<bool(const std::string&)>& replace) {
    if (read_only_) return true;
    if (!hooks_.persist_recovery) return true; // In-memory test engines do not use storage.
    auto fail = [&] {
        recovery_write_failed_ = true;
        invalidate_early_locked();
        last_recovery_journal_.reset();
        last_recovery_json_.clear();
        return false;
    };
    if (!recovery_initialized_ || (recovery_write_blocked_ && !replace)) return fail();
    const auto write = [this, &replace](const std::string& data) {
        try { return replace ? replace(data) : hooks_.persist_recovery(data); }
        catch (...) { return false; }
    };
    RecoveryJournal journal{generation_, recovery_deadline_wall_, {}};
    journal.repaired = recovery_repaired_;
    bool uncertain = false;
    for (const auto& hold : policy_.holds()) {
        if (hold.epoch) continue;
        journal.holds.push_back({hold.reason, hold.origin, hold.area, hold.generation});
        uncertain = uncertain || hold.reason == HoldReason::uncertain;
    }
    if (recovery_submission_pending_ && !uncertain)
        journal.holds.push_back({HoldReason::uncertain, HoldOrigin::global, std::nullopt, std::nullopt});
    if (tls_hold_ && tls_hold_->account == generation_ && policy_.holds().size() == 1 &&
        journal.holds.size() == 1 && journal.holds.front().reason == HoldReason::security &&
        journal.holds.front().origin == HoldOrigin::global && !journal.holds.front().area && !journal.holds.front().generation)
        journal.teaching_tls = tls_hold_->memory;
    if (last_recovery_journal_ == journal) {
        if (require_write && !write(last_recovery_json_)) return fail();
        return true;
    }
    json::Value value = json::Value::object(), entries = json::Value::array();
    value.set("schema", json::Value::number(1));
    value.set("generation", json::Value::number(static_cast<double>(journal.generation)));
    for (const auto& hold : journal.holds) {
        json::Value entry = json::Value::object();
        entry.set("reason", json::Value::number(static_cast<int>(hold.reason)));
        entry.set("origin", json::Value::number(static_cast<int>(hold.origin)));
        if (hold.area) entry.set("area", json::Value::string(std::string(to_string(*hold.area))));
        if (hold.generation) entry.set("generation", json::Value::number(static_cast<double>(*hold.generation)));
        entries.push(std::move(entry));
    }
    value.set("holds", std::move(entries));
    if (journal.repaired) value.set("repairPending", json::Value::boolean(true));
    if (journal.teaching_tls) {
        // Record only the origin of this pause. Successful checks and approval never survive restart.
        json::Value source = json::Value::object();
        source.set("schema", json::Value::number(1));
        source.set("generation", json::Value::number(static_cast<double>(journal.generation)));
        source.set("memory", json::Value::string(*journal.teaching_tls));
        value.set("teachingTLS", std::move(source));
    }
    if (journal.not_before) value.set("notBefore", json::Value::number(*journal.not_before));
    const auto data = json::serialize(value);
    if ((require_write || data != last_recovery_json_) && !write(data)) return fail();
    last_recovery_json_ = data;
    last_recovery_journal_ = std::move(journal);
    recovery_write_failed_ = false;
    return true;
}

void ConnectionEngine::set_mode(MonitoringMode mode) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (mode_ == mode) return;
        invalidate_early_locked();
        if (policy_.active_kind() == OperationKind::automatic ||
            (mode != MonitoringMode::recover && automatic_campus_verification_operation_)) cancel_locked(false);
        if (mode != MonitoringMode::recover) invalidate_campus_service_locked();
        completed_automatic_id_ = 0;
        mode_ = mode;
        session_audit_after_.reset();
        consecutive_partial_ = 0;
        consecutive_transport_passes_ = 0;
        policy_.automatic_enabled = mode != MonitoringMode::manual;
        emit(copy::format("event.modeChanged", {{"mode", std::string(copy::text("mode." + std::string(to_string(mode)) + ".title"))}}));
    }
    flush();
}

void ConnectionEngine::set_area(CampusArea area) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (area_ == area) return;
        invalidate_early_locked();
        if (policy_.busy()) cancel_locked(false);
        invalidate_campus_service_locked();
        completed_automatic_id_ = 0;
        area_ = area;
        session_audit_after_.reset();
        consecutive_partial_ = 0;
        consecutive_transport_passes_ = 0;
        last_discovery_.reset();
        last_routing_.reset();
        conflicting_campus_hints_ = false;
        pending_change_ = true;
    }
    flush();
}

void ConnectionEngine::set_probe_mode(ProbeMode mode) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (probe_mode_ != mode) {
            invalidate_early_locked();
            consecutive_partial_ = 0;
            consecutive_transport_passes_ = 0;
            session_audit_after_.reset();
        }
        probe_mode_ = mode;
        if (mode == ProbeMode::quick) full_check_pending_ = false;
        pending_change_ = true;
    }
    flush();
}

void ConnectionEngine::reset_partial_confirmation() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        invalidate_early_locked();
        if (policy_.busy()) cancel_locked(false);
        consecutive_partial_ = 0;
        consecutive_transport_passes_ = 0;
        offer_forced_login_ = false;
        last_report_.reset();
        checked_at_.reset();
        pending_change_ = true;
    }
    flush();
}

void ConnectionEngine::set_draft(const Credentials& draft) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        draft_ = draft;
        ++draft_revision_;
        pending_change_ = true;
    }
    flush();
}

void ConnectionEngine::revert_draft() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        draft_ = saved_.value_or(Credentials{});
        ++draft_revision_;
        pending_change_ = true;
    }
    flush();
}

ConnectionEngine::SaveResult ConnectionEngine::save_draft() {
    SaveResult result;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Credentials candidate{trim(draft_.account), draft_.password};
        if (read_only_ || !candidate.complete()) {
            result = SaveResult::invalid;
        } else if (saved_ && *saved_ == candidate) {
            if (draft_ != candidate) ++draft_revision_;
            draft_ = candidate;
            result = SaveResult::unchanged;
        } else if (hooks_.persist_credentials && !hooks_.persist_credentials(candidate)) {
            result = SaveResult::failed;
        } else {
            if (policy_.active_kind() == OperationKind::automatic) {
                cancel_locked(false);
                if (recovery_submission_pending_) status_ = EngineStatus::uncertain;
                else if (status_ == EngineStatus::verifying) status_ = EngineStatus::accepted;
            }
            saved_ = candidate;
            draft_ = candidate;
            ++draft_revision_;
            completed_automatic_id_ = 0;
            const bool credential_pause = status_ == EngineStatus::paused && pause_reason_locked() == HoldReason::credentials;
            generation_ += 1;
            policy_.credentials_changed(generation_);
            reset_partial_episode_locked();
            if ((status_ == EngineStatus::rejected || credential_pause) && policy_.holds().empty() &&
                !policy_.busy() && !recovery_write_blocked_ && !recovery_write_failed_ && !recovery_submission_pending_)
                status_ = online_ ? EngineStatus::online :
                    (cooldown_remaining_locked() ? EngineStatus::coolingDown : EngineStatus::idle);
            emit(copy::format("event.saved", {{"store", std::string(copy::text("app.store"))}}));
            result = SaveResult::saved;
        }
        pending_change_ = true;
    }
    flush();
    return result;
}

bool ConnectionEngine::delete_account() {
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (read_only_) return false;
        cancel_locked(false);
        draft_ = {};
        ++draft_revision_;
        removed = hooks_.erase_credentials && hooks_.erase_credentials();
        if (removed) {
            saved_.reset();
            ++generation_;
            policy_.credentials_changed(generation_);
            reset_partial_episode_locked();
            offer_forced_login_ = false;
            status_ = online_ ? EngineStatus::online : EngineStatus::needsAccount;
            emit(std::string(copy::text("account.deleted")));
        } else {
            policy_.pause_by_user();
            status_ = EngineStatus::paused;
            emit(std::string(copy::text("account.deleteFailed")));
        }
        pending_change_ = true;
    }
    flush();
    return removed;
}

void ConnectionEngine::pause_auto_login() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (policy_.active_kind() == OperationKind::automatic) cancel_locked(false);
        policy_.pause_by_user();
        emit(std::string(copy::text("event.paused")));
        invalidate_early_locked();
    }
    flush();
}

bool ConnectionEngine::resume_auto_login() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (read_only_ || sleeping_ || policy_.busy() || mode_ != MonitoringMode::recover ||
            !saved_ || draft_ != *saved_ || recovery_write_blocked_ || recovery_write_failed_ ||
            recovery_submission_pending_ || !policy_.resume()) return false;
        if (recovery_initialized_ && !persist_recovery_locked()) {
            policy_.pause_by_user();
            pending_change_ = true;
            return false;
        }
        emit(std::string(copy::text("event.resumed")));
    }
    flush();
    return true;
}

std::optional<std::string> ConnectionEngine::teaching_memory_token_locked() const {
    if (!memory_ok_ || memory_unreadable_ || memory_write_failed_ || !requires_physical_binding_ ||
        !authentication_route_ || multiple_physical_ || descriptors_.size() != 1) return std::nullopt;
    const double wall = hooks_.wall_now();
    if (!std::isfinite(wall)) return std::nullopt;
    const auto& physical = authentication_route_->descriptor;
    const auto matches = memory_.matching_ids({physical}, wall);
    if (matches.size() != 1 || suppressed_.count(matches.front())) return std::nullopt;
    for (const auto& record : memory_.records()) {
        if (record.id != matches.front() || !record.proof_teaching || record.area != "teaching" ||
            record.created > wall || record.verified > wall || wall >= record.verified + NetworkMemory::kExpirySeconds)
            continue;
        return sha256_hex("teachingTLS-v1/" + physical.kind + "/" + record.id + "/" +
            std::to_string(std::floor(record.created)));
    }
    return std::nullopt;
}

bool ConnectionEngine::can_recheck_tls_locked() const {
    if (!tls_hold_ || read_only_ || sleeping_ || mode_ != MonitoringMode::recover ||
        policy_.holds().size() != 1 || policy_.holds().front().reason != HoldReason::security ||
        policy_.holds().front().origin != HoldOrigin::global || recovery_submission_pending_ ||
        recovery_write_failed_ || recovery_write_blocked_ || !saved_ || draft_ != *saved_ ||
        tls_hold_->account != generation_ ||
        multiple_physical_ || area_ == CampusArea::dormitory || !can_verify_campus_locked()) return false;
    return teaching_memory_token_locked() == tls_hold_->memory;
}

bool ConnectionEngine::can_release_tls_locked() const {
    if (!can_recheck_tls_locked() || !tls_hold_->verified_at ||
        tls_hold_->context != campus_service_context_locked() ||
        tls_hold_->discovery != discovery_revision_ || tls_hold_->draft != draft_revision_ ||
        !last_discovery_ || last_discovery_->teaching != Discovery::confirmed ||
        last_discovery_->issue != CampusVerificationIssue::none || conflicting_campus_hints_ ||
        !last_routing_ || last_routing_->decision != RoutingDecision::selected ||
        last_routing_->choice != CampusArea::teaching ||
        required_campus_verification_locked() != Discovery::confirmed) return false;
    const double age = now() - *tls_hold_->verified_at;
    return age >= 0 && age < 300;
}

bool ConnectionEngine::release_tls_hold(const EngineSnapshot& before) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!before.can_release_tls || before.epoch != epoch_ || before.area != area_ ||
            before.generation != generation_ || before.authentication_route != authentication_route_ ||
            before.discovery_revision != discovery_revision_ || !can_release_tls_locked()) return false;
        const auto previous = policy_.holds().front();
        if (!policy_.remove_sole_security_hold()) return false;
        if (recovery_initialized_ && !persist_recovery_locked()) {
            policy_.add(previous);
            tls_hold_->verified_at.reset();
            pending_change_ = true;
            return false;
        }
        tls_hold_.reset();
        status_ = online_ ? EngineStatus::online : EngineStatus::idle;
        emit(std::string(copy::text("event.resumed")));
    }
    flush();
    return true;
}

bool ConnectionEngine::trust_current_network() {
    bool trusted = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!read_only_ && policy_.available && identity_ && link_active_ && !sleeping_ &&
            (!requires_physical_binding_ || authentication_route_)) {
            policy_.authorize();
            trusted = policy_.authorized();
            if (trusted) emit(std::string(copy::text("event.trusted")));
        }
    }
    flush();
    return trusted;
}

bool ConnectionEngine::revoke_current_trust(const EngineSnapshot& expected) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!expected.trusted || expected.busy || expected.read_only || expected.sleeping ||
            !expected.network_available || read_only_ || policy_.busy() || sleeping_ ||
            !policy_.authorized() || !policy_.available || !identity_ || !link_active_ ||
            expected.epoch != epoch_ || expected.trust_revision != policy_.trust_revision() ||
            expected.authentication_route != authentication_route_ || expected.mode != mode_ ||
            expected.area != area_ || (requires_physical_binding_ && !authentication_route_)) return false;
        policy_.revoke_authorization();
        invalidate_early_locked();
        invalidate_campus_service_locked();
        emit(std::string(copy::text("event.trustRevoked")));
    }
    flush();
    return true;
}

void ConnectionEngine::revoke_trust() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        invalidate_early_locked();
        if (policy_.busy()) cancel_locked(true);
        invalidate_campus_service_locked();
        if (policy_.authorized()) {
            policy_.revoke_authorization();
            emit(std::string(copy::text("event.trustRevoked")));
        }
    }
    flush();
}

void ConnectionEngine::reset_partial_episode_locked() {
    invalidate_early_locked();
    consecutive_partial_ = 0;
    consecutive_transport_passes_ = 0;
    partial_attempt_used_ = false;
    preparation_retry_.reset();
}

void ConnectionEngine::new_epoch_locked() {
    rapid_recovery_until_.reset();
    session_audit_after_.reset();
    full_check_pending_ = false;
    preserve_pending_submission_locked();
    reset_partial_episode_locked();
    epoch_ += 1;
    active_check_id_ = 0;
    completed_automatic_id_ = 0;
    checked_at_.reset();
    current_attempt_at_.reset();
    current_verification_at_.reset();
    remembering_operation_.reset();
    campus_verification_operation_.reset();
    invalidate_campus_service_locked();
    credential_operation_.reset();
    conflicting_campus_hints_ = false;
    policy_.reset_for_path_change();
    policy_.path_changed(epoch_);
    last_discovery_.reset();
    last_routing_.reset();
    last_report_.reset();
    online_ = false;
    offer_forced_login_ = false;
}

void ConnectionEngine::receive_path(const PathSnapshot& incoming) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        PathSnapshot path = incoming;
        const auto previous_route = authentication_route_;
        std::set<std::string> physical_interfaces;
        for (const auto& candidate : incoming.physical_candidates) physical_interfaces.insert(candidate.interface_key);
        multiple_physical_ = physical_interfaces.size() > 1 || incoming.descriptors.size() > 1;
        if (multiple_physical_ || path.constrained) invalidate_early_locked();
        const bool binding_requirement_changed = requires_physical_binding_ != incoming.requires_physical_binding;
        requires_physical_binding_ = incoming.requires_physical_binding;
        system_interfaces_ = incoming.interfaces;
        if (requires_physical_binding_) {
            std::vector<physical::Route> candidates;
            for (const auto& route : incoming.physical_candidates) {
                if (!route.descriptor.reliable()) continue;
                const auto same = std::count_if(incoming.physical_candidates.begin(), incoming.physical_candidates.end(),
                    [&](const physical::Route& other) { return other.interface_key == route.interface_key && !(other == route); });
                if (!same && std::find(candidates.begin(), candidates.end(), route) == candidates.end()) candidates.push_back(route);
            }
            auto known = [&](const physical::Route& route) {
                if (!memory_ok_ || memory_unreadable_) return false;
                const auto match = memory_.match(route.descriptor, hooks_.wall_now(), &suppressed_);
                return match.level == MatchLevel::medium || match.level == MatchLevel::strong;
            };
            std::stable_sort(candidates.begin(), candidates.end(), [&](const physical::Route& a, const physical::Route& b) {
                // Observe the current physical egress even before it is remembered.
                // A saved secondary attachment cannot stand in for a new primary;
                // selecting it here grants neither session trust nor recovery eligibility.
                if (a.is_system_primary != b.is_system_primary) return a.is_system_primary;
                if (known(a) != known(b)) return known(a);
                if (a.descriptor.kind != b.descriptor.kind) return a.descriptor.kind == "ethernet";
                return a.interface_key < b.interface_key;
            });
            authentication_route_.reset();
            if (credential_operation_ && policy_.busy() && previous_route) {
                const auto current = std::find(candidates.begin(), candidates.end(), *previous_route);
                if (current != candidates.end()) authentication_route_ = *current;
            }
            if (!authentication_route_) {
                const auto current = std::find_if(candidates.begin(), candidates.end(), [&](const auto& r) { return known(r) || r.is_system_primary; });
                if (current != candidates.end()) authentication_route_ = *current;
                else if (candidates.size() == 1) authentication_route_ = candidates.front();
            }
            path.descriptors.clear();
            if (authentication_route_) {
                path.usable = true; path.link_active = true;
                path.identity = "physical:" + authentication_route_->identity;
                path.descriptors = {authentication_route_->descriptor};
                path.interfaces = authentication_route_->display_name.empty()
                    ? authentication_route_->descriptor.kind : authentication_route_->display_name;
            } else path.identity.reset();
        } else authentication_route_.reset();
        const bool binding_changed = binding_requirement_changed || authentication_route_ != previous_route;
        const bool was_available = policy_.available;
        const bool available = path.usable && !sleeping_;
        const auto identity = path.usable && path.identity && !path.identity->empty() ? path.identity : std::nullopt;
        const auto descriptors = path.usable ? path.descriptors : std::vector<NetworkDescriptor>{};
        const bool descriptors_changed = descriptors_.size() != descriptors.size() ||
            !std::equal(descriptors_.begin(), descriptors_.end(), descriptors.begin(),
                [](const NetworkDescriptor& a, const NetworkDescriptor& b) { return a.kind == b.kind && a.raw == b.raw; });
        // A physical attachment or routing change can precede a new opaque identity.
        // Repeated unknown observations are stable; display-label changes alone do not
        // invalidate a known identity. Every actual path boundary cancels all old work.
        const bool path_changed = identity != identity_ || was_available != available ||
            link_active_ != path.link_active || (tunnel_ != path.tunnel && !authentication_route_) || binding_changed || descriptors_changed ||
            (!identity && !identity_ && interfaces_ != path.interfaces);
        tunnel_ = path.tunnel;
        constrained_ = path.constrained;
        interfaces_ = path.interfaces;
        link_active_ = path.link_active;
        if (path_changed) {
            if (policy_.busy()) token_.cancel();
            new_epoch_locked();
            if (was_available && !path.usable) emit(std::string(copy::text("event.pathLost")));
        }
        identity_ = identity;
        policy_.available = available;
        descriptors_ = descriptors;
        refresh_memory_locked();
        if (path_changed && available && authentication_route_) {
            rapid_recovery_until_ = now() + 45;
            full_check_pending_ = false;
        }
        if (!sleeping_) {
            if (!path.usable) status_ = EngineStatus::noNetwork;
            else if (path_changed || status_ == EngineStatus::noNetwork) status_ = EngineStatus::idle;
        }
        pending_change_ = true;
    }
    flush();
}

void ConnectionEngine::set_sleeping(bool sleeping) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (sleeping_ == sleeping) return;
        sleeping_ = sleeping;
        if (sleeping) {
            if (policy_.busy()) token_.cancel();
            new_epoch_locked();  // sleep is a trust boundary; the wake path is treated as new
            identity_.reset();
            descriptors_.clear();
            memory_level_ = MatchLevel::none; memory_record_.clear(); memory_area_.clear();
            policy_.available = false;
            status_ = EngineStatus::sleeping;
        } else {
            status_ = EngineStatus::idle;
        }
        pending_change_ = true;
    }
    flush();
}

ConnectionEngine::ManualLoginContext ConnectionEngine::manual_login_context_locked() const {
    return {epoch_, draft_revision_, generation_, memory_generation_, discovery_revision_, report_revision_, area_, mode_};
}

ConnectionEngine::ManualLoginContext ConnectionEngine::manual_login_context() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return manual_login_context_locked();
}

namespace {
bool completed_preflight(const ConnectivityReport& report) {
    const auto finished = [](const EndpointResult& item) {
        return item.state != EndpointState::notCompleted && item.state != EndpointState::cancelled;
    };
    return report.mode == ProbeMode::complete && report.complete_result != CompleteCheckResult::cancelled &&
           finished(report.apple) && finished(report.microsoft);
}
}

bool repair_portal_prompt(CampusArea choice, const ConnectivityReport& report, bool bound) {
    if (!bound || !completed_preflight(report) || !report.complete_partial() ||
        report.apple.succeeded() == report.microsoft.succeeded()) return false;
    const auto requires_login = [&](const EndpointResult& endpoint) {
        if (endpoint.state != EndpointState::redirect || !endpoint.authentication_required || !endpoint.campus_area_hint)
            return false;
        const auto area = *endpoint.campus_area_hint == CampusPortalHint::teaching ? CampusArea::teaching : CampusArea::dormitory;
        return choice == CampusArea::automatic || choice == area;
    };
    return requires_login(report.apple) || requires_login(report.microsoft);
}

bool EngineSnapshot::repair_only() const {
    return recovery_repaired && holds.size() == 1 && holds.front().reason == HoldReason::security &&
        holds.front().origin == HoldOrigin::global && !holds.front().area && !holds.front().generation && !holds.front().epoch;
}

bool EngineSnapshot::repair_login_allowed() const {
    return repair_only() && !busy && !sleeping && !read_only && mode != MonitoringMode::observe &&
        has_saved && draft_complete && !unsaved_changes && network_available && !needs_selection &&
        !conflicting_campus_hints && !multiple_networks && !submission_pending && !recovery_write_failed &&
        !recovery_unreadable && !cooldown_remaining;
}

bool EngineSnapshot::can_preflight_login(double now) const {
    return !read_only && status == EngineStatus::online && online && has_saved && !unsaved_changes &&
        draft_complete && mode != MonitoringMode::observe && !busy && !sleeping && !paused && holds.empty() &&
        !submission_pending && !recovery_write_failed && !recovery_unreadable && !cooldown_remaining &&
        !needs_selection && !conflicting_campus_hints && !multiple_networks && authentication_route && network_available &&
        report_is_fresh(checked_at, now) && last_report && last_report->complete_partial() &&
        completed_preflight(*last_report) && (!last_report->websites_deferred || !last_report->all_passed());
}

bool ConnectionEngine::connect(const ManualLoginContext& expected, LoginPurpose purpose, const std::function<bool()>& claim) {
    const auto scope = purpose == LoginPurpose::preflight ? std::optional{ProbeMode::complete} : std::nullopt;
    return run(OperationKind::manual, true, purpose, scope, &expected, claim);
}

bool ConnectionEngine::connect(const ManualLoginContext& expected, bool force, const std::function<bool()>& claim) {
    return connect(expected, force ? LoginPurpose::forced : LoginPurpose::standard, claim);
}

bool ConnectionEngine::connect() { return run(OperationKind::manual, true, LoginPurpose::standard); }

bool ConnectionEngine::check() { return run(OperationKind::manual, false, LoginPurpose::standard); }

bool ConnectionEngine::check_complete() { return run(OperationKind::manual, false, LoginPurpose::standard, ProbeMode::complete); }

bool ConnectionEngine::check_once(std::optional<ProbeMode> scope, const CheckRequest& request) {
    return run(OperationKind::manual, false, LoginPurpose::standard, scope, nullptr, {}, &request);
}

bool ConnectionEngine::cancel_check(std::uint64_t id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!id || active_check_id_ != id || policy_.active_kind() != OperationKind::manual) return false;
        cancel_locked(true);
    }
    flush();
    return true;
}

bool ConnectionEngine::connect_even_if_online() { return run(OperationKind::manual, true, LoginPurpose::forced); }

bool ConnectionEngine::automatic_round() { return run(OperationKind::automatic, true, LoginPurpose::standard); }

void ConnectionEngine::cancel() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!policy_.busy()) { invalidate_early_locked(); return; }
        cancel_locked(true);
    }
    flush();
}

bool ConnectionEngine::cancel_automatic_probe() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (policy_.active_kind() != OperationKind::automatic || status_ != EngineStatus::checking) return false;
        cancel_locked(false);
    }
    flush();
    return true;
}

void ConnectionEngine::preserve_pending_submission_locked() {
    if (recovery_submission_pending_)
        policy_.add(Hold{HoldReason::uncertain, std::nullopt, std::nullopt, std::nullopt, HoldOrigin::global, {}});
}

void ConnectionEngine::cancel_locked(bool mark_cancelled) {
    invalidate_early_locked();
    preserve_pending_submission_locked();
    token_.cancel();
    remembering_operation_.reset();
    campus_verification_operation_.reset();
    invalidate_campus_service_locked();
    credential_operation_.reset();
    policy_.cancel();
    active_check_id_ = 0;
    completed_automatic_id_ = 0;
    consecutive_partial_ = 0;
    consecutive_transport_passes_ = 0;
    if (status_ == EngineStatus::checking || status_ == EngineStatus::discovering)
        status_ = online_ ? EngineStatus::online : EngineStatus::idle;
    if (mark_cancelled) { status_ = EngineStatus::cancelled; rapid_recovery_until_.reset(); session_audit_after_.reset(); full_check_pending_ = false; }
    pending_change_ = true;
}

bool ConnectionEngine::can_authenticate_locked(OperationKind kind) const {
    if (read_only_) return false;
    if (kind == OperationKind::automatic) return mode_ == MonitoringMode::recover;
    return mode_ != MonitoringMode::observe;
}

bool ConnectionEngine::run(OperationKind kind, bool request_authentication, LoginPurpose purpose, std::optional<ProbeMode> check_mode,
                           const ManualLoginContext* expected, const std::function<bool()>& claim,
                           const CheckRequest* request) {
    ConnectionPolicy::Operation op;
    bool may_authenticate = false;
    std::uint64_t start_generation = 0;
    CancelToken token;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Decide permission under the same lock as admission, never from an earlier mode snapshot.
        may_authenticate = request_authentication && can_authenticate_locked(kind);
        if (recovery_repaired_ && may_authenticate)
            may_authenticate = kind == OperationKind::manual && purpose == LoginPurpose::standard &&
                snapshot_locked().repair_login_allowed();
        if (request && (!request->id || request->epoch != epoch_ || sleeping_ || policy_.busy() ||
                        !request->claim || !request->claim())) return false;
        if (expected) {
            if (*expected != manual_login_context_locked() || policy_.busy() || sleeping_ ||
                (purpose == LoginPurpose::rememberNetwork && (!may_authenticate || !snapshot_locked().can_login_and_remember)) ||
                (purpose == LoginPurpose::forced && (!offer_forced_login_ || !report_is_fresh(checked_at_, hooks_.wall_now()))) ||
                (purpose == LoginPurpose::preflight && !snapshot_locked().can_preflight_login(hooks_.wall_now())) ||
                !claim || !claim()) return false;
            may_authenticate = may_authenticate && (policy_.holds().empty() || recovery_repaired_) &&
                               !cooldown_remaining_locked() && !recovery_submission_pending_;
        }
        if (kind == OperationKind::manual && policy_.active_kind() == OperationKind::automatic) {
            if (status_ != EngineStatus::checking) return false;
            cancel_locked(false); // Only preempt a credential-free probe, never a submission.
        }
        const auto begun = policy_.begin(kind);
        if (!begun) return false;
        op = *begun;
        active_check_id_ = request ? request->id : 0;
        manual_recheck_ = fast_recheck_ = false;
        completed_automatic_id_ = 0;
        start_generation = generation_;
        token_ = token;
        conflicting_campus_hints_ = false;
        offer_forced_login_ = false;
        status_ = EngineStatus::checking;
        pending_change_ = true;
    }
    flush();
    try {
        perform(op, token, may_authenticate, purpose, check_mode, expected);
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (policy_.owns(op)) {
                invalidate_early_locked();
                if (credential_operation_ == op.id && recovery_submission_pending_) {
                    preserve_pending_submission_locked();
                    status_ = EngineStatus::uncertain;
                } else {
                    status_ = online_ ? EngineStatus::online : EngineStatus::unavailable;
                    if (kind == OperationKind::automatic) policy_.failed();
                }
                if (automatic_campus_verification_operation_ == op.id) {
                    campus_verification_failed_ = true;
                    confirmed_campus_service_.reset();
                }
                pending_change_ = true;
            }
        }
        token.cancel();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (policy_.finish(op)) {
            active_check_id_ = 0;
            if (op.kind == OperationKind::automatic && generation_ == start_generation &&
                mode_ == MonitoringMode::recover && status_ != EngineStatus::cancelled)
                completed_automatic_id_ = op.id;
            pending_change_ = true;
        }
        if (credential_operation_ == op.id) credential_operation_.reset();
        if (automatic_campus_verification_operation_ == op.id) {
            automatic_campus_verification_operation_.reset();
            if (status_ == EngineStatus::discovering) status_ = online_ ? EngineStatus::online : EngineStatus::idle;
            pending_change_ = true;
        }
    }
    flush();
    return true;
}

void ConnectionEngine::invalidate_early_locked() {
    ++recovery_revision_;
    early_.reset();
    manual_recheck_ = fast_recheck_ = false;
}

bool ConnectionEngine::fast_recheck_allowed_locked() const {
    return can_authenticate_locked(OperationKind::automatic) && saved_ && !sleeping_ && !constrained_ &&
        policy_.available && policy_.foreground && !policy_.failures() && policy_.holds().empty() &&
        !recovery_submission_pending_ && !recovery_repaired_ && !recovery_write_blocked_ && !recovery_write_failed_ &&
        !memory_write_failed_ && !preparation_retry_ && !multiple_physical_ && descriptors_.size() == 1 &&
        authentication_scope_locked() && (policy_.authorized() || memory_level_ == MatchLevel::strong || memory_level_ == MatchLevel::medium);
}

bool ConnectionEngine::matches_success_locked(const EarlyRecovery& success) const {
    return success.revision == recovery_revision_ && success.credentials == generation_ &&
        success.draft == draft_revision_ && success.trust == policy_.trust_revision() &&
        success.context == campus_service_context_locked() && success.record == memory_record_ &&
        fast_recheck_allowed_locked() && draft_ == *saved_ && !success.record.empty() &&
        remembered_entry_locked() == success.target && !tls_hold_ && !campus_verification_failed_;
}

bool ConnectionEngine::observe_early_locked(const ConnectivityReport& report, bool automatic) {
    if (!early_) return false;
    const double time = now();
    if (!policy_.cooling_down(time) || time < early_->success_at || !matches_success_locked(*early_)) {
        early_.reset();
        return false;
    }
    if (report.complete_result == CompleteCheckResult::cancelled ||
        report.apple.state == EndpointState::cancelled || report.microsoft.state == EndpointState::cancelled) {
        invalidate_early_locked();
        return false;
    }
    if (!automatic || !matches_lost_session(report, early_->target)) {
        early_->last_signal.reset();
        return false;
    }
    auto& last = early_->last_signal;
    if (!last || time < *last || time - *last > 20) {
        last = time;
        return false;
    }
    const bool ready = time - *last >= 1 && time - early_->success_at >= 10;
    last = time; // Bound discovery time from the latest observation.
    return ready;
}

void ConnectionEngine::accept_report_locked(const ConnectivityReport& report) {
    ++report_revision_;
    last_report_ = report;
    checked_at_ = hooks_.wall_now();
    // A new candidate observation must not inherit a previous service-only
    // confirmation. Authentication still obtains its own fresh discovery below.
    if (physical_hint(report.apple) || physical_hint(report.microsoft)) confirmed_campus_service_.reset();
    // Custom website failures do not block a later campus-session recovery.
    // The bound channel still needs two complete, successful base checks.
    const bool transport_recovered = requires_physical_binding_ && authentication_route_
        ? report.complete_base_passed() : report.transport_recovered();
    if (transport_recovered) {
        consecutive_transport_passes_ = std::min(2, consecutive_transport_passes_ + 1);
        if (consecutive_transport_passes_ >= 2) {
            partial_attempt_used_ = false;
            preparation_retry_.reset();
        }
    } else consecutive_transport_passes_ = 0;
    pending_change_ = true;
}

void ConnectionEngine::set_online_locked(bool settle_uncertain) {
    if (last_report_ && last_report_->complete_base_passed()) {
        last_routing_.reset();
        conflicting_campus_hints_ = false;
    }
    if (settle_uncertain) {
        recovery_submission_pending_ = false;
        policy_.verify_accepted_scope(authentication_scope_locked(), now());
    }
    if (!online_) emit(std::string(copy::text("event.online")));
    online_ = true;
    if (settle_uncertain && policy_.settle_uncertain()) emit(std::string(copy::text("event.uncertainSettled")));
    policy_.reset_failures();
    status_ = EngineStatus::online;
}

std::optional<std::uint64_t> ConnectionEngine::generation_for(const Credentials& credentials) const {
    if (saved_ && *saved_ == credentials) return generation_;
    return std::nullopt;
}

void ConnectionEngine::perform(const ConnectionPolicy::Operation& op, const CancelToken& token, bool may_authenticate, LoginPurpose purpose,
                               std::optional<ProbeMode> check_mode, const ManualLoginContext* expected) {
    const OperationKind kind = op.kind;
    const bool remember = purpose == LoginPurpose::rememberNetwork;
    const bool force = purpose == LoginPurpose::forced;
    const bool preflight = purpose == LoginPurpose::preflight;
    bool repairing = false;
    const bool automatic = kind == OperationKind::automatic;
    const bool read_only_check = !automatic && !may_authenticate;
    CampusArea area;
    std::optional<Credentials> credentials;
    ProbeMode probe_mode;
    std::uint64_t memory_gen;
    std::optional<physical::Route> expected_route;
    // The preflight publishes a new report. It must never renew consent for the original one.
    std::optional<double> confirmed_at;
    const auto expired = [&] { return (force || preflight) && expected && !report_is_fresh(confirmed_at, hooks_.wall_now()); };
    bool bound = false, prioritized = false, awaiting_submission_proof = false, prefer_teaching = false, prefer_dormitory = false, session_audit = false, preparation_pending = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!policy_.owns(op) || token.cancelled()) return;
        confirmed_at = checked_at_;
        if (expected && (*expected != manual_login_context_locked() || expired())) { status_ = EngineStatus::cancelled; return; }
        memory_gen = memory_generation_;
        refresh_memory_locked();
        area = area_;
        awaiting_submission_proof = recovery_submission_pending_ ||
            std::any_of(policy_.holds().begin(), policy_.holds().end(), [](const Hold& hold) {
                return hold.reason == HoldReason::uncertain;
            });
        // Keep the saved quick preference; use complete only for this read-only verification.
        bound = requires_physical_binding_ && authentication_route_.has_value();
        expected_route = authentication_route_;
        if (requires_physical_binding_ && !bound) { status_ = EngineStatus::unconfirmed; return; }
        if (automatic && full_check_pending_ && probe_mode_ == ProbeMode::complete) may_authenticate = false;
        prioritized = kind == OperationKind::automatic && !awaiting_submission_proof && can_prioritize_recovery_locked();
        session_audit = automatic && may_authenticate && bound && saved_ &&
            probe_mode_ == ProbeMode::quick && !paused_locked() &&
            (memory_level_ == MatchLevel::medium || memory_level_ == MatchLevel::strong || policy_.authorized()) &&
            ((session_audit_after_ && now() >= *session_audit_after_) ||
             (early_ && policy_.cooling_down(now()) && matches_success_locked(*early_)));
        preparation_pending = kind == OperationKind::automatic && may_authenticate && bound && preparation_retry_ &&
            preparation_retry_current_locked(preparation_retry_->target);
        repairing = recovery_repaired_ && may_authenticate && kind == OperationKind::manual;
        probe_mode = repairing || awaiting_submission_proof || session_audit || preparation_pending ? ProbeMode::complete :
            prioritized ? ProbeMode::quick : check_mode.value_or(probe_mode_);
        const auto remembered_entry = remembered_entry_locked();
        prefer_teaching = remembered_entry == CampusArea::teaching;
        prefer_dormitory = remembered_entry == CampusArea::dormitory;
        if (kind == OperationKind::automatic) credentials = saved_;
        else if (Credentials d{trim(draft_.account), draft_.password}; d.complete()) credentials = d;
    }

    if (!service_.set_expected_physical_route(expected_route)) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (policy_.owns(op)) {
            invalidate_early_locked();
            status_ = EngineStatus::unconfirmed;
            pending_change_ = true;
        }
        return;
    }
    if (token.cancelled()) return;
    const ConnectivityReport report = service_.probe_with_scope(probe_mode, token,
        kind == OperationKind::automatic && may_authenticate && bound, (awaiting_submission_proof || session_audit || preparation_pending) && bound);
    std::unique_lock<std::mutex> lock(mutex_);
    if (!policy_.owns(op) || token.cancelled() || expected_route != authentication_route_) return;
    if (probe_mode == ProbeMode::complete) full_check_pending_ = false;
    if (report.online() && rapid_recovery_until_) {
        rapid_recovery_until_.reset();
        full_check_pending_ = prioritized && probe_mode == ProbeMode::quick && probe_mode_ == ProbeMode::complete &&
            !physical_hint(report.apple) && !physical_hint(report.microsoft);
    }
    if (kind == OperationKind::automatic && report.websites_deferred && report.complete_base_passed() && probe_mode_ == ProbeMode::complete)
        full_check_pending_ = true;
    accept_report_locked(report);
    lock.unlock();
    if (hooks_.report) hooks_.report(report);
    lock.lock();
    if (!policy_.owns(op)) return;

    may_authenticate = may_authenticate && can_authenticate_locked(kind) && !expired() &&
        (!(preflight || repairing) || (completed_preflight(report) && !report.websites_deferred));
    const bool campus_redirect = bound && (physical_hint(report.apple) || physical_hint(report.microsoft));
    const bool authentication_required = bound &&
        ((physical_hint(report.apple) && report.apple.authentication_required) ||
         (physical_hint(report.microsoft) && report.microsoft.authentication_required));
    // A public endpoint may remain reachable after the campus session expires.
    // Periodic base-only audits also observe the peer that quick checks cancel.
    if (kind == OperationKind::automatic && may_authenticate && bound) {
        if (campus_redirect || !report.online() || (session_audit && !report.complete_base_passed()))
            session_audit_after_ = now();
        else if (!session_audit_after_ || report.complete_base_passed())
            session_audit_after_ = partial_attempt_used_ && consecutive_transport_passes_ == 1
                ? now() : now() + kSessionAuditSeconds;
    }
    const bool early_pair = observe_early_locked(report, automatic);
    const bool prompt = needs_fast_recheck(report) && fast_recheck_allowed_locked() && !cooldown_remaining_locked();
    manual_recheck_ = read_only_check && prompt;
    fast_recheck_ = automatic && prompt && (report.online() ? consecutive_partial_ == 0 : !policy_.consecutive_probe_failures());
    const bool partial = kind == OperationKind::automatic && bound
        ? authentication_required : report.recoverable_partial();
    consecutive_partial_ = kind == OperationKind::automatic && partial ? std::min(2, consecutive_partial_ + 1) : 0;
    const bool automatic_partial = kind == OperationKind::automatic && partial &&
        consecutive_partial_ >= 2 && (!partial_attempt_used_ || early_pair);
    const bool manual_partial = kind == OperationKind::manual && may_authenticate &&
        (repairing ? repair_portal_prompt(area, report, bound) : partial);
    if (remember && (report.complete_result == CompleteCheckResult::cancelled ||
        report.apple.state == EndpointState::cancelled || report.microsoft.state == EndpointState::cancelled)) {
        status_ = EngineStatus::cancelled;
        return;
    }
    if (report.online()) {
        if (kind == OperationKind::automatic) policy_.observe_probe(true);
        else policy_.reset_probe_history();
        // A single success in a complete partial report cannot resolve an uncertain submission.
        set_online_locked(bound ? report.complete_base_passed() : report.complete_all_passed());
        if ((remember && !authentication_required) ||
            (!(force && kind == OperationKind::manual && may_authenticate) && !automatic_partial && !manual_partial)) {
            offer_forced_login_ = !preflight && kind == OperationKind::manual && may_authenticate && credentials.has_value();
            const auto healthy_endpoint = [&](const EndpointResult& endpoint) {
                return endpoint.succeeded() || (report.mode == ProbeMode::quick && endpoint.state == EndpointState::notCompleted);
            };
            const bool healthy_base = healthy_endpoint(report.apple) && healthy_endpoint(report.microsoft) &&
                !report.campus_recovery_evidence.value_or(false) && !report.campus_recoverable_partial();
            if (healthy_base) {
                lock.unlock();
                confirm_remembered_campus_service(op, token, report, memory_gen);
            }
            return;
        }
    } else {
        if (kind == OperationKind::automatic) policy_.observe_probe(false);
        online_ = false;
        status_ = EngineStatus::offline;
        if (kind == OperationKind::manual && !may_authenticate) {
            emit(copy::format("event.manualCheckFailed",
                              {{"reason", std::string(copy::text("diagnosis." + std::string(to_string(report.diagnosis())) + ".title"))}}));
        }
    }

    if (!may_authenticate) return;
    if (expected && expected->draft != draft_revision_) { status_ = EngineStatus::cancelled; return; }
    if (!credentials) { status_ = EngineStatus::needsAccount; return; }
    const auto gen = generation_for(*credentials);
    const bool early_attempt = automatic && early_pair && cooldown_remaining_locked().has_value();
    if (kind == OperationKind::automatic) {
        if (paused_locked()) { status_ = EngineStatus::paused; return; }
        if (!early_attempt && cooldown_remaining_locked()) { status_ = EngineStatus::coolingDown; return; }
        if (!automatic_partial && policy_.consecutive_probe_failures() < 2) { status_ = EngineStatus::confirming; return; }
    }

    // Adapter enumeration does not establish which physical egress carries the portal.
    // A multi-attachment snapshot can display both, but cannot admit automatic credentials.
    if (kind == OperationKind::automatic && ((requires_physical_binding_ &&
        (!authentication_route_ || ((memory_level_ != MatchLevel::medium && memory_level_ != MatchLevel::strong) && !policy_.authorized()))) ||
        descriptors_.size() > 1)) {
        // A selected attachment still needs the user's trust choice; ambiguous or
        // missing attachments cannot claim that trusting one path is sufficient.
        status_ = authentication_route_ && descriptors_.size() == 1 ? EngineStatus::needsTrust : EngineStatus::unconfirmed;
        return;
    }
    CampusDiscovery discovery{Discovery::confirmed, Discovery::confirmed};
    const bool needs_discovery = remember || repairing || preflight || kind == OperationKind::automatic || area == CampusArea::automatic;
    if (needs_discovery) {
        start_discovery_locked();
        status_ = EngineStatus::discovering;
        pending_change_ = true;
        lock.unlock();
        flush();
        discovery = service_.discover(discovery_scope(area, report, bound, prefer_teaching), token);
        lock.lock();
        if (!policy_.owns(op) || token.cancelled() || expected_route != authentication_route_ || memory_gen != memory_generation_) return;
        last_discovery_ = discovery;
        current_verification_at_ = hooks_.wall_now();
        refresh_memory_locked();
        if (!preflight && !early_attempt && memory_verdict(dormitory_memory_level_, discovery, memory_ambiguous_locked()) == MemoryVerdict::authorized)
            touch_memory_locked(discovery.dormitory == Discovery::confirmed ? CampusArea::dormitory : CampusArea::teaching);
    }

    // Callbacks can change credentials or cancel the operation. Run them before
    // final admission so no pending marker is reserved for a withdrawn request.
    status_ = EngineStatus::discovering;
    pending_change_ = true;
    lock.unlock();
    flush();
    lock.lock();
    if (!policy_.owns(op) || token.cancelled()) return;
    if (!can_authenticate_locked(kind) || expected_route != authentication_route_ || memory_gen != memory_generation_ ||
        (kind == OperationKind::automatic && gen != generation_)) {
        status_ = EngineStatus::cancelled;
        return;
    }
    refresh_memory_locked();
    const auto remembered_entry = remembered_entry_locked();
    prefer_teaching = remembered_entry == CampusArea::teaching;
    prefer_dormitory = remembered_entry == CampusArea::dormitory;
    if (kind == OperationKind::automatic && bound && !policy_.authorized() &&
        memory_level_ != MatchLevel::medium && memory_level_ != MatchLevel::strong) {
        status_ = EngineStatus::needsTrust;
        return;
    }
    const auto routing = resolve_campus_routing(area, report, discovery, bound, prefer_teaching, prefer_dormitory);
    record_routing_locked(area, report, discovery, routing);
    if (routing.decision != RoutingDecision::selected) {
        if (early_attempt) invalidate_early_locked();
        conflicting_campus_hints_ = routing.decision == RoutingDecision::conflictingHints;
        status_ = EngineStatus::unconfirmed;
        pending_change_ = true;
        return;
    }
    const auto verified = needs_discovery
        ? verified_scope_locked(area, report, discovery, bound, prefer_teaching, prefer_dormitory) : std::nullopt;
    if (early_attempt && (!early_ || verified != early_->target || routing.choice != early_->target ||
        discovery.issue != CampusVerificationIssue::none ||
        (discovery.teaching_client_bound && early_->target != CampusArea::teaching))) {
        invalidate_early_locked();
        status_ = EngineStatus::unconfirmed;
        return;
    }
    if (remember) {
        const auto conflicts = [&](const EndpointResult& endpoint) {
            const auto hint = physical_hint(endpoint);
            return hint && (*hint == CampusPortalHint::teaching) != (routing.choice == CampusArea::teaching);
        };
        if (!expected || !bound || !new_network_locked() || !verified || verified != routing.choice ||
            discovery.issue != CampusVerificationIssue::none || conflicts(report.apple) || conflicts(report.microsoft) ||
            (discovery.teaching_client_bound && routing.choice != CampusArea::teaching)) {
            campus_verification_failed_ = true;
            status_ = EngineStatus::unconfirmed;
            return;
        }
    }
    if ((repairing || preflight) && (expired() || verified != routing.choice)) {
        campus_verification_failed_ = !verified;
        status_ = verified ? EngineStatus::cancelled : EngineStatus::unconfirmed;
        pending_change_ = true;
        return;
    }
    if (verified) {
        confirmed_campus_service_ = CampusServiceConfirmation{campus_service_context_locked(), now() + kCampusServiceRefreshSeconds};
        campus_service_retry_.reset();
    }
    const Plan decision = plan(kind, routing.choice, discovery, policy_.authorized(), policy_, gen, epoch_, dormitory_memory_level_, memory_ambiguous_locked());
    switch (decision.decision) {
        case PlanDecision::unconfirmed: status_ = EngineStatus::unconfirmed; if (kind == OperationKind::automatic) policy_.failed(); return;
        case PlanDecision::needsTrust: status_ = EngineStatus::needsTrust; return;
        case PlanDecision::paused: status_ = EngineStatus::paused; return;
        case PlanDecision::submit: break;
    }

    // A forget / revoke while this round was in flight must not be overtaken by its stale plan.
    if (memory_gen != memory_generation_ || (expected && (expected->draft != draft_revision_ ||
        expected->account != generation_ || expected->mode != mode_ || expired()))) { status_ = EngineStatus::cancelled; return; }
    if (recovery_repaired_) {
        if (!repairing || kind != OperationKind::manual || purpose != LoginPurpose::standard || gen != generation_ ||
            !snapshot_locked().repair_only() || recovery_submission_pending_ || cooldown_remaining_locked()) {
            status_ = EngineStatus::paused;
            return;
        }
    } else if (expected && (!policy_.holds().empty() || recovery_submission_pending_)) {
        status_ = EngineStatus::paused;
        return;
    }
    if (expected && cooldown_remaining_locked()) { status_ = EngineStatus::coolingDown; return; }
    CampusArea target = decision.target;
    if (kind == OperationKind::automatic && bound && preparation_retry_current_locked(target) && now() < preparation_retry_->after) {
        status_ = EngineStatus::unavailable;
        return;
    }
    const double reservation_started = now();
    const auto previous_cooldown = policy_.cooldown_state();
    const auto previous_deadline_wall = recovery_deadline_wall_;
    const bool previous_submission_pending = recovery_submission_pending_;
    const bool previous_partial_attempt = partial_attempt_used_;
    if (recovery_write_blocked_ || recovery_write_failed_) {
        status_ = online_ ? EngineStatus::online : EngineStatus::offline;
        return;
    }
    // Revalidate after discovery and callbacks. An early attempt spends the entire
    // opportunity even if preparation fails, and cannot seed another one.
    if (early_attempt && (!early_ || !early_->last_signal || target != early_->target ||
        !matches_success_locked(*early_) || reservation_started < *early_->last_signal || reservation_started - *early_->last_signal > 20 ||
        reservation_started - early_->success_at < 10 || !matches_lost_session(report, target))) {
        invalidate_early_locked();
        status_ = EngineStatus::cancelled;
        return;
    }
    const bool ordinary = !early_attempt && !repairing && purpose == LoginPurpose::standard &&
        !policy_.cooling_down(reservation_started) && gen == generation_ && fast_recheck_allowed_locked() &&
        draft_ == *saved_ && !memory_record_.empty() && !tls_hold_;
    invalidate_early_locked();
    const auto revision = recovery_revision_;
    const auto draft = draft_revision_;
    policy_.attempt_started(reservation_started);
    recovery_deadline_wall_ = hooks_.wall_now() + 90;
    recovery_submission_pending_ = true;
    if (!persist_recovery_locked(true) || expired()) {
        // Transport has not been entered. A later storage retry must preserve any
        // earlier unresolved submission without inventing one for this round.
        policy_.restore_cooldown_state(previous_cooldown);
        recovery_deadline_wall_ = previous_deadline_wall;
        recovery_submission_pending_ = previous_submission_pending;
        status_ = online_ ? EngineStatus::online : EngineStatus::offline;
        pending_change_ = true;
        return;
    }
    // Reserve the sustained-partial budget before invoking the transport. Restore
    // only a definitely-unsent preparation failure; uncertain results keep it spent.
    partial_attempt_used_ = true;
    consecutive_transport_passes_ = 0;
    status_ = EngineStatus::loggingIn;
    credential_operation_ = op.id;
    pending_change_ = true;
    lock.unlock();
    if (token.cancelled()) return;
    LoginAttempt attempt = service_.attempt_with_requirements(*credentials, target, token, routing.require_client_config);
    lock.lock();
    if (!policy_.owns(op)) return;

    if (!remember && !early_attempt && (attempt.outcome == Outcome::unavailable || attempt.outcome == Outcome::challengeRefused) &&
        !attempt.credential_submission_started && target == CampusArea::teaching && area == CampusArea::automatic && routing.allow_unsent_fallback) {
        lock.unlock();
        const CampusDiscovery again = service_.discover(CampusArea::dormitory, token);
        lock.lock();
        if (!policy_.owns(op)) return;
        const bool manual = kind == OperationKind::manual;
        const bool again_remembered = memory_verdict(dormitory_memory_level_, again, memory_ambiguous_locked()) == MemoryVerdict::authorized;
        const bool current = !expected || (expected->draft == draft_revision_ && expected->account == generation_ &&
            expected->mode == mode_ && policy_.holds().empty() && !expired());
        if (current && can_authenticate_locked(kind) && expected_route == authentication_route_ &&
            memory_gen == memory_generation_ && !token.cancelled() &&
            ((again.teaching == Discovery::confirmed && again.dormitory == Discovery::confirmed) || again_remembered) &&
            (manual || policy_.authorized() || again_remembered) &&
            (manual || policy_.blocking(CampusArea::dormitory, gen, epoch_) == nullptr)) {
            target = CampusArea::dormitory;
            lock.unlock();
            attempt = service_.attempt(*credentials, target, token);
            lock.lock();
            if (!policy_.owns(op)) return;
        }
    }

    // The service contract reserves these two outcomes for failures before credentials
    // were sent. Release this reservation only; an earlier submission keeps its exact
    // remaining deadline. Cancelled/uncertain results must retain the protection.
    if (!attempt.credential_submission_started &&
        (attempt.outcome == Outcome::unavailable || attempt.outcome == Outcome::challengeRefused)) {
        policy_.restore_cooldown_state(previous_cooldown);
        recovery_deadline_wall_ = previous_deadline_wall;
        recovery_submission_pending_ = previous_submission_pending;
        if (kind == OperationKind::automatic && bound && !token.cancelled()) {
            constexpr double delays[]{5, 10, 20, 30, 60, 120, 300};
            const unsigned failures = preparation_retry_current_locked(target)
                ? std::min(preparation_retry_->failures + 1, 7u) : 1;
            const double delay = constrained_ ? std::max(120.0, delays[failures - 1]) : delays[failures - 1];
            preparation_retry_ = PreparationRetry{campus_service_context_locked(), generation_, target, failures, now() + delay};
            partial_attempt_used_ = previous_partial_attempt;
        }
    } else if (attempt.outcome != Outcome::cancelled) {
        recovery_submission_pending_ = false;
    }
    if (attempt.credential_submission_started) preparation_retry_.reset();
    if (attempt.outcome != Outcome::unavailable && attempt.outcome != Outcome::challengeRefused) rapid_recovery_until_.reset();
    if (attempt.outcome == Outcome::success) {
        recovery_deadline_wall_ = hooks_.wall_now() + 90;
        full_check_pending_ = bound && probe_mode_ == ProbeMode::complete;
    }
    handle_attempt_locked(kind, target, gen, attempt);
    if (attempt.outcome != Outcome::success) return;

    std::optional<EarlyRecovery> candidate;
    if (ordinary && target == decision.target && attempt.credential_submission_started && !attempt.campus_tls_failure &&
        gen == generation_ && memory_gen == memory_generation_ && draft == draft_revision_ && revision == recovery_revision_) {
        candidate = EarlyRecovery{campus_service_context_locked(), target, memory_record_, generation_, draft,
                                  policy_.trust_revision(), revision, now(), std::nullopt};
    }

    bool enroll = remember && attempt.credential_submission_started && !attempt.campus_tls_failure;
    // Read-only verification: at most three probes, never another submission.
    const double delays[] = {0, 2, 5};
    for (const double delay : delays) {
        status_ = EngineStatus::verifying;
        pending_change_ = true;
        lock.unlock();
        flush();
        if (delay > 0) {
            if (hooks_.sleep_cancellable) hooks_.sleep_cancellable(delay, token);
            else hooks_.sleep(delay);
        }
        if (token.cancelled()) return;
        const ConnectivityReport verify = service_.probe_with_scope(bound ? ProbeMode::complete : probe_mode, token, false, bound);
        lock.lock();
        if (!policy_.owns(op)) return;
        accept_report_locked(verify);
        if (verify.online()) set_online_locked(bound ? verify.complete_base_passed() : verify.complete_all_passed());
        else online_ = false;
        lock.unlock();
        if (hooks_.report) hooks_.report(verify);
        lock.lock();
        if (!policy_.owns(op)) return;
        if (enroll && verify.online() && !verify.apple.authentication_required && !verify.microsoft.authentication_required &&
            !physical_hint(verify.apple) && !physical_hint(verify.microsoft) &&
            verify.apple.state != EndpointState::cancelled && verify.microsoft.state != EndpointState::cancelled &&
            verify.complete_result != CompleteCheckResult::cancelled &&
            !token.cancelled() && expected && expected->epoch == epoch_ && expected->account == generation_ &&
            expected->draft == draft_revision_ && expected->mode == mode_ && area == area_ &&
            memory_gen == memory_generation_ && expected_route == authentication_route_ && revision == recovery_revision_ &&
            !recovery_write_blocked_ && !recovery_write_failed_ && policy_.holds().empty() && new_network_locked()) {
            enroll = false;
            remember_verified_locked(target, {});
        }
        if (verify.complete_base_passed() && !verify.apple.authentication_required &&
            !verify.microsoft.authentication_required && !token.cancelled()) {
            if (automatic && attempt.credential_submission_started) verified_recovery_id_ = op.id;
            if (candidate && matches_success_locked(*candidate)) early_ = std::move(candidate);
        }
        if (verify.online() && ((bound && verify.complete_base_passed()) || !verify.complete_partial())) return;
    }
    if (last_report_ && last_report_->complete_partial()) {
        status_ = EngineStatus::online;
        return;
    }
    status_ = EngineStatus::accepted;
    emit(std::string(copy::text("event.accepted")));
}

void ConnectionEngine::handle_attempt_locked(OperationKind kind, CampusArea target, std::optional<std::uint64_t> gen,
                                             const LoginAttempt& attempt) {
    last_attempt_ = attempt;
    current_attempt_at_ = hooks_.wall_now();
    pending_change_ = true;
    if (attempt.outcome == Outcome::success) {
        last_success_area_ = target;
        const auto released = policy_.record_success(target, gen, epoch_);
        if (recovery_repaired_ && kind == OperationKind::manual && gen && !released.empty()) recovery_repaired_ = false;
        policy_.accepted(now(), authentication_scope_locked());
        policy_.reset_failures();
        emit(std::string(copy::text(target == CampusArea::dormitory ? "event.succeededDormitory" : "event.succeededTeaching")));
        if (!released.empty()) emit(copy::format("event.holdReleased", {{"area", area_text(target)}}));
        if (kind == OperationKind::manual && identity_ && link_active_) policy_.authorize();
        touch_memory_locked(target, true);
        return;
    }
    if (attempt.outcome == Outcome::cancelled) {
        preserve_pending_submission_locked();
        status_ = EngineStatus::cancelled;
        return;
    }
    if (attempt.outcome == Outcome::security) {
        if (recovery_repaired_) {
            policy_.remove_sole_security_hold();
            recovery_repaired_ = false;
        }
        tls_hold_.reset();
        if (attempt.error == PortalError::tls && attempt.campus_tls_failure && !attempt.credential_submission_started &&
            target == CampusArea::teaching && gen == generation_ && saved_ && policy_.holds().empty()) {
            if (const auto memory = teaching_memory_token_locked()) tls_hold_ = TlsHold{*memory, generation_};
        }
    }
    const auto hold = policy_.record_failure(area_ == CampusArea::automatic, target, gen, epoch_, attempt);
    switch (attempt.outcome) {
        case Outcome::rejected:
        case Outcome::invalidCredentials: status_ = EngineStatus::rejected; break;
        case Outcome::uncertain: status_ = EngineStatus::uncertain; break;
        case Outcome::security: status_ = EngineStatus::security; break;
        default: status_ = EngineStatus::unavailable; break;
    }
    const std::string reason_key = attempt.error != PortalError::none
                                       ? "portalError." + std::string(to_string(attempt.error))
                                       : (attempt.outcome == Outcome::rejected ? std::string("portalError.rejected")
                                                                               : "portalError." + std::string(to_string(attempt.outcome)));
    emit(copy::format("event.failed", {{"reason", std::string(copy::text(reason_key))}}));
    if (hold && hold->reason == HoldReason::credentials && hold->area) {
        emit(copy::format("event.holdCreated",
                          {{"area", area_text(hold->area)},
                           {"scope", std::string(copy::text(hold->sticky() ? "hold.scope.sticky" : "hold.scope.network"))}}));
    }
    if (kind == OperationKind::automatic) policy_.failed();
}

bool ConnectionEngine::paused_locked() const {
    if (mode_ != MonitoringMode::recover || !saved_) return false;
    if (recovery_write_blocked_ || recovery_write_failed_) return true;
    const std::optional<std::uint64_t> gen = generation_;
    if (policy_.global_hold(gen, epoch_)) return true;
    if (area_ == CampusArea::automatic)
        return policy_.blocking(CampusArea::teaching, gen, epoch_) && policy_.blocking(CampusArea::dormitory, gen, epoch_);
    return policy_.blocking(area_, gen, epoch_) != nullptr;
}

std::optional<HoldReason> ConnectionEngine::pause_reason_locked() const {
    if (!paused_locked()) return std::nullopt;
    if (recovery_write_blocked_ || recovery_write_failed_) return HoldReason::security;
    const std::optional<std::uint64_t> gen = generation_;
    if (const Hold* h = policy_.global_hold(gen, epoch_)) return h->reason;
    const CampusArea probe = area_ == CampusArea::automatic ? CampusArea::teaching : area_;
    if (const Hold* h = policy_.blocking(probe, gen, epoch_)) return h->reason;
    return HoldReason::credentials;
}

AutoLoginState ConnectionEngine::auto_login_locked() const {
    if (mode_ != MonitoringMode::recover) return AutoLoginState::off;
    if (!saved_) return AutoLoginState::needsAccount;
    if (paused_locked()) return AutoLoginState::paused;
    if (descriptors_.size() > 1) return AutoLoginState::awaitingProof;
    if (!policy_.authorized() && requires_physical_binding_ && authentication_route_ &&
        memory_level_ != MatchLevel::medium && memory_level_ != MatchLevel::strong) return AutoLoginState::needsTrust;
    if (!policy_.authorized() && needs_dormitory_eligibility_locked()) {
        switch (memory_verdict(dormitory_memory_level_, last_discovery_.value_or(CampusDiscovery{}), memory_ambiguous_locked())) {
            case MemoryVerdict::authorized: break;
            case MemoryVerdict::awaitingProof:
                if (online_ && !last_discovery_) break;  // presentation only; a future login still requires fresh proof
                return AutoLoginState::awaitingProof;
            default: return AutoLoginState::needsTrust;
        }
    }
    if ((!online_ || status_ == EngineStatus::coolingDown) && cooldown_remaining_locked().has_value()) return AutoLoginState::coolingDown;
    if (area_ == CampusArea::automatic) {
        for (const Hold& h : policy_.holds())
            if (h.area && h.generation == std::optional<std::uint64_t>(generation_)) return AutoLoginState::limited;
    }
    return AutoLoginState::ready;
}

std::optional<CampusArea> ConnectionEngine::remembered_entry_locked() const {
    if (!memory_ok_ || !requires_physical_binding_ || !authentication_route_ || descriptors_.size() != 1) return std::nullopt;
    const auto match = memory_.match(authentication_route_->descriptor, hooks_.wall_now(), &suppressed_);
    if (match.level != MatchLevel::medium && match.level != MatchLevel::strong) return std::nullopt;
    const auto record = std::find_if(memory_.records().begin(), memory_.records().end(), [&](const MemoryRecord& value) {
        return value.id == match.record;
    });
    if (record == memory_.records().end() || !record->proof_teaching) return std::nullopt;
    if (record->area == "teaching") return CampusArea::teaching;
    if (record->area == "dormitory" && record->proof_dormitory) return CampusArea::dormitory;
    return std::nullopt;
}

ConnectionEngine::CampusServiceContext ConnectionEngine::campus_service_context_locked() const {
    return {epoch_, memory_generation_, area_, authentication_route_};
}

bool ConnectionEngine::automatic_campus_verification_eligible_locked() const {
    return mode_ == MonitoringMode::recover && !read_only_ && !sleeping_ && policy_.available && policy_.foreground &&
        remember_blocker_locked().empty() && (memory_level_ == MatchLevel::medium || memory_level_ == MatchLevel::strong);
}

void ConnectionEngine::invalidate_campus_service_locked() {
    if (tls_hold_) tls_hold_->verified_at.reset();
    automatic_campus_verification_operation_.reset();
    confirmed_campus_service_.reset();
    campus_service_retry_.reset();
    campus_verification_failed_ = false;
    last_discovery_.reset();
    last_routing_.reset();
    conflicting_campus_hints_ = false;
    pending_change_ = true;
}

void ConnectionEngine::confirm_remembered_campus_service(const ConnectionPolicy::Operation& op, const CancelToken& token,
                                                       const ConnectivityReport& report, std::uint64_t memory_generation) {
    CampusServiceContext context;
    CampusArea discovery_area;
    bool prefer_teaching = false, prefer_dormitory = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!policy_.owns(op) || token.cancelled() || memory_generation != memory_generation_ ||
            !automatic_campus_verification_eligible_locked()) return;
        context = campus_service_context_locked();
        if (confirmed_campus_service_ && confirmed_campus_service_->context == context &&
            now() < confirmed_campus_service_->refresh_after && required_campus_verification_locked() == Discovery::confirmed) return;
        if (campus_service_retry_ && campus_service_retry_->context == context && now() < campus_service_retry_->after) return;
        // This phase keeps the current owner and does not reserve or submit authentication.
        automatic_campus_verification_operation_ = op.id;
        confirmed_campus_service_.reset();
        campus_service_retry_ = CampusServiceRetry{context, now() + 30};
        start_discovery_locked();
        status_ = EngineStatus::discovering;
        const auto remembered_entry = remembered_entry_locked();
        prefer_teaching = remembered_entry == CampusArea::teaching;
        prefer_dormitory = remembered_entry == CampusArea::dormitory;
        discovery_area = discovery_scope(context.area, report, context.route.has_value(), prefer_teaching);
    }
    flush();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (automatic_campus_verification_operation_ != op.id || !policy_.owns(op) || token.cancelled() ||
            context != campus_service_context_locked() || !automatic_campus_verification_eligible_locked()) return;
    }
    const auto discovery = service_.discover(discovery_area, token);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (automatic_campus_verification_operation_ != op.id || !policy_.owns(op) || token.cancelled() ||
            context != campus_service_context_locked() || !automatic_campus_verification_eligible_locked()) return;
        last_discovery_ = discovery;
        current_verification_at_ = hooks_.wall_now();
        record_routing_locked(context.area, report, discovery,
            resolve_campus_routing(context.area, report, discovery, context.route.has_value(), prefer_teaching, prefer_dormitory));
        const bool confirmed = verified_scope_locked(context.area, report, discovery, context.route.has_value(), prefer_teaching, prefer_dormitory).has_value();
        if (confirmed) {
            // Refresh only during an ordinary healthy check. This timestamp grants no
            // authentication authority and never changes saved proof or its expiry.
            confirmed_campus_service_ = CampusServiceConfirmation{context, now() + kCampusServiceRefreshSeconds};
            campus_service_retry_.reset();
        } else {
            confirmed_campus_service_.reset();
            // Retry eligibility starts at completion. The controller retains its original cadence.
            campus_service_retry_ = CampusServiceRetry{context, now() + 30};
        }
        campus_verification_failed_ = !confirmed;
        automatic_campus_verification_operation_.reset();
        status_ = online_ ? EngineStatus::online : EngineStatus::idle;
        pending_change_ = true;
    }
    flush();
}

void ConnectionEngine::start_discovery_locked() {
    ++discovery_revision_;
    confirmed_campus_service_.reset();
    last_discovery_.reset();
    last_routing_.reset();
    campus_verification_failed_ = false;
    conflicting_campus_hints_ = false;
    pending_change_ = true;
}

void ConnectionEngine::record_routing_locked(CampusArea choice, const ConnectivityReport& report,
                                            const CampusDiscovery& discovery, const CampusRoutingResolution& routing) {
    last_routing_ = routing;
    routing_area_ = choice;
    routing_epoch_ = epoch_;
    routing_discovery_ = discovery;
    routing_apple_hint_ = physical_hint(report.apple);
    routing_microsoft_hint_ = physical_hint(report.microsoft);
}

std::optional<CampusRoutingResolution> ConnectionEngine::current_routing_locked() const {
    if (!last_discovery_) return std::nullopt;
    const auto report = last_report_.value_or(ConnectivityReport{});
    if (last_routing_ && routing_epoch_ == epoch_ && routing_area_ == area_ && routing_discovery_ == last_discovery_ &&
        routing_apple_hint_ == physical_hint(report.apple) && routing_microsoft_hint_ == physical_hint(report.microsoft)) return last_routing_;
    const auto remembered_entry = remembered_entry_locked();
    return resolve_campus_routing(area_, report, *last_discovery_, requires_physical_binding_ && authentication_route_.has_value(),
        remembered_entry == CampusArea::teaching, remembered_entry == CampusArea::dormitory);
}

bool ConnectionEngine::needs_dormitory_eligibility_locked() const {
    if (area_ != CampusArea::automatic) return area_ == CampusArea::dormitory;
    if (const auto routing = current_routing_locked()) {
        if (routing->decision == RoutingDecision::selected && routing->choice != CampusArea::automatic)
            return routing->choice == CampusArea::dormitory;
        if (routing->decision == RoutingDecision::conflictingHints || routing->decision == RoutingDecision::needsSelection) return false;
        if (routing->decision == RoutingDecision::unconfirmed) {
            const auto apple = last_report_ ? physical_hint(last_report_->apple) : std::nullopt;
            const auto microsoft = last_report_ ? physical_hint(last_report_->microsoft) : std::nullopt;
            if (apple && microsoft && apple != microsoft) return false;
            return (apple ? apple : microsoft) == CampusPortalHint::dormitory;
        }
    }
    return (last_discovery_ && last_discovery_->dormitory == Discovery::confirmed) ||
        dormitory_memory_level_ == MatchLevel::medium || dormitory_memory_level_ == MatchLevel::strong;
}

bool ConnectionEngine::needs_memory_update_locked() const {
    if ((memory_level_ != MatchLevel::medium && memory_level_ != MatchLevel::strong) || !needs_dormitory_eligibility_locked()) return false;
    const auto verdict = memory_verdict(dormitory_memory_level_, last_discovery_.value_or(CampusDiscovery{}), memory_ambiguous_locked());
    return verdict == MemoryVerdict::notRemembered || verdict == MemoryVerdict::conflict;
}

Discovery ConnectionEngine::required_campus_verification_locked() const {
    if (campus_verification_failed_) return Discovery::unconfirmed;
    if (!policy_.available || sleeping_ || !last_discovery_) return Discovery::notChecked;
    // A completed independent check used its own current hints. The published
    // connectivity report remains unchanged and may contain an older redirect.
    if (confirmed_campus_service_ && confirmed_campus_service_->context == campus_service_context_locked()) return Discovery::confirmed;
    if (const auto routing = current_routing_locked(); routing && routing->decision != RoutingDecision::selected) return Discovery::unconfirmed;
    if (last_discovery_->teaching == Discovery::confirmed &&
        (!needs_dormitory_eligibility_locked() || last_discovery_->dormitory == Discovery::confirmed)) return Discovery::confirmed;
    return last_discovery_->teaching == Discovery::notChecked && last_discovery_->dormitory == Discovery::notChecked
        ? Discovery::notChecked : Discovery::unconfirmed;
}

std::optional<CampusArea> ConnectionEngine::verified_scope_locked(CampusArea choice, const ConnectivityReport& report,
                                                                 const CampusDiscovery& discovery, bool bound, bool prefer_teaching, bool prefer_dormitory) const {
    const auto routing = resolve_campus_routing(choice, report, discovery, bound, prefer_teaching, prefer_dormitory);
    // Automatic denotes coverage of both services without a preferred login entry.
    // Authentication still requires a selected route before it reaches this helper.
    if (routing.decision == RoutingDecision::needsSelection && discovery.issue == CampusVerificationIssue::none &&
        choice == CampusArea::automatic && bound && discovery.teaching == Discovery::confirmed &&
        discovery.dormitory == Discovery::confirmed) return CampusArea::automatic;
    if (routing.decision != RoutingDecision::selected) return std::nullopt;
    const auto target = routing.choice;
    if (discovery.teaching != Discovery::confirmed) return std::nullopt;
    if (target == CampusArea::teaching || (target == CampusArea::automatic && discovery.teaching_client_bound)) return CampusArea::teaching;
    if (discovery.dormitory == Discovery::confirmed) return CampusArea::dormitory;
    return target == CampusArea::automatic ? std::optional<CampusArea>(CampusArea::teaching) : std::nullopt;
}

std::optional<double> ConnectionEngine::checked_at() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return checked_at_;
}

EngineSnapshot ConnectionEngine::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snapshot_locked();
}

EngineSnapshot ConnectionEngine::snapshot_locked() const {
    EngineSnapshot s;
    s.status = status_;
    if (last_report_) s.diagnosis = last_report_->diagnosis();
    s.last_report = last_report_;
    s.checked_at = checked_at_;
    s.report_revision = report_revision_;
    if (manual_recheck_ && !policy_.busy() && fast_recheck_allowed_locked() && !cooldown_remaining_locked())
        s.manual_recheck_seconds = 1;
    s.online = online_;
    s.busy = policy_.busy();
    s.busy_kind = policy_.active_kind();
    s.completed_automatic_id = completed_automatic_id_;
    s.automatic_recovery_verified = completed_automatic_id_ && completed_automatic_id_ == verified_recovery_id_;
    s.mode = mode_;
    s.area = area_;
    s.probe_mode = probe_mode_;
    s.read_only = read_only_;
    s.has_saved = saved_.has_value();
    s.draft_complete = Credentials{trim(draft_.account), draft_.password}.complete();
    s.unsaved_changes = saved_ ? !(*saved_ == draft_) : (!draft_.account.empty() || !draft_.password.empty());
    s.saved_account_hint = saved_ ? mask_account(saved_->account) : std::string();
    s.auto_login = auto_login_locked();
    s.paused = paused_locked();
    s.pause_reason = pause_reason_locked();
    s.holds = policy_.holds();
    s.cooldown_remaining = cooldown_remaining_locked();
    s.trusted = policy_.authorized();
    s.trust_revision = policy_.trust_revision();
    s.multiple_networks = descriptors_.size() > 1;
    s.can_trust = !read_only_ && policy_.available && identity_.has_value() && link_active_ && !policy_.authorized() && !s.multiple_networks
        && (!requires_physical_binding_ || authentication_route_.has_value());
    s.network_available = policy_.available;
    s.sleeping = sleeping_;
    s.tunnel = tunnel_;
    s.constrained = constrained_;
    s.interfaces = interfaces_;
    s.authentication_route = authentication_route_;
    s.system_interfaces = system_interfaces_;
    s.offer_forced_login = offer_forced_login_ && report_is_fresh(checked_at_, hooks_.wall_now());
    s.last_attempt = last_attempt_;
    s.last_success_area = last_success_area_;
    s.last_discovery = last_discovery_;
    s.current_attempt_at = current_attempt_at_;
    if (last_discovery_) s.current_verification_at = current_verification_at_;
    s.recovery_write_failed = recovery_write_failed_ || recovery_write_blocked_;
    s.recovery_unreadable = recovery_write_blocked_;
    s.recovery_repairable = recovery_repairable_;
    s.recovery_repaired = recovery_repaired_;
    s.submission_pending = recovery_submission_pending_;
    s.next_check_seconds = next_check_delay_locked();
    s.epoch = epoch_;
    if (saved_) s.generation = generation_;
    s.memory_level = memory_level_;
    s.remembered = memory_level_ == MatchLevel::medium || memory_level_ == MatchLevel::strong;
    s.needs_network_memory_update = needs_memory_update_locked();
    s.recovery_setup_has_network = (s.remembered && !s.needs_network_memory_update) ||
        (!requires_physical_binding_ && area_ == CampusArea::teaching);
    s.required_campus_verification = required_campus_verification_locked();
    s.required_campus_confirmed = s.required_campus_verification == Discovery::confirmed;
    s.dormitory_required = needs_dormitory_eligibility_locked();
    const auto routing = current_routing_locked();
    s.needs_selection = routing && routing->decision == RoutingDecision::needsSelection && !online_;
    s.discovery_revision = discovery_revision_;
    s.remember_blocker = remember_blocker_locked();
    s.can_remember = !policy_.busy() && s.remember_blocker.empty();
    s.can_login_and_remember = s.can_remember && !s.remembered && !s.needs_selection && !conflicting_campus_hints_ &&
        can_authenticate_locked(OperationKind::manual) && !recovery_repaired_ && !recovery_submission_pending_ &&
        !recovery_write_blocked_ && !recovery_write_failed_ && policy_.holds().empty() &&
        !cooldown_remaining_locked() && new_network_locked();
    s.verifying_memory = remembering_operation_.has_value();
    s.auto_verifying_campus = automatic_campus_verification_operation_.has_value();
    s.verifying_campus = campus_verification_operation_.has_value() || s.auto_verifying_campus;
    s.automatic_campus_verification_failed = automatic_campus_verification_eligible_locked() && campus_verification_failed_ &&
        campus_service_retry_ && campus_service_retry_->context == campus_service_context_locked();
    s.automatic_campus_verification_pending = s.automatic_campus_verification_failed;
    s.can_verify_campus = can_verify_campus_locked();
    s.can_recheck_tls = can_recheck_tls_locked();
    s.can_release_tls = s.can_recheck_tls && can_release_tls_locked();
    s.conflicting_campus_hints = conflicting_campus_hints_;
    s.memory_count = static_cast<std::size_t>(std::count_if(memory_.records().begin(), memory_.records().end(),
        [&](const MemoryRecord& record) { return !suppressed_.count(record.id); }));
    s.memory_unreadable = memory_unreadable_;
    s.memory_write_failed = memory_write_failed_;
    if (!s.multiple_networks && auto_login_locked() == AutoLoginState::awaitingProof) s.proof_wait = tunnel_ ? "tunnel" : "unconfirmed";
    else if (dormitory_memory_level_ == MatchLevel::conflict && auto_login_locked() == AutoLoginState::needsTrust) s.proof_wait = "conflict";
    return s;
}

bool ConnectionEngine::paused() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return paused_locked();
}

AutoLoginState ConnectionEngine::auto_login_state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return auto_login_locked();
}

int ConnectionEngine::next_check_delay() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return next_check_delay_locked();
}

std::optional<AuthenticationScope> ConnectionEngine::authentication_scope_locked() const {
    if (!requires_physical_binding_ || !authentication_route_ || !authentication_route_->descriptor.reliable()) return std::nullopt;
    AuthenticationScope scope{authentication_route_->descriptor.kind, authentication_route_->interface_key};
    return scope.valid() ? std::optional<AuthenticationScope>(scope) : std::nullopt;
}

std::optional<double> ConnectionEngine::cooldown_remaining_locked() const {
    return policy_.cooldown_remaining(now(), authentication_scope_locked());
}

bool ConnectionEngine::can_prioritize_recovery_locked() const {
    return rapid_recovery_until_ && now() < *rapid_recovery_until_ && mode_ == MonitoringMode::recover && !read_only_ &&
        saved_ && policy_.available && policy_.foreground && !sleeping_ && !paused_locked() &&
        !recovery_submission_pending_ && !cooldown_remaining_locked().has_value();
}

bool ConnectionEngine::preparation_retry_current_locked(CampusArea target) const {
    return preparation_retry_ && preparation_retry_->context == campus_service_context_locked() &&
        preparation_retry_->credential_generation == generation_ && preparation_retry_->target == target;
}

int ConnectionEngine::next_check_delay_locked() const {
    if (early_ && early_->last_signal && policy_.cooling_down(now()) && matches_success_locked(*early_))
        return static_cast<int>(std::clamp(std::ceil(early_->success_at + 10 - now()), 1.0, 10.0));
    if (fast_recheck_ && fast_recheck_allowed_locked() && !cooldown_remaining_locked()) return 1;
    if (mode_ == MonitoringMode::recover && !read_only_ && !paused_locked() &&
        !cooldown_remaining_locked() && preparation_retry_ && preparation_retry_current_locked(preparation_retry_->target) &&
        now() < preparation_retry_->after) {
        return static_cast<int>(std::clamp(std::ceil(preparation_retry_->after - now()), 1.0, 300.0));
    }
    if (mode_ == MonitoringMode::recover && !read_only_ && probe_mode_ == ProbeMode::quick &&
        session_audit_after_ && now() >= *session_audit_after_ && partial_attempt_used_ && consecutive_transport_passes_ == 1 &&
        policy_.available && !sleeping_ && !paused_locked()) return 2;
    if (rapid_recovery_until_ && now() < *rapid_recovery_until_ && status_ == EngineStatus::idle &&
        policy_.available && !sleeping_ && mode_ != MonitoringMode::manual) return 0;
    if (full_check_pending_ && policy_.available && !sleeping_ && probe_mode_ == ProbeMode::complete && !paused_locked() && !recovery_submission_pending_) return 2;
    if (can_prioritize_recovery_locked() && status_ != EngineStatus::needsTrust) {
        if (!last_report_ || status_ == EngineStatus::idle) return 0;
        if (policy_.consecutive_probe_failures() == 1) return 1;
        if (!online_) return 3;
    }
    if (mode_ == MonitoringMode::recover && !read_only_ && consecutive_partial_ == 1 && !partial_attempt_used_ &&
        !paused_locked() && !cooldown_remaining_locked().has_value()) {
        const bool login_redirect = requires_physical_binding_ && authentication_route_ && last_report_ &&
            ((physical_hint(last_report_->apple) && last_report_->apple.authentication_required) ||
             (physical_hint(last_report_->microsoft) && last_report_->microsoft.authentication_required));
        return login_redirect ? 1 : 5;
    }
    const int delay = policy_.next_check_delay(constrained_, now(), paused_locked());
    if (mode_ == MonitoringMode::recover && !read_only_ && saved_ && !constrained_ &&
        policy_.available && policy_.foreground && !sleeping_ && !paused_locked() &&
        status_ == EngineStatus::online && requires_physical_binding_ && authentication_route_ && descriptors_.size() == 1 &&
        (policy_.authorized() || memory_level_ == MatchLevel::medium || memory_level_ == MatchLevel::strong)) return std::min(delay, 15);
    return delay;
}

Credentials ConnectionEngine::draft() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return draft_;
}

bool ConnectionEngine::draft_matches_saved() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return saved_ && saved_->account == trim(draft_.account) && saved_->password == draft_.password;
}

// ---------------- network memory ----------------
void ConnectionEngine::refresh_memory_locked() {
    memory_level_ = MatchLevel::none;
    dormitory_memory_level_ = MatchLevel::none;
    memory_record_.clear();
    dormitory_memory_record_.clear();
    memory_area_.clear();
    if (!memory_ok_ || !policy_.available || sleeping_ || !link_active_ || !identity_ || identity_->empty() || descriptors_.empty() ||
        (requires_physical_binding_ && !authentication_route_)) return;
    const auto m = memory_.match_any(descriptors_, hooks_.wall_now(), &suppressed_);
    memory_level_ = m.level;
    memory_record_ = m.record;
    memory_area_ = m.area;
    const auto dorm = memory_.match_any(descriptors_, hooks_.wall_now(), &suppressed_, true);
    dormitory_memory_level_ = dorm.level;
    dormitory_memory_record_ = dorm.record;
}

bool ConnectionEngine::restore_memory(const std::optional<std::string>& text) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (remembering_operation_ || campus_verification_operation_ || automatic_campus_verification_operation_) cancel_locked(true);
    invalidate_campus_service_locked();
    ++memory_generation_;
    memory_ok_ = false;
    memory_unreadable_ = false;
    pending_change_ = true;
    if (!hooks_.random_hex || !hooks_.persist_memory) return true;  // memory support is disabled
    if (!text) {
        memory_ = NetworkMemory(hooks_.random_hex());
        memory_ok_ = memory_.has_salt();
    } else if (auto decoded = NetworkMemory::decode(*text, hooks_.wall_now()); decoded && decoded->has_salt()) {
        memory_ = std::move(*decoded);
        memory_ok_ = true;
    } else {
        memory_unreadable_ = true;
        return false;
    }
    refresh_memory_locked();
    return true;
}

bool ConnectionEngine::new_network_locked() const {
    // Merging aliases and Wi-Fi preferences requires the separate network management flow.
    return requires_physical_binding_ && authentication_route_ && !multiple_physical_ &&
        remember_blocker_locked().empty() && memory_.matching_ids(descriptors_, hooks_.wall_now()).empty();
}

std::string ConnectionEngine::remember_blocker_locked() const {
    if (read_only_) return "readOnly";
    if (memory_unreadable_) return "unreadable";
    if (!memory_ok_ || !policy_.available || sleeping_ || !link_active_ || !identity_ || identity_->empty() ||
        (requires_physical_binding_ && !authentication_route_)) return "needsProof";
    if (descriptors_.size() != 1 || !descriptors_.front().reliable()) return descriptors_.empty() ? "needsProof" : "unreliable";
    return "";
}

bool ConnectionEngine::commit_memory_locked(NetworkMemory next, const std::vector<std::string>& ids_to_suppress,
                                             const std::string& freshly_remembered) {
    for (const auto& id : suppressed_)
        if (id != freshly_remembered) next.forget(id);
    if (hooks_.persist_memory && hooks_.persist_memory(next.encode())) {
        memory_ = std::move(next);
        memory_write_failed_ = false;
        return true;
    }
    // The old file is untouched. A revocation still has to hold for this session.
    for (const auto& id : ids_to_suppress) suppressed_.insert(id);
    memory_write_failed_ = true;
    invalidate_early_locked();
    return false;
}

void ConnectionEngine::touch_memory_locked(CampusArea area, bool authenticated) {
    const std::string& record = area == CampusArea::dormitory ? dormitory_memory_record_ : memory_record_;
    if (!memory_ok_ || record.empty()) return;
    const auto& records = memory_.records();
    const auto prior = std::find_if(records.begin(), records.end(), [&](const MemoryRecord& item) { return item.id == record; });
    if (prior == records.end()) return;
    const std::string preferred = authenticated ? (area == CampusArea::dormitory ? "dormitory" : "teaching") : prior->area;
    NetworkMemory next = memory_;
    const bool changed = authenticated && area == CampusArea::teaching && prior->proof_dormitory
        ? next.prefer_authenticated_area(record, preferred) : next.touch(record, hooks_.wall_now(), preferred);
    if (changed) {
        commit_memory_locked(std::move(next), {});
        refresh_memory_locked();
    }
}

ConnectionEngine::RememberResult ConnectionEngine::remember_rejection_locked() const {
    const auto blocker = remember_blocker_locked();
    if (blocker == "readOnly") return RememberResult::readOnly;
    if (blocker == "unreadable") return RememberResult::unreadable;
    if (blocker == "unreliable") return RememberResult::unreliable;
    if (policy_.busy()) return RememberResult::busy;
    return RememberResult::needsProof;
}

std::optional<ConnectionEngine::RememberRequest> ConnectionEngine::prepare_remember() {
    RememberRequest request;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (policy_.busy() || !remember_blocker_locked().empty()) return std::nullopt;
        const auto operation = policy_.begin(OperationKind::manual);
        if (!operation) return std::nullopt;
        completed_automatic_id_ = 0;
        request.operation_ = *operation;
        request.epoch_ = epoch_;
        request.memory_generation_ = memory_generation_;
        request.area_ = area_;
        request.selection_report_ = last_report_.value_or(ConnectivityReport{});
        const auto remembered_entry = remembered_entry_locked();
        request.prefer_teaching_ = remembered_entry == CampusArea::teaching;
        request.prefer_dormitory_ = remembered_entry == CampusArea::dormitory;
        request.route_ = authentication_route_;
        request.merging_record_ids_ = memory_.merge_candidates(descriptors_.front(), hooks_.wall_now());
        token_ = request.token_;
        remembering_operation_ = operation->id;
        confirmed_campus_service_.reset();
        campus_service_retry_.reset();
        start_discovery_locked();
        offer_forced_login_ = false;
        status_ = EngineStatus::discovering;
        pending_change_ = true;
    }
    flush();
    return request;
}

bool ConnectionEngine::owns_remember_locked(const RememberRequest& request) const {
    return remembering_operation_ == request.operation_.id && policy_.owns(request.operation_) &&
        !request.token_.cancelled() && epoch_ == request.epoch_ && memory_generation_ == request.memory_generation_ &&
        area_ == request.area_ && authentication_route_ == request.route_ &&
        remember_blocker_locked().empty();
}

bool ConnectionEngine::can_verify_campus_locked() const {
    return !policy_.busy() && remember_blocker_locked().empty() &&
        (memory_level_ == MatchLevel::medium || memory_level_ == MatchLevel::strong);
}

std::optional<ConnectionEngine::CampusVerificationRequest> ConnectionEngine::prepare_verify_campus() {
    CampusVerificationRequest request;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!can_verify_campus_locked()) return std::nullopt;
        const auto operation = policy_.begin(OperationKind::manual);
        if (!operation) return std::nullopt;
        completed_automatic_id_ = 0;
        request.operation_ = *operation;
        request.epoch_ = epoch_;
        request.memory_generation_ = memory_generation_;
        request.area_ = area_;
        request.selection_report_ = last_report_.value_or(ConnectivityReport{});
        const auto remembered_entry = remembered_entry_locked();
        request.prefer_teaching_ = remembered_entry == CampusArea::teaching;
        request.prefer_dormitory_ = remembered_entry == CampusArea::dormitory;
        request.route_ = authentication_route_;
        request.previous_status_ = status_;
        token_ = request.token_;
        campus_verification_operation_ = operation->id;
        confirmed_campus_service_.reset();
        campus_service_retry_.reset();
        start_discovery_locked();
        status_ = EngineStatus::discovering;
        pending_change_ = true;
    }
    flush();
    return request;
}

bool ConnectionEngine::owns_campus_verification_locked(const CampusVerificationRequest& request) const {
    return campus_verification_operation_ == request.operation_.id && policy_.owns(request.operation_) &&
        !request.token_.cancelled() && epoch_ == request.epoch_ && memory_generation_ == request.memory_generation_ &&
        area_ == request.area_ && authentication_route_ == request.route_ && remember_blocker_locked().empty() &&
        (memory_level_ == MatchLevel::medium || memory_level_ == MatchLevel::strong);
}

ConnectionEngine::CampusVerificationResult ConnectionEngine::verify_campus(const CampusVerificationRequest& request) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!owns_campus_verification_locked(request)) return CampusVerificationResult::cancelled;
    }
    const bool bound = service_.set_expected_physical_route(request.route_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!owns_campus_verification_locked(request)) return CampusVerificationResult::cancelled;
    }
    auto selection_report = request.selection_report_;
    if (bound && refresh_selection_hints(request.area_, selection_report)) {
        selection_report = service_.probe_verification_hints(request.token_);
        std::lock_guard<std::mutex> lock(mutex_);
        if (!owns_campus_verification_locked(request)) return CampusVerificationResult::cancelled;
    }
    CampusDiscovery discovery;
    if (bound) discovery = service_.discover(discovery_scope(request.area_, selection_report,
        request.route_.has_value(), request.prefer_teaching_), request.token_);
    CampusVerificationResult result = CampusVerificationResult::unavailable;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!owns_campus_verification_locked(request)) return CampusVerificationResult::cancelled;
        if (bound) {
            last_discovery_ = discovery;
            current_verification_at_ = hooks_.wall_now();
            record_routing_locked(request.area_, selection_report, discovery,
                resolve_campus_routing(request.area_, selection_report, discovery,
                    request.route_.has_value(), request.prefer_teaching_, request.prefer_dormitory_));
            result = verified_scope_locked(request.area_, selection_report, discovery,
                request.route_.has_value(), request.prefer_teaching_, request.prefer_dormitory_) ? CampusVerificationResult::confirmed : CampusVerificationResult::needsProof;
        }
        campus_verification_failed_ = result != CampusVerificationResult::confirmed;
        if (result == CampusVerificationResult::confirmed)
            confirmed_campus_service_ = CampusServiceConfirmation{campus_service_context_locked(), now() + kCampusServiceRefreshSeconds};
        // A service check never changes memory age/preference, trust, holds, cooldown or probe history.
        policy_.finish(request.operation_);
        campus_verification_operation_.reset();
        if (result == CampusVerificationResult::confirmed && can_recheck_tls_locked() &&
            last_routing_ && last_routing_->decision == RoutingDecision::selected &&
            last_routing_->choice == CampusArea::teaching && discovery.teaching == Discovery::confirmed &&
            discovery.issue == CampusVerificationIssue::none && !conflicting_campus_hints_) {
            tls_hold_->context = campus_service_context_locked();
            tls_hold_->verified_at = now();
            tls_hold_->discovery = discovery_revision_;
            tls_hold_->draft = draft_revision_;
        }
        status_ = request.previous_status_;
        pending_change_ = true;
    }
    flush();
    return result;
}

ConnectionEngine::RememberResult ConnectionEngine::remember_verified_locked(CampusArea scope,
        const std::vector<std::string>& merging) {
    RememberResult result;
    const bool dormitory_scope = scope == CampusArea::dormitory;
    const bool both = scope == CampusArea::automatic;
    NetworkMemory next = memory_;
    const auto id = next.remember(descriptors_.front(), both ? "" : dormitory_scope ? "dormitory" : "teaching",
                                  true, both || dormitory_scope, hooks_.wall_now(), hooks_.random_hex());
    if (!id) result = RememberResult::unreliable;
    else if (hooks_.prepare_memory_merge && [&] {
        std::vector<std::string> removed;
        for (const auto& candidate : merging)
            if (std::none_of(next.records().begin(), next.records().end(), [&](const MemoryRecord& record) { return record.id == candidate; }))
                removed.push_back(candidate);
        return !removed.empty() && !hooks_.prepare_memory_merge(*id, removed);
    }()) result = RememberResult::failed;
    else if (!commit_memory_locked(std::move(next), {}, *id)) result = RememberResult::failed;
    else {
        invalidate_early_locked();
        if (dormitory_scope) policy_.authorize();  // teaching memory only selects Wi-Fi; it grants no session trust
        suppressed_.erase(*id);
        refresh_memory_locked();
        confirmed_campus_service_ = CampusServiceConfirmation{campus_service_context_locked(), now() + kCampusServiceRefreshSeconds};
        campus_service_retry_.reset();
        emit(std::string(copy::text("event.remembered")));
        result = RememberResult::remembered;
    }
    return result;
}

ConnectionEngine::RememberResult ConnectionEngine::trust_and_remember() {
    const auto request = prepare_remember();
    if (request) return trust_and_remember(*request);
    std::lock_guard<std::mutex> lock(mutex_);
    return remember_rejection_locked();
}

ConnectionEngine::RememberResult ConnectionEngine::trust_and_remember(const RememberRequest& request) {
    std::optional<physical::Route> expected;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!owns_remember_locked(request)) return RememberResult::cancelled;
        expected = request.route_;
    }
    if (!service_.set_expected_physical_route(expected)) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // Binding may synchronously observe a changed path or cancellation. Only
            // this request may release its operation or publish its failed proof.
            if (!owns_remember_locked(request)) return RememberResult::cancelled;
            status_ = online_ ? EngineStatus::online : paused_locked() ? EngineStatus::paused : EngineStatus::unconfirmed;
            policy_.finish(request.operation_);
            remembering_operation_.reset();
            pending_change_ = true;
        }
        flush();
        return RememberResult::needsProof;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!owns_remember_locked(request)) return RememberResult::cancelled;
    }
    auto selection_report = request.selection_report_;
    if ((request.area_ == CampusArea::automatic && request.route_) ||
        refresh_selection_hints(request.area_, selection_report)) {
        selection_report = service_.probe_verification_hints(request.token_);
        std::lock_guard<std::mutex> lock(mutex_);
        if (!owns_remember_locked(request)) return RememberResult::cancelled;
    }
    // The selected area is fixed when the operation is reserved. Discovery never reads credentials.
    const auto discovery = service_.discover(request.area_ == CampusArea::teaching ? CampusArea::teaching : CampusArea::dormitory,
                                             request.token_);
    RememberResult result = RememberResult::needsProof;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!owns_remember_locked(request)) return RememberResult::cancelled;
        last_discovery_ = discovery;
        current_verification_at_ = hooks_.wall_now();
        record_routing_locked(request.area_, selection_report, discovery,
            resolve_campus_routing(request.area_, selection_report, discovery,
                request.route_.has_value(), request.prefer_teaching_, request.prefer_dormitory_));
        const auto scope = verified_scope_locked(request.area_, selection_report, discovery,
            request.route_.has_value(), request.prefer_teaching_, request.prefer_dormitory_);
        if (scope) result = remember_verified_locked(*scope, request.merging_record_ids_);
        // Discovery alone cannot prove Internet connectivity or settle an authentication hold.
        status_ = online_ ? EngineStatus::online : paused_locked() ? EngineStatus::paused : EngineStatus::idle;
        if (result == RememberResult::needsProof && !online_ && !paused_locked()) status_ = EngineStatus::unconfirmed;
        policy_.finish(request.operation_);
        remembering_operation_.reset();
        pending_change_ = true;
    }
    flush();
    return result;
}

void ConnectionEngine::forget_network(const std::string& id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (read_only_ || !memory_ok_) return;
        const auto ids = memory_.equivalent_ids(id);
        if (ids.empty()) return;
        const auto current = memory_.matching_ids(descriptors_, hooks_.wall_now());
        const bool affects_current = std::any_of(ids.begin(), ids.end(), [&](const std::string& removed) {
            return std::find(current.begin(), current.end(), removed) != current.end();
        });
        if (affects_current) {
            if (policy_.busy()) cancel_locked(false);
            invalidate_campus_service_locked();
            ++memory_generation_;
            policy_.revoke_authorization();
        }
        NetworkMemory next = memory_;
        for (const auto& removed : ids) next.forget(removed);
        commit_memory_locked(std::move(next), ids);
        refresh_memory_locked();
        emit(std::string(copy::text("event.forgot")));
        pending_change_ = true;
    }
    flush();
}

void ConnectionEngine::forget_current_network() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (read_only_) return;
        if (policy_.busy()) cancel_locked(false);
        invalidate_campus_service_locked();
        ++memory_generation_;
        policy_.revoke_authorization();
        if (memory_ok_) {
            NetworkMemory next = memory_;
            const auto ids = memory_.matching_ids(descriptors_, hooks_.wall_now());
            for (const auto& id : ids) next.forget(id);
            if (!ids.empty()) commit_memory_locked(std::move(next), ids);
        }
        refresh_memory_locked();
        emit(std::string(copy::text("event.forgot")));
        pending_change_ = true;
    }
    flush();
}

void ConnectionEngine::forget_all_networks() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (read_only_) return;
        if (policy_.busy()) cancel_locked(false);
        invalidate_campus_service_locked();
        ++memory_generation_;
        policy_.revoke_authorization();
        if (memory_ok_) {
            std::vector<std::string> ids;
            for (const auto& r : memory_.records()) ids.push_back(r.id);
            NetworkMemory next = memory_;
            next.forget_all();
            if (!ids.empty()) commit_memory_locked(std::move(next), ids);
        }
        refresh_memory_locked();
        emit(std::string(copy::text("event.forgotAll")));
        pending_change_ = true;
    }
    flush();
}

std::vector<std::string> ConnectionEngine::current_remembered_ids() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!memory_ok_ || !policy_.available || sleeping_ || !link_active_ || !identity_ || identity_->empty() ||
        descriptors_.size() != 1 || !descriptors_.front().reliable()) return {};
    auto ids = memory_.matching_ids(descriptors_, hooks_.wall_now());
    ids.erase(std::remove_if(ids.begin(), ids.end(), [&](const std::string& id) { return suppressed_.count(id) != 0; }), ids.end());
    return ids;
}

std::vector<MemoryRecord> ConnectionEngine::remembered_networks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<MemoryRecord> out;
    for (const auto& r : memory_.records())
        if (!suppressed_.count(r.id)) out.push_back(r);
    return out;
}

}  // namespace szu

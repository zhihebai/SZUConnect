#pragma once

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace earlytest {
using wiredtest::hint;
using wiredtest::online;

inline ConnectivityReport lost() { return hint(CampusPortalHint::teaching); }

inline ConnectivityReport anomaly(EndpointState apple, EndpointState microsoft = EndpointState::unexpectedResponse) {
    auto report = ConnectivityReport::simple(false, false);
    report.apple.state = apple;
    report.microsoft.state = microsoft;
    return report;
}

struct Session : wiredtest::Fixture {
    const double zero = clock + 1;
    const double wall_zero = wall + 1;

    explicit Session(ProbeMode mode = ProbeMode::complete) : wiredtest::Fixture(CampusArea::automatic, "teaching") {
        engine->set_probe_mode(mode);
    }

    void at(double seconds) {
        clock = zero + seconds;
        wall = wall_zero + seconds;
    }

    void observe(double seconds, const ConnectivityReport& report = lost()) {
        at(seconds);
        service.response = report;
        engine->automatic_round();
    }

    void start(Harness& t, bool follow_up = true) {
        observe(-1);
        observe(0);
        const auto state = engine->snapshot();
        t.check(state.tunnel && state.remembered && !state.multiple_networks && state.authentication_route == route &&
            state.online && state.automatic_recovery_verified && state.last_report && state.last_report->complete_base_passed() &&
            service.submissions == std::vector<CampusArea>{CampusArea::teaching} && state.cooldown_remaining == 90,
            "t=0: one saved login verified on the remembered physical interface under TUN");
        if (follow_up) {
            observe(2, online());
            t.check(!engine->snapshot().automatic_recovery_verified, "later probes cannot claim an earlier submission");
        }
    }
};
}  // namespace earlytest

inline void early_recovery_tests(Harness& t) {
    using namespace earlytest;
    t.begin("early-recovery-clock");
    struct Timing { int first, second; std::size_t total; };
    constexpr Timing cases[] = {{3, 9, 1}, {3, 10, 2}, {9, 10, 2}, {20, 20, 1}, {21, 22, 2},
        {21, 41, 2}, {21, 42, 1}, {88, 89, 2}, {89, 90, 2}};
    for (const auto [first, second, total] : cases) {
        Session f;
        f.start(t);
        const auto label = std::to_string(first) + "/" + std::to_string(second);
        f.observe(first);
        t.check(f.service.attempts.size() == 1 && f.engine->next_check_delay() == std::max(1, 10 - first),
            "first signal schedules confirmation without credentials at " + label);
        f.observe(second);
        t.check(f.service.attempts.size() == total && f.service.submissions == std::vector<CampusArea>(total, CampusArea::teaching),
            "submission count at " + label);
        if (total == 2) {
            t.check(f.engine->snapshot().online && f.engine->snapshot().cooldown_remaining == 90,
                "verified retry starts a new full cooldown at " + label);
            if (second < 90) {
                f.observe(second + 2, online());
                f.observe(second + 21);
                f.observe(second + 22);
                t.check(f.service.attempts.size() == 2, "no chained exception after " + label);
            }
        }
    }
    for (const auto mode : {ProbeMode::quick, ProbeMode::complete}) {
        Session f(mode);
        f.start(t, false);
        f.observe(21);
        f.observe(22);
        t.check(f.service.submissions.size() == 2, mode == ProbeMode::quick ?
            "quick monitoring accepts same-operation verification" : "deferred full check does not swallow the first loss");
    }

    t.begin("early-recovery-evidence");
    auto partial = lost();
    partial.apple.state = EndpointState::success;
    for (const auto& signal : {partial, anomaly(EndpointState::tls), anomaly(EndpointState::timeout)}) {
        Session f;
        f.start(t);
        f.observe(21, signal);
        t.check(f.service.attempts.size() == 1 && f.engine->snapshot().online == signal.online() &&
            f.engine->next_check_delay() == 1, "single public success stays online while a login redirect gets rechecked");
        const auto before = f.service.discoveries.size();
        f.observe(22, signal);
        t.check(f.service.discoveries.size() > before && f.service.discovery_bindings.back() == f.route.interface_key &&
            f.service.submissions == std::vector<CampusArea>(2, CampusArea::teaching) &&
            f.service.attempt_bindings.back() == f.route.interface_key && f.service.fixture_credentials,
            "failure pattern requires fresh campus proof and one submission on the original binding");
    }
    auto success_page = lost();
    success_page.microsoft.authentication_required = false;
    auto http_error = anomaly(EndpointState::tls);
    http_error.microsoft.unexpected_http_error = true;
    auto website = online();
    website.complete_result = CompleteCheckResult::partial;
    website.recovery_evidence = true;
    website.campus_recovery_evidence = false;
    const std::pair<const char*, ConnectivityReport> ignored[] = {
        {"both timeouts", anomaly(EndpointState::timeout, EndpointState::timeout)},
        {"DNS and unexpected content", anomaly(EndpointState::dns)},
        {"TLS and HTTP error", http_error},
        {"Apple alone", anomaly(EndpointState::success)},
        {"Microsoft alone", anomaly(EndpointState::tls, EndpointState::success)},
        {"non-campus redirect", anomaly(EndpointState::success, EndpointState::redirect)},
        {"success page", success_page}, {"other area", hint(CampusPortalHint::dormitory)},
        {"conflict", hint(CampusPortalHint::teaching, CampusPortalHint::dormitory)},
        {"cancelled", anomaly(EndpointState::cancelled)}, {"healthy", online()}, {"website only", website}
    };
    for (const auto& [label, report] : ignored) {
        Session f;
        f.start(t);
        f.observe(21, report);
        f.observe(22, report);
        t.check(f.service.attempts.size() == 1 && f.engine->snapshot().online == report.online(),
            std::string("no early authentication for ") + label);
    }
    {
        Session f;
        f.start(t);
        f.service.proof = {Discovery::unconfirmed, Discovery::confirmed, false, CampusVerificationIssue::tls};
        const auto before = f.service.discoveries.size();
        f.observe(21, anomaly(EndpointState::tls));
        f.observe(22, anomaly(EndpointState::tls));
        t.check(f.service.discoveries.size() > before && f.service.attempts.size() == 1,
            "Apple TLS plus unexpected content cannot override failed campus TLS or switch to dormitory");
    }
    {
        Session f;
        f.start(t);
        f.at(21);
        f.service.response = lost();
        f.engine->check_complete();
        f.observe(22);
        t.check(f.service.attempts.size() == 1, "a read-only check cannot supply the first automatic observation");
    }

    {
        Session f;
        f.start(t, false);
        f.observe(21, partial);
        f.observe(22, partial);
        t.check(f.service.submissions.size() == 2, "two fresh partial prompts after immediate verification");
    }
    {
        Session f;
        f.at(0);
        f.service.response = lost();
        f.engine->connect();
        f.observe(2, online());
        f.observe(21);
        f.observe(22);
        t.check(f.service.submissions.size() == 2, "a normal verified saved-account login can seed one recovery");
    }
    for (bool conflict : {false, true}) {
        wiredtest::Fixture f(CampusArea::automatic, "dormitory");
        const auto dorm = hint(CampusPortalHint::dormitory);
        f.service.response = dorm;
        f.engine->automatic_round();
        ++f.clock;
        f.engine->automatic_round();
        f.clock += 2;
        f.engine->automatic_round();
        f.service.proof.teaching_client_bound = conflict;
        f.service.response = anomaly(EndpointState::timeout);
        f.clock += 19;
        f.engine->automatic_round();
        ++f.clock;
        f.engine->automatic_round();
        t.check(f.service.submissions == std::vector<CampusArea>(conflict ? 1 : 2, CampusArea::dormitory),
                "a fresh teaching configuration cannot redirect an early dormitory retry");
    }
    t.begin("early-recovery-invalidation");
    for (bool targeted : {true, false}) {
        Session f;
        t.check(f.engine->trust_current_network(), "temporary trust coexists with network memory");
        f.start(t);
        f.observe(21);
        if (targeted) {
            t.check(f.engine->revoke_current_trust(f.engine->snapshot()), "revoke only current trust");
        } else {
            f.engine->revoke_trust();
        }
        f.observe(22);
        f.observe(23);
        const auto state = f.engine->snapshot();
        t.check(!state.trusted && state.remembered && f.service.submissions.size() == 1 &&
                state.cooldown_remaining == 67, "revocation drops early eligibility without removing saved memory");
    }
    for (const std::string reason : {"pause", "sleep", "cancel", "credential", "area", "strategy", "path", "dual", "forget"}) {
        Session f;
        f.start(t);
        f.at(10);
        if (reason == "pause") {
            f.engine->pause_auto_login();
            t.check(f.engine->resume_auto_login(), "resume user pause before checking for a stale exception");
        } else if (reason == "sleep") {
            f.engine->set_sleeping(true);
            f.engine->set_sleeping(false);
            f.engine->receive_path(f.path());
        } else if (reason == "cancel") {
            f.service.during_probe = [&] { f.engine->cancel(); };
            f.observe(10);
            f.service.during_probe = {};
        } else if (reason == "credential") {
            f.engine->set_draft({"wired-session-fixture-account", "new-fixture-password"});
            t.check(f.engine->save_draft() == ConnectionEngine::SaveResult::saved, "change saved credentials");
        } else if (reason == "area") {
            f.engine->set_area(CampusArea::teaching);
            f.engine->set_area(CampusArea::automatic);
        } else if (reason == "strategy") {
            f.engine->reset_partial_confirmation();
        } else if (reason == "path") {
            auto changed = f.path();
            changed.physical_candidates.front().identity = "new-fixture-epoch";
            f.engine->receive_path(changed);
            f.engine->receive_path(f.path());
        } else if (reason == "dual") {
            auto both = f.path();
            auto other = physical_attachment("fixture-secondary").route;
            other.interface_index = 8;
            other.interface_luid = 800;
            other.identity = "fixture-secondary";
            other.is_system_primary = false;
            both.physical_candidates.push_back(other);
            both.descriptors.push_back(other.descriptor);
            f.engine->receive_path(both);
            f.engine->receive_path(f.path());
        } else {
            f.engine->forget_current_network();
        }
        f.observe(21);
        f.observe(22);
        t.check(f.service.attempts.size() == 1, "old early-login permission cannot survive " + reason);
    }
    {
        Session before, after;
        before.start(t);
        after.at(3);
        t.check(after.engine->restore_recovery(before.journal) && after.engine->snapshot().cooldown_remaining == 87,
            "restart restores the durable cooldown");
        after.observe(21);
        after.observe(22);
        t.check(after.service.attempts.empty(), "restart never restores the early-login exception");
    }
    {
        Session f;
        f.start(t);
        f.observe(21);
        f.service.during_discovery = [&] { f.wall += NetworkMemory::kExpirySeconds + 1; };
        const auto before = f.service.discoveries.size();
        f.observe(22);
        t.check(f.service.discoveries.size() > before && f.service.attempts.size() == 1,
            "memory expiring during independent discovery cannot authorize submission");
    }
    for (const bool change_path : {false, true}) {
        Session f;
        f.start(t);
        f.observe(21);
        bool entered = false;
        f.service.during_discovery = [&] {
            entered = true;
            if (change_path) {
                auto changed = f.path();
                changed.physical_candidates.front().identity = "late-fixture-epoch";
                f.engine->receive_path(changed);
            } else f.engine->cancel();
        };
        f.observe(22);
        f.service.during_discovery = {};
        t.check(entered && f.service.attempts.size() == 1, "late campus discovery cannot authorize an obsolete submission");
    }

    {
        Session f;
        f.start(t);
        f.observe(21);
        f.service.during_discovery = [&] { f.engine->set_probe_mode(ProbeMode::quick); };
        f.observe(22);
        t.check(f.service.submissions.size() == 1, "changing probe preferences invalidates an in-flight early retry");
    }
    for (const int discovery_seconds : {1, 21}) {
        Session f;
        f.start(t);
        f.observe(21);
        f.service.during_discovery = [&] { f.clock += discovery_seconds; };
        f.observe(41);
        t.check(f.service.submissions.size() == (discovery_seconds == 1 ? 2u : 1u),
                "a valid pair at 20 seconds tolerates discovery latency but not stale discovery");
    }
    t.begin("early-recovery-grant");
    for (const std::string reason : {"accepted", "partial", "forced", "unsaved", "repair"}) {
        Session f;
        if (reason == "repair") {
            f.clock -= 90;
            f.wall -= 90;
            t.check(!f.engine->restore_recovery("{broken") &&
                f.engine->repair_recovery([](const std::string&) { return true; }), "prepare repaired recovery journal");
        }
        f.at(0);
        if (reason == "accepted" || reason == "partial") {
            auto verify = anomaly(EndpointState::timeout, EndpointState::timeout);
            if (reason == "partial") verify.apple.state = EndpointState::success;
            f.service.reports = {lost(), verify, verify, verify};
            f.engine->connect();
            f.service.reports.clear();
        } else if (reason == "forced") {
            f.service.response = online();
            f.engine->connect_even_if_online();
        } else {
            if (reason == "unsaved") f.engine->set_draft({"draft-fixture", "draft-fixture-password"});
            f.engine->connect();
            if (reason == "unsaved") f.engine->revert_draft();
        }
        t.check(f.service.submissions.size() == 1, "first submission for " + reason);
        f.observe(2, online());
        f.observe(21);
        f.observe(22);
        t.check(f.service.attempts.size() == 1, "later healthy reports cannot issue a grant after " + reason);
    }
    for (const auto outcome : {Outcome::rejected, Outcome::uncertain, Outcome::security, Outcome::unavailable}) {
        Session f;
        f.start(t);
        f.service.outcome = outcome;
        f.observe(21);
        f.observe(22);
        const auto state = f.engine->snapshot();
        t.check(f.service.attempts == std::vector<CampusArea>(2, CampusArea::teaching),
            "failed early retry cannot fall back to a different protocol");
        if (outcome == Outcome::rejected || outcome == Outcome::uncertain || outcome == Outcome::security)
            t.check(!state.holds.empty(), "early retry retains denial, uncertainty and security holds");
        f.service.outcome = Outcome::success;
        f.observe(43);
        f.observe(44);
        t.check(f.service.attempts.size() == 2, "failed early retry cannot be repeated inside cooldown");
    }
    {
        Session f;
        bool reject_next_write = false;
        ConnectionEngine::Hooks hooks;
        hooks.now = [&] { return f.clock; };
        hooks.wall_now = [&] { return f.wall; };
        hooks.sleep = [](double) {};
        hooks.random_hex = [] { return "00112233445566778899aabbccddeeff"; };
        hooks.persist_memory = [](const std::string&) { return true; };
        hooks.persist_recovery = [&](const std::string& value) {
            if (std::exchange(reject_next_write, false)) return false;
            f.journal = value;
            return true;
        };
        const auto saved = f.engine->draft();
        f.engine = std::make_unique<ConnectionEngine>(f.service, hooks);
        f.engine->configure(MonitoringMode::recover, CampusArea::automatic, ProbeMode::complete, saved);
        f.engine->restore_recovery(std::nullopt);
        NetworkMemory memory(hooks.random_hex());
        memory.remember(f.route.descriptor, "teaching", true, true, f.wall - 7200, "b184abcd");
        f.engine->restore_memory(memory.encode());
        f.engine->receive_path(f.path());
        f.start(t);
        f.observe(21);
        reject_next_write = true;
        f.observe(22);
        const auto state = f.engine->snapshot();
        t.check(!reject_next_write && f.service.attempts.size() == 1 && !state.submission_pending &&
            state.cooldown_remaining == 68, "failed reservation retains the previous deadline without sending");
        f.observe(43);
        f.observe(44);
        t.check(f.service.attempts.size() == 1, "successful storage retry cannot revive the exception");
    }
}

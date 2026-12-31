#include "compact_status.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

#include "shared_copy.hpp"

namespace szu::app {
namespace {

using motion::Position;
using motion::Tone;

const CompactAction check{"check", "compact.state.check"};
const CompactAction full{"complete", "compact.state.complete"};
const CompactAction account{"account", "action.account"};
const CompactAction update{"update", "compact.state.update"};
const CompactAction network{"network", "action.network"};
const CompactAction wifi_options{"wifi", "compact.state.wifiOptions"};
const CompactAction retry_wifi{"retryWiFi", "compact.state.wifiRetry"};
const CompactAction search_wifi{"searchWiFi", "compact.state.findWiFi"};
const CompactAction wireless_settings{"wirelessSettings", "compact.state.openSettings"};
const CompactAction location_settings{"locationSettings", "compact.state.openSettings"};
const CompactAction recovery_settings{"guard", "compact.recovery.settings"};
const CompactAction verify{"verify", "campus.verify.action"};
const CompactAction direct{"proxyAssistant", "compact.state.direct"};

std::wstring network_name(const AppController& app, const EngineSnapshot& s) {
    if (s.sleeping || !app.observing_network()) return win::widen(copy::text("env.access.pending"));
    if (s.authentication_route) {
        const auto name = app.authentication_target_name();
        if (!name.empty()) return win::widen(name);
    }
    const auto& observed = app.network();
    if (observed.current_label && observed.path.link_active && !observed.current_label->display_name.empty() &&
        !s.multiple_networks) return win::widen(observed.current_label->display_name);
    const std::string key = "env.access." + observed.access;
    return win::widen(copy::text(copy::contains(key) ? key : "env.access.unknown"));
}

std::wstring named(std::string_view key, const std::wstring& name) {
    return win::widen(copy::format(key, {{"name", win::narrow(name)}}));
}

std::wstring minute_text(std::string_view key, double age) {
    return win::widen(copy::format(key, {{"count", std::to_string(static_cast<unsigned>(age / 60))}}));
}

std::wstring site_timeout(const InternetCheckReport& report) {
    if (report.cancelled || report.websites_deferred || report.base.mode != ProbeMode::complete) return {};
    for (const auto& site : report.websites) {
        if (!site.target.enabled || site.result.state != "timeout") continue;
        const auto& url = site.target.url;
        const auto scheme = url.find("://");
        if (scheme == std::string::npos) continue;
        const auto first = scheme + 3;
        const auto host = url.substr(first, url.find_first_of("/?#", first) - first);
        if (host.empty() || host.find('@') != std::string::npos) continue;
        return win::widen(copy::format("compact.state.notResponding", {{"name", host}}));
    }
    return {};
}

bool same_wifi_name(const AppController& app) {
    const auto& label = app.network().current_label;
    if (!label || label->kind != "wifi" || !label->ssid || label->ssid->empty()) return false;
    const auto current = app.current_network_record_id();
    const auto candidates = app.wifi_candidates();
    return std::any_of(candidates.begin(), candidates.end(), [&](const auto& candidate) {
        return current != candidate.id && candidate.ssid == *label->ssid;
    });
}

void describe_connections(CompactStatus& out, const AppController& app, const EngineSnapshot& s) {
    const auto& routes = app.network().path.physical_candidates;
    if (!s.multiple_networks && routes.size() < 2 && app.network().access != "multiple") return;
    const auto wifi = [](const auto& route) { return route.descriptor.kind == "wifi"; };
    const auto cable = [](const auto& route) { return route.descriptor.kind == "ethernet"; };
    const auto primary = [](const auto& route) { return route.is_system_primary; };
    const bool both = std::any_of(routes.begin(), routes.end(), wifi) && std::any_of(routes.begin(), routes.end(), cable);
    out.subtitle = win::widen(copy::text(both ? "compact.state.bothLinks" : "env.access.multiple"));
    if (!s.authentication_route) {
        out.secondary = win::widen(copy::text("compact.state.unknownRoute"));
        return;
    }
    if (!both || std::count_if(routes.begin(), routes.end(), primary) != 1) return;
    const auto& route = *std::find_if(routes.begin(), routes.end(), primary);
    const auto required = [](const EndpointResult& endpoint) {
        return endpoint.state == EndpointState::redirect && endpoint.authentication_required && endpoint.campus_area_hint;
    };
    const bool selected = route == *s.authentication_route;
    const bool system_physical = !s.tunnel && !app.network().path.tunnel;
    if ((selected && !out.system_only) || (!selected && out.system_only && system_physical))
        out.subtitle = win::widen(copy::text(wifi(route) ? "compact.state.usingWiFi" : "compact.state.usingCable"));
    if (!selected && out.dual && system_physical && !s.conflicting_campus_hints && !s.needs_selection &&
        std::find(routes.begin(), routes.end(), *s.authentication_route) != routes.end() &&
        (required(s.last_report->apple) || required(s.last_report->microsoft))) {
        const auto label = app.snapshot().authentication_route == s.authentication_route ? out.network :
            win::widen(copy::text(wifi(*s.authentication_route) ? "memory.item.wifi" : "memory.item.ethernet"));
        out.secondary = named("compact.state.needsLogin", label);
    }
}

bool usable(const std::optional<ConnectivityReport>& report) {
    return report && report->complete_result != CompleteCheckResult::cancelled;
}

bool held(const EngineSnapshot& s, HoldReason reason) {
    return s.pause_reason == reason || std::any_of(s.holds.begin(), s.holds.end(), [&](const Hold& hold) {
        return hold.reason == reason && (!hold.area || s.area == *hold.area || s.paused);
    });
}

std::optional<CampusArea> limited_area(const EngineSnapshot& s) {
    if (s.paused || s.holds.empty()) return std::nullopt;
    const auto target = s.holds.front().area;
    if (!target || target == CampusArea::automatic || target == s.area) return std::nullopt;
    for (const auto& hold : s.holds)
        if (hold.reason != HoldReason::credentials || hold.area != target) return std::nullopt;
    return target;
}

}  // namespace

bool CompactStatus::offers(std::string_view command) const {
    return std::any_of(actions.begin(), actions.end(), [&](const auto& candidate) { return candidate.action == command; });
}

bool compact_fresh(std::optional<double> stamp, double now) {
    return report_is_fresh(stamp, now);
}

std::wstring compact_elapsed(std::optional<double> stamp, double now) {
    if (!compact_fresh(stamp, now)) return {};
    const double age = now - *stamp;
    return age < 60 ? win::widen(copy::text("compact.state.justNow")) : minute_text("compact.state.minutesAgo", age);
}

std::optional<double> compact_minute_boundary(std::optional<double> stamp, double now) {
    if (!compact_fresh(stamp, now)) return std::nullopt;
    const double next = *stamp + (std::floor((now - *stamp) / 60) + 1) * 60;
    return next > now && next < *stamp + kReportFreshSeconds ? std::optional{next} : std::nullopt;
}

std::optional<double> compact_next_expiry(const AppController& app, double now) {
    std::optional<double> next;
    for (const auto& stamp : {app.last_checked(), app.system_checked_at()}) {
        if (!compact_fresh(stamp, now)) continue;
        const double expires = *stamp + kReportFreshSeconds;
        if (expires > now && (!next || expires < *next)) next = expires;
    }
    return next;
}

bool compact_can_preflight(const AppController& app, const EngineSnapshot& s, double now) {
    return app.can_preflight_login(s, now);
}

bool compact_can_force(const AppController& app, const EngineSnapshot& s) {
    return !app.read_only() && !app.account_area_review_required() && !s.read_only && !s.busy && !s.sleeping &&
        !s.recovery_write_failed && !s.recovery_repaired && !s.paused && s.holds.empty() &&
        !s.cooldown_remaining && !s.unsaved_changes && s.draft_complete && s.mode != MonitoringMode::observe &&
        !s.needs_selection && !s.conflicting_campus_hints && s.network_available && app.observing_network() &&
        !app.system_connectivity_running() && compact_fresh(s.checked_at) &&
        usable(s.last_report) && s.last_report->online() && !s.last_report->has_recovery_evidence() &&
        s.offer_forced_login && !s.last_report->websites_deferred && !s.last_report->website_only_issues();
}

CompactStatus compact_status(const AppController& app, const EngineSnapshot& s,
                             const status::Presentation& presentation, double now,
                             std::optional<std::uint64_t> declined) {
    CompactStatus out;
    const auto system = app.system_probe_display();
    out.revision = {s.epoch, app.report_revision(), system.revision, app.context_revision(), s.discovery_revision,
                    app.wifi_revision(), s.generation.value_or(0), app.active_check(), s.trust_revision};
    const auto stamp = s.checked_at;
    const auto& path = app.network().path;
    const bool read_only = s.read_only || app.read_only();
    const bool attached = path.link_active || app.network().other_physical_link_active ||
        (!path.tunnel && (s.network_available || path.usable));
    const bool observed = app.observing_network() && !s.sleeping;
    const bool physical = observed && usable(s.last_report) && compact_fresh(stamp, now);
    const bool current = observed && usable(system.report) && compact_fresh(system.stamp, now);
    const bool system_leads = current && status::system_path_can_lead(s) &&
        (!physical || (!s.last_report->online() && system.report->online()));
    const auto& report = system_leads ? system.report : s.last_report;
    const bool fresh = physical || system_leads;
    const bool online = fresh && report->online();
    const auto finding = app.wifi_status();
    const bool searching = !read_only && finding == "searching";
    const bool busy = s.busy || system.running || searching;
    const bool cooling = s.cooldown_remaining && *s.cooldown_remaining > 0;
    const bool repair_only = s.repair_only();
    const bool repair_login = s.repair_login_allowed();
    const bool restricted = (s.paused || !s.holds.empty()) && !repair_login;
    const bool storage_problem = !busy && !read_only && s.recovery_write_failed;
    const auto storage_detail = s.recovery_unreadable ? "compact.state.journal" : "compact.state.writeFailed";
    const bool automatic = !read_only && s.mode == MonitoringMode::recover && s.has_saved;
    out.network = network_name(app, s);
    out.system_only = system_leads && online;
    out.dual = out.system_only && physical && !s.last_report->online();
    out.auto_checked = automatic;
    out.auto_paused = !read_only && (s.paused || !s.holds.empty() || s.recovery_write_failed ||
        s.recovery_repaired || s.can_recheck_tls || s.can_release_tls || s.status == EngineStatus::rejected ||
        s.status == EngineStatus::security || s.status == EngineStatus::uncertain || (!s.busy && s.submission_pending));
    out.auto_enabled = !read_only && !s.sleeping && app.settings_writable() && (automatic || !busy);
    out.auto_needs_account = !s.has_saved || s.unsaved_changes;
    out.refresh_enabled = !busy && observed && (attached || path.usable);
    out.cancel = busy && !s.sleeping;
    out.line.attachment = s.epoch;
    out.line.busy = out.cancel;
    out.line.probing = s.busy && s.status == EngineStatus::checking && !s.verifying_campus && !s.verifying_memory;
    if (fresh && s.status != EngineStatus::cancelled) {
        out.checked_at = system_leads ? system.stamp : stamp;
        out.elapsed = compact_elapsed(out.checked_at, now);
        out.line.result = std::bit_cast<motion::Id>(*out.checked_at);
    }

    enum class Indicator { automatic, paused, attention };
    const auto show = [&](const std::string& headline, std::string detail, Position position,
                          std::vector<CompactAction> actions = {}, double lift = 0, Tone tone = Tone::warning,
                          Indicator indicator = Indicator::automatic) {
        // Keep the actions and protection hints selected below. A partial base
        // result should not draw a green endpoint, even when one site works.
        const bool partial = headline == "compact.state.online" && report &&
            (report->apple.authentication_required || report->microsoft.authentication_required ||
             (report->mode == ProbeMode::complete && !report->all_passed()));
        if (partial) {
            position = Position::uncertain;
            lift = 0.75;
        }
        if (headline == "compact.state.online" && (out.line.probing || (!s.busy && system.running)))
            out.headline = "status.checking.headline";
        else if (partial) out.headline = "compact.state.partial";
        else if (out.system_only && headline == "compact.state.online") out.headline = "env.systemOnline.title";
        else out.headline = headline;
        out.detail = std::move(detail);
        if (out.subtitle.empty()) out.subtitle = out.detail.empty() ? out.network : win::widen(copy::text(out.detail));
        out.line.position = position;
        out.line.lift = position == Position::connected ? 1 : lift;
        out.line.tone = position == Position::connected ? Tone::normal : tone;
        const bool danger = tone == Tone::danger;
        const bool paused = indicator == Indicator::paused;
        const bool attention = danger || indicator == Indicator::attention;
        out.tone = busy ? "busy" : danger ? "danger" : paused ? "paused" : attention ? "warning" : position == Position::connected ?
            "success" : tone == Tone::inactive ? "neutral" : "warning";
        out.tray_state = busy ? "busy" : position == Position::disconnected ? "disconnected" :
            position == Position::connected ? "online" : tone == Tone::inactive ? "idle" : "attention";
        if (busy && !actions.empty()) actions = {searching ? CompactAction{"cancelWiFi", "action.cancel"} :
                                                             CompactAction{"cancel", "action.cancel"}};
        if (!actions.empty()) {
            out.action = actions.front().action;
            out.action_label = actions.front().action_label;
            out.actions = std::move(actions);
        }
        return std::move(out);
    };

    if (s.sleeping) return show("status.sleeping.headline", {}, Position::network, {}, 0.5, Tone::inactive);
    if (searching) {
        const auto preferences = app.wifi_preferences();
        const auto candidates = app.wifi_candidates();
        const auto selected = [&](const auto& target) { return preferences.selected(target); };
        if (std::count_if(candidates.begin(), candidates.end(), selected) == 1) {
            const auto& target = *std::find_if(candidates.begin(), candidates.end(), selected);
            out.subtitle = win::widen(target.ssid.empty() ? target.display_name : target.ssid);
        }
        return show("compact.state.searching", "compact.state.searchAllowed", Position::disconnected, {wifi_options});
    }
    if (!observed) return show("compact.state.locating", {}, Position::network, {}, 0.5, Tone::inactive);
    if (s.busy) {
        const std::string title = s.busy_kind == OperationKind::automatic ? "compact.state.reconnecting" : "compact.state.signing";
        if (s.verifying_memory || s.verifying_campus) {
            if (online && s.auto_verifying_campus)
                return show("compact.state.online", "compact.state.verification", Position::connected);
            return show("compact.state.verifying", {}, Position::campus, {check}, 0.34, Tone::inactive);
        }
        if (s.status == EngineStatus::discovering || (s.status == EngineStatus::loggingIn && !s.submission_pending))
            return show(title, "compact.state.verification", Position::campus, {check}, 0.34);
        if (s.status == EngineStatus::loggingIn)
            return show(title, "compact.state.submitting", Position::campus, {check}, 0.64);
        // The probe callback can publish an online snapshot before the round finishes.
        if (s.status == EngineStatus::verifying || s.status == EngineStatus::online)
            return show("compact.state.validating", {}, Position::campus, {check}, 0.9);
        if (s.status == EngineStatus::checking && physical && !online && s.diagnosis == Diagnosis::portal)
            return show("compact.state.confirm", {}, Position::campus, {check}, 0.06);
    }

    if (!attached && !online) {
        // An unclassified link suppresses Wi-Fi search. A radio join can also precede the next path snapshot.
        if (app.network().access == "unknown" || finding == "connectionUnclear" ||
            finding == "connected" || finding == "joined") {
            const bool joining = finding == "joined" || (finding == "connected" && app.network().access != "unknown");
            out.network = win::widen(copy::text("env.access.pending"));
            if (storage_problem)
                return show(joining ? "compact.state.locating" : "compact.state.unknown", storage_detail,
                            Position::network, {recovery_settings}, 0.5, Tone::danger);
            return show(joining ? "compact.state.locating" : "compact.state.unknown",
                        finding == "connectionUnclear" ? "wifiRecovery.status.connectionUnclear" : "",
                        Position::network, {network}, 0.5, Tone::inactive);
        }
        if (read_only) return show("status.noNetwork.headline", "compact.state.attach", Position::disconnected);
        if (storage_problem)
            return show("status.noNetwork.headline", storage_detail, Position::disconnected, {recovery_settings}, 0, Tone::danger);
        if (!busy && repair_only)
            return show("status.noNetwork.headline", "compact.state.attach", Position::disconnected, {recovery_settings});
        const bool repeat = app.can_retry_wifi_search();
        const bool once = !repeat && app.can_search_wifi_once();
        // A one-time search has no timer to detect permission or radio changes on the same path.
        const auto settings_actions = [&](const CompactAction& settings) {
            std::vector<CompactAction> actions{settings};
            if (once) actions.push_back({search_wifi.action, retry_wifi.action_label});
            return actions;
        };
        std::string detail = "compact.state.attach";
        if (app.wifi_unreadable()) detail = "wifiRecovery.unreadable";
        else if (finding == "permissionRequired")
            return show("compact.state.noLocation", "compact.state.wifiAccess", Position::disconnected, settings_actions(location_settings));
        else if (finding == "systemConnectionRequired")
            return show("compact.state.password", "compact.state.wifiProtected", Position::disconnected, settings_actions(wireless_settings));
        else if (finding == "wifiOff")
            return show("compact.state.radioOff", "compact.state.wifiOff", Position::disconnected, settings_actions(wireless_settings));
        else if (finding == "waiting") detail = repeat || once ? "compact.state.wifiMiss" : "compact.state.searchAllowed";
        else if (finding == "failed" && once) detail = "compact.state.findFailed";
        else if (finding == "paused") detail = "compact.state.wifiPause";
        else if (finding != "disabled" && copy::contains("wifiRecovery.status." + finding)) detail = "wifiRecovery.status." + finding;
        auto action = repeat ? retry_wifi : once ? search_wifi : wifi_options;
        if (once && (finding == "waiting" || finding == "failed")) action.action_label = "compact.state.wifiRetry";
        return show("status.noNetwork.headline", detail, Position::disconnected, {action});
    }
    if (!busy && !read_only) {
        const auto protected_login = [&](const char* title, const char* detail, const CompactAction& action,
                                         double lift = 0, Tone tone = Tone::danger) {
            out.protected_online = online && !out.system_only;
            return show(out.protected_online ? "compact.state.online" : title, detail,
                        online ? Position::connected : Position::campus, {action}, lift, tone, Indicator::attention);
        };
        if (storage_problem)
            return protected_login(s.recovery_unreadable ? "compact.recovery.unreadable" : "compact.state.storage",
                                   online && s.recovery_unreadable ? "compact.state.journalShort" : storage_detail,
                                   !s.recovery_unreadable ? full : s.recovery_repairable ?
                                       CompactAction{"guard", "compact.state.repair"} : recovery_settings);
        if ((!s.recovery_repaired && (s.status == EngineStatus::security || held(s, HoldReason::security))) ||
            s.can_recheck_tls || s.can_release_tls) {
            const auto action = s.can_release_tls ? CompactAction{"releaseTLS", "compact.state.continue"} :
                s.can_recheck_tls ? CompactAction{"verify", online ? "compact.state.continue" : "compact.state.recheck"} :
                CompactAction{"complete", "compact.state.recheck"};
            return protected_login("compact.state.stopped", s.can_release_tls ? "compact.state.tlsChecked" :
                s.can_recheck_tls ? (online ? "compact.state.pastSecurity" : "compact.state.tlsFailed") :
                "compact.state.security", action);
        }
        if (s.status == EngineStatus::uncertain || s.submission_pending || held(s, HoldReason::uncertain))
            return protected_login("compact.state.uncertain", online ? "compact.state.pastUnknown" : "compact.state.sent",
                                   {"complete", online ? "compact.state.continue" : "compact.state.check"}, 0.5, Tone::warning);
        if (s.status == EngineStatus::rejected || held(s, HoldReason::credentials))
            return protected_login("status.rejected.headline", online ? "compact.state.pastRejected" : "compact.state.rejected", update);
        if (s.recovery_repaired && held(s, HoldReason::userPaused))
            return protected_login("compact.hold.userPaused.title", "compact.recovery.temporary", recovery_settings, 0, Tone::warning);
        if (s.recovery_repaired && !repair_only)
            return protected_login("compact.recovery.temporary", "compact.state.paused", recovery_settings, 0, Tone::warning);
        if (repair_only && cooling)
            return protected_login("compact.recovery.temporary", "compact.recovery.wait", check, 0.5, Tone::warning);
        if (repair_only && s.mode == MonitoringMode::observe)
            return protected_login("compact.recovery.temporary", "compact.recovery.manual", recovery_settings, 0, Tone::warning);
        if (app.account_area_review_required()) {
            return show("compact.home.reviewTitle", "compact.home.reviewArea",
                        online ? Position::connected : Position::campus, {account}, 0, Tone::warning, Indicator::attention);
        }
        if (repair_only && !repair_login) {
            if (out.auto_needs_account)
                return protected_login("compact.recovery.temporary",
                    app.credential_read_failed() ? "settings.account.readFailed" :
                    s.unsaved_changes ? "compact.home.finishDraft" : "ready.account.missing", account, 0, Tone::warning);
            if (s.needs_selection || s.conflicting_campus_hints)
                return protected_login("compact.recovery.temporary",
                    s.needs_selection ? "compact.state.both" : "compact.state.conflict", account, 0, Tone::warning);
            return protected_login("compact.recovery.temporary",
                s.multiple_networks ? "env.access.multiple" : "compact.state.unknown", network, 0, Tone::warning);
        }
        if (const auto area = limited_area(s)) {
            const auto title = online ? "compact.state.online" : fresh ? "compact.state.offline" : "status.idle.headline";
            return show(title, *area == CampusArea::teaching ? "compact.state.pauseTeaching" : "compact.state.pauseDormitory",
                        online ? Position::connected : Position::campus, {{"account", "compact.state.continue"}});
        }
        if (restricted) {
            const bool user_only = compact_user_pause(s);
            const bool resume = user_only && automatic && s.paused && !s.unsaved_changes;
            const auto action = resume ? CompactAction{"resume", "compact.state.continue"} : account;
            return show(online ? "compact.state.online" : "compact.state.paused",
                        online ? "compact.state.paused" : "", online ? Position::connected : Position::campus,
                        {action}, 0, Tone::warning, user_only ? Indicator::paused : Indicator::attention);
        }
    }
    if (s.status == EngineStatus::cancelled && !busy)
        return show("status.cancelled.headline", {}, Position::uncertain, {check}, 0, Tone::inactive);
    if (!fresh) {
        const bool expired = stamp || system.stamp;
        if (busy) return show("status.checking.headline", {}, Position::network, {}, 0.5, Tone::inactive);
        const auto previous = stamp ? stamp : system.stamp;
        const auto& prior = stamp ? s.last_report : system.report;
        if (previous && *previous >= 0 && now - *previous >= kReportFreshSeconds &&
            now - *previous < 3600 && usable(prior)) {
            out.subtitle_refresh = *previous + (std::floor((now - *previous) / 60) + 1) * 60;
            out.subtitle = minute_text(prior->online() ? "compact.state.wasOnline" : "compact.state.wasOffline",
                                       now - *previous);
        }
        return show(expired ? "compact.state.expired" : "status.idle.headline", expired ? "compact.state.stale" : "",
                    Position::network, {check}, 0.5, Tone::inactive);
    }
    if (!busy && !read_only && !online && !cooling && !restricted && s.network_available &&
        (s.needs_selection || s.conflicting_campus_hints) && s.mode != MonitoringMode::observe && app.settings_writable()) {
        out.asking = true;
        out.question = win::widen(copy::text("compact.state.areaQuestion"));
        out.explanation = win::widen(copy::text(s.conflicting_campus_hints ? "compact.state.conflict" : "compact.state.both"));
        return show("compact.state.offline", "compact.state.chooseBeforeLogin", Position::campus,
                    {{"teaching", "hold.area.teaching"}, {"dormitory", "hold.area.dormitory"}});
    }
    if (!busy && !cooling && !restricted && !s.recovery_repaired && automatic && declined != s.epoch && !s.trusted && s.can_trust &&
        !s.multiple_networks && !s.conflicting_campus_hints && !s.needs_selection &&
        (s.auto_login == AutoLoginState::needsTrust || s.status == EngineStatus::needsTrust) &&
        (s.required_campus_confirmed || s.status == EngineStatus::needsTrust || (physical && s.diagnosis == Diagnosis::portal))) {
        out.asking = true;
        out.question = named("compact.state.trustQuestion", out.network);
        out.explanation = win::widen(copy::text(same_wifi_name(app) ? "compact.state.sameName" : "compact.state.confirmSchool"));
        if (!online && physical && s.can_login_and_remember && !out.auto_needs_account && s.draft_complete &&
            s.diagnosis == Diagnosis::portal)
            return show("compact.state.offline", "compact.state.portal", Position::campus,
                        {{"deny", "compact.state.deny"}, {"login", "compact.login.once"}, {"loginRemember", "compact.login.remember"}});
        std::vector<CompactAction> trust{{"deny", "compact.state.deny"}, {"once", "compact.state.once"}};
        if (s.can_remember) trust.push_back({"allow", "compact.state.allow"});
        return show(online ? "compact.state.online" : "compact.state.offline", online ? "" : "compact.state.portal",
                    online ? Position::connected : Position::campus, std::move(trust));
    }
    if (online) {
        if (read_only) return show("compact.state.online", "compact.state.readOnly", Position::connected);
        if (s.memory_write_failed && !s.remembered && !out.system_only)
            return show("compact.state.online", "compact.login.notSaved", Position::connected, {network}, 1, Tone::warning);
        if (declined == s.epoch && !s.trusted && !s.remembered && automatic)
            return show("compact.state.online", {}, Position::connected);
        if (!busy && (!out.system_only || (out.dual && s.status == EngineStatus::unconfirmed)) && s.can_verify_campus &&
            (s.automatic_campus_verification_failed || s.required_campus_verification == Discovery::unconfirmed))
            return show("compact.state.online", std::string(status::campus_verification_hint_key(s)), Position::connected,
                        {app.should_suggest_proxy_assistant() ? direct : verify});
        if (!busy && repair_login && physical && !out.system_only) {
            const bool prompted = repair_portal_prompt(s.area, *report, s.authentication_route.has_value());
            return show("compact.state.online", prompted ? "compact.recovery.verify" : "compact.recovery.whenNeeded",
                        Position::connected, {prompted ? CompactAction{"login", "action.partialLogin"} : recovery_settings},
                        1, Tone::warning, Indicator::attention);
        }
        const auto sites = !out.system_only && (report->complete_partial() || report->websites_deferred)
            ? app.internet_report() : std::nullopt;
        if (sites && sites->selected_count && !report->websites_deferred) out.subtitle = site_timeout(*sites);
        if (!busy && !out.system_only && presentation.primary == "partialLogin" &&
            report->campus_recoverable_partial() && compact_can_preflight(app, s, now)) {
            if (out.subtitle.empty()) describe_connections(out, app, s);
            return show("compact.state.online", {}, Position::connected, {{"login", "action.partialLogin"}});
        }
        if (!out.system_only && out.subtitle.empty() && (report->websites_deferred || report->website_only_issues())) {
            if (sites && sites->selected_count && (report->websites_deferred || sites->websites_deferred)) {
                out.subtitle = out.network;
                return show("compact.state.online", "compact.state.sitesDeferred", Position::connected);
            }
            if (sites && sites->website_only_issues())
                return show("compact.state.online", "compact.state.sites", Position::connected);
        }
        if (out.subtitle.empty()) describe_connections(out, app, s);
        return show("compact.state.online", {}, Position::connected);
    }
    if (busy) return show("status.checking.headline", {}, Position::uncertain, {}, 0, Tone::inactive);
    if (read_only) return show("compact.state.offline", "compact.state.readOnly", Position::uncertain, {check});
    if (s.status == EngineStatus::accepted)
        return show("compact.state.awaiting", s.mode == MonitoringMode::manual ? "compact.state.checkAgain" : "compact.state.soon",
                    Position::campus, {check}, 0.82);
    if (cooling)
        return show("compact.state.wait", automatic ? "compact.state.delay" : "compact.state.delayManual",
                    Position::campus, {check}, 0.5);
    if (app.should_suggest_proxy_assistant()) return show("compact.state.proxyBlocked", "compact.state.proxy", Position::network, {direct});
    if (s.status == EngineStatus::unavailable || s.status == EngineStatus::unconfirmed || s.multiple_networks ||
        (s.can_verify_campus && s.required_campus_verification == Discovery::unconfirmed)) {
        const auto detail = s.last_discovery ? std::string(status::campus_verification_hint_key(s)) :
            s.multiple_networks ? "compact.state.unknown" : "compact.state.failed";
        return show("compact.state.service", detail, Position::network,
                    {s.can_verify_campus ? CompactAction{"verify", "compact.state.retry"} : network});
    }
    if (s.status == EngineStatus::confirming)
        return show("compact.state.confirm", {}, s.diagnosis == Diagnosis::portal ? Position::campus : Position::uncertain, {check}, 0.06);
    const auto portal = [](const EndpointResult& endpoint) {
        return endpoint.state == EndpointState::redirect && endpoint.campus_area_hint.has_value();
    };
    if (physical && s.network_available && !s.conflicting_campus_hints && !s.needs_selection &&
        (portal(report->apple) || portal(report->microsoft) || s.status == EngineStatus::needsTrust)) {
        if (s.mode == MonitoringMode::observe)
            return show("compact.state.offline", "compact.state.observe", Position::campus, {account});
        if (s.status == EngineStatus::needsTrust && !s.trusted)
            return show("compact.state.offline", "compact.state.noTrust", Position::campus, {network});
        const bool form = out.auto_needs_account;
        if (!form && s.can_login_and_remember && s.draft_complete)
            return show("compact.state.offline", "compact.state.portal", Position::campus,
                        {{"login", "compact.login.once"}, {"loginRemember", "compact.login.remember"}});
        return show("compact.state.offline", repair_login ? "compact.recovery.verify" : "compact.state.portal", Position::campus,
                    {{form ? "loginForm" : "login", form ? "compact.state.loginForm" : "compact.state.login"}});
    }
    const auto diagnosis = "diagnosis." + std::string(to_string(report->diagnosis())) + ".title";
    if (report->diagnosis() == Diagnosis::timeout) out.subtitle = named("compact.state.notResponding", out.network);
    return show("compact.state.offline", copy::contains(diagnosis) ? diagnosis : presentation.detail,
                Position::uncertain, {{"check", "compact.state.recheck"}});
}

}  // namespace szu::app

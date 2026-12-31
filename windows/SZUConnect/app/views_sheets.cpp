#include <algorithm>
#include <cmath>

#include "shared_copy.hpp"
#include "shared_tokens.hpp"
#include "szu/win/system.hpp"
#ifdef SZU_VIEW_TESTING
#include "compact_about.hpp"
#endif
#include "compact_home.hpp"
#include "compact_settings.hpp"
#include "views.hpp"
#include "fluent.hpp"
#include "dialog_window.hpp"
#include "menu_flyout.hpp"
#include <shellapi.h>

namespace szu::app {
namespace {
#ifdef SZU_VIEW_TESTING
void legacy_guard_header(Builder&, ViewContext&, const EngineSnapshot&, const status::Readiness&, bool, bool);
void legacy_guard_status(Builder&, ViewContext&, const std::wstring&);
void legacy_guard_actions(Builder&, std::vector<ButtonSpec>);
void legacy_tutorial_actions(Builder&, const std::vector<ButtonSpec>&, const std::wstring&, std::function<void()>);
#endif

bool same_holds(const std::vector<Hold>& expected, const std::vector<Hold>& actual) {
    return std::equal(expected.begin(), expected.end(), actual.begin(), actual.end(), [](const Hold& a, const Hold& b) {
        return a.reason == b.reason && a.area == b.area && a.generation == b.generation &&
            a.epoch == b.epoch && a.origin == b.origin && a.rejection == b.rejection;
    });
}

bool editing_guard(const ViewContext& ctx) {
    return ctx.ui.page == Page::settings && ctx.ui.settings_tab == 0 &&
        ctx.ui.settings_guard_expanded && ctx.ui.overlays.empty() && !ctx.app.read_only();
}

bool user_pause_only(const EngineSnapshot& state) {
    return state.mode == MonitoringMode::recover && state.has_saved && state.paused &&
        state.pause_reason == HoldReason::userPaused && state.holds.size() == 1 &&
        state.holds.front().reason == HoldReason::userPaused;
}

bool can_resume_guard(const EngineSnapshot& state) {
    return user_pause_only(state) && !state.recovery_write_failed && !state.submission_pending && !state.read_only && !state.busy &&
        !state.sleeping && !state.unsaved_changes && state.status != EngineStatus::rejected &&
        state.status != EngineStatus::security && state.status != EngineStatus::uncertain;
}

void append_guard_detail(Builder& b, std::wstring& result, const std::wstring& item) {
    if (!result.empty()) {
        const auto last = result.find_last_of(L'\n');
        const auto line = last == std::wstring::npos ? result : result.substr(last + 1);
        result += b.measure_text(line + L"，" + item, TextStyle::caption, 10000).width > b.width() ? L"\n" : L"，";
    }
    result += item;
}

void protection_banner(Builder& b, const EngineSnapshot& snap, const status::Banner& banner, bool compact) {
    const auto show = [&](std::string_view tone, std::string_view title, std::string_view detail) {
        if (!compact) return b.banner("guard.banner", std::string(tone), T(title), T(detail), L"", {});
        const auto color = tone == "danger" || tone == "warning" ? std::string(tone) : "textPrimary";
        b.text(T(title), TextStyle::callout_strong, color, Role::status, "guard.banner");
        b.gap(tokens::kSpaceXxs);
        auto description = T(detail);
        if (user_pause_only(snap) && title == "compact.hold.userPaused.title")
            description = T("hold.scope.sticky") + L"。" + description;
        b.text(description, TextStyle::caption, "textSecondary", Role::status, "guard.banner.detail");
    };
    if (!compact || (!banner.key.starts_with("hold.") && banner.key != "banner.limited"))
        return show(banner.tone, banner.key + ".title", banner.key + ".detail");
    const auto held = [&](HoldReason reason) {
        return snap.pause_reason == reason || std::any_of(snap.holds.begin(), snap.holds.end(),
            [reason](const Hold& hold) { return hold.reason == reason; });
    };
    if (held(HoldReason::security) && (!snap.recovery_repaired || snap.can_recheck_tls || snap.can_release_tls))
        return show(snap.can_release_tls ? "info" : "danger",
        snap.can_release_tls ? "compact.state.tlsChecked" : "compact.hold.security.title",
        snap.can_release_tls ? "compact.hold.checked" : snap.can_recheck_tls ? "compact.hold.security.detail" :
            "compact.hold.notChecked");
    if (snap.submission_pending || held(HoldReason::uncertain))
        return show("warning", "compact.hold.uncertain.title", "compact.hold.uncertain.detail");
    if (banner.key == "banner.limited")
        return show("warning", "compact.hold.limited.title", "compact.hold.limited.detail");
    if (held(HoldReason::credentials))
        return show("danger", "compact.hold.credentials.title", "compact.hold.credentials.detail");
    if (snap.recovery_repaired && held(HoldReason::userPaused))
        return show("warning", "compact.hold.userPaused.title", "compact.recovery.temporary");
    if (snap.recovery_repaired) return show("warning", "compact.recovery.temporary", "compact.state.paused");
    return show(banner.tone, "compact." + banner.key + ".title", "compact." + banner.key + ".detail");
}

void confirm_guard_resume(ViewContext& ctx, const EngineSnapshot& before) {
    if (!can_resume_guard(before)) return;
    if (ctx.pending_area(before) || ctx.app.account_area_review_required()) return ctx.open("reviewPanelArea");
    if (ctx.app.offline_smoke() || !IsWindow(ctx.hwnd) || !IsWindowEnabled(ctx.hwnd)) return;
    const auto draft = ctx.app.draft_revision();
    if (!confirm_dialog(ctx.hwnd, {T("compact.home.resume"), T("compact.home.resumeDetail"), T("fluent.dialog.resume")})) return;
    const auto current = ctx.app.snapshot();
    if (!IsWindow(ctx.hwnd) || !IsWindowEnabled(ctx.hwnd) || !editing_guard(ctx) || !can_resume_guard(current) ||
        ctx.pending_area(current) || ctx.app.account_area_review_required() ||
        current.epoch != before.epoch || current.area != before.area || current.generation != before.generation ||
        draft != ctx.app.draft_revision() || !same_holds(before.holds, current.holds)) return ctx.refresh();
    ctx.app.resume();
    ctx.refresh();
}

}

void build_inline_guard(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    const status::Presentation p = status::present(status::input_from(snap));
    const auto feedback = ctx.app.memory_verification_message();
#ifdef SZU_VIEW_TESTING
    const auto ready = status::recovery_readiness(snap, feedback == "campus.verify.failed");
#endif
    const bool read_only = ctx.app.read_only();
    const bool recover = snap.mode == MonitoringMode::recover && !read_only && (!ctx.ui.compact || snap.has_saved);
    const bool identification_needed = ctx.app.physical_identification_needed();
    const bool offer_remember = !snap.remembered || snap.needs_network_memory_update;
    const bool selection_needed = snap.needs_selection && !snap.required_campus_confirmed && !read_only && snap.network_available && !snap.paused && snap.holds.empty() &&
        (!snap.cooldown_remaining || *snap.cooldown_remaining <= 0);
#ifdef SZU_VIEW_TESTING
    if (!ctx.ui.compact) legacy_guard_header(b, ctx, snap, ready, recover, read_only);
#endif
    if (recover && (!ctx.ui.compact || ctx.app.physical_connection_names().size() > 1 || identification_needed)) {
        const auto target = ctx.app.authentication_target_name();
        if (!target.empty()) {
            b.text(F("env.authenticationTarget", {{"name", target}}),
                ctx.ui.compact ? TextStyle::callout : TextStyle::callout_strong, "textPrimary");
            b.gap(tokens::kSpaceXs);
        }
        const auto physical_primary = ctx.app.physical_system_primary_name();
        const auto physical_names = ctx.app.physical_connection_names();
        if (!physical_primary.empty() && (!ctx.ui.compact || target.empty() || physical_names.size() > 1)) {
            b.text(F("env.systemPrimary", {{"name", physical_primary}}), TextStyle::caption, "textSecondary", Role::text, "network.systemPrimary");
            b.gap(tokens::kSpaceXs);
        }
        if (physical_names.size() > 1) {
            std::string names;
            for (const auto& name : physical_names) names += (names.empty() ? "" : "、") + name;
            b.text(F("env.connectedPhysical", {{"list", names}}), TextStyle::caption, "textSecondary", Role::text, "network.connectedPhysical");
            b.gap(tokens::kSpaceXs);
        }
        const auto& net = ctx.app.network();
        if (net.tunnel_known && net.tunnel.tunnel && !physical_primary.empty() && target.empty()) {
            b.text(T("env.tunnelSeparate"), TextStyle::caption, "textSecondary", Role::text, "network.tunnelSeparate");
            b.gap(tokens::kSpaceXs);
            b.text(T("env.campusPhysicalChannel"), TextStyle::caption, "textSecondary", Role::text, "network.campusPhysicalChannel");
            b.gap(tokens::kSpaceXs);
        }
    }
    const float network_confirmation_top = b.y();
    const auto campus_status = T(status::campus_verification_key(snap));
    if (read_only) b.text(campus_status, TextStyle::caption, "textSecondary", Role::status, "status.campusVerification");
#ifdef SZU_VIEW_TESTING
    else if (!ctx.ui.compact) legacy_guard_status(b, ctx, campus_status);
#endif
    else {
        const float icon_width = 28;
        const float gap = tokens::kSpaceXs;
        const auto size = b.measure_text(campus_status, TextStyle::callout, 10000);
        const auto label_width = std::min(std::ceil(size.width), std::max(1.0f, b.width() - icon_width - gap));
        const auto label_height = b.measure_text(campus_status, TextStyle::callout, label_width).height;
        const auto icon_height = std::max(icon_width, b.measure_text(T("action.save"), TextStyle::callout, 10000).height + 8);
        b.row({[&](Builder& label) {
            label.gap(std::max(0.0f, (icon_height - label_height) / 2));
            label.text(campus_status, TextStyle::callout, "textPrimary", Role::status, "status.campusVerification");
        }, [&](Builder& info) {
            info.gap(std::max(0.0f, (label_height - icon_height) / 2));
            compact_settings_action(info, {"guard.memory.info", L"", ButtonStyle::plain,
                [&ctx] { ctx.open("info:memory"); }, "info"}, info_label("memory"));
        }}, {label_width, icon_width}, gap);
    }
    if (snap.conflicting_campus_hints) {
        b.gap(tokens::kSpaceXs);
        b.text(T("campus.entry.conflicting"), TextStyle::caption, "warning", Role::status, "campus.entries.conflicting");
    }
    if (selection_needed) {
        b.gap(tokens::kSpaceXs);
        b.text(T("campus.entry.bothDetected"), TextStyle::caption, "warning", Role::status, "campus.entries.selection");
    }
    b.gap(tokens::kSpaceS);
    if (read_only && !ctx.ui.compact) {
        b.text(T("settings.readOnlyLaunch"), TextStyle::caption, "warning");
    }
#ifdef SZU_VIEW_TESTING
    if (!ctx.ui.compact && !read_only && !recover)
        b.text(T("mode." + std::string(to_string(snap.mode)) + ".detail"), TextStyle::caption, "textSecondary");
    if (!ctx.ui.compact && recover) {
        std::vector<ChipSpec> chips;
        for (const auto& item : ready.items) chips.push_back({T(item.key), item.tone, std::string(tone_icon(item.tone)), {}});
        b.chips(std::move(chips));
    }
#endif
    if (recover) {
        if (snap.recovery_setup_has_network && ((!ctx.ui.compact && snap.auto_login == AutoLoginState::ready) || snap.auto_login == AutoLoginState::awaitingProof) && feedback.empty()) {
            b.gap(tokens::kSpaceS);
            b.text(T(status::campus_verification_hint_key(snap)), TextStyle::caption, "textSecondary", Role::status, "guard.campus.hint");
        }
        const bool recovery_notice = ctx.ui.compact && (snap.recovery_write_failed || snap.repair_only());
        const bool inline_trust = ctx.ui.compact && p.banner && p.banner->key == "banner.needsTrust" &&
            offer_remember && !identification_needed && !snap.trusted;
        const bool show_banner = !recovery_notice && !inline_trust && p.banner && p.banner->key != "banner.readOnly" &&
            (!selection_needed || p.banner->key.starts_with("hold.")) &&
            !(snap.recovery_setup_has_network && p.banner->key == "banner.awaitingProof");
        if (show_banner) {
            b.gap(tokens::kSpaceS);
            protection_banner(b, snap, *p.banner, ctx.ui.compact);
        }
        if (!snap.proof_wait.empty() && !selection_needed && !(snap.recovery_setup_has_network && (snap.proof_wait == "unconfirmed" || snap.proof_wait == "tunnel"))) {
            b.gap(8);
            b.text(T("memory.wait." + snap.proof_wait), TextStyle::caption, "warning", Role::status);
        }
        if ((!snap.online || snap.status == EngineStatus::coolingDown || snap.recovery_repaired) && snap.cooldown_remaining && *snap.cooldown_remaining > 0) {
            b.gap(tokens::kSpaceS);
            b.text(F("guard.cooldown", {{"seconds", std::to_string(static_cast<int>(*snap.cooldown_remaining + 0.99))}}), TextStyle::caption, "info", Role::status, "guard.cooldown");
        }
        for (const Hold& hold : snap.holds) {
            if (ctx.ui.compact && show_banner && user_pause_only(snap) && !hold.area && !hold.epoch) continue;
            const auto reason = std::string(ctx.ui.compact ? "compact.hold." : "hold.") + std::string(to_string(hold.reason));
            b.gap(tokens::kSpaceS);
            const bool repaired = ctx.ui.compact && snap.recovery_repaired && hold.reason == HoldReason::security &&
                                  hold.origin == HoldOrigin::global && !hold.generation && !hold.epoch && !hold.area;
            b.text(F("guard.holdLine", {{"reason", U(repaired ? "compact.recovery.temporary" : reason + ".title")},
                {"area", U("hold.area." + (hold.area ? std::string(to_string(*hold.area)) : "all"))},
                {"scope", U(hold.epoch ? "hold.scope.network" : "hold.scope.sticky")}}), TextStyle::caption, "warning");
        }
    }
    if (identification_needed) {
        b.gap(tokens::kSpaceS);
        b.text(T(ctx.app.physical_identification_detail()), TextStyle::callout, "warning", Role::status, "network.identification.reason");
        b.gap(tokens::kSpaceS);
        const bool copied = ctx.ui.copied == "guard.identification.copy";
        std::vector<ButtonSpec> identification{{"network.identification.refresh", T("env.identification.refresh"), ButtonStyle::secondary,
            [&ctx] { ctx.app.refresh_physical_identification(); ctx.refresh(); }, "refresh", !snap.busy},
            {"network.identification.copy", T(copied ? "records.copyDone" : "env.identification.copy"), ButtonStyle::secondary,
            [&ctx] { if (ctx.app.copy_diagnostics(ctx.hwnd)) ctx.copied("guard.identification.copy"); ctx.refresh(); }, copied ? "check" : "copy"}};
        if (ctx.ui.compact) compact_settings_actions(b, identification);
        else b.buttons(std::move(identification));
        b.gap(tokens::kSpaceS);
        b.text(T("env.identification.localOnly"), TextStyle::caption, "textSecondary");
        const auto identification_feedback = ctx.app.identification_feedback();
        if (!identification_feedback.empty()) {
            b.gap(tokens::kSpaceXs);
            b.text(T(identification_feedback),
                TextStyle::caption, "textSecondary", Role::status, "network.identification.feedback");
        }
    }
    if (read_only) return;
    b.gap(tokens::kSpaceS);
    if (offer_remember && !identification_needed && (!ctx.ui.compact || snap.trusted || snap.dormitory_required)) {
        const bool caution = (ctx.ui.compact && !snap.trusted && snap.dormitory_required &&
            !snap.verifying_memory && !snap.verifying_campus && (snap.can_remember || snap.can_trust));
        b.text(T(caution ? "compact.home.insecure" : snap.trusted ? "memory.sessionTrusted" : "memory.notRemembered"),
            TextStyle::caption, caution ? "warning" : "textSecondary", Role::status, "guard.memory.state");
        b.gap(tokens::kSpaceS);
    }
    std::vector<ButtonSpec> actions;
    if (selection_needed && !snap.busy && (!ctx.ui.compact || !offer_remember)) {
        actions.push_back({ctx.ui.compact ? "guard.chooseArea" : "guard.area", T("account.areaTitle"), ButtonStyle::secondary,
            [&ctx] { ctx.open("account"); ctx.refresh(); }, "globe"});
    }
    if (recover && snap.has_saved) {
        if (user_pause_only(snap)) {
            if (snap.unsaved_changes) b.text(T("compact.home.finishDraft"), TextStyle::caption, "warning");
            actions.push_back({"guard.pause", T(ctx.ui.compact ? "compact.state.resume" : "action.resume"), ButtonStyle::secondary,
                [&ctx] { ctx.app.resume(); ctx.refresh(); }, "play", can_resume_guard(snap)});
        } else if (!snap.paused) {
            actions.push_back({"guard.pause", T(ctx.ui.compact ? "compact.hold.pause" : "action.pause"), ButtonStyle::secondary,
                [&ctx] { ctx.app.pause(); ctx.refresh(); }, "pause"});
        }
    }
    if (snap.verifying_memory || snap.verifying_campus) {
        actions.push_back({"guard.memory.cancel", T("action.cancel"), ButtonStyle::secondary,
            [&ctx] { ctx.app.cancel(); ctx.refresh(); }, "x"});
    } else if (ctx.ui.compact && snap.can_release_tls) {
        if (snap.unsaved_changes) b.text(T("compact.home.finishDraft"), TextStyle::caption, "warning");
        actions.push_back({"guard.releaseTLS", T("compact.state.releaseTLS"), ButtonStyle::secondary,
            [&ctx] { compact_release_tls(ctx); }, "shield-check", !snap.unsaved_changes && !snap.busy});
    } else if (identification_needed) {
        // Local identification actions above explain why this attachment cannot be remembered yet.
    } else if (!offer_remember || (ctx.ui.compact && snap.can_recheck_tls)) {
        actions.push_back({"campus.verify", T("campus.verify.action"), ButtonStyle::secondary,
            [&ctx] { ctx.app.verify_campus_service(); ctx.refresh(); }, "shield-check", snap.can_verify_campus});
    } else {
        actions.push_back({"guard.remember", T(snap.area == CampusArea::teaching ? "memory.rememberTeaching" : "memory.remember"), ButtonStyle::secondary, [&ctx] { ctx.app.remember_network(); ctx.refresh(); },
            "bookmark", snap.can_remember});
#ifdef SZU_VIEW_TESTING
        if (snap.trusted && !ctx.ui.compact) {
            actions.push_back({"guard.revoke", T("action.revokeTrust"), ButtonStyle::plain, [&ctx] { ctx.app.revoke_trust(); ctx.refresh(); }, ""});
        }
#endif
        if (!snap.trusted) {
            actions.push_back({"guard.once", T("memory.once"), ButtonStyle::plain, [&ctx] { ctx.app.trust(); ctx.refresh(); }, "", snap.can_trust});
        }
    }
#ifdef SZU_VIEW_TESTING
    if (!ctx.ui.compact && !snap.verifying_memory && !snap.verifying_campus && !identification_needed &&
        (!offer_remember || snap.needs_network_memory_update)) {
        actions.push_back({"guard.forget", T("memory.forget"), ButtonStyle::plain, [&ctx] { ctx.app.forget_network(); ctx.refresh(); }, ""});
    }
#endif
    if (ctx.ui.compact) {
        for (auto& item : actions) {
            const bool resume = item.id == "guard.pause" && snap.paused;
            const bool release = item.id == "guard.releaseTLS";
            item.action = [&ctx, command = std::move(item.action), id = item.id, epoch = snap.epoch, area = snap.area,
                           generation = snap.generation, paused = snap.paused, mode = snap.mode, enabled = item.enabled,
                           memory = snap.verifying_memory, campus = snap.verifying_campus, automatic = snap.auto_verifying_campus,
                           resume, release, discovery = snap.discovery_revision, draft = ctx.app.draft_revision(),
                           holds = (resume || release) ? snap.holds : std::vector<Hold>{}] {
                if (!enabled || !editing_guard(ctx)) return;
                const auto current = ctx.app.snapshot();
                if (current.epoch != epoch || current.area != area || current.generation != generation ||
                    current.paused != paused || current.mode != mode || current.read_only) return ctx.refresh();
                if ((resume || release) && (draft != ctx.app.draft_revision() || !same_holds(holds, current.holds)))
                    return ctx.refresh();
                if (resume) return confirm_guard_resume(ctx, current);
                if (release && (!current.can_release_tls || discovery != current.discovery_revision)) return ctx.refresh();
                if (id == "guard.memory.cancel" && (memory != current.verifying_memory ||
                    campus != current.verifying_campus || automatic != current.auto_verifying_campus)) return ctx.refresh();
                if ((id == "guard.once" && !current.can_trust) ||
                    (id == "guard.remember" && !current.can_remember) ||
                    (id == "campus.verify" && !current.can_verify_campus)) return ctx.refresh();
                if ((id == "guard.once" || id == "guard.remember") &&
                    (ctx.pending_area(current) || ctx.app.account_area_review_required())) return ctx.open("reviewPanelArea");
                command();
            };
        }
    }
    const float memory_top = b.y();
    if (ctx.ui.compact) compact_settings_actions(b, actions);
#ifdef SZU_VIEW_TESTING
    else legacy_guard_actions(b, std::move(actions));
#endif
    Widget anchor; anchor.kind = Kind::panel; anchor.id = "guard.memory";
    anchor.rect = D2D1::RectF(b.left(), b.y() > memory_top ? memory_top : network_confirmation_top,
        b.left() + b.width(), b.y()); b.add(std::move(anchor));
    const bool already_shown = ctx.ui.compact && (((snap.verifying_memory || snap.verifying_campus) &&
            (feedback == "memory.verification.checking" || feedback == "campus.verify.checking")) ||
        (feedback == "campus.verify.confirmed" && snap.required_campus_confirmed));
    if (!feedback.empty() && !already_shown) {
        b.gap(tokens::kSpaceS);
        const std::string tone = (feedback == "memory.verification.remembered" || feedback == "campus.verify.confirmed") ? "success" :
            feedback == "memory.verification.checking" || feedback == "memory.verification.pending" || feedback == "campus.verify.checking" ||
            feedback == "memory.verification.busy" ? "textSecondary" : "warning";
        const auto displayed_feedback = (feedback == "campus.verify.failed" || feedback == "campus.verify.autoFailed" ||
            (ctx.ui.compact && feedback == "memory.verification.needsProof" && snap.last_discovery &&
             snap.last_discovery->issue != CampusVerificationIssue::none && !snap.required_campus_confirmed))
            ? status::campus_verification_hint_key(snap, true) : std::string_view(feedback);
        b.text(T(displayed_feedback), TextStyle::caption, tone, Role::status, "guard.memory.feedback");
    }
    if (!identification_needed && offer_remember && !snap.can_remember && !snap.busy && !snap.remember_blocker.empty()) {
        b.gap(tokens::kSpaceS);
        const std::string blocker = snap.remember_blocker == "unreliable" && !snap.authentication_route && ctx.app.network().path.descriptors.size() > 1
            ? "multiple" : snap.remember_blocker;
        b.text(blocker == "unreadable" ? T("memory.unreadable") : T("memory.hint." + blocker), TextStyle::caption,
            "textSecondary", Role::status, "guard.memory.blocker");
    }
}

namespace {
void campus_diagnosis_result(Builder& b, ViewContext& ctx) {
    auto& app = ctx.app;
    const CompatState compat = app.compat();
    if (compat.running) b.text(T("compat.running"), TextStyle::callout, "textPrimary", Role::status, "compat.progress");
    if (compat.done) {
        const float label_width = std::ceil(std::max(b.measure_text(T("compat.row.campus"), TextStyle::callout, 2048).width,
            b.measure_text(T("compat.row.public"), TextStyle::callout, 2048).width));
        const auto table_rule = [&b](const char* id) {
            b.gap(tokens::kSpaceS);
            Widget line; line.kind = Kind::divider; line.id = std::string("compat.table.divider.") + id;
            line.rect = D2D1::RectF(b.left(), b.y(), b.left() + b.width(), b.y()); b.add(std::move(line));
            b.gap(tokens::kSizeBorderWidth + tokens::kSpaceS);
        };
        b.row({[](Builder&) {},
            [](Builder& col) { col.text(T("compat.column.direct"), TextStyle::callout_strong, "textPrimary", Role::heading, "compat.table.direct"); },
            [](Builder& col) { col.text(T("compat.column.system"), TextStyle::callout_strong, "textPrimary", Role::heading, "compat.table.system"); }},
            {label_width, 0, 0}, tokens::kSpaceM, 1);
        table_rule("header");
        const auto diagnosis_row = [&b, label_width, &table_rule](const char* id, const char* key,
            const std::string& direct, const std::string& system) {
            const auto result_cell = [id](Builder& col, const std::string& result, const char* path) {
                const char* tone = result == "reachable" ? "success" : result == "notRun" || result == "cancelled" ? "textSecondary" : "warning";
                col.text(T("compat.result." + result), TextStyle::callout, tone, Role::status, std::string("compat.table.") + id + "." + path);
            };
            b.row({[id, key](Builder& col) { col.text(T(key), TextStyle::callout, "textPrimary", Role::text, std::string("compat.table.") + id + ".label"); },
                [direct, result_cell](Builder& col) { result_cell(col, direct, "direct"); },
                [system, result_cell](Builder& col) { result_cell(col, system, "system"); }}, {label_width, 0, 0}, tokens::kSpaceM, 1);
            table_rule(id);
        };
        diagnosis_row("campus", "compat.row.campus", compat.input.campus_direct, compat.input.campus_system);
        diagnosis_row("public", "compat.row.public", compat.input.public_direct, compat.input.public_system);
        b.gap(tokens::kSpaceXs);
        const std::string verdict = compat.verdict.verdict;
        const std::string tone = verdict == "allReachable" ? "success" : verdict == "cancelled" ? "neutral" : "warning";
        if (ctx.ui.compact && verdict == "allReachable") {
            const bool partial = compat.current_path_included &&
                (compat.input.campus_system != "reachable" || compat.input.public_system != "reachable");
            b.text(T(partial ? "direct.only.title" : "direct.pass.title"), TextStyle::body_strong,
                   "textPrimary", Role::status, "compat.verdict");
            b.gap(4);
            b.text(T(partial ? "direct.only.detail" : "direct.pass.detail"), TextStyle::caption, "textSecondary");
            return;
        }
        if (ctx.ui.compact) {
            b.text(T("compat.verdict." + verdict + ".title"), TextStyle::body_strong, "textPrimary", Role::status, "compat.verdict");
            b.gap(4);
            b.text(T("compat.verdict." + verdict + ".detail"), TextStyle::caption, "textSecondary");
        } else b.banner("compat.verdict", tone, T("compat.verdict." + verdict + ".title"), T("compat.verdict." + verdict + ".detail"), L"", {});
        for (const auto& rec : compat.verdict.recommendations) {
            b.gap(tokens::kSpaceS); b.text(T("compat.rec." + rec), TextStyle::callout, "textPrimary");
        }
    }
}

}  // namespace

void build_egress_notice(Builder& b, ViewContext& ctx, const std::string& id) {
    const auto& net = ctx.app.network();
    const auto status = ctx.app.physical_egress_status();
    if (!net.tunnel_known || !net.path.tunnel || status == "unknown" || status == "normal") return;
    const bool forwarding = status == "forwarding" || status == "forwardingAndWeakHostSend";
    b.card_begin("surfaceMuted", "border", tokens::kSpaceM, tokens::kRadiusMedium);
    b.title_row(id, "info", T(forwarding ? "env.sharing.title" : "env.sharing.bindingTitle"), TextStyle::callout_strong, "warning",
        T("info.networkSharing.title"), [&ctx] { ctx.open("info:networkSharing"); });
    b.gap(tokens::kSpaceS);
    b.text(T(forwarding ? "env.sharing.detail" : "env.sharing.bindingDetail"), TextStyle::callout, "textSecondary", Role::status, id + ".detail");
    if (forwarding) {
        b.gap(tokens::kSpaceS);
        b.button(id + ".settings", T("env.sharing.open"), ButtonStyle::secondary, [&ctx] {
            if (!ctx.app.offline_smoke()) ShellExecuteW(ctx.hwnd, L"open", L"ms-settings:network-mobilehotspot", nullptr, nullptr, SW_SHOWNORMAL);
        });
    }
    b.card_end();
    b.gap(tokens::kSpaceM);
}

namespace {
void guide_symbol(Builder& b, std::string state, const std::wstring& caption, bool current) {
    const float size = std::max(25.f, std::ceil(b.canvas().line_height(TextStyle::body)));
    const float x = b.left() + size + 12;
    const float width = b.width() - size - 12;
    const float h = std::ceil(b.measure_text(caption, TextStyle::body, width).height);
    const float y = b.y() + 4;
    const float top = y + std::max(0.f, h - size) / 2;
    Widget icon;
    icon.kind = Kind::icon;
    icon.icon = "tray." + state;
    icon.id = "guide.symbol." + state;
    icon.color = current ? "accent" : "textPrimary";
    icon.rect = D2D1::RectF(b.left(), top, b.left() + size, top + size);
    b.add(std::move(icon));
    Builder label(b.scene(), b.canvas(), b.layer(), x, width, y + std::max(0.f, size - h) / 2);
    label.text(caption, TextStyle::body, current ? "accent" : "textPrimary", Role::text, "guide.explain." + state);
    b.set_y(y + std::max(h, size));
}

void tutorial(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const status::Presentation& p) {
    const int step = std::clamp(ctx.ui.tutorial_step, 1, static_cast<int>(kGuideSteps.size()));
    const std::string name = kGuideSteps[static_cast<std::size_t>(step - 1)];
    const auto active = [&ctx, step] {
        return !ctx.ui.compact || (ctx.ui.tutorial_visible && ctx.ui.overlays.empty() && ctx.ui.tutorial_step == step);
    };
    const auto finish = [&ctx, active](const char* status) {
        if (!active()) return;
        const bool completed = std::string_view(status) == "completed";
        if (completed || ctx.app.settings().tutorial == "none") ctx.app.set_tutorial(status);
        if (completed && ctx.complete_guide) return ctx.complete_guide();
        if (ctx.ui.compact) return ctx.close();
        ctx.ui.tutorial_visible = false; ctx.refresh();
    };
    auto title = T("guide." + name + ".title");
    if (ctx.ui.compact) {
        const auto prefix = title.find_first_not_of(L"0123456789");
        if (prefix != std::wstring::npos && prefix > 0 && title.compare(prefix, 2, L". ") == 0)
            title.erase(0, prefix + 2);
    }
    const auto progress = std::to_wstring(step) + L" / " + std::to_wstring(kGuideSteps.size());
    const auto progress_size = b.measure_text(progress, TextStyle::caption, 10000);
    const float progress_width = std::ceil(progress_size.width) + 2;
    const float close_size = ctx.ui.compact ? design::size::icon_button : tokens::kSizeMinTarget;
    const float close_height = ctx.ui.compact
        ? std::max(close_size, std::round(b.canvas().line_height(TextStyle::body)) + 12) : close_size;
    const float title_width = std::max(1.f, b.width() - progress_width - close_size - 20);
    const auto title_style = ctx.ui.compact ? TextStyle::body_strong : TextStyle::headline;
    const bool stacked = ctx.ui.compact && std::ceil(b.measure_text(title, title_style, 10000).width) > title_width;
    const auto title_size = b.measure_text(title, title_style, stacked ? b.width() : title_width);
    const float header_height = std::max({close_height, stacked ? 0.f : title_size.height, progress_size.height});
    const auto heading = [&](Builder& cell) {
        if (!stacked) cell.gap((header_height - title_size.height) / 2);
        cell.text(title, title_style, "textPrimary", Role::heading, "tutorial.coach.title");
    };
    const auto counter = [&](Builder& cell) {
        cell.gap((header_height - progress_size.height) / 2);
        cell.text(progress, TextStyle::caption, "textSecondary");
    };
    const auto dismiss = [&](Builder& close) {
        close.gap((header_height - close_height) / 2);
        const auto skip = [finish] { finish("skipped"); };
        if (!ctx.ui.compact) return close.icon_button("tutorial.close", T("guide.exit"), "x", skip);
        card_buttons(close, {{"tutorial.close", L"", ButtonStyle::plain, skip, "x"}});
        close.scene().widgets.back().name = T("guide.exit");
    };
    if (stacked) {
        b.row({counter, dismiss}, {0, close_size}, 8, 1);
        b.gap(4);
        heading(b);
    } else b.row({heading, counter, dismiss}, {0, progress_width, close_size}, 10, 1);
    b.gap(ctx.ui.compact ? 4.f : 9.f);
    std::string body = "guide." + name + ".body";
    if (name == "memory") {
        if (snap.recovery_setup_has_network) body = "guide.memory.done";
    }
    b.text(T(body), TextStyle::callout, ctx.ui.compact ? "textPrimary" : "textSecondary");
    if (name == "welcome" || name == "marks") {
        const auto now = compact_status(ctx.app, snap, p, AppController::wall_now(), ctx.ui.declined_prompt(snap, ctx.app));
        if (name == "welcome") {
            guide_symbol(b, now.tray_state, F("guide.current", {{"status", U(now.headline)}}), true);
        } else {
            for (const char* state : {"online", "busy", "idle", "attention", "disconnected", "collapse"}) {
                const auto text = T(std::string("guide.mark.") + state);
                const bool selected = state == now.tray_state;
                guide_symbol(b, state, selected ? T("guide.now") + text : text, selected);
            }
        }
    }
    const bool fresh = !snap.busy && ctx.app.last_checked() && *ctx.app.last_checked() >= ctx.ui.tutorial_entered_at;
    std::wstring status_text;
    if (name == "detection") {
        if (snap.busy) status_text = T("guide.check.running");
        else if (fresh) {
            const auto system = ctx.app.system_connectivity();
            const auto result = system && system->online() && !snap.online && status::system_path_can_lead(snap) ? U("env.systemOnline.title") : U(p.headline);
            status_text = F("guide.check.done", {{"result", result}});
        } else status_text = T("guide.check.waiting");
    } else if ((name == "account" || name == "recovery") && ctx.app.credential_read_failed()) {
        status_text = T("settings.account.readFailed");
    } else if (name == "account") status_text = T(snap.unsaved_changes ? "guide.account.unsaved" : snap.has_saved ? "guide.account.saved" : "guide.account.empty");
    else if (name == "panel") {
        const auto system = ctx.app.system_connectivity();
        status_text = T(snap.busy ? "guide.login.running" : snap.online ? "guide.login.online" :
            system && system->online() && status::system_path_can_lead(snap) ? "guide.login.systemOnline" : "guide.login.waiting");
    } else if (name == "memory") {
        if (snap.recovery_setup_has_network) status_text = T("guide.memory.saved");
        else if (snap.verifying_memory) status_text = T("memory.verification.checking");
        else if (!ctx.ui.compact || !snap.network_available) status_text = T("guide.memory.waiting");
    }
    else if (name == "recovery") {
        if (ctx.ui.compact && ctx.app.read_only()) status_text = T("settings.readOnlyMode");
        else if (ctx.ui.compact && snap.mode == MonitoringMode::recover && !snap.has_saved)
            status_text = T("guide.account.empty");
        else {
            const auto mode = ctx.ui.compact && snap.mode == MonitoringMode::recover
                ? U("compact.home.autoLogin") : U("mode." + std::string(to_string(snap.mode)) + ".title");
            status_text = F("guide.recovery.mode", {{"mode", mode}});
        }
    }
    if (!status_text.empty()) {
        b.gap(ctx.ui.compact ? 6.f : 9.f);
        b.text(status_text, TextStyle::caption, ctx.ui.compact ? "textSecondary" : "accent", Role::status, "tutorial.coach.status");
        if (ctx.ui.compact) b.scene().widgets.back().live = true;
    }
    b.gap(9.f);
    std::vector<ButtonSpec> actions;
    if (step > 1) actions.push_back({"tutorial.back", T("tutorial.back"), ctx.ui.compact ? ButtonStyle::plain : ButtonStyle::secondary, [&ctx, step, active] {
        if (!active()) return;
        ctx.ui.tutorial_step = step - 1; ctx.ui.tutorial_entered_at = AppController::wall_now(); focus_tutorial(ctx);
    }, ""});
    if (name != "welcome" && name != "finish") actions.push_back({"tutorial.focus", T("guide.focus"), ButtonStyle::plain,
        [&ctx, active] { if (active()) focus_tutorial(ctx); }, ""});
    const bool needs_action = (name == "detection" && !fresh) || (name == "account" && !snap.has_saved);
    const auto next_title = T(needs_action ? "guide.skipStep" : name == "finish" ? "tutorial.finish" :
        name == "welcome" ? "guide.start" : name == "more" ? "guide.toSettings" : "tutorial.next");
    const auto next = [&ctx, step, finish, active] {
        if (!active()) return;
        if (step == static_cast<int>(kGuideSteps.size())) finish("completed");
        else { ctx.ui.tutorial_step = step + 1; ctx.ui.tutorial_entered_at = AppController::wall_now(); focus_tutorial(ctx); }
    };
#ifdef SZU_VIEW_TESTING
    if (!ctx.ui.compact) return legacy_tutorial_actions(b, actions, next_title, next);
#endif
    // 保存和检测结果会把“跳过”改成“下一步”，预留两种文字中较宽的一种。
    constexpr float gap = 8;
    const ButtonSpec primary{"tutorial.next", next_title, ButtonStyle::link, next, ""};
    float primary_width = std::max(64.f, card_button_width(b, next_title));
    if (name == "detection" || name == "account")
        primary_width = std::max({primary_width, card_button_width(b, T("tutorial.next")),
                                  card_button_width(b, T("guide.skipStep"))});
    float leading = 0;
    for (const auto& item : actions) leading += card_button_width(b, item.label) + gap;
    const bool single = leading + primary_width <= b.width();
    const bool stack = leading - gap > b.width();
    const auto button = [&](const ButtonSpec& item, float x, float width) {
        Builder cell(b.scene(), b.canvas(), b.layer(), x, width, b.y(), false);
        card_buttons(cell, {item});
        b.scene().widgets.back().rect.left = x;
        return cell.y();
    };
    float x = b.left(), bottom = b.y();
    for (const auto& item : actions) {
        const float width = stack ? b.width() : card_button_width(b, item.label);
        bottom = button(item, x, width);
        if (stack) b.set_y(bottom + gap);
        else x += width + gap;
    }
    if (!single && !actions.empty()) b.set_y(bottom + gap);
    const float width = single ? primary_width : b.width();
    b.set_y(button(primary, b.left() + b.width() - width, width));
}

}  // namespace

void build_tutorial_coach(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const status::Presentation& p) {
    tutorial(b, ctx, snap, p);
}

namespace {

bool active_confirmation(const UiState& ui, std::string_view sheet, std::uint64_t serial) {
    return !ui.compact || (serial == ui.confirmation_serial && !ui.overlays.empty() && ui.overlays.back() == sheet);
}

}

namespace {
constexpr const char* direct_formats[] = {"verge", "mihomo", "singbox", "generic", "v2rayn", "party"};
int direct_file_index(int client) { return client == 6 ? 0 : client; }
std::wstring direct_format(int client) {
    if (client == 6) return T("direct.script");
    return T(std::string("proxyAssistant.format.") + direct_formats[client]);
}

void form_button(Builder& b, ButtonSpec spec, float width, float height = 32, CompactControl control = CompactControl::button) {
    Widget w;
    w.kind = Kind::button; w.control = control; w.role = Role::button; w.style = TextStyle::body;
    w.id = std::move(spec.id); w.text = std::move(spec.label); w.name = w.text;
    w.icon = std::move(spec.icon); w.button = spec.style;
    w.action = std::move(spec.action); w.enabled = spec.enabled; w.focusable = true;
    w.rect = D2D1::RectF(b.left(), b.y(), b.left() + width, b.y() + height);
    b.add(std::move(w)); b.gap(height);
}

void form_commands(Builder& b, const std::vector<ButtonSpec>& commands, bool equal = false) {
    if (commands.empty()) return;
    const float gap = 8;
    const auto count = static_cast<float>(commands.size());
    const float cell = (b.width() - (count - 1) * gap) / count;
    std::vector<float> widths;
    float total = 0, h = 32;
    for (const auto& cmd : commands) {
        const auto sz = b.measure_text(cmd.label, TextStyle::body, 10000);
        const auto w = std::max(80.f, std::ceil(sz.width) + 26);
        widths.push_back(equal ? std::max(cell, w) : w);
        total += widths.back();
        h = std::max(h, sz.height + 10);
    }
    const float left = b.width() - total - (count - 1) * gap;
    const bool stack = left < -.01f;
    float x = b.left() + (stack ? 0 : std::max(0.f, left));
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto w = stack ? b.width() : widths[i];
        Builder part(b.scene(), b.canvas(), b.layer(), x, w, b.y());
        form_button(part, commands[i], w, h);
        if (stack && i + 1 < commands.size()) b.gap(h + gap);
        else x += w + gap;
    }
    b.gap(h);
}

void direct_rule(Builder& b, ViewContext& ctx, std::string key, std::string value, bool preview) {
    const auto text = win::widen((preview ? "+ " : "") + value);
    constexpr float inset = design::size::row_left, button = design::size::icon_button, right = 6, gap = 8;
    const auto width = std::max(1.f, b.width() - inset - (preview ? inset : right + button + gap));
    const auto text_height = b.measure_text(text, TextStyle::mono, width).height;
    const auto h = std::max(34.f, text_height + 10);
    const auto y = b.y();
    Builder label(b.scene(), b.canvas(), b.layer(), b.left() + inset, width, y + (h - text_height) / 2);
    label.text(text, TextStyle::mono, preview ? "success" : "textPrimary", Role::text, key + ".value");
    if (!preview) {
        Widget copy; copy.kind = Kind::button; copy.role = Role::button; copy.button = ButtonStyle::plain;
        copy.control = CompactControl::button; copy.focusable = true; copy.id = key;
        copy.name = T(ctx.ui.copied == key ? "action.copied" : "action.copy") + L" " + text;
        copy.icon = ctx.ui.copied == key ? "check" : "copy";
        const float end = b.left() + b.width() - right;
        copy.rect = D2D1::RectF(end - button, y + (h-button)/2, end, y + (h+button)/2);
        copy.action = [&ctx, key, value] {
            if (!ctx.app.offline_smoke() && win::copy_to_clipboard(ctx.hwnd, value)) ctx.copied(key);
            ctx.refresh();
        };
        b.add(std::move(copy));
    }
    b.gap(h);
}

/// 校园直连的固定底栏，左侧可显示检测反馈，主按钮在最右。正文在它上面滚动。
void window_footer(Builder& b, std::vector<ButtonSpec> commands) {
    auto& scene = b.scene();
    auto& pane = scene.layers.front();
    const float line = std::max(design::size::control_height, std::round(b.canvas().line_height(TextStyle::body)) + 12);
    // 先按等宽排；放不下就各按各的字宽；还放不下（字很大）才竖着排
    const float gap = 8, inner = b.width(), spaces = gap * static_cast<float>(commands.size() - 1);
    std::vector<float> widths;
    float widest = 96, natural = spaces;
    for (const auto& item : commands) {
        widths.push_back(std::max(72.f, card_button_width(b, item.label)));
        widest = std::max(widest, widths.back());
        natural += widths.back();
    }
    float total = widest * static_cast<float>(commands.size()) + spaces;
    if (total <= inner) widths.assign(commands.size(), widest);
    else total = natural;
    const bool stacked = total > inner;
    float height = stacked ? 32 + (line + gap) * static_cast<float>(commands.size()) - gap : line + 32;
    const float bottom = pane.viewport.bottom;
    const bool pinned = bottom - height - pane.viewport.top >= 160;
    // 较矮的工作区里，表格下方的结论可能完全落在视口外。保留原表格和读屏节点，
    // 在检测按钮旁同步显示完整结论。大字或多按钮时另起一行，不挤掉正文的最小高度。
    std::wstring note;
    float note_width = inner - total - 12, note_height = 0, above = 0;
    const auto* status = scene.find("compat.progress");
    if (!status) status = scene.find("compat.verdict");
    if (pinned && status && status->rect.bottom > bottom - height &&
        std::any_of(commands.begin(), commands.end(), [](const ButtonSpec& item) { return item.id == "proxy.test"; })) {
        note = status->text;
        if (note_width > 0) note_height = b.measure_text(note, TextStyle::caption, note_width).height;
        if (note_width <= 0 || note_height > line + 12) {
            note_width = inner;
            note_height = b.measure_text(note, TextStyle::caption, note_width).height;
            if (bottom - height - std::ceil(note_height) - gap - pane.viewport.top >= 160) {
                above = std::ceil(note_height) + gap;
                height += above;
            } else note.clear();
        }
    }
    const float top = pinned ? bottom - height : b.y() + 16;
    Builder foot(scene, b.canvas(), 0, b.left(), inner, top + 16, !pinned);
    const auto first = scene.widgets.size();
    Widget back;
    back.kind = Kind::panel;
    back.control = CompactControl::foot;
    back.rect = D2D1::RectF(0, top, 2 * b.left() + inner, top + height);
    foot.add(std::move(back));
    if (!note.empty()) {
        const float start = top + 16 + (above > 0 ? 0.f : (line - note_height) / 2);
        Builder label(scene, b.canvas(), 0, b.left(), note_width, start, false);
        label.text(note, TextStyle::caption, "textPrimary", Role::none, "proxy.footer.status");
    }
    float x = b.left() + inner - total, y = top + 16 + above;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        auto& item = commands[i];
        const float width = widths[i];
        Widget w;
        w.kind = Kind::button;
        w.control = CompactControl::button;
        w.role = Role::button;
        w.style = TextStyle::body;
        w.button = item.style;
        w.id = std::move(item.id);
        w.text = w.name = std::move(item.label);
        w.action = std::move(item.action);
        w.enabled = item.enabled;
        w.focusable = true;
        w.radius = design::size::control_radius;
        w.rect = stacked ? D2D1::RectF(b.left(), y, b.left() + inner, y + line) : D2D1::RectF(x, y, x + width, y + line);
        foot.add(std::move(w));
        if (stacked) y += line + gap;
        else x += width + gap;
    }
    if (!pinned) {
        b.set_y(top + height);
        return;
    }
    scene.compact_footer_height = height;
    scene.compact_footer_bottom = bottom;
    scene.compact_footer_begin = first;
    scene.compact_footer_end = scene.widgets.size();
    pane.viewport.bottom = bottom - height;
}

/// 提示条：图标加一两句话，警示时换底色。
void notice_bar(Builder& b, const std::wstring& text, bool warning, const char* id) {
    const float left = 48, width = std::max(1.f, b.width() - left - 16);
    const float h = b.measure_text(text, TextStyle::body, width).height, height = std::max(44.f, std::ceil(h) + 16), top = b.y();
    Widget back;
    back.kind = Kind::panel;
    back.control = CompactControl::notice;
    back.tone = warning ? "warning" : "";
    back.rect = D2D1::RectF(b.left(), top, b.left() + b.width(), top + height);
    b.add(std::move(back));
    Widget glyph;
    glyph.kind = Kind::icon;
    glyph.control = CompactControl::glyph;
    glyph.icon = warning ? "f.warn" : "f.info";
    glyph.tone = warning ? "warning" : "accent";
    const float cy = top + height / 2;
    glyph.rect = D2D1::RectF(b.left() + 16, cy - 10, b.left() + 36, cy + 10);
    b.add(std::move(glyph));
    Builder line(b.scene(), b.canvas(), 0, b.left() + left, width, top + (height - h) / 2);
    line.text(text, TextStyle::body, "textPrimary", Role::text, id);
    b.set_y(top + height);
}

void direct_window(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    auto& app = ctx.app;
    const int client = std::clamp(ctx.ui.proxy_assistant_client, 0, 6);
    const bool file = client == 1 || client == 2 || client == 6;
    const bool writable = !app.read_only() && !snap.busy && !app.proxy_config_picking();
    const auto current = [&ctx, client, serial = ctx.ui.confirmation_serial, revision = app.proxy_config_revision()] {
        return ctx.ui.tool == "proxyAssistant" && ctx.ui.overlays.empty() && ctx.ui.confirmation_serial == serial &&
               ctx.ui.proxy_assistant_client == client && revision == ctx.app.proxy_config_revision() &&
               !ctx.app.proxy_config_picking();
    };
    const auto title_height = b.text(T("direct.title"), TextStyle::title, "textPrimary", Role::heading, "proxy.client.heading");
    b.gap(std::max(0.f, design::type::title_line - title_height));
    b.gap(12);
    const auto& net = app.network();
    const bool tunnel = snap.tunnel || net.tunnel.tunnel || net.path.tunnel;
    const auto& proxy = app.proxy_summary().state;
    notice_bar(b, T(tunnel ? "direct.tunnel" : proxy == "on" ? "direct.proxy" :
                    proxy == "off" && net.tunnel_known ? "direct.off" : "proxyAssistant.intro"), tunnel || proxy == "on", "proxy.intro");
    b.gap(12);
    if (tunnel) build_egress_notice(b, ctx, "proxy.egress");
    {
        SettingsCard card(b, "proxy.client");
        const auto title = direct_format(client);
        CardRow row{"proxy.client.row", "route", T("direct.client")};
        row.title_role = Role::text;
        const float h = std::max(design::size::control_height, std::round(b.canvas().line_height(TextStyle::body)) + 12);
        card.row(row, card_combo_width(b, title), h, [&](Builder& end) {
            form_button(end, {"proxy.changeClient", title, ButtonStyle::secondary, [&ctx, client, current, &scene = end.scene()] {
                if (!current() || ctx.app.offline_smoke()) return;
                // 高对比度等回退到系统菜单时也要按打开瞬间的滚动位置定位。
                const auto* combo = scene.find("proxy.changeClient");
                if (!combo || !combo->enabled || combo->layer != scene.top_layer()) return;
                const auto rect = scene.visible_rect(*combo);
                const auto clip = scene.viewport(*combo);
                if (rect.top >= clip.bottom || rect.bottom <= clip.top) return;
                const float dpi = GetDpiForWindow(ctx.hwnd) / 96.f;
                POINT pt{std::lround(rect.left * dpi), std::lround(std::min(rect.bottom, clip.bottom) * dpi)};
                if (!ClientToScreen(ctx.hwnd, &pt)) return;
                HMENU menu = CreatePopupMenu();
                if (!menu) return;
                for (const int index : {0, 4, 5, 3, 1, 2, 6}) {
                    if (index == 1) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    AppendMenuW(menu, MF_STRING | (client == index ? MF_CHECKED : 0), index + 1, direct_format(index).c_str());
                }
                const auto choice = popup_menu(ctx.hwnd, menu, TPM_RETURNCMD | TPM_NONOTIFY, pt);
                DestroyMenu(menu);
                if (choice > 0 && choice <= 7 && current()) select_direct_format(ctx, static_cast<int>(choice)-1);
            }, "", !app.proxy_config_picking()}, end.width(), h, CompactControl::combo);
        });
    }
    const auto check = app.compat();
    const auto& preview = app.proxy_config_preview();
    const bool editing = file && preview.ready && preview.changed;
    const bool rules = client == 0 || (client == 1 && editing &&
        std::find(preview.changes.begin(), preview.changes.end(), "rules") != preview.changes.end());
    const bool script_steps = client == 6 && !preview.ready;
    b.gap(file && !script_steps ? 16.f : 11.f);
    if (!file || script_steps) {
        // 步骤说明按字号的 1.5 倍预留行高。
        const auto body = b.canvas().font_metrics(TextStyle::body);
        const float line_height = std::max(body.line_height, 1.5f * body.size);
        for (int n = 1; n <= 3; ++n) {
            const auto number = std::to_string(n);
            auto step = T(script_steps ? "proxyAssistant.script.step" + number :
                "direct." + std::string(direct_formats[client]) + "." + number);
            // The shared script instructions already include numbers for the plain-text guide.
            const auto prefix = std::to_wstring(n) + L". ";
            if (script_steps && step.starts_with(prefix)) step.erase(0, prefix.size());
            Widget mark;
            mark.kind = Kind::panel;
            mark.control = CompactControl::step;
            mark.text = std::to_wstring(n);
            const float top = b.y() + std::max(0.f, (line_height - 20) / 2);
            mark.rect = D2D1::RectF(b.left(), top, b.left() + 20, top + 20);
            b.add(std::move(mark));
            Builder line(b.scene(), b.canvas(), b.layer(), b.left() + 32, b.width() - 32, b.y());
            const float measured = line.text(step, TextStyle::body, "textPrimary", Role::text, "proxy.step." + number);
            const float height = std::max(measured, std::round(measured / body.line_height) * line_height);
            b.set_y(std::max(top + 20, b.y() + height) + (n < 3 ? 5.f : 0.f));
        }
    }
    if (file) {
        if (preview.ready) {
            b.text(F("proxyAssistant.file", {{"name",preview.filename}}), TextStyle::body, "textPrimary", Role::text, "proxy.file");
            if (editing) for (const auto& change : preview.changes) {
                b.gap(4); b.text(T("proxyAssistant.change." + change), TextStyle::body, "textPrimary");
            }
        } else {
            if (script_steps) b.gap(12);
            const auto lead = script_steps ? "proxyAssistant.scriptFile" : client == 1 ? "direct.yaml" : "direct.json";
            b.text(T(lead), TextStyle::body, "textSecondary", Role::text, "proxy.file.guide");
        }
        b.gap(6); b.text(T("direct.backup"), TextStyle::caption, "textSecondary");
    }
    if (rules || !file) {
        b.gap(16);
        const bool whole = client == 0 || client == 4;
        const auto copy = T(ctx.ui.copied == "proxy.copyRules" ? "action.copied" :
            client == 4 ? "direct.copy" : "fluent.rules.copy");
        const float copy_width = std::ceil(b.measure_text(copy, TextStyle::body, 10000).width) + 8;
        SettingsCard card(b, "proxy.rules", T("fluent.rules"), whole ? copy_width : 0.f, [&](Builder& side) {
            Widget link;
            link.kind = Kind::button;
            link.control = CompactControl::link;
            link.role = Role::button;
            link.button = ButtonStyle::link;
            link.style = TextStyle::body;
            link.id = "proxy.copyRules";
            link.center = true;
            link.text = copy;
            link.name = ctx.ui.copied == link.id ? copy : T("direct.copy");
            link.focusable = true;
            link.action = [&ctx,client,current] {
                if (!current() || ctx.app.offline_smoke()) return;
                const bool copied = client == 4 ? win::copy_to_clipboard(ctx.hwnd, proxyassist::v2rayn_rules()) :
                    win::copy_to_clipboard(ctx.hwnd, "DOMAIN,net.szu.edu.cn,DIRECT\nIP-CIDR,172.30.255.42/32,DIRECT,no-resolve");
                if (copied) ctx.copied("proxy.copyRules");
                ctx.refresh();
            };
            const float h = std::max(20.f, side.canvas().line_height(TextStyle::body)) + 2;
            link.rect = D2D1::RectF(side.left(), side.y() - 3, side.left() + side.width(), side.y() + h + 3);
            side.add(std::move(link));
            side.gap(h);
        });
        card.body("proxy.rules.lines", 0, 0, 0, [&](Builder& inner) {
            if (client == 4) {
                constexpr auto inset = design::size::row_left;
                Builder code(inner.scene(), inner.canvas(), inner.layer(), inner.left() + inset,
                             std::max(1.f, b.width() - 2 * inset), inner.y() + 10);
                code.text(win::widen(proxyassist::v2rayn_rules()), TextStyle::mono, "textPrimary", Role::text,
                          "proxy.rules.json");
                inner.set_y(code.y() + 10);
                return;
            }
            Builder wide(inner.scene(), inner.canvas(), inner.layer(), inner.left(), b.width(), inner.y());
            const auto tint = wide.scene().widgets.size();
            if (editing) {
                Widget back;
                back.control = CompactControl::card;
                back.tone = "rulePreview";
                wide.add(std::move(back));
            }
            direct_rule(wide, ctx, "proxy.rule.domain", rules ? "DOMAIN,net.szu.edu.cn,DIRECT" : "net.szu.edu.cn", editing);
            direct_rule(wide, ctx, "proxy.rule.address", rules ? "IP-CIDR,172.30.255.42/32,DIRECT,no-resolve" :
                client == 3 ? "172.30.255.42" : "172.30.255.42/32", editing);
            if (editing) wide.scene().widgets[tint].rect = D2D1::RectF(wide.left(), inner.y(), wide.left() + wide.width(), std::round(wide.y()));
            inner.set_y(wide.y());
        }, true);
    }
    if (check.done || check.running) { b.gap(16); campus_diagnosis_result(b,ctx); }
    if (!app.proxy_config_feedback().empty()) {
        b.gap(8); b.text(T(app.proxy_config_feedback()),TextStyle::caption,"textPrimary",Role::status,"proxy.feedback");
        if (app.proxy_config_feedback()=="proxyAssistant.saved") {
            b.gap(4); b.text(T(std::string("proxyAssistant.reload.")+direct_formats[direct_file_index(client)]),TextStyle::caption);
        }
    }
    if (app.proxy_config_has_backup()) {
        b.gap(12);
        form_commands(b, {{"proxy.restore", T("proxyAssistant.restore"),ButtonStyle::secondary,[&ctx,current] {
            if (current() && ctx.app.proxy_config_has_backup()) ctx.open("proxyRestore");
        }, "",writable},
                          {"proxy.discard", T("proxyAssistant.discard"),ButtonStyle::secondary,[&ctx,current] {
            if (current() && ctx.app.proxy_config_has_backup()) ctx.open("proxyDiscard");
        }, "",writable}});
    }
    if (app.read_only()) { b.gap(8); b.text(T("proxyAssistant.readonly"),TextStyle::caption); }

    std::vector<ButtonSpec> actions;
    if (!editing && (client == 1 || client == 6)) {
        const std::string key = client == 6 ? "proxy.copyScript" : "compat.copyRules";
        actions.push_back({key, T(ctx.ui.copied == key ? "action.copied" : client == 6 ?
            "proxyAssistant.copy" : "compat.rules.copy"), ButtonStyle::secondary, [&ctx, current, client, key] {
            if (!current() || ctx.app.offline_smoke()) return;
            if (client == 6 ? ctx.app.copy_proxy_script(ctx.hwnd) : ctx.app.copy_rules(ctx.hwnd)) ctx.copied(key);
            ctx.refresh();
        }, ""});
    }
    if (file && !editing) actions.push_back({"proxy.select", T("proxyAssistant.select"), ButtonStyle::secondary, [&ctx,current,client] {
            if (!current() || static_cast<int>(ctx.app.proxy_config_format()) != direct_file_index(client)) return;
            ctx.app.prepare_proxy_config(ctx.hwnd); ctx.refresh();
        }, "", writable});
    if (!editing) actions.push_back({"proxy.test", T(check.running ? "action.stopDiagnosis" : "direct.check"), ButtonStyle::secondary,
        [&ctx, current, running = check.running] {
            if (!current() || running != ctx.app.compat().running) return;
            if (running) ctx.app.cancel_compat(); else ctx.app.run_compat(true);
            ctx.refresh();
        }, "", check.running || !snap.busy});
    if (editing) {
        actions.push_back({"proxy.abandon", T("direct.abandon"), ButtonStyle::secondary, [&ctx,current] {
            if (current()) { ctx.app.close_proxy_assistant(); ctx.refresh(); }
        }, ""});
        actions.push_back({"proxy.save", T("direct.save"), ButtonStyle::primary, [&ctx,current,client] {
            if (current() && static_cast<int>(ctx.app.proxy_config_format()) == direct_file_index(client)) {
                ctx.app.apply_proxy_config(); ctx.refresh();
            }
        }, "", writable});
    }
    if (!editing) actions.push_back({"proxy.done",T("action.done"),ButtonStyle::primary,[&ctx,current] {
        if (current()) ctx.open("closeWindow");
    },""});
    window_footer(b, std::move(actions));
}
}

void select_direct_format(ViewContext& ctx, int selected) {
    if (ctx.ui.tool != "proxyAssistant" || !ctx.ui.overlays.empty() || selected < 0 || selected >= 7 ||
        selected == ctx.ui.proxy_assistant_client || ctx.app.proxy_config_picking()) return;
    ctx.app.close_proxy_assistant();
    if (direct_file_index(selected) < 3) ctx.app.set_proxy_config_format(static_cast<proxyassist::Format>(direct_file_index(selected)));
    ctx.ui.proxy_assistant_client = selected;
    ctx.ui.proxy_client_picker = false;
    ctx.ui.copied.clear();
    ctx.refresh();
}

namespace {

bool same_account(const ViewContext& ctx) {
    return !ctx.ui.compact || (ctx.ui.delete_draft_revision == ctx.app.draft_revision() &&
        ctx.ui.delete_account_generation == ctx.app.snapshot().generation);
}

std::vector<std::pair<std::string, double>> network_targets(const AppController& app) {
    std::vector<std::pair<std::string, double>> targets;
    for (const auto& record : app.remembered_networks()) targets.emplace_back(record.id, record.created);
    std::sort(targets.begin(), targets.end());
    return targets;
}

bool same_network_list(const ViewContext& ctx) {
    if (!ctx.ui.compact) return true;
    const auto state = ctx.app.snapshot();
    return ctx.ui.network_confirmation_epoch == state.epoch && !state.memory_unreadable &&
        ctx.ui.network_confirmation_targets && !ctx.ui.network_confirmation_targets->empty() &&
        *ctx.ui.network_confirmation_targets == network_targets(ctx.app);
}

bool current_network_name(const ViewContext& ctx, bool wifi) {
    if (!ctx.ui.compact || !ctx.ui.network_name_baseline) return same_network_list(ctx);
    if (!ctx.ui.network_edit_matches(wifi ? "wifiName" : "memoryRename")) return false;
    const auto state = ctx.app.snapshot();
    if (state.memory_unreadable || ctx.ui.network_confirmation_epoch != state.epoch ||
        !ctx.ui.network_confirmation_targets) return false;
    // An editor belongs to one record, even when another window forgets a different network.
    const auto& original = *ctx.ui.network_name_baseline;
    const auto& targets = *ctx.ui.network_confirmation_targets;
    const auto captured = std::find_if(targets.begin(), targets.end(), [&](const auto& target) { return target.first == original.id; });
    if (captured == targets.end()) return false;
    const auto records = ctx.app.remembered_networks();
    if (std::none_of(records.begin(), records.end(), [&](const auto& record) {
        return record.id == original.id && record.created == captured->second;
    })) return false;
    const auto current = wifi ? ctx.app.wifi_name(original.id) :
        ctx.app.network_name_known(original.id) ? ctx.app.network_name(original.id) : std::string{};
    return win::widen(current) == original.original && (!wifi || ctx.app.can_edit_wifi_name(original.id));
}

bool editing_network_name(const ViewContext& ctx, const std::string& id, std::uint64_t serial, bool wifi) {
    if (ctx.app.read_only()) return false;
    if (!ctx.ui.compact) return true;
    if (!active_confirmation(ctx.ui, wifi ? "wifiName" : "memoryRename", serial) ||
        ctx.ui.network_name_id != id || id.empty() || !current_network_name(ctx, wifi)) return false;
    if (wifi) return ctx.app.can_edit_wifi_name(id);
    const auto records = ctx.app.remembered_networks();
    return std::any_of(records.begin(), records.end(), [&](const auto& record) { return record.id == id; });
}

}

void close_name_editor(ViewContext& ctx) {
    auto& ui = ctx.ui;
    if (ui.overlays.empty() || !ui.network_edit_matches(ui.overlays.back())) return;
    if (ui.network_edit_pending()) {
        const auto serial = ui.confirmation_serial;
        const auto sheet = ui.overlays.back();
        const auto id = ui.network_name_id;
        const auto draft = ui.network_name_draft;
        if (ctx.app.offline_smoke() || !IsWindowVisible(ctx.hwnd) || !IsWindowEnabled(ctx.hwnd) ||
            !confirm_dialog(ctx.hwnd, {T("fluent.dialog.discardTitle"), T("memory.discardName"), T("fluent.dialog.discard")}) ||
            !IsWindowVisible(ctx.hwnd) || !IsWindowEnabled(ctx.hwnd) ||
            !active_confirmation(ui, sheet, serial) || ui.network_name_id != id || ui.network_name_draft != draft) return;
    }
    ctx.close();
}

std::optional<WebsiteCheck> WebsiteDetails::resolve(const AppController& app, const EngineSnapshot& snap, double now) const {
    if (!app.observing_network() || snap.sleeping || (snap.busy && !snap.verifying_memory && !snap.verifying_campus) ||
        snap.epoch != epoch || snap.report_revision != report_revision || snap.generation != generation ||
        snap.checked_at != checked_at || !report_is_fresh(checked_at, now) || !snap.last_report ||
        snap.last_report->mode != ProbeMode::complete || snap.last_report->websites_deferred ||
        snap.last_report->complete_result == CompleteCheckResult::cancelled ||
        app.website_follow_system_proxy() != follow_system_proxy) return std::nullopt;
    const auto latest = app.internet_report();
    if (!latest || latest->cancelled || latest->websites_deferred || latest->base.mode != ProbeMode::complete ||
        latest->follow_system_proxy != follow_system_proxy) return std::nullopt;
    for (const auto& site : latest->websites) {
        if (site.target.enabled && site.target.id == target_id) return site;
    }
    return std::nullopt;
}

namespace {
std::vector<ButtonSpec> backup_actions(ViewContext& ctx, const std::string& name, const EngineSnapshot& snap) {
    const bool discard = name == "proxyDiscard";
    const auto active = [&ctx, name, serial = ctx.ui.confirmation_serial] {
        return active_confirmation(ctx.ui, name, serial);
    };
    const auto revision = ctx.app.proxy_config_revision();
    return {{discard ? "proxy.discardCancel" : "proxy.restoreCancel", T("action.cancel"), ButtonStyle::plain,
             [&ctx, active] { if (active()) ctx.close(); }, ""},
        {discard ? "proxy.discardConfirm" : "proxy.restoreConfirm",
         T(discard ? "proxyAssistant.discardTitle" : "proxyAssistant.restore"), ButtonStyle::secondary,
         [&ctx, active, revision, discard] {
            if (!active() || revision != ctx.app.proxy_config_revision() || !ctx.app.proxy_config_has_backup() ||
                ctx.app.proxy_config_picking() || ctx.app.read_only() || ctx.app.snapshot().busy) return;
            if (discard) ctx.app.discard_proxy_config_backup();
            else ctx.app.restore_proxy_config();
            ctx.close();
        }, "", !ctx.app.read_only() && !snap.busy && !ctx.app.proxy_config_picking() && ctx.app.proxy_config_has_backup()}};
}

void deletion_detail(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, bool compact) {
    if (ctx.ui.compact && !ctx.ui.delete_draft_revision) {
        ctx.ui.delete_draft_revision = ctx.app.draft_revision();
        ctx.ui.delete_account_generation = snap.generation;
    }
    const bool valid = same_account(ctx) || ctx.ui.account_feedback == "account.deleteFailed";
    b.text(T(!valid ? "settings.account.changed" : compact ? "compact.delete.body" : "account.deleteDetail"),
           compact ? TextStyle::body : TextStyle::callout, !valid ? "warning" : compact ? "textPrimary" : "textSecondary");
    if (ctx.ui.account_feedback == "account.deleteFailed") {
        b.gap(tokens::kSpaceS); b.text(T("account.deleteFailed"), TextStyle::caption, "danger", Role::status);
    }
}
}

namespace {
/// 紧凑对话框与设置页的输入框高度均为 32 DIP。
void dialog_field(Builder& b, const ViewContext& ctx, const char* id, const std::wstring& label) {
    if (!ctx.ui.compact) return b.field(id, label, L"", false, false);
    Widget w;
    w.kind = Kind::field;
    w.role = Role::field;
    w.compact = true;
    w.focusable = true;
    w.radius = design::size::control_radius;
    w.id = id;
    w.name = label;
    const float h = std::max(design::size::control_height, std::round(b.canvas().line_height(TextStyle::body)) + 12);
    w.rect = D2D1::RectF(b.left(), b.y(), b.left() + b.width(), b.y() + h);
    b.add(std::move(w));
    b.gap(h);
}

void confirmation_body(Builder& b, ViewContext& ctx, const std::string& name,
                       const EngineSnapshot& snap, std::vector<ButtonSpec>& actions) {
    if (ctx.ui.compact && UiState::edits_network(name) && !ctx.ui.network_confirmation_epoch) {
        ctx.ui.network_confirmation_epoch = snap.epoch;
        ctx.ui.network_confirmation_targets = network_targets(ctx.app);
    }
    if (name == "settingsDirty") {
        const auto active = [&ctx,serial=ctx.ui.confirmation_serial] { return active_confirmation(ctx.ui,"settingsDirty",serial); };
        b.text(T("compact.dirty.body"),TextStyle::body,"textPrimary");
        actions = {{"settings.dirty.save", T("action.save"),ButtonStyle::primary,
            [&ctx,active] { if (active()) ctx.open("saveAccountEdits"); },""},
            {"settings.dirty.discard",T("compact.dirty.discard"),ButtonStyle::secondary,
            [&ctx,active] { if (active()) ctx.open("discardAccountEdits"); },""},
            {"settings.dirty.cancel",T("action.cancel"),ButtonStyle::secondary,
            [&ctx,active] { if (active()) ctx.close(); },""}};
    } else if (name == "websiteResult") {
        const auto& details = ctx.ui.website_details;
        const auto site = details ? details->resolve(ctx.app, snap) : std::nullopt;
        if (!site) {
            ctx.ui.clear_website_details();
            b.text(T("compact.history.expiredAction"), TextStyle::callout, "textSecondary", Role::status, "website.details.expired");
            return;
        }
        const auto& result = site->result;
        const std::string state = result.state;
        b.text(win::widen(site->target.url), TextStyle::caption, "textSecondary", Role::text, "website.details.target");
        b.gap(tokens::kSpaceM);
        b.text(T("website.state." + state + ".title"), TextStyle::headline, "textSecondary");
        b.gap(tokens::kSpaceM);
        b.text(F("website.state." + state + ".detail", {{"code", std::to_string(result.status)}}), TextStyle::callout, "textSecondary");
        if (result.status >= 100 && result.status <= 599) {
            b.gap(8);
            b.text(L"HTTP " + std::to_wstring(result.status), TextStyle::caption, "textSecondary");
        }
        b.gap(tokens::kSpaceM);
        b.text(T("website.result.strategy"), TextStyle::caption_strong, "textSecondary");
        const std::string strategy = details->follow_system_proxy ? "system" : "direct";
        b.gap(tokens::kSpaceXs);
        b.text(T("website.strategy." + strategy + ".title"), TextStyle::callout, "textSecondary");
        b.gap(tokens::kSpaceXs);
        b.text(T("website.strategy." + strategy + ".detail"), TextStyle::callout, "textSecondary");
        if (state != "accessible" && state != "cancelled" && state != "invalidInput" && state != "securityPolicy") {
            b.gap(tokens::kSpaceM);
            b.text(T("internet.routingWarning.title"), TextStyle::headline, "textSecondary");
            b.gap(tokens::kSpaceM);
            b.text(T("internet.routingWarning.body"), TextStyle::callout, "textSecondary");
        }
        b.gap(tokens::kSpaceM);
        b.text(T("website.result.scope"), TextStyle::callout, "textSecondary");
    } else if (name == "wifiName") {
        const bool valid = current_network_name(ctx, true);
        if (!valid) {
            b.text(T("guard.networkChanged"), TextStyle::caption, "warning");
            b.gap(8);
        }
        dialog_field(b, ctx, "memory.name", T("wifiRecovery.windows.manualSSID"));
        b.gap(8); b.text(T("wifiRecovery.windows.manualSSID.detail"), TextStyle::caption, "textSecondary");
        if (!ctx.ui.network_name_error.empty()) b.text(T(ctx.ui.network_name_error), TextStyle::caption, "danger", Role::status);
        actions = {{"memory.nameCancel", T("memory.nameCancel"), ButtonStyle::plain,
            [&ctx, serial = ctx.ui.confirmation_serial] { if (active_confirmation(ctx.ui, "wifiName", serial)) ctx.close(); }, ""},
            {"memory.nameSave", T("wifiRecovery.windows.manualSSID.save"), ButtonStyle::primary,
                [&ctx, id = ctx.ui.network_name_id, serial = ctx.ui.confirmation_serial] {
            if (!editing_network_name(ctx, id, serial, true)) return;
            const auto ssid = win::narrow(ctx.ui.network_name_draft);
            if (!NetworkLabels::valid_ssid(ssid)) ctx.ui.network_name_error = "wifiRecovery.windows.manualSSID.invalid";
            else if (ctx.app.set_wifi_name(ctx.ui.network_name_id, ssid)) { ctx.close(); return; }
            else ctx.ui.network_name_error = "wifiRecovery.saveFailed";
            ctx.refresh();
        }, "", valid && !ctx.app.read_only() && !ctx.app.wifi_unreadable()}};
    } else if (name == "memoryRename") {
        const bool valid = current_network_name(ctx, false);
        if (!valid) {
            b.text(T("guard.networkChanged"), TextStyle::caption, "warning");
            b.gap(8);
        }
        dialog_field(b, ctx, "memory.name", T("memory.renameTitle"));
        b.gap(8);
        b.text(T("memory.renameDetail"), TextStyle::caption, "textSecondary");
        if (!ctx.ui.network_name_error.empty()) b.text(T(ctx.ui.network_name_error), TextStyle::caption, "danger", Role::status);
        actions = {{"memory.nameCancel", T("memory.nameCancel"), ButtonStyle::plain,
            [&ctx, serial = ctx.ui.confirmation_serial] { if (active_confirmation(ctx.ui, "memoryRename", serial)) ctx.close(); }, ""},
            {"memory.nameSave", T("memory.nameSave"), ButtonStyle::primary,
                [&ctx, id = ctx.ui.network_name_id, serial = ctx.ui.confirmation_serial] {
            if (!editing_network_name(ctx, id, serial, false)) return;
            if (ctx.app.rename_network(id, win::narrow(ctx.ui.network_name_draft))) ctx.close();
            else { ctx.ui.network_name_error = "error.storage"; ctx.refresh(); }
        }, "", valid && !ctx.app.read_only() && !NetworkLabels::clean_name(win::narrow(ctx.ui.network_name_draft)).empty()}};
    } else if (name == "memoryForget") {
        const auto id = ctx.ui.network_name_id;
        const auto current = [&ctx, id, epoch = ctx.ui.network_forget_epoch] {
            if (!ctx.ui.compact) return true;
            if (ctx.ui.network_name_id != id || ctx.ui.network_forget_epoch != epoch || !same_network_list(ctx)) return false;
            if (epoch) return ctx.app.snapshot().epoch == *epoch && ctx.app.current_network_record_id() == id;
            const auto records = ctx.app.remembered_networks();
            return std::any_of(records.begin(), records.end(), [&](const auto& record) { return record.id == id; });
        };
        const bool valid = current();
        const auto which = [&] {                                           // 是哪一个网络：类型、入口、上次确认时间。同名时靠它分辨
            const auto records = ctx.app.remembered_networks();
            const auto target = std::find_if(records.begin(), records.end(), [&](const auto& record) { return record.id == id; });
            if (target == records.end()) return;
            const auto connected = ctx.app.current_network_record_id() == id;
            auto detail = (connected ? T("memory.currentConnection") + L"，" : L"") +
                T("memory.kind." + ctx.app.network_kind(id));
            if (!target->area.empty()) append_guard_detail(b, detail, T("memory.entry." + target->area));
            append_guard_detail(b, detail, F("memory.verified", {{"date", stamp_text(target->verified)}}));
            b.text(detail, TextStyle::caption, "textSecondary", Role::status, "memory.forgetTarget");
        };
        if (ctx.ui.compact) {
            b.text(T(valid ? "fluent.forget.body" : "guard.networkChanged"), TextStyle::body, valid ? "textPrimary" : "warning");
            if (valid) {
                b.gap(10);
                which();
            }
        } else {
            b.text(valid ? F("memory.forgetConfirmDetail", {{"name", ctx.app.network_display_name(id)}}) :
                T("guard.networkChanged"), TextStyle::callout, valid ? "textSecondary" : "warning");
        }
        actions = {{"memory.forgetCancel", T("action.cancel"), ButtonStyle::plain,
            [&ctx, serial = ctx.ui.confirmation_serial] { if (active_confirmation(ctx.ui, "memoryForget", serial)) ctx.close(); }, ""},
            {"memory.forgetConfirm", T("memory.forget"), ButtonStyle::secondary,
                [&ctx, id, current, serial = ctx.ui.confirmation_serial] {
                if (!active_confirmation(ctx.ui, "memoryForget", serial)) return;
                if (ctx.app.read_only() || !current()) { ctx.refresh(); return; }
                ctx.app.forget_network(id);
                ctx.close();
            }, "", !ctx.app.read_only() && valid}};
    } else if (name == "memoryForgetAll") {
        const bool valid = same_network_list(ctx);
        const bool network_changed = ctx.ui.compact && ctx.ui.network_confirmation_epoch != snap.epoch;
        b.text(T(valid ? ctx.ui.compact ? "fluent.forgetAll.body" : "memory.forgetAllConfirmDetail" :
                 network_changed ? "guard.networkChanged" : "settings.networks.changed"), ctx.ui.compact ? TextStyle::body : TextStyle::callout,
            !valid ? "warning" : ctx.ui.compact ? "textPrimary" : "textSecondary");
        actions = {{"memory.forgetAllCancel", T("action.cancel"), ButtonStyle::plain,
            [&ctx, serial = ctx.ui.confirmation_serial] { if (active_confirmation(ctx.ui, "memoryForgetAll", serial)) ctx.close(); }, ""},
            {"memory.forgetAllConfirm", T("memory.forgetAll"), ButtonStyle::secondary, [&ctx, serial = ctx.ui.confirmation_serial] {
                if (ctx.app.read_only() || !active_confirmation(ctx.ui, "memoryForgetAll", serial)) return;
                if (!same_network_list(ctx)) return ctx.refresh();
                ctx.app.forget_all_networks(); ctx.close();
            }, "", !ctx.app.read_only() && valid}};
    }
}

std::vector<ButtonSpec> deletion_actions(ViewContext& ctx) {
    return {
        {"account.deleteCancel", T("action.cancel"), ButtonStyle::plain, [&ctx, serial = ctx.ui.confirmation_serial] {
            if (active_confirmation(ctx.ui, "accountDelete", serial)) ctx.close();
        }, ""},
        {"account.deleteConfirm", T("account.delete"), ButtonStyle::secondary, [&ctx, serial = ctx.ui.confirmation_serial] {
            if (!active_confirmation(ctx.ui, "accountDelete", serial) || !ctx.app.can_delete_account()) return;
            if (!same_account(ctx)) return ctx.refresh();
            ctx.ui.reload_account_inputs = true;
            if (ctx.app.delete_account()) {
                ctx.ui.account_feedback = "account.deleted"; ctx.ui.reload_account_inputs = true; ctx.close();
            } else { ctx.ui.account_feedback = "account.deleteFailed"; ctx.refresh(); }
        }, "", ctx.app.can_delete_account() && same_account(ctx)}
    };
}
}

#ifdef SZU_VIEW_TESTING
#include "../tests/legacy_sheets.inc"
#endif

void build_overlay(Builder& b, ViewContext& ctx, const std::string& name, const EngineSnapshot& snap,
                   [[maybe_unused]] const status::Presentation& p) {
    if (name == "proxyAssistant" && ctx.ui.compact && ctx.ui.tool == "proxyAssistant")
        return direct_window(b, ctx, snap);
#ifdef SZU_VIEW_TESTING
    legacy_overlay(b, ctx, name, snap, p);
#endif
}

bool compact_dialog(const std::string& name) {
    for (const auto* known : {"accountDelete", "proxyRestore", "proxyDiscard", "memoryForget", "memoryForgetAll", "memoryRename",
                              "wifiName", "settingsDirty", "websiteResult"})
        if (name == known) return true;
    return false;
}

void build_compact_confirmation(Builder& b, ViewContext& ctx, const std::string& name,
                                const EngineSnapshot& snap, float available_height) {
    constexpr float pad = 24, body_pad = 22;
    auto& scene = b.scene();
    const bool account = name == "accountDelete", backup = name == "proxyRestore" || name == "proxyDiscard";
    const auto title = account ? T("compact.delete.title") : name == "proxyDiscard" ? T("compact.proxy.discard.title") :
        name == "proxyRestore" ? T("compact.proxy.restore.title") : name == "memoryForget" ?
            F("fluent.forget.title", {{"name", ctx.app.network_display_name(ctx.ui.network_name_id)}}) :
        name == "memoryForgetAll" ? T("fluent.forgetAll.title") : name == "memoryRename" ? T("fluent.rename.title") :
        name == "wifiName" ? T("wifiRecovery.windows.manualSSID") : name == "settingsDirty" ? T("compact.dirty.title") : T("website.result.details");
    const float inner = std::max(1.f, b.width() - 2 * pad);
    const auto start = scene.widgets.size();
    Widget frame;
    frame.kind = Kind::panel;
    frame.control = CompactControl::dialog;
    frame.id = "sheet.frame";
    b.add(std::move(frame));
    Builder body(scene, b.canvas(), b.layer(), b.left() + pad, inner, body_pad);
    body.text(title, TextStyle::title, "textPrimary", Role::heading, name == "settingsDirty" ? "settings.dirty.title" : "sheet.title");
    body.gap(10);
    std::vector<ButtonSpec> actions;                                       // 取消、执行；三个按钮时按给定顺序
    if (account) {
        deletion_detail(body, ctx, snap, true);
        actions = deletion_actions(ctx);
        actions.back().label = T("compact.delete.confirm");
    } else if (backup) {
        body.text(T(name == "proxyDiscard" ? "proxyAssistant.discardDetail" : "proxyAssistant.restoreDetail"),
                  TextStyle::body, "textPrimary", Role::text, "proxy.backup.detail");
        actions = backup_actions(ctx, name, snap);
    } else {
        confirmation_body(body, ctx, name, snap, actions);
        if (name == "websiteResult")
            actions = {{"sheet.close", T("fluent.ok"), ButtonStyle::primary, [&ctx, serial = ctx.ui.confirmation_serial] {
                if (active_confirmation(ctx.ui, "websiteResult", serial)) ctx.close();
            }, ""}};
        else if (name == "memoryForget") actions.back().label = T("fluent.forget.go");
        else if (name == "memoryForgetAll") actions.back().label = T("fluent.forgetAll.go");
        else if (name == "memoryRename") actions.back().label = T("action.save");
    }
    for (auto& item : actions) if (item.style == ButtonStyle::plain) item.style = ButtonStyle::secondary;
    const auto body_height = std::round(body.y() + body_pad);

    // 按钮区：等宽，执行在左、取消在右；一个按钮占右半边。Tab 仍先到取消，回车不会误触执行
    const auto footer_begin = scene.widgets.size();
    Builder footer(scene, b.canvas(), b.layer(), b.left() + pad, inner, pad);
    Widget background;
    background.kind = Kind::panel;
    background.control = CompactControl::dialog_foot;
    background.radius = design::size::panel_radius;
    footer.add(std::move(background));
    if (actions.size() == 2) {
        form_commands(footer, {actions.back(), actions.front()}, true);
        // 窄窗或大字改为纵向排列时也要先聚焦取消，保留两键各自的绘制位置。
        std::iter_swap(scene.widgets.end() - 1, scene.widgets.end() - 2);
    } else if (actions.size() == 1) {
        const float half = (inner - 8) / 2;
        Builder right(scene, b.canvas(), b.layer(), footer.left() + half + 8, half, footer.y());
        form_commands(right, actions, true);
        footer.set_y(right.y());
    } else {
        form_commands(footer, actions, true);
    }
    const auto footer_height = std::round(footer.y() + pad);
    scene.widgets[footer_begin].rect = D2D1::RectF(b.left() + 1, 0, b.left() + b.width() - 1, footer_height - 1);
    const float h = std::min(body_height + footer_height, std::max(1.f, available_height - 16));
    const float top = std::round(b.y() + (available_height - h) / 2);
    const bool fixed = h >= footer_height + 60;
    const float split = fixed ? h - footer_height : body_height;
    scene.widgets[start].rect = D2D1::RectF(b.left(), top, b.left() + b.width(), top + h);
    for (auto i = start + 1; i < scene.widgets.size(); ++i) {
        auto& widget = scene.widgets[i];
        const auto offset = top + (i >= footer_begin ? split : 0);
        widget.rect.top += offset;
        widget.rect.bottom += offset;
        widget.scrolls = i < footer_begin || !fixed;
    }
    auto& layer = scene.layers[static_cast<std::size_t>(b.layer())];
    layer.modal = true;
    layer.frame = scene.widgets[start].rect;
    layer.viewport = D2D1::RectF(b.left() + 1, top, b.left() + b.width() - 1, top + (fixed ? split : h));
    layer.content_height = body_height + (fixed ? 0 : footer_height);
}

}  // namespace szu::app

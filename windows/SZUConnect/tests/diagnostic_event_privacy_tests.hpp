#pragma once
#include <limits>

#include "../core/generated/shared_copy.hpp"
#include "szu/presentation.hpp"

template<class Harness> void run_diagnostic_event_privacy_tests(Harness& t) {
    using namespace szu;
    constexpr double now = 1800000000;
    records::ExportContext context{"1.2.0", "40", "windows", "recover", "automatic", "complete", now};
    {
        const auto failure = [](double time) {
            auto report = ConnectivityReport::simple(false, false);
            report.apple.state = EndpointState::timeout;
            return records::sample_from(report, time);
        };
        const auto verify_window = [&](const records::HealthLog& log, double excluded) {
            const auto before = json::serialize(log.to_json());
            const auto report = records::diagnostics_export(context, log, {});
            const auto summary = records::diagnostics_summary_text(context, log);
            const auto* stats = report.find("summary");
            const auto* samples = report.find("samples");
            t.check(stats && stats->number_at("samples") == 2 && stats->number_at("successPercent") == 50 &&
                stats->number_at("medianLatencyMilliseconds") == 42 && samples && samples->size() == 2 &&
                samples->items().back().string_at("date") == records::iso8601(now) &&
                json::serialize(*samples).find(records::iso8601(excluded)) == std::string::npos,
                "exported details and statistics use the compact timeline window, including a check at the cutoff instant now");
            t.check(summary.find(copy::format("records.health.samples", {{"count", "2"}})) != std::string::npos &&
                summary.find(copy::format("records.health.successRate", {{"percent", "50"}})) != std::string::npos &&
                summary.find(records::iso8601(now)) != std::string::npos &&
                summary.find(records::iso8601(excluded)) == std::string::npos,
                "the copied count, success rate and recent failures exclude the same out-of-window check");
            t.check(log.items().size() == 3 && json::serialize(log.to_json()) == before,
                "a diagnostic projection never edits retained observations");
        };
        auto success = records::sample_from(ConnectivityReport::simple(true, true), now - records::HealthLog::kWindowSeconds + 1);
        success.latency_ms = 42;
        records::HealthLog edge;
        edge.append(failure(now - records::HealthLog::kWindowSeconds));
        edge.append(success);
        edge.append(failure(now));
        verify_window(edge, now - records::HealthLog::kWindowSeconds);
        records::HealthLog rollback;
        rollback.append(failure(now + 1));
        rollback.append(success);
        rollback.append(failure(now));
        verify_window(rollback, now + 1);
        auto restored = context;
        restored.now = now + 1;
        const auto recovered = records::diagnostics_export(restored, rollback, {});
        t.check(recovered.find("samples") && recovered.find("samples")->size() == 2 &&
            recovered.find("samples")->items().front().string_at("date") == records::iso8601(now + 1) &&
            records::diagnostics_summary_text(restored, rollback).find(records::iso8601(now + 1)) != std::string::npos,
            "checks reappear when the clock catches up, while the oldest check reaches the open lower bound");
    }
    const std::string marker = R"(fixture-ssid 192.0.2.77 C:\fixture-user\cache https://fixture.invalid/?token=fixture-token)";
    const std::string diagnostic(copy::text("event.diagnosticsFailure"));
    records::FailureContext failure;
    failure.started_at = now - 4;
    failure.collected_at = now;
    failure.operation = "automatic";
    failure.monitoring_mode = "recover";
    failure.area = "dormitory";
    failure.status = "offline";
    failure.environment = {"wifi", "on", "detected", false};
    failure.campus_state = "unconfirmed";
    failure.campus_issue = CampusVerificationIssue::tls;

    records::EventLog source;
    source.append(now - 6, marker);
    source.append(now - 5, diagnostic + marker, true, failure);
    source.append(now - 4, copy::format("event.failed", {{"reason", marker}}), true);
    source.append(now - 3, std::string(copy::text("event.online")) + '\0' + marker);
    source.append(now - 2, "event.online");
    source.append(now - 1, "unknown", true, failure);
    source.append(now, diagnostic, true, failure);
    auto saved = source.to_json();
    for (auto& item : saved.find("events")->items()) {
        item.set("id", json::Value::string(marker));
        item.set("code", json::Value::string("event.online"));
        item.set("extra", json::Value::string(marker));
        if (auto* c = item.find("context")) {
            c->set("note", json::Value::string(marker));
            c->find("environment")->set("systemProxy", json::Value::string(marker));
        }
    }
    const auto loaded = records::EventLog::from_json(json::serialize(saved));
    t.check(loaded && loaded->items().size() == 7 && loaded->items().front().message == marker,
        "legacy messages remain readable locally, including unrecognized text");
    if (!loaded || loaded->items().size() != 7) return;
    const auto local = json::serialize(loaded->to_json());
    const auto report = records::diagnostics_export(context, {}, *loaded);
    const auto* list = report.find("events");
    t.check(list && list->is_array() && list->size() == 7, "diagnostic event count preserves valid legacy timestamps");
    if (!list || list->size() != 7) return;
    for (std::size_t i = 0; i < 6; ++i) {
        const auto& row = list->items()[i];
        const auto& original = loaded->items()[i];
        t.check(row.string_at("message") == "" && row.string_at("date") == records::iso8601(original.time) &&
            row.size() == (original.failure ? 3u : 2u) &&
            (original.failure ? row.string_at("kind") == "failure" : !row.find("kind")),
            "unknown events keep only time, failure classification and the required empty message");
    }
    const auto& known = list->items().back();
    const auto* safe = known.find("context");
    t.check(known.size() == 4 && known.string_at("message") == diagnostic && safe &&
        safe->string_at("status") == "offline" && safe->find("environment") &&
        safe->find("environment")->string_at("systemProxy") == "unknown" && safe->find("campusVerification") &&
        safe->find("campusVerification")->string_at("issue") == "tls",
        "recognized diagnostic events retain their bounded anonymous evidence");
    t.check(json::serialize(loaded->to_json()) == local && local.find("fixture-token") != std::string::npos,
        "export never replaces local history with sanitized output");
    const auto exported = json::serialize(report);
    const auto summary = records::diagnostics_summary_text(context, {});
    for (const auto* secret : {"fixture-ssid", "192.0.2.77", "fixture-user", "fixture.invalid", "fixture-token"}) {
        t.check(exported.find(secret) == std::string::npos && summary.find(secret) == std::string::npos,
            "shared diagnostic output excludes legacy local text and extra fields");
    }

    const std::vector<std::string> known_events{
        std::string(copy::text("event.succeededDormitory")),
        copy::format("event.modeChanged", {{"mode", std::string(copy::text("mode.observe.title"))}}),
        copy::format("event.manualCheckFailed", {{"reason", std::string(copy::text("diagnosis.timeout.title"))}}),
        copy::format("event.failed", {{"reason", std::string(copy::text("portalError.timeout"))}}),
        copy::format("event.holdCreated", {{"area", std::string(copy::text("hold.area.teaching"))},
            {"scope", std::string(copy::text("hold.scope.network"))}}),
        copy::format("event.holdReleased", {{"area", std::string(copy::text("hold.area.dormitory"))}})};
    records::EventLog supported;
    for (const auto& text : known_events) supported.append(now, text);
    t.check(!supported.append(std::numeric_limits<double>::quiet_NaN(), marker) &&
        !supported.append(std::numeric_limits<double>::infinity(), marker + "2") &&
        !supported.append(253402300800.0, marker + "3"), "invalid dates cannot enter the event log");
    for (const auto text : {"0000-01-01T00:00:00Z", "2026-02-29T00:00:00Z", "2100-02-29T23:59:59Z",
                           "2026-04-31T00:00:00Z", "2026-12-31T23:59:60Z"})
        t.check(!records::parse_iso8601(text), "invalid calendar days and overflows never roll into another date");
    for (const auto text : {"0001-01-01T00:00:00Z", "2000-02-29T00:00:00Z", "2024-02-29T23:59:59Z", "9999-12-31T23:59:59Z"}) {
        const auto stamp = records::parse_iso8601(text);
        t.check(stamp && records::iso8601(*stamp) == text, "valid old timestamps retain the original calendar date");
    }
    t.check(!records::EventLog::from_json(R"({"events":[{"date":"2026-02-31T00:00:00Z","message":"legacy"}]})") &&
        !records::HealthLog::from_json(R"({"samples":[{"date":"2026-04-31T00:00:00Z","online":true}]})"),
        "invalid dates use the existing corrupt-file handling path");
    const auto rebuilt = records::diagnostics_export(context, {}, supported);
    const auto* rows = rebuilt.find("events");
    t.check(rows && rows->size() == known_events.size(), "invalid timestamps never enter exported events");
    if (rows && rows->size() == known_events.size()) {
        for (std::size_t i = 0; i < known_events.size(); ++i)
            t.check(rows->items()[i].string_at("message") == known_events[i], "fixed localized event template is retained");
    }

    records::HealthLog same_time;
    auto sample = records::sample_from(ConnectivityReport::simple(true, true), now);
    sample.transient_id = 42;
    for (std::size_t i = 0; i < records::HealthLog::kLimit; ++i) same_time.append(sample);
    const auto before = same_time.items()[1].transient_id;
    const auto previous = same_time.items().back().transient_id;
    same_time.append(sample);
    t.check(before && same_time.items().front().transient_id == before && same_time.items().back().transient_id != previous &&
        same_time.items().back().transient_id != sample.transient_id, "equal-time sample identity survives FIFO eviction");
    const auto stored = json::serialize(same_time.to_json());
    const auto restored = records::HealthLog::from_json(stored);
    t.check(restored && json::serialize(restored->to_json()) == stored &&
        restored->items().front().transient_id != before && stored.find("transient") == std::string::npos,
        "sample identities are assigned in memory and never serialized");

    records::EventLog same_second;
    for (std::size_t i = 0; i < records::EventLog::kLimit; ++i) same_second.append(now, i % 2 ? "a" : "b");
    const auto second = same_second.items()[1].transient_id;
    t.check(!same_second.append(now, "a") && same_second.append(now, "b") &&
        same_second.items().front().transient_id == second && second != same_second.items().back().transient_id,
        "event IDs remain stable after deduplication and FIFO eviction");
    const auto events = json::serialize(same_second.to_json());
    const auto fresh = records::EventLog::from_json(events);
    t.check(fresh && json::serialize(fresh->to_json()) == events && fresh->items().front().transient_id != second &&
        events.find("transient") == std::string::npos, "session-only event identities neither survive reload nor change local JSON");
}

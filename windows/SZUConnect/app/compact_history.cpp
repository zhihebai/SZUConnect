#include "compact_history.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <cwchar>
#include <cwctype>
#include <functional>
#include <string_view>
#include <utility>

#include "compact_home.hpp"
#include "dialog_window.hpp"
#include "menu_flyout.hpp"
#include "record_feedback.hpp"
#include "shared_copy.hpp"
#include "szu_design.hpp"

namespace szu::app {

struct HistoryTimeline {
    struct Point {
        std::size_t source;
        motion::Id id;
        double time;
        bool interrupted, failed, online;
        std::optional<std::size_t> incident;
    };
    struct Incident {
        std::vector<std::size_t> points;
        std::optional<std::size_t> recovery;
    };
    std::vector<Point> points;
    std::vector<Incident> incidents;
    motion::Timeline line;
    std::size_t passed = 0, measured = 0;
    std::optional<double> median, next_sample;
};

namespace {

constexpr std::size_t kPage = 8;
constexpr std::size_t kBatch = 4 * kPage;
constexpr auto kIncident = HistoryFilter::incidents;
constexpr auto kSample = HistoryFilter::samples;
constexpr auto kEvent = HistoryFilter::events;
constexpr float kIcon = 32;
constexpr double kMaxLocalTime = 32535215999.0;

bool interrupted(const records::Sample& s) {
    return s.complete_result == "cancelled" || s.apple == "cancelled" || s.microsoft == "cancelled";
}

bool failed(const records::Sample& s) {
    if (interrupted(s)) return false;
    const auto endpoint_failed = [](std::string_view value) { return value != "success" && value != "notCompleted"; };
    return endpoint_failed(s.apple) || endpoint_failed(s.microsoft) || (s.mode == "complete" &&
        (s.apple == "success" || s.microsoft == "success") && s.site_passed >= 0 && s.site_passed < s.site_total);
}

std::wstring title(const records::Sample& s) {
    if (interrupted(s)) return T("status.cancelled.headline");
    if (s.online) return T(failed(s) ? "compact.history.partial" : "compact.history.connected");
    if (s.apple == "notCompleted" && s.microsoft == "notCompleted") return T("diagnosis.incomplete.title");
    if (s.diagnosis == "portal") return T("compact.history.portal");
    if (s.diagnosis.empty()) return T("records.sampleResult.failed");
    return T("diagnosis." + s.diagnosis + ".title");
}

std::wstring duration(double ms) {
    if (!std::isfinite(ms) || ms <= 0) return T("endpoint.successTitle");
    if (ms < 1) return L"<1 ms";
    return std::to_wstring(std::lround(std::min(ms, 120000.0))) + L" ms";
}

std::wstring endpoint(std::string_view state, std::optional<double> ms, bool quick, bool show_failure_time = false) {
    if (state == "notCompleted") return T(quick ? "dashboard.notWaited" : "env.internet.notChecked");
    if (state == "success") return ms ? duration(*ms) : T("endpoint.successTitle");
    auto result = T("endpoint." + std::string(state));
    if (show_failure_time && ms && std::isfinite(*ms) && *ms > 0) result += L" " + duration(*ms);
    return result;
}

std::wstring day(double time, double now) {
    const auto local = [](double t) {
        const auto stamp = static_cast<std::time_t>(t);
        std::tm result{};
        localtime_s(&result, &stamp);
        return result;
    };
    if (time < 0 || time > kMaxLocalTime) return win::widen(records::iso8601(time).substr(0, 10));
    const auto date = local(time);
    auto current = local(now);
    if (date.tm_year == current.tm_year && date.tm_yday == current.tm_yday) return T("compact.history.today");
    --current.tm_mday;
    current.tm_isdst = -1;
    if (std::mktime(&current) != -1 && date.tm_year == current.tm_year && date.tm_yday == current.tm_yday)
        return T("compact.history.yesterday");
    wchar_t buffer[16]{};
    std::wcsftime(buffer, 16, L"%Y-%m-%d", &date);
    return buffer;
}

std::wstring event_time(double time, bool seconds) {
    if (time < 0 || time > kMaxLocalTime) return win::widen(records::iso8601(time).substr(11, seconds ? 9 : 5));
    return win::widen(seconds ? clock_seconds(time) : clock_text(time));
}

std::string row_id(motion::Id id) {
    return "records.row." + std::to_string(id);
}

const HistoryTimeline& timeline(ViewContext& ctx, double now) {
    const auto& data = ctx.app.health().items();
    auto& previous = ctx.ui.history_timeline;
    const auto recent = [now](double stamp) { return now >= stamp && now - stamp < records::HealthLog::kWindowSeconds; };
    if (previous && (!previous->next_sample || *previous->next_sample > now) &&
        std::all_of(previous->points.begin(), previous->points.end(), [&](const auto& p) {
            return p.source < data.size() && data[p.source].transient_id == p.id && recent(p.time);
        }) && std::count_if(data.begin(), data.end(), [&](const auto& sample) { return recent(sample.time); }) ==
              static_cast<std::ptrdiff_t>(previous->points.size())) return *previous;

    auto next = std::make_shared<HistoryTimeline>();
    auto& points = next->points;
    points.reserve(data.size());
    std::vector<double> timings;
    timings.reserve(data.size());
    for (std::size_t i = 0; i < data.size(); ++i) {
        const auto& s = data[i];
        const double boundary = s.time > now ? s.time : s.time + records::HealthLog::kWindowSeconds;
        if (boundary > now && std::isfinite(boundary) && (!next->next_sample || boundary < *next->next_sample))
            next->next_sample = boundary;
        if (!recent(s.time)) continue;
        points.push_back({i, s.transient_id, s.time, interrupted(s), failed(s), s.online, {}});
        if (points.back().interrupted || (s.apple == "notCompleted" && s.microsoft == "notCompleted")) continue;
        ++next->measured;
        if (s.online) ++next->passed;
        if (s.latency_ms >= 0) timings.push_back(s.latency_ms);
    }
    if (!timings.empty()) {
        const auto middle = timings.begin() + static_cast<std::ptrdiff_t>(timings.size() / 2);
        std::nth_element(timings.begin(), middle, timings.end());
        next->median = timings.size() % 2 ? *middle : (*std::max_element(timings.begin(), middle) + *middle) / 2;
    }
    std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    auto& line = next->line;
    line.samples.reserve(points.size());
    double total = 0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (i) total += std::min(720.0, points[i].time - points[i-1].time);
        line.samples.push_back(total);
    }
    for (auto& x : line.samples) x /= std::max(total, 1.0);

    HistoryTimeline::Incident* active = nullptr;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto& p = points[i];
        if (p.interrupted) continue;
        if (p.failed) {
            if (!active || p.time - points[active->points.back()].time >= 600) {
                active = &next->incidents.emplace_back();
                line.gaps.push_back({p.id, line.samples[i], line.samples[i]});
            }
            points[i].incident = next->incidents.size() - 1;
            active->points.push_back(i);
            line.gaps.back().last = line.samples[i];
        } else if (active && p.online) {
            active->recovery = i;
            active = nullptr;
        }
    }
    if (previous) ctx.ui.set_history_hover();
    previous = std::move(next);
    return *previous;
}

struct Entry {
    motion::Id id;
    double time;
    std::wstring name, suffix;
    std::vector<std::pair<double, std::wstring>> detail;
    std::wstring second_result;
    std::optional<std::size_t> inline_detail;
};

std::wstring endpoints(const records::Sample& s) {
    return L"Apple " + endpoint(s.apple, s.apple_ms, s.mode == "quick", true) +
        L"，Microsoft " + endpoint(s.microsoft, s.microsoft_ms, s.mode == "quick", true);
}

std::wstring context_text(const auto& c, bool show_access = true) {
    std::wstring result;
    const auto append = [&](const std::string& key) {
        if (!result.empty()) result += L"，";
        result += T(key);
    };
    if (c.operation == "automatic" || c.operation == "manual")
        append(c.operation == "automatic" ? "compact.history.auto" : "compact.history.manual");
    if (c.monitoring_mode == "manual" || c.monitoring_mode == "observe" || c.monitoring_mode == "recover")
        append("mode." + c.monitoring_mode + ".title");
    if (c.area == "automatic" || c.area == "dormitory" || c.area == "teaching") append("area." + c.area + ".title");
    if (show_access && !c.environment.refreshing && !c.environment.connection.empty() && c.environment.connection != "unknown")
        append("env.access." + c.environment.connection);
    return result;
}

std::wstring sites(const records::Sample& s) {
    return F("compact.history.sites", {{"passed", std::to_string(s.site_passed)}, {"total", std::to_string(s.site_total)}});
}

// Stored events describe separate steps. Keep their original text on disk.
std::wstring event_label(const records::Event& event) {
    if (event.message == copy::text("event.online")) return T("compact.history.baseReachable");
    if (event.message == copy::text("event.succeededTeaching"))
        return T("area.teaching.title") + T("compact.history.loginSuccess");
    if (event.message == copy::text("event.succeededDormitory"))
        return T("area.dormitory.title") + T("compact.history.loginSuccess");
    return win::widen(event.message);
}

bool covers_failure(const records::Sample& issue, const records::Sample& next) {
    const auto covered = [](const auto& before, const auto& after) {
        return before == "success" || before == "notCompleted" || after == "success";
    };
    if (!covered(issue.apple,next.apple) || !covered(issue.microsoft,next.microsoft)) return false;
    if (issue.site_passed >= 0 && issue.site_passed < issue.site_total &&
        (next.complete_result != "allPassed" || next.site_total != issue.site_total || next.site_passed != next.site_total))
        return false;
    if (!issue.context || !next.context) return true;
    const auto& a = *issue.context;
    const auto& b = *next.context;
    return a.area == b.area && a.environment.connection == b.environment.connection;
}

Entry incident(const AppController& app, const HistoryTimeline& past, std::size_t index, bool details) {
    const auto& gap = past.incidents[index];
    const auto& start = past.points[gap.points.front()];
    const auto sample = [&](std::size_t p) -> const records::Sample& { return app.health().items()[past.points[p].source]; };
    const auto& first = sample(gap.points.front());
    Entry row{start.id, start.time, title(first), {}, {}};
    const auto offline = std::find_if(gap.points.begin(), gap.points.end(), [&](auto p) { return !sample(p).online; });
    if (std::any_of(gap.points.begin(), gap.points.end(), [&](auto p) { return sample(p).diagnosis == "portal"; }))
        row.name = T("compact.history.portal");
    else if (offline != gap.points.end()) row.name = title(sample(*offline));
    else if (first.apple == "timeout") row.name = L"Apple " + T("endpoint.timeout");
    else if (first.microsoft == "timeout") row.name = L"Microsoft " + T("endpoint.timeout");
    else if (first.site_total > 0 && first.site_passed < first.site_total) row.name = T("compact.history.websiteFailure");
    if (gap.recovery) {
        const auto recovery = past.points[*gap.recovery].time;
        if (std::floor(start.time / 60) != std::floor(recovery / 60) &&
            std::all_of(gap.points.begin(),gap.points.end(),[&](auto p){ return covers_failure(sample(p),sample(*gap.recovery)); }))
            row.suffix = F("compact.history.until", {{"time",clock_text(recovery)}});
    }
    if (!details) return row;
    std::wstring previous;
    std::size_t count = 0;
    for (auto p : gap.points) {
        const auto& s = sample(p);
        auto message = endpoints(s);
        if (s.site_total > 0) message += L"，" + sites(s);
        if (message == previous && count) {
            auto& [stamp,text] = row.detail.back();
            text = previous + L"，";
            if (std::floor(stamp / 60) != std::floor(s.time / 60))
                text += F("compact.history.until",{{"time",clock_text(s.time)}}) + L" ";
            text += F("compact.history.attempts", {{"count",std::to_string(++count)}});
        } else {
            row.detail.emplace_back(s.time, message);
            previous = std::move(message);
            count = 1;
        }
    }
    const auto end = past.points[gap.recovery.value_or(gap.points.back())].time;
    for (const auto& event : app.events().items())
        if (event.time >= row.time && event.time <= end + 1) row.detail.emplace_back(event.time, event_label(event));
    if (gap.recovery) {
        const auto& result = sample(*gap.recovery);
        const bool complete = result.mode == "complete" && result.complete_result == "allPassed" &&
            std::all_of(gap.points.begin(), gap.points.end(), [&](auto p) { return covers_failure(sample(p), result); });
        row.detail.emplace_back(end, T(complete ? "compact.history.recovered" : "records.sampleResult.quick"));
    }
    std::stable_sort(row.detail.begin(), row.detail.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (!gap.recovery && index + 1 < past.incidents.size()) {
        row.detail.emplace_back(0, T("compact.history.split"));
    } else if (!gap.recovery) {
        row.detail.emplace_back(0, T("compact.history.noRecovery"));
        row.detail.emplace_back(0, T("compact.history.retry"));
    }
    const auto access = first.context && !first.context->environment.refreshing ?
        first.context->environment.connection : std::string{};
    if (first.context) row.detail.emplace_back(0, context_text(*first.context,false));
    row.detail.emplace_back(0, access.empty() || access == "unknown" ? T("compact.history.noAccessMode") :
        F("compact.history.privateAccess",{{"connection",U("env.access." + access)}}));
    return row;
}

Entry sample_entry(const records::Sample& s, motion::Id id, bool details) {
    const bool quick = s.mode == "quick";
    Entry row{id, s.time, title(s), endpoint(s.apple, s.apple_ms, quick), {},
              endpoint(s.microsoft, s.microsoft_ms, quick)};
    if (details) {
        row.detail.emplace_back(0, T(quick ? "probe.quick.title" : "probe.complete.title"));
        if (s.context) row.detail.emplace_back(0, context_text(*s.context));
        if (s.apple == "success" && s.microsoft == "success") row.inline_detail = row.detail.size();
        row.detail.emplace_back(0, endpoints(s));
        if (s.site_total > 0) row.detail.emplace_back(0, sites(s));
        if (s.latency_ms >= 0 && !s.apple_ms && !s.microsoft_ms)
            row.detail.emplace_back(0, F("records.health.latency", {{"ms",std::to_string(std::lround(s.latency_ms))}}));
    }
    return row;
}

Entry event_entry(const records::Event& e, motion::Id id, bool details) {
    Entry row{id, e.time, event_label(e), {}, {}};
    if (e.context && e.context->operation == "manual") row.suffix = T("compact.history.byHand");
    if (details) {
        row.detail.emplace_back(e.time, row.name);
        if (e.context) {
            row.detail.emplace_back(0, context_text(*e.context));
            const auto& key = e.context->campus_state;
            row.detail.emplace_back(0, T("env.campusVerification." +
                ((key == "checking" || key == "confirmed" || key == "unconfirmed") ? key : std::string("notChecked"))));
            const auto& state = e.context->status;
            const auto* advice = state == "uncertain" ? "compact.state.sent" :
                state == "security" ? "diagnosis.security.detail" :
                state == "rejected" || state == "invalidCredentials" ? "status.rejected.detail" :
                state == "cancelled" ? "status.cancelled.detail" :
                state == "unavailable" ? "status.unavailable.detail" :
                state == "noNetwork" ? "status.noNetwork.detail" :
                key == "unconfirmed" ? "compact.history.verification" : nullptr;
            if (advice) row.detail.emplace_back(0, T(advice));
        }
    }
    return row;
}

std::wstring folded(std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return text;
}

bool matches(const Entry& row, const std::wstring& date, const std::wstring& query) {
    if (query.empty()) return true;
    const auto stamp = row.time < 0 || row.time > kMaxLocalTime ? records::iso8601(row.time) : stamp_text(row.time);
    auto text = date + L" " + win::widen(stamp) + L" " + row.name + L" " + row.suffix + L" " + row.second_result;
    for (const auto& [time, value] : row.detail) {
        if (time) text += L" " + event_time(time, true);
        text += L" " + value;
    }
    return folded(std::move(text)).find(query) != std::wstring::npos;
}

float width(Builder& b, std::wstring_view text, TextStyle style = TextStyle::caption) {
    return std::ceil(b.measure_text(text, style, 10000).width) + 1;
}

float line_height(Builder& b) {
    return std::max(kIcon, std::ceil(b.canvas().line_height(TextStyle::body)) + 6);
}

void one_line(Builder& b, std::wstring text, float x, float w, float cy, const char* color,
              TextStyle style = TextStyle::caption, std::wstring spoken = {}) {
    if (w <= 0 || text.empty()) return;
    const auto h = b.canvas().line_height(style);
    Widget item;
    item.kind = Kind::text;
    item.compact = true;
    item.style = style;
    item.text = std::move(text);
    item.color = color;
    if (!spoken.empty()) {
        item.role = Role::text;
        item.name = std::move(spoken);
    }
    item.rect = D2D1::RectF(x, cy - h/2, x+w, cy + h/2);
    b.add(std::move(item));
}

void action(Builder& b, float x, float w, float h, ButtonSpec spec, std::wstring name = {},
            TextStyle style = TextStyle::body) {
    Widget item;
    item.kind = Kind::button;
    item.control = CompactControl::button;
    item.style = style;
    item.button = spec.style;
    item.color = spec.style == ButtonStyle::plain ? "textSecondary" : "textPrimary";
    item.name = name.empty() ? spec.label : std::move(name);
    item.id = std::move(spec.id);
    item.text = std::move(spec.label);
    item.icon = std::move(spec.icon);
    item.role = Role::button;
    item.focusable = true;
    item.action = std::move(spec.action);
    item.enabled = spec.enabled;
    item.rect = D2D1::RectF(x,b.y(),x+w,b.y()+h);
    b.add(std::move(item));
}

struct Option {
    std::wstring text;
    bool checked = false;
    bool enabled = true;
};

struct OptionsMenu {
    HMENU popup = CreatePopupMenu();
    explicit OptionsMenu(const std::vector<Option>& items) {
        if (!popup) return;
        UINT command = 0;
        for (const auto& item : items) {
            ++command;
            if (item.text.empty()) AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
            else AppendMenuW(popup, MF_STRING | (item.checked ? MF_CHECKED : 0) | (item.enabled ? 0 : MF_GRAYED), command, item.text.c_str());
        }
    }
    OptionsMenu(const OptionsMenu&) = delete;
    OptionsMenu& operator=(const OptionsMenu&) = delete;
    ~OptionsMenu() { if (popup) DestroyMenu(popup); }
};

UINT menu(HWND hwnd, const std::vector<Option>& items) {
    if (!hwnd || !IsWindow(hwnd)) return 0;
    OptionsMenu list(items);
    if (!list.popup) return 0;
    POINT point{};
    RECT frame{};
    GetWindowRect(hwnd, &frame);
    if (!GetCursorPos(&point) || !PtInRect(&frame, point))
        point = {(frame.left + frame.right)/2, (frame.top + frame.bottom)/2};
    const UINT selected = popup_menu(hwnd, list.popup, TPM_RETURNCMD | TPM_NONOTIFY, point);
    return IsWindow(hwnd) && selected && selected <= items.size() && items[selected - 1].enabled ? selected : 0;
}

const char* filter_title(HistoryFilter filter) {
    return filter == kSample ? "compact.history.allChecks" : filter == kEvent ? "compact.history.actions" : "compact.history.incidents";
}

std::vector<Option> filter_options(HistoryFilter old, bool failures) {
    std::vector<Option> items{{T(filter_title(kIncident)), old == kIncident}, {T(filter_title(kSample)), old == kSample},
        {T(filter_title(kEvent)), old == kEvent}};
    if (old != kIncident) {
        items.push_back({});
        items.push_back({T("records.failuresOnly"),failures});
    }
    return items;
}

void choose_filter(ViewContext& ctx) {
    const auto old = ctx.ui.history_filter;
    const auto changed = menu(ctx.hwnd, filter_options(old, ctx.ui.failures_only));
    if (!changed || !ctx.ui.was_showing_history) return;
    if (changed == 5) ctx.ui.failures_only = !ctx.ui.failures_only;
    else {
        const auto filter = changed == 2 ? kSample : changed == 3 ? kEvent : kIncident;
        if (filter == old) return;
        ctx.ui.history_filter = filter;
    }
    ctx.ui.history_selection.reset();
    ctx.ui.history_limit = kPage;
    ctx.ui.history_offset = 0;
    ctx.ui.history_scroll = 0;
    ctx.ui.home_focus = "records.filter";
    ctx.refresh();
}

std::vector<Option> diagnostics_options() {
    return {{T("action.copyDiagnostics")}, {T("action.exportDiagnostics")}, {}, {T("info.recordDiagnostics.title")},
        {T("info.records.title")}};
}

void diagnostics(ViewContext& ctx, std::uint64_t revision, bool exporting) {
    auto& app = ctx.app;
    const auto current = [&] {
        return ctx.ui.was_showing_history && !ctx.ui.history_searching && !app.diagnostics_export_picking() &&
            app.diagnostics_export_revision() == revision && app.diagnostics_export_running() == exporting;
    };
    if (!current()) return;
    if (exporting) {
        export_record_report(ctx);
        ctx.refresh();
        return;
    }
    const auto selected = menu(ctx.hwnd, diagnostics_options());
    if (!selected || !current()) return;
    if (selected == 1) copy_record_summary(ctx);
    if (selected == 2) export_record_report(ctx);
    if (selected == 4) ctx.open("info:recordDiagnostics");
    if (selected == 5) ctx.open("info:records");
    ctx.refresh();
}

void history_bar(Builder& b, ViewContext& ctx) {
    // Keep the same inset at the window edge and the column divider.
    const auto end = b.left() + b.width() + design::size::pad - 10;
    const float h = line_height(b);
    if (ctx.ui.history_searching) {
        const auto height = std::max(kIcon,std::ceil(b.canvas().line_height(TextStyle::body))+12);
        Widget field;
        field.id = "records.search";
        field.rect = D2D1::RectF(b.left(),b.y(),end-kIcon-6,b.y()+height);
        field.name = T("compact.history.searchHint");
        field.detail = field.name;
        field.kind = Kind::field;
        field.role = Role::field;
        field.compact = field.focusable = true;
        b.add(std::move(field));
        action(b,end-kIcon,kIcon,height,{"records.closeSearch",{},ButtonStyle::plain,[&ctx] {
            close_history_layer(ctx.ui);
            ctx.ui.home_focus = "records.openSearch";
            ctx.refresh();
        },"x"},T("compact.history.closeSearch"));
        b.gap(height);
        return;
    }
    const auto title = T(filter_title(ctx.ui.history_filter));
    const auto restriction = ctx.ui.failures_only && ctx.ui.history_filter != kIncident ? T("records.failuresOnly") : std::wstring{};
    const auto filter = restriction.empty() ? title : title + L"，" + restriction;
    constexpr auto style = TextStyle::caption_strong;
    const auto available = b.width()-kIcon*2;
    const auto full = width(b,filter,style)+21;
    // A wrapped filter still has one hit target and one accessible name.
    const bool wrap = !restriction.empty() && full > available;
    const auto fw = std::min(available,wrap ? std::max(width(b,title,style),width(b,restriction,style))+21 : full);
    const auto extra = wrap ? std::ceil(b.canvas().line_height(style)) : 0.f;
    action(b,b.left(),fw,h+extra,{"records.filter",{},ButtonStyle::plain,[&ctx]{ choose_filter(ctx); },{}},
        T("compact.history.filter") + L" " + filter);
    one_line(b,wrap ? title : filter,b.left(),fw-16,b.y()+h/2,"textPrimary",style);
    if (wrap) one_line(b,restriction,b.left(),fw-16,b.y()+h/2+extra,"textPrimary",style);
    Widget glyph;
    glyph.kind = Kind::icon;
    glyph.icon = "chevron-down";
    glyph.color = "textSecondary";
    glyph.rect = D2D1::RectF(b.left()+fw-14,b.y()+h/2-5,b.left()+fw-4,b.y()+h/2+5);
    b.add(std::move(glyph));
    action(b,end-kIcon*2-2,kIcon,h,{"records.openSearch",{},ButtonStyle::plain,[&ctx]{
        ctx.ui.history_searching = true;
        ctx.ui.home_focus = "records.search";
        ctx.refresh();
    },"search"}, T("records.search"));
    const bool exporting = ctx.app.diagnostics_export_running();
    const auto revision = ctx.app.diagnostics_export_revision();
    action(b,end-kIcon,kIcon,h,{"records.export",{},ButtonStyle::plain,
        [&ctx,revision,exporting]{diagnostics(ctx,revision,exporting);},exporting?"x":"share",!ctx.app.diagnostics_export_picking()},
        T(exporting ? "records.cancelExport" : "records.diagnostics.title"));
    b.gap(h+extra);
}

float history_row_height(const FontMetricsInfo& font, bool check) {
    return std::max(check ? design::size::dense_row : design::size::history_row,
        std::ceil(std::max(font.line_height, font.size * 1.5f)) + 8);
}

void draw_entry(Builder& b, ViewContext& ctx, const Entry& row, float column) {
    const bool selected = ctx.ui.history_selection == row.id;
    const bool check = ctx.ui.history_filter == kSample;
    const auto label = event_time(row.time, check);
    const auto style = check ? TextStyle::caption : TextStyle::body;
    const auto font = b.canvas().font_metrics(style);
    const auto scale = font.size / (check ? design::type::caption : design::type::body);
    const float first_line = history_row_height(font, check);
    const float clock_width = std::max((check ? 54.f : 40.f) * scale,width(b,label));
    const float clock_gap = check ? 8.f : 10.f;
    const float title_x = b.left() + clock_width + clock_gap;
    const auto available = b.width() - clock_width - clock_gap;
    const auto first_width = row.suffix.empty() ? 0.0f : width(b, row.suffix);
    const auto second_width = check ? width(b, row.second_result) : 0.0f;
    const auto right = b.left() + b.width();
    const auto occupied = check ? column * 2 + 8 : first_width;
    const bool show_results = first_width > 0 && available >= occupied + width(b, row.name, style) + 8 &&
        (!check || (first_width <= column && second_width <= column));
    const bool second_line = !check && !show_results && !row.suffix.empty();
    const auto h = first_line + (second_line ? std::ceil(b.canvas().line_height(TextStyle::caption)) : 0.f);
    Widget button;
    button.kind = Kind::button;
    button.control = CompactControl::list_row;
    button.checked = selected;
    button.button = ButtonStyle::plain;
    button.id = row_id(row.id);
    button.name = label + L" " + row.name;
    if (check) button.name += L" Apple " + row.suffix + L" Microsoft " + row.second_result;
    else if (!row.suffix.empty()) button.name += L" " + row.suffix;
    button.name += L" " + T(selected ? "disclosure.expanded" : "disclosure.collapsed");
    button.role = Role::button;
    button.focusable = true;
    button.action = [&ctx,id=row.id] {
        if (ctx.ui.history_selection == id) ctx.ui.history_selection.reset();
        else ctx.ui.history_selection = id;
        ctx.refresh();
    };
    button.rect = D2D1::RectF(b.left()-14,b.y(),b.left()+b.width()+14,b.y()+h);
    const auto first = b.scene().widgets.size();
    b.add(std::move(button));
    const auto muted = "textSecondary";
    one_line(b,label,b.left(),clock_width,b.y()+first_line/2,muted);
    one_line(b, row.name, title_x, available - (show_results ? occupied + 8 : 0),
        b.y() + first_line / 2, "textPrimary",style);
    if (second_line) one_line(b,row.suffix,title_x,available,b.y()+(h+first_line)/2,muted);
    if (show_results) {
        const auto first_right = right - (check ? column + 8 : 0);
        one_line(b, row.suffix, first_right - first_width, first_width, b.y() + h / 2, muted);
        if (check) one_line(b, row.second_result, right - second_width, second_width, b.y() + h / 2, muted);
    }
    b.gap(h);
    const auto tie = [&] { for (auto i = first; i < b.scene().widgets.size(); ++i) b.scene().widgets[i].anchor = row_id(row.id); };
    if (!selected) return tie();
    const auto log_width = std::max(50.f * scale,width(b,L"00:00:00"));
    for (std::size_t index = 0; index < row.detail.size(); ++index) {
        if (show_results && row.inline_detail == index) continue;
        const auto& [time,message] = row.detail[index];
        if (message.empty()) continue;
        const bool annotation = !time && ctx.ui.history_filter == kIncident && index + 1 == row.detail.size();
        b.gap(index == 0 ? 5.f : 2.f);
        b.row({[time](Builder& stamp) {
            if (time) stamp.text(event_time(time, true),TextStyle::caption,"textSecondary");
        },[&message,annotation](Builder& value) {
            std::wstring_view line = message;
            const auto split = line.find(L"，Microsoft");
            if (split != line.npos && width(value, line) > value.width()) {
                value.text(line.substr(0, split), TextStyle::caption, "textPrimary");
                line.remove_prefix(split + 1);
                constexpr std::wstring_view separator = L"，";
                for (auto next = line.find(separator); next != line.npos && width(value, line) > value.width();
                     next = line.find(separator)) {
                    value.text(line.substr(0, next), TextStyle::caption, "textPrimary");
                    line.remove_prefix(next + separator.size());
                }
            }
            value.text(line, TextStyle::caption, annotation ? "textSecondary" : "textPrimary");
        }},
        {log_width,0},8,115);
    }
    b.gap(8);
    tie();  // 主行与明细共享展开进度。
}

void sample_summary(Builder& b, const HistoryTimeline& past) {
    b.gap(6);
    b.text(F("compact.history.summary",{{"passed",std::to_string(past.passed)},{"total",std::to_string(past.measured)}}),
        TextStyle::caption,"textSecondary",Role::text,"records.health.passed");
    if (!past.median) return;
    b.text(F("compact.history.median",{{"ms",std::to_string(std::lround(*past.median))}}),
        TextStyle::caption,"textSecondary",Role::text,"records.health.median");
}

void history_rows(Builder& b, ViewContext& ctx, const HistoryTimeline& past, double now) {
    const auto filter = ctx.ui.history_filter;
    const auto& events = ctx.app.events().items();
    const auto& data = ctx.app.health().items();
    auto query = folded(ctx.ui.search);
    if (const auto start = query.find_first_not_of(L" \t\n\r"); start == std::wstring::npos) query.clear();
    else query = query.substr(start,query.find_last_not_of(L" \t\n\r")-start+1);
    const auto count = filter == kIncident ? past.incidents.size() : filter == kEvent ? events.size() : past.points.size();
    struct Match { std::size_t index; motion::Id id; };
    const auto describe = [&](Match match, bool detail) {
        if (filter == kSample) return sample_entry(data[past.points[match.index].source],match.id,detail);
        if (filter == kEvent) return event_entry(events[match.index],match.id,detail);
        return incident(ctx.app,past,match.index,detail);
    };
    std::vector<Match> results;
    results.reserve(count);
    for (auto index = count; index-- > 0;) {
        if (ctx.ui.failures_only && ((filter == kSample && !past.points[index].failed) ||
            (filter == kEvent && !events[index].failure))) continue;
        const Match match{index,filter == kEvent ? events[index].transient_id :
            filter == kSample ? past.points[index].id : past.line.gaps[index].id};
        if (!query.empty()) {
            const auto row = describe(match,true);
            if (!matches(row,day(row.time,now),query)) continue;
        }
        results.push_back(match);
    }
    auto& ui = ctx.ui;
    const auto update_page = [&](std::size_t start, std::size_t end, bool expandable) {
        HistoryPageState page;
        page.filter = filter;
        page.failures_only = ui.failures_only;
        page.searching = ui.history_searching;
        page.exporting = ctx.app.diagnostics_export_running();
        page.newer = start != 0;
        page.older = end < results.size();
        page.expandable = page.older && expandable;
        page.selection = ui.history_selection;
        page.rows.reserve(end - start + 2);
        if (page.newer) page.rows.push_back(results[start > kBatch ? start - kBatch : 0].id);
        for (std::size_t index = start; index < end; ++index) page.rows.push_back(results[index].id);
        if (page.older) page.rows.push_back(results[end].id);
        if (ui.history_page != page) {
            ui.history_page = std::move(page);
            ++ui.history_revision;
        }
    };
    if (results.empty()) {
        ui.history_selection.reset();
        ui.history_offset = 0;
        update_page(0, 0, false);
        b.gap(20);
        const auto empty = !query.empty() || (ctx.ui.failures_only && filter != kIncident) ? "records.noMatch.title" :
            filter == kIncident && !past.points.empty() ? "compact.history.noIncidents" : "records.empty.title";
        b.text(T(empty),TextStyle::caption,"textSecondary",Role::text,"records.empty");
        b.scene().widgets.back().center = true;
        b.gap(14);
        return;
    }
    auto limit = std::clamp(ui.history_limit,kPage,kBatch);
    auto& start = ui.history_offset;
    if (start >= results.size()) start = ((results.size()-1)/kBatch)*kBatch;
    if (ui.history_selection) {
        const auto selected = std::find_if(results.begin(),results.end(),[&ui](Match m){return m.id == ui.history_selection;});
        if (selected != results.end()) {
            const auto position = static_cast<std::size_t>(selected-results.begin());
            if (position < start || position >= start+limit) {
                start = position / kBatch * kBatch;
                limit = std::max(limit, ((position-start)/kPage+1)*kPage);
                ui.history_limit = limit;
            }
        } else ui.history_selection.reset();
    }
    const auto end = std::min(start+limit,results.size());
    update_page(start, end, limit < kBatch);
    const auto page = [&](bool newer) {
        const bool expand = !newer && limit < kBatch;
        const auto next = newer ? (start > kBatch ? start-kBatch : 0) : end;
        const auto focus = row_id(results[next].id);
        const auto key = newer ? "compact.history.newer" : expand ? "compact.history.more" : "compact.history.older";
        const auto h = line_height(b);
        b.gap(4);
        action(b,b.left(),b.width(),h,{newer ? "records.newer" : "records.more",T(key),ButtonStyle::link,
            [&ctx,next,expand,focus] {
                if (expand) ctx.ui.history_limit += kPage;
                else {
                    ctx.ui.history_selection.reset();
                    ctx.ui.history_offset = next;
                    ctx.ui.history_limit = kBatch;
                }
                ctx.ui.home_focus = focus;
                ctx.refresh();
            },newer ? "arrow-left" : expand ? "chevron-down" : "chevron-right"});
        b.gap(h);
    };
    if (start > 0) page(true);
    const auto column = filter == kSample ? std::max(52.f,width(b,L"8888 ms")) : 0.f;
    std::wstring previous_day;
    for (auto i = start; i < end; ++i) {
        const auto row = describe(results[i],ui.history_selection == results[i].id);
        const auto date = day(row.time,now);
        if (date != previous_day) {
            b.gap(7);
            b.text(date, TextStyle::caption_strong, "textSecondary", Role::heading);
            b.scene().widgets.back().anchor = "day." + win::narrow(date);
            b.gap(2);
            previous_day = date;
        }
        draw_entry(b, ctx, row, column);
    }
    if (end < results.size()) page(false);
    if (filter == kSample && !past.points.empty() && query.empty() && !ctx.ui.failures_only)
        sample_summary(b,past);
}

struct Result {
    std::wstring text;
    const char* color = "textPrimary";
};

bool valid_clock(std::optional<double> stamp, double now) {
    return stamp && std::isfinite(*stamp) && *stamp >= 0 && *stamp <= now;
}

struct ProbeColumn {
    const ConnectivityReport* report = nullptr;
    double stamp = 0;
    bool fresh = false;
    const char* placeholder = "env.internet.notChecked";

    Result result(EndpointResult ConnectivityReport::*field) const {
        if (!report) return {T(placeholder),"textSecondary"};
        if (!fresh) return {T("compact.history.expired"),"textSecondary"};
        const auto& value = report->*field;
        const bool muted = value.state == EndpointState::notCompleted || value.state == EndpointState::cancelled;
        return {endpoint(to_string(value.state), value.succeeded() ? std::optional(value.elapsed*1000.0) : std::nullopt,
            report->mode == ProbeMode::quick), muted ? "textSecondary" : value.succeeded() ? "textPrimary" : "warning"};
    }
};

void website_results(Builder& b, ViewContext& ctx, const EngineSnapshot& snap,
                     const std::optional<InternetCheckReport>& internet, bool fresh) {
    if (!std::any_of(ctx.app.website_targets().begin(), ctx.app.website_targets().end(),
        [](const auto& target){ return target.enabled; })) return;
    if (internet && internet->base.mode == ProbeMode::quick && !snap.busy) return;
    const auto chips = check_chips(b,ctx,snap,internet);
    if (chips.size() <= 2) return;

    // Windows website probes can bypass the system proxy but are not bound to the campus adapter.
    const bool last = internet && !internet->websites_deferred && !internet->websites.empty() && chips[2].action;
    const bool system = last ? internet->follow_system_proxy : ctx.app.website_follow_system_proxy();
    b.gap(9);
    b.text(F("compact.history.websiteMode",{{"mode",U(system ? "website.strategy.system.title" : "website.strategy.direct.title")}}),
        TextStyle::caption_strong,"textSecondary",Role::heading,"network.websites");
    const auto h = line_height(b);
    bool pending = false;
    for (std::size_t i = 2; i < chips.size(); ++i) {
        const auto& chip = chips[i];
        const auto* check = last && i-2 < internet->websites.size() ? &internet->websites[i-2] : nullptr;
        const auto value = check ? (!fresh ? T("compact.history.expired") : check->result.passed() ?
            duration(check->result.elapsed*1000.0) : T("website.state." + check->result.state + ".title")) :
            T(chip.tone == "busy" ? "dashboard.checking" : "env.internet.notChecked");
        const auto value_width = width(b,value);
        const auto enabled = check && fresh && chip.action;
        const bool muted = !enabled || check->result.state == "notRun" || check->result.state == "cancelled";
        const bool stack = value_width + width(b,L"example.org") + 10 > b.width();
        auto spoken = chip.label + L" " + value;
        if (enabled) action(b,b.left(),b.width(),h+(stack ? h : 0),{chip.id,{},ButtonStyle::plain,chip.action,{}},
            spoken + L" " + T("website.result.details"));
        one_line(b,chip.label,b.left(),stack ? b.width() : b.width()-value_width-10,b.y()+h/2,
            enabled ? "accent" : "textSecondary", TextStyle::caption, enabled ? std::wstring{} : std::move(spoken));
        if (stack) b.gap(h);
        one_line(b,value,stack ? b.left() : b.left()+b.width()-value_width,stack ? b.width() : value_width,b.y()+h/2,
            muted ? "textSecondary" : check->result.passed() ? "textPrimary" : "warning");
        b.gap(h);
        pending |= !check && chip.tone != "busy";
    }
    if (pending) b.text(T("compact.history.sitePending"),TextStyle::caption,"textSecondary",Role::status,"network.websites.pending");
}

struct Observations {
    ProbeColumn current, physical;
    bool shared_stamp = false;
    bool shared_results = false;
};

Observations observations(const AppController& app, const EngineSnapshot& snap, const SystemProbeDisplay& system,
                          const std::optional<InternetCheckReport>& internet, double now) {
    const bool observed = app.observing_network() && !snap.sleeping;
    const bool running = snap.busy && !snap.verifying_memory && !snap.verifying_campus;
    const auto column = [&](const std::optional<ConnectivityReport>& report, std::optional<double> stamp, bool busy) -> ProbeColumn {
        if (!observed) return {};
        if (busy) return {nullptr,0,false,"dashboard.checking"};
        if (!report || !valid_clock(stamp,now)) return {};
        if (report->complete_result == CompleteCheckResult::cancelled) return {nullptr,0,false,"endpoint.cancelled"};
        return {&*report,*stamp,compact_fresh(stamp,now)};
    };
    const bool interrupted_check = observed && !snap.busy && snap.status == EngineStatus::cancelled &&
        !internet && snap.last_report && valid_clock(snap.checked_at,now);
    const auto physical = interrupted_check ? ProbeColumn{nullptr,0,false,"endpoint.cancelled"} :
        column(snap.last_report,snap.checked_at,running);
    const auto current = column(system.report,system.stamp,system.running);
    const bool shared_stamp = current.fresh && physical.fresh && current.report->mode == physical.report->mode &&
        std::floor(physical.stamp) == std::floor(current.stamp);
    const auto& net = app.network();
    const auto equal = [&](EndpointResult ConnectivityReport::*field) {
        const auto& a = current.report->*field;
        const auto& b = physical.report->*field;
        return a.state == b.state && !a.authentication_required && !b.authentication_required &&
            !a.campus_area_hint && !b.campus_area_hint &&
            (a.succeeded() || a.state == EndpointState::notCompleted) &&
            current.result(field).text == physical.result(field).text;
    };
    const bool same = shared_stamp && !snap.multiple_networks && !net.other_physical_link_active &&
        net.path.physical_candidates.size() == 1 && (net.access == "wifi" || net.access == "ethernet") &&
        net.tunnel_known && !net.tunnel.tunnel && !net.path.tunnel && !snap.tunnel && app.proxy_summary().state == "off" &&
        current.report->online() && physical.report->online() && equal(&ConnectivityReport::apple) &&
        equal(&ConnectivityReport::microsoft);
    return {current,physical,shared_stamp,same};
}

void comparison(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, double now, const Observations& checks,
                std::optional<InternetCheckReport> internet) {
    const auto& [current,physical,shared_stamp,same] = checks;
    // Reserve the column gutter even when large text makes the site name wider than its share.
    constexpr float gutter = 10.f;
    const float name_width = std::max(width(b,L"Microsoft"), b.width() * (same ? .38f : .46f) - gutter);
    const float columns = same ? 1.f : 2.f;
    const bool narrow = (b.width()-name_width)/columns - gutter < width(b,L"88888 ms");
    const auto label = [&](Builder& cell, const char* path, const char* key, const ProbeColumn& source) {
        const auto prefix = "network.comparison." + std::string(path) + ".";
        cell.text(T(key),TextStyle::caption,"textSecondary",Role::heading,prefix+"heading");
        if (shared_stamp) return;
        if (source.report) {
            const auto time = win::widen(clock_seconds(source.stamp));
            const auto mode = T(source.report->mode == ProbeMode::quick ? "compact.history.quick" : "compact.history.complete");
            cell.row({[&](Builder& c){ c.text(time,TextStyle::caption,"textSecondary",Role::text,prefix+"time"); },
                [&](Builder& c){ c.text(mode,TextStyle::caption,"textSecondary",Role::text,prefix+"mode"); }},
                {width(cell,time),0},4,width(cell,mode));
        } else {
            cell.text(T(source.placeholder),TextStyle::caption,"textSecondary",Role::text,prefix+"time");
        }
    };
    const auto row = [&](const auto& name, const auto& system, const auto& direct) {
        if (narrow) {
            name(b);
            if (same) system(b);
            else b.row({system,direct},{0,0},gutter,1);
        } else if (same) b.row({name,system},{name_width,0},gutter,1);
        else b.row({name,system,direct},{name_width,0,0},gutter,1);
    };
    row([](Builder&){},
        [&](Builder& c) { label(c,"system","compact.history.currentPath",current); },
        [&](Builder& c) { label(c,"physical","env.physicalProbe",physical); });
    const auto display = [&](const char* id, const wchar_t* name, EndpointResult ConnectivityReport::*field) {
        b.gap(4);
        const auto result = [&](Builder& c, const ProbeColumn& source, const char* path) {
            const auto val = source.result(field);
            c.text(val.text,TextStyle::caption,val.color,
                Role::text,std::string("network.comparison.")+path+"."+id);
            if (!val.text.empty()) {
                auto heading = T(std::string_view(path) == "system" ? "compact.history.currentPath" : "env.physicalProbe");
                if (same) heading += L"，" + T("env.physicalProbe");
                c.scene().widgets.back().name = heading + L" " + name + L" " + val.text;
            }
        };
        row([name](Builder& c){ c.text(name,TextStyle::caption,"textSecondary"); },
            [&](Builder& c){ result(c,current,"system"); },
            [&](Builder& c){ result(c,physical,"physical"); });
    };
    display("apple",L"Apple",&ConnectivityReport::apple);
    display("microsoft",L"Microsoft",&ConnectivityReport::microsoft);
    if (same) {
        b.gap(4);
        b.row({[](Builder& c){ c.text(T("env.physicalProbe"),TextStyle::caption,"textSecondary",Role::heading,
            "network.comparison.physical.heading"); },[](Builder& c) {
            c.text(T("compact.station.same"),TextStyle::caption,"textPrimary",Role::text,"network.comparison.same");
        }},{name_width,0},gutter,60);
    }
    if ((current.report && !current.fresh) || (physical.report && !physical.fresh)) {
        b.gap(6);
        b.text(T("compact.history.expiredAction"),TextStyle::caption,"textSecondary",Role::status,"network.expired");
    }
    if (!physical.report || (internet && internet->cancelled)) internet.reset();
    if (ctx.app.observing_network() && !snap.sleeping) website_results(b,ctx,snap,internet,physical.fresh);
    std::wstring summary;
    if (shared_stamp)
        summary = win::widen(clock_text(physical.stamp)) + L" " +
            T(physical.report->mode == ProbeMode::quick ? "probe.quick.title" : "probe.complete.title");
    if (const auto next = ctx.app.next_check(); next && *next > now && !snap.sleeping) {
        if (!summary.empty()) summary += L"，";
        summary += F("compact.station.next",{{"time",clock_text(*next)}});
    }
    if (!summary.empty()) {
        b.gap(6);
        b.text(summary,TextStyle::caption,"textSecondary",Role::text,
            shared_stamp ? "network.comparison.common" : "network.environment.next");
    }
}

bool multiple_links(const AppController& app, const EngineSnapshot& snap) {
    return snap.multiple_networks || app.network().access == "multiple" ||
        app.network().path.physical_candidates.size() > 1;
}

bool unresolved(const AppController& app, const EngineSnapshot& snap) {
    return !snap.sleeping && app.observing_network() && !snap.authentication_route && multiple_links(app,snap);
}

std::wstring authorization(const AppController& app, const EngineSnapshot& snap) {
    if (snap.read_only) return T("auto.readOnly.chip");
    if (snap.paused || snap.auto_login == AutoLoginState::paused) return T("auto.paused.chip");
    if (snap.mode != MonitoringMode::recover) return T("compact.history.disabled");
    if (!snap.has_saved) return T("compact.history.noAccount");
    if (snap.auto_login == AutoLoginState::limited) return T("auto.limited.chip");
    if (!snap.network_available || snap.sleeping) return T("compact.history.noConnection");
    if (unresolved(app,snap)) return T("compact.history.waiting");
    if (snap.needs_selection || snap.conflicting_campus_hints) return T("compact.state.area");
    if (snap.auto_login == AutoLoginState::awaitingProof) return T("auto.awaitingProof.chip");
    if (snap.auto_login == AutoLoginState::needsTrust) return T("compact.history.waiting");
    if (snap.cooldown_remaining && *snap.cooldown_remaining > 0)
        return F("compact.history.cooldown", {{"seconds",std::to_string(static_cast<long>(std::ceil(*snap.cooldown_remaining)))}});
    if (snap.remembered && !snap.needs_network_memory_update) return T("compact.history.allowed");
    if (snap.trusted) return T("compact.station.once");
    return T("compact.history.waiting");
}

std::wstring timed(double stamp, const char* key, double now) {
    const auto label = day(stamp,now);
    const auto prefix = label == T("compact.history.today") ? std::wstring{} : label + L" ";
    return prefix + win::widen(clock_text(stamp)) + L" " + T(key);
}

std::pair<std::wstring,bool> login(const EngineSnapshot& snap, double now) {
    if (!valid_clock(snap.current_attempt_at,now) || !snap.last_attempt) return {T("compact.history.noLogin"),false};
    auto key = "compact.history.loginUnknown";
    bool problem = false;
    switch (snap.last_attempt->outcome) {
    case Outcome::success: key = "compact.history.loginSuccess"; break;
    case Outcome::rejected: case Outcome::invalidCredentials: key = "compact.history.loginDenied"; problem = true; break;
    case Outcome::security: key = "compact.history.loginBlocked"; problem = true; break;
    case Outcome::unavailable: case Outcome::challengeRefused: key = "compact.history.unsent"; break;
    case Outcome::cancelled: case Outcome::uncertain:
        if (!snap.last_attempt->credential_submission_started) key = "compact.history.unsent";
        else problem = true;
        break;
    }
    return {timed(*snap.current_attempt_at,key,now),problem};
}

void fact(Builder& b, const char* key, const std::wstring& value, const char* id, bool warning = false) {
    const auto label = T(key);
    const auto label_width = std::max(width(b,T("compact.history.automatic")),width(b,label));
    // The 16 DIP minimum gap includes one DIP of rounding from width().
    const float gap = std::max(15.f,64.f-label_width);
    const auto draw_label = [&](Builder& cell) { cell.text(label,TextStyle::caption,"textSecondary"); };
    const auto draw_value = [&](Builder& cell) {
        cell.text(value,TextStyle::caption,warning ? "warning" : "textPrimary",Role::text,
            std::string("network.environment.")+id);
    };
    if (label_width + gap + width(b,value) <= b.width()) {
        b.row({draw_label,draw_value},{label_width,0},gap,1);
        b.gap(4);
    } else {
        draw_label(b);
        b.gap(2);
        draw_value(b);
        b.gap(8);
    }
}

struct Station {
    std::wstring name, summary;
    enum Tone { neutral, ok, problem } tone = neutral;
};

Station access_station(const AppController& app, const EngineSnapshot& snap, const CompactStatus& display) {
    if (!app.observing_network() || snap.sleeping) return {T("nav.connection"),T("env.access.pending")};
    const auto& net = app.network();
    const auto& paths = net.path.physical_candidates;
    if (!net.path.link_active && paths.empty() && !net.other_physical_link_active &&
        display.line.position == motion::Position::disconnected)
        return {T("compact.station.disconnect"),T("compact.station.noAccess"),Station::problem};
    if (!net.path.link_active && paths.empty() && !net.other_physical_link_active)
        return {T("nav.connection"),T("env.access.pending")};
    if (multiple_links(app,snap)) {
        const auto has = [&](const char* kind) {
            return std::any_of(paths.begin(),paths.end(),[kind](const auto& route){return route.descriptor.kind == kind;});
        };
        const auto name = T(has("wifi") && has("ethernet") ? "compact.station.dual" : "env.access.multiple");
        if (unresolved(app,snap)) return {name,T("compact.station.pending"),Station::problem};
        return {name,T("compact.station.both"),Station::ok};
    }
    if (net.access == "wifi" || net.access == "ethernet")
        return {display.network,T(net.access == "wifi" ? "compact.station.wifi" : "compact.station.ethernet"),Station::ok};
    return {T("nav.connection"),T("env.access."+net.access)};
}

void network_options(ViewContext& ctx, const CompactRevision& revision, std::optional<double> checked);

void access_facts(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const CompactStatus& display) {
    auto& app = ctx.app;
    const auto connection = [&](const std::wstring& value) {
        // Keep the connection menu beside its fact, even when no trust action is offered.
        b.row({[&](Builder& text) {
            text.gap(std::max(0.f,(kIcon-text.canvas().line_height(TextStyle::caption))/2));
            fact(text,"nav.connection",value,"access");
        },[&](Builder& button) {
            action(button,button.left(),kIcon,kIcon,{"network.more",{},ButtonStyle::plain,
                [&ctx,revision=display.revision,checked=snap.checked_at] { network_options(ctx,revision,checked); },"more",!snap.busy},
                T("compact.history.moreActions"));
            button.gap(kIcon);
        }}, {0,kIcon},6,1);
    };
    if (!app.observing_network() || snap.sleeping) {
        connection(T("env.access.pending"));
        return;
    }
    const auto& net = app.network();
    const auto primary = win::widen(app.physical_system_primary_name());
    const auto target = snap.authentication_route ? win::widen(app.authentication_target_name()) : std::wstring{};
    const bool single = net.path.physical_candidates.size() == 1 && !snap.multiple_networks &&
        !net.other_physical_link_active && (net.access == "wifi" || net.access == "ethernet");
    std::wstring connected;
    for (const auto& name : app.physical_connection_names()) {
        if (!connected.empty()) connected += L"，";
        connected += win::widen(name);
    }
    if (connected.empty()) connected = T("env.access."+net.access);
    connection(connected);
    if (!primary.empty() && (!single || connected != primary))
        fact(b,"env.connectionDetails.systemPrimary",primary,"systemPrimary");
    const auto* subtitle = b.scene().find("home.networkName");
    const bool target_shown = single && subtitle && !subtitle->compact && subtitle->text == target &&
        ctx.ui.home_presentation && ctx.ui.home_presentation->network == target;
    if (!target.empty() && !target_shown)
        fact(b,"compact.station.loginOn",target,"authenticationTarget");
    fact(b,"compact.history.automatic",authorization(app,snap),"authorization");
    const auto& proxy = app.proxy_summary().state;
    const bool tunnel = snap.tunnel || net.tunnel.tunnel || net.path.tunnel;
    if (proxy == "off" && net.tunnel_known) {
        fact(b,"compact.station.proxy",T(tunnel ? "compact.station.tunnel" : "env.tunnel.notDetected"),"proxy");
    } else {
        fact(b,"env.layer.proxy",T("env.proxy."+proxy),"proxy");
        if (tunnel || !net.tunnel_known)
            fact(b,"env.layer.tunnel",T(tunnel ? "env.tunnel.detected" : "env.tunnel.unknown"),"tunnel");
    }
    if (unresolved(app,snap)) {
        b.gap(6);
        b.text(T("compact.station.unresolved"),TextStyle::caption,"warning",Role::status,"network.environment.identification");
    } else if (app.physical_identification_needed())
        fact(b,"compact.history.identity",T(app.physical_identification_detail()),"identification");
}

Station service_station(const EngineSnapshot& snap, double now) {
    const auto name = T("compact.home.campus");
    const auto campus = status::campus_verification_key(snap);
    if (campus == "env.campusVerification.checking") return {name,T("env.connectionDetails.checking")};
    if (!snap.network_available || snap.sleeping) return {name,T("compact.station.noService")};
    if (valid_clock(snap.current_verification_at,now) && snap.last_discovery) {
        if (campus == "env.campusVerification.confirmed")
            return {name,T("compact.station.confirmed"),Station::ok};
        if (campus == "env.campusVerification.unconfirmed") {
            auto key = "compact.history.unconfirmed";
            switch (snap.last_discovery->issue) {
            case CampusVerificationIssue::tls: case CampusVerificationIssue::dnsTls: key = "endpoint.tls"; break;
            case CampusVerificationIssue::dnsTimeout: key = "endpoint.timeout"; break;
            case CampusVerificationIssue::dns: key = "endpoint.dns"; break;
            case CampusVerificationIssue::connection: key = "endpoint.network"; break;
            default: break;
            }
            return {name,T(key),Station::problem};
        }
    }
    return {name,T("compact.station.unconfirmed")};
}

Station campus_station(const EngineSnapshot& snap, const Station& service, double now) {
    if (snap.network_available && !snap.sleeping && valid_clock(snap.current_attempt_at,now) && snap.last_attempt) {
        const auto outcome = snap.last_attempt->outcome;
        if (outcome == Outcome::rejected || outcome == Outcome::invalidCredentials)
            return {service.name,T("status.rejected.headline"),Station::problem};
        if (outcome == Outcome::uncertain && snap.last_attempt->credential_submission_started)
            return {service.name,T("compact.history.loginUnknown"),Station::problem};
    }
    return service;
}

void campus_facts(Builder& b, const EngineSnapshot& snap, const Station& service, double now) {
    auto verification = service.summary;
    if (service.tone != Station::neutral && valid_clock(snap.current_verification_at,now)) {
        const auto stamp = *snap.current_verification_at;
        const auto date = day(stamp,now);
        verification = (date == T("compact.history.today") ? std::wstring{} : date + L" ") +
            win::widen(clock_text(stamp)) + L" " + service.summary;
    }
    fact(b,"compact.station.campus",verification,"campusService",service.tone == Station::problem);
    const auto [attempt,problem] = login(snap,now);
    fact(b,"compact.history.lastLogin",attempt,"lastLogin",problem);
    fact(b,"compact.station.entry",snap.area == CampusArea::automatic ? T("compact.station.entryAuto") :
        T("area."+std::string(to_string(snap.area))+".title"),"area");
}

Station internet_station(const Observations& probes) {
    const auto name = T("compact.home.internet");
    const bool direct = !probes.current.report &&
        std::string_view(probes.current.placeholder) == "env.internet.notChecked" && probes.physical.fresh;
    const auto& source = direct ? probes.physical : probes.current;
    if (!source.report) return {name,T(source.placeholder)};
    if (!source.fresh) return {name,T("compact.history.expired")};
    const auto prefix = direct ? T("env.physicalProbe") + L" " : std::wstring{};
    const auto& report = *source.report;
    if (!report.online()) {
        const bool redirect = report.apple.state == EndpointState::redirect || report.microsoft.state == EndpointState::redirect;
        if (report.apple.state == EndpointState::notCompleted && report.microsoft.state == EndpointState::notCompleted)
            return {name,T("env.internet.notChecked")};
        return {name,prefix + T(redirect ? "compact.history.portal" : "compact.station.noResponse"),Station::problem};
    }
    if ((report.mode == ProbeMode::complete && !report.all_passed()) ||
        report.apple.authentication_required || report.microsoft.authentication_required)
        return {name,prefix + T("compact.history.partial"),Station::problem};
    double elapsed = 0;
    for (const auto* probe : {&report.apple,&report.microsoft})
        if (probe->succeeded() && std::isfinite(probe->elapsed) && probe->elapsed > 0 &&
            (elapsed == 0 || probe->elapsed < elapsed)) elapsed = probe->elapsed;
    return {name,prefix + duration(elapsed * 1000),Station::ok};
}

const char* station_id(int index) {
    return index == 0 ? "network.station.access" : index == 1 ? "network.station.campus" : "network.station.internet";
}

void station_row(Builder& b, ViewContext& ctx, int index, const Station& station, bool open, bool all) {
    const auto style = open ? TextStyle::body_strong : TextStyle::body;
    const auto right = b.left()+b.width();
    constexpr float arrow = 8.f, gap = 9.f;
    const auto edge = right - (all ? 0.f : arrow + gap);
    const auto name_left = b.left()+15;
    const auto available = std::max(1.f,edge-name_left);
    const auto fact_width = std::min(width(b,station.summary),available);
    const bool stack = width(b,station.name,style)+gap+fact_width > available;
    const auto line = std::max(design::size::station_row,std::ceil(b.canvas().line_height(style))+6);
    const auto h = line + (stack ? std::ceil(b.canvas().line_height(TextStyle::caption)) : 0.f);
    const auto cy = b.y()+line/2;
    Widget row;
    row.id = station_id(index);
    row.rect = D2D1::RectF(b.left()-14,b.y(),right+14,b.y()+h);
    row.name = station.name + L" " + station.summary;
    if (all) row.role = Role::heading;
    else {
        row.name += L" " + T(open ? "disclosure.expanded" : "disclosure.collapsed");
        row.kind = Kind::button;
        row.control = CompactControl::list_row;
        row.button = ButtonStyle::plain;
        row.role = Role::button;
        row.focusable = true;
        row.action = [&ctx,index] { compact_station(ctx,index); };
    }
    b.add(std::move(row));
    Widget dot;
    dot.rect = D2D1::RectF(b.left(),cy-3,b.left()+6,cy+3);
    dot.radius = 3;
    if (station.tone == Station::neutral) dot.border = "textTertiary";
    else dot.fill = station.tone == Station::ok ? "panelInk" : "panelOrange";
    b.add(std::move(dot));
    one_line(b,station.name,name_left,stack ? available : available-fact_width-gap,cy,"textPrimary",style);
    one_line(b,station.summary,stack ? name_left : edge-fact_width,fact_width,stack ? cy+h/2 : cy,
        station.tone == Station::problem ? "warning" : "textSecondary");
    if (!all) {
        Widget chevron;
        chevron.kind = Kind::icon;
        chevron.control = CompactControl::glyph;
        chevron.icon = "chevron-right";
        chevron.tone = "stationChevron";
        chevron.checked = open;
        chevron.rect = D2D1::RectF(right-arrow,cy-arrow/2,right,cy+arrow/2);
        chevron.color = "textTertiary";
        b.add(std::move(chevron));
    }
    b.gap(h);
}

struct NetworkDialogs {
    std::function<bool()> interactive;
    std::function<UINT(const std::vector<Option>&)> choose;
    std::function<bool(bool)> confirm;
};

void network_options(ViewContext& ctx, const CompactRevision& revision, std::optional<double> checked,
                     const NetworkDialogs& dialogs) {
    auto& app = ctx.app;
    const auto epoch = revision.epoch;
    const auto state = app.snapshot();
    if (state.epoch != epoch || state.busy || !ctx.ui.was_showing_details) return;
    const auto id = app.current_network_record_id();
    const auto draft = app.draft_revision();
    const auto serial = ctx.ui.confirmation_serial;
    const auto allowed = [&](const EngineSnapshot& s) {
        if (!ctx.ui.was_showing_details || !ctx.ui.overlays.empty() || ctx.ui.auto_login_prompt || ctx.pending_area(s) ||
            ctx.ui.confirmation_serial != serial || !dialogs.interactive() ||
            s.checked_at != checked || s.epoch != epoch || s.mode != state.mode ||
            s.area != state.area || s.authentication_route != state.authentication_route || app.draft_revision() != draft ||
            !s.last_report || !s.last_report->website_only_issues()) return false;
        const auto internet = app.internet_report();
        return internet && compact_site_preflight(app,s,*internet) &&
            compact_status(app,s,status::present(status::input_from(s))).revision == revision;
    };
    std::vector<Option> entries{{T("compact.history.refresh")},{T("compact.history.identify")},
        {T("env.identification.copy")},{},{T("info.proxyModes.title")},{T("info.probe.title")},
        {T("memory.forget"), false, id && !app.read_only()}};
    const bool offered = allowed(state);
    if (offered) entries.push_back({T("compact.history.loginCheck")});
    const auto revocable = [&](const EngineSnapshot& s) {
        return s.trusted && !s.busy && !s.read_only && !s.sleeping && s.network_available &&
               s.epoch == epoch && s.trust_revision == revision.trust && s.authentication_route == state.authentication_route &&
               s.mode == state.mode && s.area == state.area && id == app.current_network_record_id() &&
               !app.read_only() && app.observing_network() && !app.worker_active() &&
               !app.system_connectivity_running() && !app.wifi_searching() &&
               ctx.ui.was_showing_details && ctx.ui.overlays.empty() && !ctx.ui.auto_login_prompt &&
               ctx.ui.confirmation_serial == serial && dialogs.interactive() &&
               compact_status(app,s,status::present(status::input_from(s))).revision == revision;
    };
    const UINT revoke_id = static_cast<UINT>(entries.size() + 1);
    if (revocable(state)) entries.push_back({T("compact.history.revoke")});
    const bool revoke_offered = entries.size() == revoke_id;
    const auto selected = dialogs.choose(entries);
    if (!selected) return;
    const auto current = app.snapshot();
    if (current.epoch != epoch || current.busy || !ctx.ui.was_showing_details) return;
    if (selected == 1) app.refresh_environment();
    else if (selected == 2) app.refresh_physical_identification();
    else if (selected == 3) {
        ctx.copied(app.copy_diagnostics(ctx.hwnd) ? "network.more" : "network.copy.failed");
    } else if (selected == 5) ctx.open("info:proxyModes");
    else if (selected == 6) ctx.open("info:probe");
    else if (selected == 7 && !app.read_only() && id && id == app.current_network_record_id()) {
        ctx.ui.network_name_id = *id;
        ctx.ui.network_forget_epoch = epoch;
        ctx.open("memoryForget");
    } else if (selected == revoke_id && revoke_offered && revocable(current) && dialogs.confirm(true)) {
        if (revocable(app.snapshot())) app.revoke_current_trust(state);
    } else if (selected == 8 && offered && allowed(current) && dialogs.confirm(false)) {
        const auto fresh = app.snapshot();
        if (allowed(fresh)) app.preflight_login(fresh);
    }
    ctx.refresh();
}

void network_options(ViewContext& ctx, const CompactRevision& revision, std::optional<double> checked) {
    network_options(ctx,revision,checked,{
        [&ctx] { return IsWindow(ctx.hwnd) && IsWindowEnabled(ctx.hwnd) && IsWindowVisible(ctx.hwnd); },
        [&ctx](const auto& entries) { return menu(ctx.hwnd,entries); },
        [&ctx](bool revoke) {
            const auto body = T(revoke ? "compact.history.revokeBody" : "compact.history.loginCheckBody");
            const auto title = T(revoke ? "compact.history.revokeTitle" : "compact.history.loginCheckTitle");
            return !ctx.app.offline_smoke() && confirm_dialog(ctx.hwnd,{title,body,T(revoke ? "fluent.dialog.revoke" : "fluent.dialog.check")});
        }
    });
}

void network_actions(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const CompactStatus& display, int station) {
    auto& app = ctx.app;
    const auto safe = [&ctx,revision=display.revision](auto permission, auto task, bool grants_access = false) {
        return [&ctx,revision,permission,task,grants_access] {
            const auto current = ctx.app.snapshot();
            const auto state = compact_status(ctx.app,current,status::present(status::input_from(current)));
            if (state.revision == revision && !state.line.busy && !current.sleeping && ctx.app.observing_network() &&
                !current.read_only && !ctx.app.read_only() && permission(current)) {
                if (grants_access && (ctx.pending_area(current) || ctx.app.account_area_review_required()))
                    return ctx.open("reviewPanelArea");
                task(ctx.app);
            }
            ctx.refresh();
        };
    };
    std::vector<ButtonSpec> commands;
    if (!app.read_only() && !snap.read_only && !snap.sleeping && app.observing_network() && !display.line.busy) {
        if (station == 1 && !multiple_links(app,snap) &&
            (snap.can_verify_campus || (snap.remembered && !snap.needs_network_memory_update)))
            commands.push_back({"network.verify",T("compact.station.confirm"),ButtonStyle::secondary,
                safe([](const auto& s){return s.can_verify_campus;},[](auto& a){ a.verify_campus_service(); }),{},snap.can_verify_campus});
        if (station == 0 && !unresolved(app,snap) && (!snap.remembered || snap.needs_network_memory_update) && snap.can_remember)
            commands.push_back({"network.remember",T("compact.station.allow"),ButtonStyle::secondary,
                safe([](const auto& s){return s.can_remember;},[](auto& a){a.remember_network();},true),{},!snap.busy});
        if (station == 0 && !unresolved(app,snap) && !snap.trusted && (!snap.remembered || snap.needs_network_memory_update) && snap.can_trust)
            commands.push_back({"network.once",T("compact.station.once"),ButtonStyle::secondary,
                safe([](const auto& s){return s.can_trust;},[](auto& a){a.trust();},true),{},!snap.busy});
        if (station == 1 && !ctx.pending_area(snap) && compact_can_force(app,snap))
            commands.push_back({"network.login",T("compact.station.force"),ButtonStyle::secondary,
                safe([&ctx,checked=snap.checked_at,draft=app.draft_revision()](const auto& s) {
                    return !ctx.pending_area(s) && s.checked_at == checked && ctx.app.draft_revision() == draft &&
                        compact_can_force(ctx.app,s);
                },[&ctx](auto& a) {
                    a.force_login(AppController::LoginOrigin::panel, [&ctx](const EngineSnapshot& current) {
                        return ctx.ui.was_showing_details && ctx.ui.overlays.empty() && !ctx.ui.auto_login_prompt &&
                            !ctx.pending_area(current) && compact_can_force(ctx.app,current);
                    });
                }),{},!snap.busy});
        if (station == 1 && !ctx.pending_area(snap) && display.offers("login") &&
            snap.last_report && snap.last_report->campus_recoverable_partial() && compact_can_preflight(app,snap))
            commands.push_back({"network.preflight",T("action.partialLogin"),ButtonStyle::secondary,
                [&ctx,revision=display.revision,stamp=snap.checked_at] {
                    const auto current = ctx.app.snapshot();
                    const auto state = compact_status(ctx.app,current,status::present(status::input_from(current)));
                    if (state.revision == revision && current.checked_at == stamp && state.offers("login") &&
                        !ctx.pending_area(current) && current.last_report && current.last_report->campus_recoverable_partial() &&
                        compact_can_preflight(ctx.app,current)) compact_login(ctx);
                },{}});
    }
    if (station == 0 && unresolved(app,snap))
        commands.push_back({"network.identify",T("compact.station.identify"),ButtonStyle::secondary,
            [&ctx,epoch=snap.epoch] {
                const auto current = ctx.app.snapshot();
                if (current.epoch == epoch && unresolved(ctx.app,current) && !current.busy) ctx.app.refresh_physical_identification();
                ctx.refresh();
            },{},!snap.busy});
    if (station == 1) commands.push_back({"network.proxyAssistant",T("compact.history.direct"),ButtonStyle::secondary,[&ctx] {
        ctx.open("proxyAssistant");
    },{}});
    if (station == 2) commands.push_back({"network.check",T(display.cancel ? "action.cancel" : "compact.history.runComplete"),ButtonStyle::secondary,
        [&ctx,revision=display.revision,cancel=display.cancel] { compact_check(ctx,revision,cancel,true); },
        {},display.cancel || display.refresh_enabled || display.offers("complete")});
    if (commands.empty()) return;
    b.gap(7);
    const auto right = b.left()+b.width();
    const float height = line_height(b);
    float x = b.left();
    const auto wrap = [&](float w) {
        if (x > b.left() && x + w > right) { b.gap(height+4); x = b.left(); }
    };
    for (auto& command : commands) {
        const auto w = std::min(b.width(), width(b, command.label, TextStyle::body) + 2 * design::size::button_pad);
        const auto needed = station == 2 && &command == &commands.back() ? w+6+kIcon : w;
        wrap(std::min(needed,b.width()));
        const auto name = command.id == "network.check" && !display.cancel ? T("compact.history.runOnce") :
            command.id == "network.proxyAssistant" ? T("proxyAssistant.title") : command.label;
        action(b,x,w,height,std::move(command),name);
        x += w+6;
    }
    if (station == 2) wrap(kIcon);
    if (station == 2) action(b,x,kIcon,height,{"network.comparison.info",{},ButtonStyle::plain,
        [&ctx] { ctx.open("info:networkComparison"); },"info"},info_label("networkComparison"));
    b.gap(height);
}

}  // namespace

#ifdef SZU_VIEW_TESTING
void test_history_menus(ViewContext& ctx, const std::function<void(HMENU,const char*)>& capture) {
    if (!ctx.app.offline_smoke()) return;
    const auto show = [&](const std::vector<Option>& choices, const char* name) {
        OptionsMenu list(choices);
        capture(list.popup, name);
    };
    show(filter_options(kIncident, false), "menu-history-filter");
    show(filter_options(kSample, true), "menu-history-failures");
    show(diagnostics_options(), "menu-history-export");
    UiState ui;
    ui.compact = ui.was_showing_details = true;
    ViewContext details{ctx.app, ui, ctx.hwnd, [] {}, [](const std::string&) {}, [] {}, [](const std::string&) {}};
    const auto s = ctx.app.snapshot();
    const auto revision = compact_status(ctx.app,s,status::present(status::input_from(s))).revision;
    network_options(details, revision, s.checked_at, {
        [] { return true; },
        [&](const auto& entries) { show(entries, "menu-network-details"); return 0u; },
        [](bool) { return false; }
    });
}

void test_revoke_menu(ViewContext& ctx, const std::function<bool(bool,bool)>& choose,
                      const std::function<bool()>& confirm) {
    if (!ctx.app.offline_smoke()) return;
    const auto s = ctx.app.snapshot();
    const auto revision = compact_status(ctx.app,s,status::present(status::input_from(s))).revision;
    network_options(ctx,revision,s.checked_at,{
        [] { return true; },
        [&](const auto& entries) {
            const bool offered = entries.back().text == T("compact.history.revoke");
            const bool forget = entries[6].text == T("memory.forget") && entries[6].enabled;
            return choose(offered,forget) && offered ? static_cast<UINT>(entries.size()) : 0u;
        },
        [&](bool revoke) { return revoke && confirm(); }
    });
}

void test_site_preflight_menu(ViewContext& ctx, const std::function<bool(bool)>& choose,
                              const std::function<bool()>& confirm) {
    if (!ctx.app.offline_smoke()) return;
    const auto s = ctx.app.snapshot();
    const auto revision = compact_status(ctx.app,s,status::present(status::input_from(s))).revision;
    network_options(ctx,revision,s.checked_at,{
        [] { return true; },
        [&](const auto& entries) {
            const bool offered = entries.size() >= 8 && entries[7].text == T("compact.history.loginCheck");
            return choose(offered) && offered ? 8u : 0u;
        },
        [&](bool revoke) { return !revoke && confirm(); }
    });
}
#endif

bool compact_site_preflight(const AppController& app, const EngineSnapshot& snap, const InternetCheckReport& report) {
    if (!compact_can_preflight(app,snap) || !snap.last_report->website_only_issues() ||
        snap.last_report->campus_recoverable_partial() || report.websites_deferred || report.websites.empty() ||
        report.websites.size() != report.selected_count || !report.website_only_issues() ||
        report.has_campus_recovery_evidence()) return false;
    return std::any_of(report.websites.begin(),report.websites.end(),[](const WebsiteCheck& check) {
        const auto& result = check.result;
        return check.target.enabled && !result.passed() && result.state != "cancelled" && result.state != "notRun";
    });
}

std::wstring configure_history_line(ViewContext& ctx, motion::LineInput& input) {
    const auto now = AppController::wall_now();
    const auto& past = timeline(ctx,now);
    input.history = std::shared_ptr<const motion::Timeline>(ctx.ui.history_timeline,&past.line);
    input.selected.reset();
    input.marker.reset();
    const auto& gaps = past.line.gaps;
    if (!ctx.ui.history_hover || *ctx.ui.history_hover >= past.points.size()) {
        if (ctx.ui.history_filter != kEvent && ctx.ui.history_selection) {
            const auto selected = std::find_if(past.points.begin(),past.points.end(),[&](const auto& point) {
                return point.id == ctx.ui.history_selection;
            });
            if (selected != past.points.end() && selected->incident)
                input.selected = gaps[*selected->incident].id;
        }
        return {};
    }
    const auto index = *ctx.ui.history_hover;
    input.marker = past.line.samples[index];
    const auto& sample = ctx.app.health().items()[past.points[index].source];
    const auto incident = past.points[index].incident;
    if (incident && ctx.ui.history_hover_gap == gaps[*incident].id) {
        const auto& active = gaps[*incident];
        input.selected = active.id;
        const auto nearby = std::count_if(gaps.begin(),gaps.end(),[&](const auto& gap) {
            return std::abs((gap.first + gap.last) - (active.first + active.last)) * (input.width - design::size::history_spare) / 2 <= 2;
        });
        if (nearby > 1) return event_time(sample.time,true) + L" " +
            F("compact.history.nearby",{{"count",std::to_string(nearby)}});
    }
    return day(sample.time,now) + L" " + win::widen(clock_text(sample.time)) + L"　" + title(sample);
}

void build_history_axis(Builder& b, const UiState& ui, float y) {
    const auto& past = ui.history_timeline;
    if (!past || past->points.empty()) return;
    const auto start = past->points.front().time;
    const auto label = day(start,AppController::wall_now()) + L" " + event_time(start,false);
    const auto now = T("compact.history.axisNow");
    const auto right = width(b,now);
    const auto height = b.canvas().line_height(TextStyle::caption);
    const auto top = std::max(y,b.y()-design::size::line_area+design::size::line_y+7);
    const auto cy = top + height / 2;
    one_line(b,label,b.left(),b.width()-right-8,cy,"textSecondary",TextStyle::caption,label);
    b.scene().widgets.back().id = "records.axis.start";
    one_line(b,now,b.left()+b.width()-right,right,cy,"textSecondary",TextStyle::caption,now);
    b.scene().widgets.back().id = "records.axis.end";
    if (top + height > b.y()) b.set_y(top + height);
}

int compact_initial_station(const CompactStatus& display, const EngineSnapshot& snap) {
    using motion::Position;
    if (display.line.position == Position::disconnected ||
        (!snap.authentication_route && (snap.multiple_networks || !display.secondary.empty()))) return 0;
    if (display.dual || display.line.position == Position::network || display.line.position == Position::campus) return 1;
    return 2;
}

HistoryPreview history_preview(const UiState& ui, const motion::Timeline& shown, double x, double width) {
    const auto& past = ui.history_timeline;
    if (!past || &past->line != &shown || !std::isfinite(x) || !std::isfinite(width) || width <= design::size::history_spare) return {};
    // The enlarged click target can include successful checks and cancelled samples.
    const auto gap = shown.hit(x,width);
    if (!gap) return {shown.nearest(x,width), {}};
    const auto found = std::find_if(shown.gaps.begin(),shown.gaps.end(),[&](const auto& item) { return item.id == *gap; });
    if (found == shown.gaps.end()) return {};
    const auto& failures = past->incidents[static_cast<std::size_t>(found - shown.gaps.begin())].points;
    const auto fraction = (x-design::size::history_left)/(width-design::size::history_spare);
    const auto next = std::lower_bound(failures.begin(),failures.end(),fraction,
        [&](std::size_t point, double value) { return shown.samples[point] < value; });
    if (next != failures.begin() && (next == failures.end() ||
        fraction - shown.samples[*(next-1)] < shown.samples[*next] - fraction)) return {*(next-1), gap};
    return {*next, gap};
}

std::string select_history_gap(UiState& ui, motion::Id gap) {
    if (!ui.history_timeline) return {};
    const auto& gaps = ui.history_timeline->line.gaps;
    const auto found = std::find_if(gaps.begin(),gaps.end(),[gap](const auto& x){return x.id == gap;});
    if (found == gaps.end()) return {};
    ui.history_filter = kIncident;
    ui.history_searching = false;
    ui.search.clear();
    ui.history_selection = gap;
    ui.set_history_hover();
    const auto rank = static_cast<std::size_t>(gaps.end()-found-1);
    ui.history_offset = rank / kBatch * kBatch;
    ui.history_limit = std::max(ui.history_limit,(rank % kBatch / kPage + 1)*kPage);
    return row_id(gap);
}

bool close_history_layer(UiState& ui) {
    if (ui.history_searching) {
        ui.history_searching = false;
        ui.search.clear();
        ui.history_limit = kPage;
        ui.history_offset = 0;
        return true;
    }
    if (!ui.history_selection) return false;
    ui.history_selection.reset();
    return true;
}

std::optional<double> next_history_change(const UiState& ui, double now) {
    if (!ui.history_timeline || !std::isfinite(now) || now < 0 || now > kMaxLocalTime) return std::nullopt;
    auto next = ui.history_timeline->next_sample;
    const auto stamp = static_cast<std::time_t>(now);
    std::tm local{};
    if (localtime_s(&local, &stamp) == 0) {
        ++local.tm_mday;
        local.tm_isdst = -1;
        local.tm_hour = local.tm_min = local.tm_sec = 0;
        const double midnight = static_cast<double>(std::mktime(&local));
        if (midnight > now && (!next || midnight < *next)) next = midnight;
    }
    return next;
}

void HistoryToolbar::pin_if_room(Scene& scene, float footer) const {
    auto& pane = scene.layers.front();
    auto& bar = scene.compact_history_bar;
    // Include a wrapped filter, native search edit and any live export result.
    // The shared header and right column stay at their original coordinates.
    bar.minimum = bottom + minimum_list + footer;
    if (pane.viewport.bottom + scene.compact_footer_height < bar.minimum) return;
    bar.height = bottom - pane.viewport.top;
    pane.viewport.top = bottom;
    for (auto i = first; i < end; ++i) scene.widgets[i].scrolls = false;
}

HistoryToolbar build_compact_history(Builder& b, ViewContext& ctx, double now) {
    const auto& past = timeline(ctx,now);
    const auto first = b.scene().widgets.size();
    b.gap(6);
    history_bar(b,ctx);
    b.gap(2);
    const auto& feedback = current_record_copy(ctx) ? ctx.ui.records_feedback : ctx.app.diagnostics_export_feedback();
    if (!feedback.empty()) b.text(T(feedback), TextStyle::caption, record_feedback_color(feedback), Role::status, "records.feedback");
    const bool check = ctx.ui.history_filter == kSample;
    const auto font = b.canvas().font_metrics(check ? TextStyle::caption : TextStyle::body);
    const HistoryToolbar toolbar{first, b.scene().widgets.size(), b.y(), std::max(72.f, 2 * history_row_height(font, check))};
    history_rows(b,ctx,past,now);
    auto& input = b.scene().signal_input;
    if (!ctx.ui.history_selection && !ctx.ui.history_hover && input && input->history) input->selected.reset();
    b.gap(8);
    return toolbar;
}

void compact_station(ViewContext& ctx, int station) {
    auto& ui = ctx.ui;
    if (station < 0 || station > 2 || ui.auto_login_prompt || !ui.overlays.empty()) return;
    if (!ui.was_showing_details) return ctx.open("network."+std::to_string(station));
    if (ui.was_showing_history) return;
    ui.detail_station = ui.detail_station == station ? -1 : station;
    ui.home_focus = station_id(station);
    ui.details_scroll = 0;
    ctx.refresh();
}

void build_compact_network(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const status::Presentation& presentation) {
    const auto now = AppController::wall_now();
    const auto display = ctx.ui.home_presentation ? *ctx.ui.home_presentation : compact_status(ctx.app,snap,presentation,now);
    const auto system = ctx.app.system_probe_display();
    const auto internet = ctx.app.internet_report();
    const auto probes = observations(ctx.app,snap,system,internet,now);
    const auto service = service_station(snap,now);
    const Station stations[]{access_station(ctx.app,snap,display),campus_station(snap,service,now),internet_station(probes)};
    const bool all = b.scene().right_pane.has_value();
    Widget anchor;
    anchor.id = "home.network";
    anchor.rect = D2D1::RectF(b.left(),b.y(),b.left()+b.width(),b.y()+34);
    b.add(std::move(anchor));
    b.gap(5);
    const auto group = [&](std::size_t first, const std::string& key) {
        if (!all) for (auto n = first; n < b.scene().widgets.size(); ++n) b.scene().widgets[n].anchor = key;
    };
    for (int i = 0; i < 3; ++i) {
        const bool open = all || ctx.ui.detail_station == i;
        const auto first = b.scene().widgets.size();
        station_row(b,ctx,i,stations[i],open,all);
        group(first,"station.row." + std::to_string(i));
        if (!open) continue;
        const auto facts = b.scene().widgets.size();
        Builder content(b.scene(),b.canvas(),0,b.left()+15,b.width()-15,b.y()+2);
        if (i == 0) access_facts(content,ctx,snap,display);
        else if (i == 1) campus_facts(content,snap,service,now);
        else comparison(content,ctx,snap,now,probes,internet);
        network_actions(content,ctx,snap,display,i);
        group(facts,"station.body." + std::to_string(i));
        b.set_y(content.y()+9);
    }
    const auto end = b.scene().widgets.size();
    if (!all) {
        // 末组的下边界不能依赖可选的反馈行。
        Widget edge;
        edge.rect = D2D1::RectF(b.left(),b.y(),b.left(),b.y());
        b.add(std::move(edge));
    }
    if (const auto refreshed = ctx.app.environment_refreshed()) {
        b.text(F(ctx.app.environment_refresh_incomplete() ? "env.refreshedPartial" : "env.refreshed",
            {{"time",clock_seconds(*refreshed)}}),TextStyle::caption,"textSecondary",Role::status,"network.refresh.feedback");
    }
    if (const auto feedback = ctx.app.identification_feedback(); !feedback.empty())
        b.text(T(feedback),TextStyle::caption,"textSecondary",Role::status,"network.identification.feedback");
    if (ctx.ui.copied == "network.more") b.text(T("records.copyDone"),TextStyle::caption,"textSecondary",Role::status,"network.copy.feedback");
    if (ctx.ui.copied == "network.copy.failed") b.text(T("records.copyFailed"),TextStyle::caption,"warning",Role::status,"network.copy.feedback");
    const auto feedback = ctx.app.memory_verification_message();
    if (!feedback.empty() && (snap.memory_write_failed || !snap.remembered || !snap.required_campus_confirmed))
        b.text(T(feedback),TextStyle::caption,"textSecondary",Role::status,"network.memory.feedback");
    build_egress_notice(b,ctx,"network.egress");
    group(end,"station.row.3");
    b.gap(7);
}

}  // namespace szu::app

#include "compact_about.hpp"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fluent.hpp"
#include "license_documents.hpp"
#include "shared_copy.hpp"
#include "szu/win/system.hpp"
#include "szu_design.hpp"
#include "views.hpp"

namespace szu::app {
namespace {

constexpr float kDisclosureIndent = 15;
constexpr float kGap = 7;

float control_height(Builder& b) {
    return std::max(design::size::control_height, std::ceil(b.canvas().line_height(TextStyle::body)) + 8);
}

float button_width(Builder& b, const std::wstring& label) {
    return std::ceil(b.measure_text(label, TextStyle::body, 10000).width) + 2 * design::size::button_pad;
}

void button(Builder& b, ButtonSpec spec, float width = 0, bool centered = false,
            std::wstring name = {}, bool checked = false) {
    Widget w;
    w.kind = Kind::button;
    w.role = Role::button;
    w.button = spec.style;
    w.control = CompactControl::button;
    w.checked = checked;
    w.text = std::move(spec.label);
    w.id = std::move(spec.id);
    w.enabled = spec.enabled;
    w.focusable = true;
    w.name = name.empty() ? w.text : std::move(name);
    w.compact = w.name != w.text;
    w.action = std::move(spec.action);
    width = std::min(b.width(), width > 0 ? width : button_width(b, w.text));
    const float x = b.left() + (centered ? (b.width() - width) / 2 : 0);
    const float h = control_height(b);
    w.rect = D2D1::RectF(x, b.y(), x + width, b.y() + h);
    b.add(std::move(w));
    b.gap(h);
}

void heading(Builder& b, const char* id) {
    b.text(T(id), TextStyle::body_strong, "textPrimary", Role::heading, id);
    b.gap(5);
}

void glyph(Builder& b, const std::string& icon, float x, float cy, float size, const char* color) {
    Widget mark;
    mark.kind = Kind::icon;
    mark.icon = icon;
    mark.color = color;
    mark.rect = D2D1::RectF(x, cy - size / 2, x + size, cy + size / 2);
    b.add(std::move(mark));
}

void disclosure(Builder& b, const std::string& id, const std::wstring& label, bool expanded,
                std::function<void()> toggle, const char* heading_id = nullptr) {
    const auto style = heading_id ? TextStyle::body_strong : TextStyle::body;
    const float width = std::max(1.0f, b.width() - kDisclosureIndent);
    const float h = b.measure_text(label, style, width).height;
    const float top = b.y();
    const float height = std::max(design::size::control_height, std::ceil(h + 8));
    const float cy = top + height / 2;
    Widget row;
    row.kind = Kind::panel;
    row.control = CompactControl::button;
    row.button = ButtonStyle::plain;
    row.id = id;
    row.role = Role::button;
    row.focusable = true;
    row.checked = expanded;
    row.text = label;
    row.name = label + L"，" + T(expanded ? "disclosure.expanded" : "disclosure.collapsed");
    row.action = std::move(toggle);
    row.radius = design::size::control_radius;
    row.rect = D2D1::RectF(b.left(), top, b.left() + b.width(), top + height);
    b.add(std::move(row));
    Widget text;
    text.kind = Kind::text;
    text.style = style;
    text.text = label;
    if (heading_id) {
        text.id = heading_id;
        text.role = Role::heading;
        text.name = label;
    }
    const float left = b.left() + (heading_id ? 0 : kDisclosureIndent);
    text.rect = D2D1::RectF(left, cy - h / 2, left + width, cy + h / 2);
    b.add(std::move(text));
    const float arrow = heading_id ? b.left() + b.width() - 10 : b.left();
    glyph(b, "right", arrow, cy, 10, "textSecondary");
    auto& chevron = b.scene().widgets.back();
    chevron.control = CompactControl::glyph;
    chevron.id = id + ".arrow";
    chevron.tone = "disclosureChevron";
    chevron.checked = expanded;
    b.set_y(top + height);
}

void toggle_item(std::vector<std::string>& opened, const std::string& key) {
    const auto found = std::find(opened.begin(), opened.end(), key);
    if (found == opened.end()) opened.push_back(key);
    else opened.erase(found);
}

void external_link(Builder& b, ViewContext& ctx, const std::string& id, const std::wstring& label,
                   std::string_view url, bool center = false) {
    const float size = 12;
    const float width = std::max(1.0f, b.width() - size - 4);
    const auto dimensions = b.measure_text(label, TextStyle::body, width);
    const float top = b.y();
    const float height = std::max(center ? 24.f : design::size::control_height, dimensions.height + 4);
    const float cy = top + height / 2;
    const bool inline_link = center && ctx.ui.tool == "about" && b.measure_text(label, TextStyle::body, 10000).width <= width;
    const float occupied = std::min(width, inline_link ? std::ceil(dimensions.width) : dimensions.width);
    const float left = b.left() + (center ? (width - occupied) / 2 : 0);
    Widget link;
    link.kind = inline_link ? Kind::button : Kind::panel;
    link.control = inline_link ? CompactControl::link : CompactControl::button;
    link.compact = inline_link;
    link.button = ButtonStyle::link;
    link.id = id;
    link.text = label;
    link.detail = win::widen(url);
    link.name = label == link.detail ? label : label + L"，" + link.detail;
    link.rect = inline_link ? D2D1::RectF(left, top, left + occupied + 4 + size, top + height)
                            : D2D1::RectF(b.left(), top, b.left() + b.width(), top + height);
    link.radius = design::size::control_radius;
    link.role = Role::link;
    link.focusable = true;
    link.action = [&ctx, url = std::string(url)] {
        if (!ctx.app.offline_smoke()) win::open_official_link(url);
    };
    b.add(std::move(link));
    if (!inline_link) {
        Widget text;
        text.kind = Kind::text;
        text.center = center;
        text.text = label;
        text.style = TextStyle::body;
        text.color = "accent";
        text.rect = D2D1::RectF(b.left(), cy - dimensions.height / 2, b.left() + width, cy + dimensions.height / 2);
        b.add(std::move(text));
    }
    glyph(b, "external-link", left + occupied + 4, cy, size, "accent");
    b.set_y(top + height);
}

void link_card(Builder& b, ViewContext& ctx, const char* title, std::initializer_list<const char*> keys) {
    SettingsCard card(b, title, T(title));
    for (const auto* key : keys) {
        const auto link = std::find_if(std::begin(kOfficialLinks), std::end(kOfficialLinks),
            [key](const Link& value) { return std::string_view(value.key) == key; });
        if (link == std::end(kOfficialLinks)) continue;
        auto host = std::string_view(link->url);
        if (const auto protocol = host.find("://"); protocol != host.npos) host.remove_prefix(protocol + 3);
        const auto id = std::string("help.link.") + key;
        CardRow row{id + ".row", "", T(std::string("link.") + key)};
        row.title_role = Role::none;
        row.detail = win::widen(host.substr(0, host.find('/')));
        row.detail_role = Role::none;  // 整行链接的辅助名称已包含完整地址。
        const auto address = win::widen(link->url);
        card.button(row, id, row.title + L"，" + address, [&ctx, url = std::string(link->url)] {
            if (!ctx.app.offline_smoke()) win::open_official_link(url);
        }, "out");
        for (auto& w : b.scene().widgets)
            if (w.id == id) {
                w.role = Role::link;
                w.detail = address;
            }
    }
}

void quick_start(Builder& b, ViewContext& ctx) {
    Builder head(b.scene(), b.canvas(), b.layer(), b.left() + 1, b.width() - 2, b.y());
    head.text(T("help.intro.title"), TextStyle::body_strong, "textPrimary", Role::heading, "help.quickStart");
    b.set_y(std::round(head.y()) + 7);
    b.text(T("help.overview"), TextStyle::body, "textSecondary", Role::text, "help.overview");
    b.gap(12);
    SettingsCard card(b, "help.start");
    const bool open = ctx.ui.help_quick_start_expanded;
    CardRow steps{"help.quickStart.row", "line", T("fluent.help.steps")};
    steps.title_role = Role::none;
    card.button(steps, "help.quickStart.disclosure", steps.title + L"，" + T(open ? "disclosure.expanded" : "disclosure.collapsed"),
        [&ctx] { ctx.ui.help_quick_start_expanded = !ctx.ui.help_quick_start_expanded; ctx.refresh(); }, "down", true, open);
    if (open)
        card.body("help.quickStart.steps", design::size::row_indent, 0, 14, [&](Builder& inner) {
            constexpr std::pair<const char*, const char*> list[] = {
                {"setup.helpNetworkTitle", "setup.helpNetwork"}, {"setup.helpAccountTitle", "setup.helpAccount"},
                {"setup.helpCheckTitle", "setup.helpCheck"}, {"setup.helpMemoryTitle", "setup.helpMemory"},
                {"setup.helpRecoveryTitle", "setup.helpRecovery"}, {"setup.helpWifiTitle", "setup.wifi.body"}
            };
            std::size_t index = 0;
            for (const auto& [title, detail] : list) {
                const auto id = "help.quickStart.step." + std::to_string(index++);
                inner.gap(10);
                inner.text(T(title), TextStyle::body, "textPrimary", Role::heading, id + ".title");
                inner.gap(2);
                inner.text(T(detail), TextStyle::caption, "textSecondary", Role::text, id + ".detail");
            }
        });
}

std::wstring search_key(std::wstring value) {
    std::erase_if(value, [](wchar_t c) {
        return std::iswspace(c) || c == L'-' || c == L'\u2010' || c == L'\u2011' || c == L'\u3000';
    });
    for (auto& ch : value) ch = static_cast<wchar_t>(std::towlower(ch));
    return value;
}

void feedback(Builder& b, ViewContext& ctx);

void faq(Builder& b, ViewContext& ctx, const std::wstring& query) {
    const bool searching = !query.empty();
    const auto& selections = searching ? ctx.ui.collapsed_help_matches : ctx.ui.expanded_help_faq;
    bool found = false;
    {
        const char* title = searching ? "help.search.results" : "help.faqTitle";
        SettingsCard card(b, title, T(title));
        for (const char* key : {"autoLogin", "nonCampus", "dorm", "rejected", "uncertain", "vpn", "wifi",
                                "deviceLimit", "close", "paused", "detach", "privacy", "history", "noInternet",
                                "cooldown", "update", "cleanup", "contact", "official"}) {
            const auto id = std::string("help.faq.") + key;
            const auto question = T(id + ".q");
            const bool selected = std::find(selections.begin(), selections.end(), key) != selections.end();
            const bool expanded = searching ? !selected : selected;
            const auto answer = searching || expanded ? T(id + ".a") : std::wstring{};
            const bool contact = std::string_view(key) == "contact";
            if (searching && search_key(question).find(query) == std::wstring::npos &&
                search_key(answer).find(query) == std::wstring::npos &&
                !(contact && search_key(T("about.feedback.copyEmail") + win::widen(links::kFeedbackEmail)).find(query) != std::wstring::npos))
                continue;
            found = true;
            CardRow row{id + ".row", "", question};
            row.title_role = Role::none;
            card.button(row, id, question + L"，" + T(expanded ? "disclosure.expanded" : "disclosure.collapsed"), [&ctx, key, searching] {
                toggle_item(searching ? ctx.ui.collapsed_help_matches : ctx.ui.expanded_help_faq, key);
                ctx.refresh();
            }, "down", true, expanded);
            if (!expanded) continue;
            const auto top = b.y();
            const auto tint = b.scene().widgets.size();
            card.body(id + ".body", design::size::row_left, 2, 14, [&](Builder& inner) {
                Widget back;
                back.control = CompactControl::card;
                back.tone = "helpAnswer";
                inner.add(std::move(back));
                Builder text(inner.scene(), inner.canvas(), inner.layer(), inner.left(), std::max(1.f, b.width() - design::size::row_left - 40), inner.y());
                text.text(answer, TextStyle::body, "textSecondary", Role::text, id + ".answer");
                if (contact) feedback(text, ctx);
                inner.set_y(text.y());
            });
            b.scene().widgets[tint].rect = D2D1::RectF(b.left(), top, b.left() + b.width(), b.y());
        }
    }
    if (!found)
        b.text(T("help.search.empty"), TextStyle::body, "textSecondary", Role::status, "help.search.empty");
}

void shortcuts(Builder& b) {
    SettingsCard card(b, "help.shortcuts", T("help.shortcuts"));
    constexpr std::pair<const wchar_t*, const char*> entries[] = {
        {L"Ctrl+R / F5", "help.keys.check"}, {L"Ctrl+Shift+R", "help.keys.full"},
        {L"Ctrl+L", "action.login"}, {L"Ctrl+Y / Ctrl+2", "tray.history"}, {L"Ctrl+I", "connection.tile.network"},
        {L"Ctrl+F", "help.keys.search"}, {L"Ctrl+, / Ctrl+3", "nav.settings"}, {L"Ctrl+1", "help.keys.home"},
        {L"Ctrl+W", "help.keys.close"}, {L"Esc", "help.keys.back"}, {L"Ctrl+Q", "help.keys.quit"}
    };
    std::size_t index = 0;
    for (const auto& [keys, label] : entries) {
        CardRow row{"help.keys.row." + std::to_string(index++), "", T(label)};
        row.title_role = Role::text;
        row.spoken = row.title + L"，" + keys;
        row.height = 40;
        card.row(row, card_keys_width(b, keys), std::max(22.f, std::round(b.canvas().line_height(TextStyle::caption)) + 5),
                 [keys = std::wstring(keys)](Builder& end) { card_keys(end, keys); });
    }
}

void plain_license_list(Builder& b, ViewContext& ctx) {
    const auto& docs = license_documents();
    const auto& opened = ctx.ui.expanded_licenses;
    for (const auto& doc : docs) {
        const std::string id = doc.id;
        const bool expanded = std::find(opened.begin(), opened.end(), id) != opened.end();
        disclosure(b, "about.license." + id, doc.title, expanded, [&ctx, id] {
            toggle_item(ctx.ui.expanded_licenses, id);
            ctx.refresh();
        });
        if (!expanded) continue;
        if (doc.text.empty()) {
            b.text(T("about.licenses.unavailable"), TextStyle::caption, "warning", Role::status);
            continue;
        }
        const auto copy_id = "about.license.copy." + id;
        const bool copied = ctx.ui.copied == copy_id;
        const auto copy = T(copied ? "action.copied" : "action.copy");
        button(b, {copy_id, copy, ButtonStyle::secondary, [&ctx, document = &doc, copy_id] {
            if (!ctx.app.offline_smoke() && win::copy_to_clipboard(ctx.hwnd, document->text)) {
                ctx.copied(copy_id);
                ctx.refresh();
            }
        }, "", !ctx.app.offline_smoke()}, button_width(b, T("action.copied")), false, copy + L"，" + doc.title);
        b.gap(8);
        b.text(win::widen(doc.text), TextStyle::caption, "textPrimary", Role::text, "about.license.text." + id);
        b.gap(8);
    }
}

void license_list(Builder& b, ViewContext& ctx) {
    const auto& docs = license_documents();
    const auto label = T("about.licenses.title") + L"，" + F("about.licenses.count", {{"count", std::to_string(docs.size())}});
    if (ctx.ui.tool != "about") {
        disclosure(b, "about.licenses.disclosure", label, ctx.ui.licenses_expanded,
            [&ctx] { ctx.ui.licenses_expanded = !ctx.ui.licenses_expanded; ctx.refresh(); }, "about.licenses");
    }
    if (!ctx.ui.licenses_expanded) return;
    if (ctx.ui.tool != "about") return plain_license_list(b, ctx);
    b.gap(20);
    SettingsCard card(b, "about.licenses", label);
    const auto& opened = ctx.ui.expanded_licenses;
    for (const auto& doc : docs) {
        const std::string id = doc.id;
        const bool expanded = std::find(opened.begin(), opened.end(), id) != opened.end();
        CardRow row{"about.license.row." + id, "", doc.title};
        row.title_role = Role::none;
        card.button(row, "about.license." + id, row.title + L"，" + T(expanded ? "disclosure.expanded" : "disclosure.collapsed"), [&ctx, id] {
            toggle_item(ctx.ui.expanded_licenses, id);
            ctx.refresh();
        }, "down", true, expanded);
        if (!expanded) continue;
        card.body("about.license.body." + id, design::size::row_left, 0, 14, [&](Builder& inner) {
            if (doc.text.empty()) {
                inner.text(T("about.licenses.unavailable"), TextStyle::caption, "warning", Role::status);
                return;
            }
            const auto copy_id = "about.license.copy." + id;
            const bool copied = ctx.ui.copied == copy_id;
            const auto copy = T(copied ? "action.copied" : "action.copy");
            button(inner, {copy_id, copy, ButtonStyle::secondary, [&ctx, document = &doc, copy_id] {
                if (!ctx.app.offline_smoke() && win::copy_to_clipboard(ctx.hwnd, document->text)) {
                    ctx.copied(copy_id);
                    ctx.refresh();
                }
            }, "", !ctx.app.offline_smoke()}, button_width(b, T("action.copied")), false, copy + L"，" + doc.title);
            inner.gap(8);
            inner.text(win::widen(doc.text), TextStyle::caption, "textPrimary", Role::text, "about.license.text." + id);
        });
    }
}

void centered(Builder& b, const char* id, std::wstring label, TextStyle style, Role role = Role::text,
              const char* color = "textSecondary") {
    Widget text;
    text.kind = Kind::text;
    text.id = id;
    text.name = label;
    text.text = std::move(label);
    text.style = style;
    text.role = role;
    text.color = color;
    text.center = true;
    const auto h = b.measure_text(text.text, style, b.width()).height;
    text.rect = D2D1::RectF(b.left(), b.y(), b.left() + b.width(), b.y() + h);
    b.add(std::move(text));
    b.gap(h);
}

void brand(Builder& b, ViewContext& ctx) {
    const bool standalone = ctx.ui.tool == "about";
    const float icon = std::min(b.width(), 72.f);
    glyph(b, "appBrand", b.left() + (b.width() - icon) / 2, b.y() + icon / 2, icon, "textPrimary");
    b.gap(icon + 12);
    auto name = T(standalone ? "app.name" : "about.productName");
    if (!standalone && b.measure_text(name, TextStyle::title, 10000).width > b.width()) {
        const auto split = name.find(L' ');
        if (split != std::wstring::npos) name.replace(split, 1, L"\n");
    }
    centered(b, "about.product", std::move(name), TextStyle::title, Role::heading, "textPrimary");
    b.gap(3);
    centered(b, "about.version", F("about.version", {{"version", kVersion}}), TextStyle::caption);
    b.gap(2);
    auto description = T("about.shortDescription");
    if (b.measure_text(description, TextStyle::caption, 10000).width > b.width())
        description = T("about.shortDescription.narrow");
    centered(b, "about.shortDescription", std::move(description), TextStyle::caption);
    b.gap(9);
    centered(b, "about.author", T("about.developer.description"), TextStyle::caption, Role::text, "textPrimary");
    auto project = standalone ? T("about.project.home") : win::widen(links::kProjectUrl);
    if (standalone && b.measure_text(project, TextStyle::body, 10000).width + 16 > b.width())
        project = T("about.project.short");
    external_link(b, ctx, "about.project", project, links::kProjectUrl, true);
    b.gap(12);
}

void email_button(Builder& b, ViewContext& ctx, float width, bool center) {
    const bool copied = ctx.ui.copied == "about.feedback.copy";
    const auto copy = T(copied ? "action.copied" : "about.feedback.copyEmail");
    button(b, {"about.feedback.copy", copy, ButtonStyle::secondary, [&ctx] {
        if (!ctx.app.offline_smoke() && win::copy_to_clipboard(ctx.hwnd, std::string(links::kFeedbackEmail))) {
            ctx.copied("about.feedback.copy");
            ctx.refresh();
        }
    }, "", !ctx.app.offline_smoke()}, width, center, copy + L"，" + win::widen(links::kFeedbackEmail));
}

void about_actions(Builder& b, ViewContext& ctx) {
    const auto copy_width = button_width(b, T("about.feedback.copyEmail"));
    const auto license = T("about.licenses.short");
    const auto license_width = button_width(b, license);
    const auto license_button = [&](Builder& cell) {
        const auto name = T("about.licenses.title") + L"，" +
            T(ctx.ui.licenses_expanded ? "disclosure.expanded" : "disclosure.collapsed");
        button(cell, {"about.licenses.disclosure", license, ButtonStyle::secondary, [&ctx] {
            ctx.ui.licenses_expanded = !ctx.ui.licenses_expanded;
            ctx.refresh();
        }, ""}, license_width, true, name, ctx.ui.licenses_expanded);
    };
    const float pad = (b.width() - copy_width - license_width - kGap) / 2;
    if (pad < 1) {
        email_button(b, ctx, copy_width, true);
        b.gap(kGap);
        license_button(b);
        return;
    }
    b.row({[](Builder&) {}, [&](Builder& cell) { email_button(cell, ctx, copy_width, true); },
           [](Builder&) {}, license_button}, {pad, copy_width, kGap, license_width}, 0, 1);
}

void feedback(Builder& b, ViewContext& ctx) {
    b.gap(8);
    if (ctx.ui.tool != "help") heading(b, "about.contact.title");
    const auto address = win::widen(links::kFeedbackEmail);
    const auto address_size = b.measure_text(address, TextStyle::body, 10000);
    const float copy_width = button_width(b, T("about.feedback.copyEmail"));
    const bool fits = address_size.width + kGap + copy_width <= b.width();
    b.row({[&](Builder& text) {
        if (fits) text.gap(std::max(0.f, (control_height(b) - address_size.height) / 2));
        text.text(address, TextStyle::body, "textPrimary", Role::text, "about.feedback.email");
    }, [&](Builder& control) {
        email_button(control, ctx, copy_width, false);
    }}, {0, copy_width}, kGap, address_size.width);
    b.gap(6);
    if (ctx.ui.tool != "help") {
        b.text(T("about.feedback.detail"), TextStyle::caption, "textSecondary");
        b.gap(4);
        b.text(T("about.feedback.faultHint"), TextStyle::caption, "textSecondary");
        b.gap(4);
    }
    b.text(T("about.feedback.subject"), TextStyle::caption, "textSecondary", Role::text, "about.feedback.subject");
    disclosure(b, "about.feedback.example", T("about.feedback.exampleTitle"), ctx.ui.feedback_example_expanded,
        [&ctx] { ctx.ui.feedback_example_expanded = !ctx.ui.feedback_example_expanded; ctx.refresh(); });
    if (ctx.ui.feedback_example_expanded)
        b.text(T("about.feedback.example"), TextStyle::caption, "textSecondary", Role::text, "about.feedback.example.body");
}

void storage(Builder& b, ViewContext& ctx) {
    heading(b, "about.storage.title");
    b.text(T("about.storage.body"), TextStyle::caption, "textSecondary");
    b.gap(8);
    button(b, {"about.deleteAccount", T("account.delete"), ButtonStyle::secondary, [&ctx] {
        if (!ctx.app.can_delete_account()) return;
        ctx.ui.account_feedback.clear();
        ctx.open("accountDelete");
    }, "", ctx.app.can_delete_account()});
    if (ctx.ui.account_feedback == "account.deleted") {
        b.gap(4);
        b.text(T("account.deleted"), TextStyle::caption, "success", Role::status);
    }
    b.gap(12);
    b.text(T("uninstall.hint"), TextStyle::caption, "textSecondary");
    b.gap(8);
    button(b, {"about.uninstall", T("uninstall.open"), ButtonStyle::secondary, [&ctx] {
        if (ctx.app.read_only() || ctx.app.offline_smoke()) return;
        ctx.ui.uninstall_feedback = open_uninstaller().error_key;
        ctx.refresh();
    }, "", !ctx.app.read_only() && !ctx.app.offline_smoke()});
    if (!ctx.ui.uninstall_feedback.empty()) {
        b.gap(4);
        b.text(T(ctx.ui.uninstall_feedback), TextStyle::caption, "danger", Role::status);
    }
}

}  // namespace

void build_help_search(Builder& b, ViewContext& ctx) {
    const float top = b.y();
    const float height = control_height(b);
    const float right = b.left() + b.width();
    Widget field;
    field.kind = Kind::field;
    field.rect = D2D1::RectF(b.left(), top, right, top + height);
    field.radius = design::size::control_radius;
    field.compact = true;
    field.id = "help.search";
    field.role = Role::field;
    field.name = T("help.search");
    field.detail = field.name;
    field.focusable = true;
    b.add(std::move(field));
    if (ctx.ui.help_search.empty()) {
        glyph(b, "search", right - 26, top + height / 2, design::size::icon, "textSecondary");
    } else {
        Widget clear;
        clear.kind = Kind::button;
        clear.control = CompactControl::button;
        clear.button = ButtonStyle::plain;
        clear.id = "help.search.clear";
        clear.role = Role::button;
        clear.icon = "x";
        clear.name = T("help.search.clear");
        clear.rect = D2D1::RectF(right - design::size::icon_button - 2, top, right - 2, top + height);
        clear.action = [&ctx] { ctx.open("clearHelpSearch"); };
        clear.focusable = true;
        b.add(std::move(clear));
    }
    b.gap(height);
}

void build_compact_help(Builder& b, ViewContext& ctx, bool include_search) {
    if (include_search) {
        build_help_search(b, ctx);
        b.gap(10);
    }
    // 与固定搜索栏下方的 10 DIP 合计留 16 DIP，搜索与清空时首个标题不跳动。
    b.gap(6);
    const auto query = search_key(ctx.ui.help_search);
    if (!query.empty()) {
        faq(b, ctx, query);
        return;
    }
    quick_start(b, ctx);
    card_gap(b);
    faq(b, ctx, query);
    card_gap(b);
    shortcuts(b);
    card_gap(b);
    link_card(b, ctx, "help.links.account", {"activation", "forgot", "identity", "self"});
    card_gap(b);
    link_card(b, ctx, "help.links.guides", {"teachingGuide", "library", "dormAccount", "dormFAQ"});
    card_gap(b);
    link_card(b, ctx, "help.links.support", {"nc", "download", "contact"});
}

void build_compact_about(Builder& b, ViewContext& ctx) {
    brand(b, ctx);
    if (ctx.ui.tool == "about") about_actions(b, ctx);
    license_list(b, ctx);
    if (ctx.ui.tool == "about") return;
    feedback(b, ctx);
    b.gap(16);
    storage(b, ctx);
}

}  // namespace szu::app

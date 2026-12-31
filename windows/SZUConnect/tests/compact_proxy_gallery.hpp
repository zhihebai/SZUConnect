#pragma once

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

void emit_proxy_gallery(View& view) {
    auto& ui = view.ui;
    auto& app = view.context.app;
    ui.page = Page::settings;
    ui.tool = "settings";
    ui.anchored = false;
    ui.settings_tab = 1;
    view.layout(460, 620);
    view.click("settings.proxyAssistant");
    require(view.opened == "proxyAssistant", "proxy settings action");
    app.open_proxy_assistant();
    ui.page = Page::connection;
    ui.tool = "proxyAssistant";
    ui.proxy_assistant_client = 0;
    ui.proxy_client_picker = false;
    const auto shot = [&](std::string name, std::string anchor = {}, bool dark = false) {
        view.render("gallery-proxy-" + name + "-460", 460, ui.overlays.empty() ? 0.f : 520.f, dark, 192, 1, false, anchor);
    };
    // 提示条：有代理或虚拟网卡时是警示底色，其余是普通底色
    const auto warned = [&] {
        const auto& widgets = view.host.scene.widgets;
        const auto bar = std::find_if(widgets.begin(), widgets.end(), [](const Widget& w) { return w.control == CompactControl::notice; });
        require(bar != widgets.end(), "the direct window opens with one notice");
        const auto icon = std::find_if(widgets.begin(), widgets.end(), [](const Widget& w) {
            return w.control == CompactControl::glyph && (w.icon == "f.info" || w.icon == "f.warn");
        });
        const auto text = view.widget("proxy.intro").rect;
        const auto min_height = std::max(44.f, text.bottom - text.top + 16);
        const auto height = bar->rect.bottom - bar->rect.top;
        require(icon != widgets.end() && icon->rect.right + 12 == text.left &&
                std::abs(icon->rect.top + icon->rect.bottom - text.top - text.bottom) < .1f &&
                height >= min_height - .01f && height < min_height + 1.01f,
                "direct notice centers its glyph alongside the entire message");
        return bar->tone == "warning";
    };
    shot("unknown");
    require(view.widget("proxy.intro").text == T("proxyAssistant.intro"), "unknown tunnel does not rule out interception");
    OfflineProxyGallery::environment(app, false, false);
    shot("start");
    require(view.widget("proxy.intro").text == T("direct.off") &&
            !warned(), "no proxy or tunnel requires no change");
    const auto check_steps = [&] {
        const auto& widgets = view.host.scene.widgets;
        int count = 0;
        for (const auto& w : widgets) {
            if (w.control != CompactControl::step) continue;
            const auto& step = view.widget("proxy.step." + std::to_string(++count));
            const auto center = step.rect.top + view.canvas.line_height(TextStyle::body) / 2;
            require(!step.text.starts_with(std::to_wstring(count) + L". ") &&
                    w.rect.right + 12 == step.rect.left &&
                    std::abs((w.rect.top + w.rect.bottom) / 2 - center) < 1.f,
                "one step marker aligns with the first line even when the instructions wrap");
        }
        require(count == 3, "three direct configuration steps");
    };
    const auto check_rules = [&] {
        check_steps();
        const auto& widgets = view.host.scene.widgets;
        require(std::none_of(widgets.begin(), widgets.end(), [](const Widget& w) { return w.tone == "rulePreview"; }),
            "ordinary copyable rules do not look like pending file edits");
        const auto& first = view.widget("proxy.rule.domain");
        const auto& second = view.widget("proxy.rule.address");
        const auto& domain = view.widget("proxy.rule.domain.value");
        const auto& address = view.widget("proxy.rule.address.value");
        require(first.rect.right - first.rect.left == 32 && first.rect.bottom - first.rect.top == 32 &&
                second.rect.right - second.rect.left == 32 && second.rect.bottom - second.rect.top == 32 &&
                first.rect.bottom <= second.rect.top && domain.rect.bottom <= address.rect.top &&
                domain.rect.right + 8 <= first.rect.left && address.rect.right + 8 <= second.rect.left,
            "wrapped rules keep separate full-size copy targets outside their text");
    };
    check_rules();
    require(view.widget("proxy.rule.domain.value").rect.left == 36 &&
            view.widget("proxy.rule.address").rect.top - view.widget("proxy.rule.domain").rect.top == 34,
        "single-line rules share one compact code block");
    const auto& copy_all = view.widget("proxy.copyRules");
    const auto label = view.canvas.measure(copy_all.text, TextStyle::body, 10000);
    require(copy_all.control == CompactControl::link && copy_all.center && copy_all.rect.right == 439 &&
            copy_all.rect.right - copy_all.rect.left >= label.width + 8 &&
            copy_all.rect.bottom - copy_all.rect.top >= 28 && copy_all.rect.bottom < view.widget("proxy.rule.domain").rect.top,
            "copy-all link keeps its padding and a distinct target above the rule rows");
    require(view.widget("proxy.step.2").rect.top - view.widget("proxy.step.1").rect.top >= 26 &&
            view.widget("proxy.step.3").rect.top - view.widget("proxy.step.2").rect.top >= 47,
            "direct instructions reserve 21 DIP per line plus five DIP between steps");
    view.widget("proxy.done");
    require(!view.host.scene.find("sheet.frame"), "direct uses a dedicated window");
    require(!view.host.scene.find("proxy.footer.status"), "no diagnostic status before the first check");
    OfflineProxyGallery::environment(app, true, false);
    view.render("gallery-proxy-system-460", 460, 530);
    require(view.widget("proxy.intro").text == T("direct.proxy") &&
            warned(), "system proxy guidance");
    view.render("gallery-proxy-system-large-460", 460, 530, false, 192, 1.5f);
    const auto wrapped = view.widget("proxy.intro").rect;
    require(wrapped.bottom - wrapped.top > view.canvas.line_height(TextStyle::body) + 1 && warned(),
            "wrapped large-text notice keeps its icon and text aligned");
    OfflineProxyGallery::environment(app, false, true);
    shot("tunnel", {}, true);
    require(view.widget("proxy.intro").text == T("direct.tunnel") &&
            warned(), "tunnel remains visible on the physical path");
    OfflineProxyGallery::environment(app, false, false);
    for (const auto& [client, name] : std::initializer_list<std::pair<int, const char*>>{
            {3, "generic"}, {5, "party"}, {4, "v2rayn"}, {0, "verge"}, {6, "script"}, {2, "json"}, {1, "yaml"}}) {
        select_direct_format(view.context, client);
        shot(name);
        view.widget("proxy.changeClient");
        if (client == 1 || client == 2 || client == 6) {
            const auto& guide = view.widget("proxy.file.guide");
            require(guide.style == TextStyle::body && guide.color == "textSecondary" &&
                    guide.text == T(client == 6 ? "proxyAssistant.scriptFile" : client == 1 ? "direct.yaml" : "direct.json"),
                    "file guidance uses the secondary lead style for the selected format");
        }
        if (client == 6) {
            check_steps();
            view.widget("proxy.copyScript");
        }
        if (client == 4) {
            check_steps();
            const auto& copy = view.widget("proxy.copyRules");
            const auto& code = view.widget("proxy.rules.json");
            require(copy.control == CompactControl::link && copy.text == T("direct.copy") &&
                    copy.rect.bottom <= code.rect.top && code.style == TextStyle::mono &&
                    code.text == win::widen(proxyassist::v2rayn_rules()) &&
                    !view.host.scene.find("proxy.rule.domain") && !view.host.scene.find("proxy.rule.address"),
                "v2rayN previews its entire clipboard payload under one copy action");
        } else view.hidden("proxy.rules.json");
        if (client == 1) view.widget("compat.copyRules");
        require(ui.proxy_assistant_client == client, "client selection");
    }
    const auto stale = view.widget("proxy.select").action;
    OfflineProxyGallery::preview(app);
    shot("preview");
    view.hidden("proxy.file.guide");
    const auto& preview_widgets = view.host.scene.widgets;
    const auto preview_top = view.widget("proxy.rule.domain.value").rect.top;
    const auto preview_bottom = view.widget("proxy.rule.address.value").rect.bottom;
    require(std::count_if(preview_widgets.begin(), preview_widgets.end(), [&](const Widget& w) {
                return w.tone == "rulePreview" && w.control == CompactControl::card && !w.focusable &&
                       w.rect.top <= preview_top && w.rect.bottom >= preview_bottom;
            }) == 1, "one noninteractive preview tint covers both additions");
    require(view.widget("proxy.save").button == ButtonStyle::primary &&
            view.widget("proxy.abandon").button == ButtonStyle::secondary && !view.host.scene.find("proxy.done") &&
            !view.widget("proxy.save").scrolls &&
            view.widget("proxy.rule.domain.value").color == "success" &&
            view.widget("proxy.rule.address.value").color == "success",
            "configuration preview highlights both additions and its sole write action");
    const auto stale_save = view.widget("proxy.save").action;
    for (const auto* operation : {"restore", "discard"}) {
        const std::string key = std::string("proxy.") + operation;
        view.click(key);
        require(view.opened == (key == "proxy.restore" ? "proxyRestore" : "proxyDiscard"), "backup confirmation");
        ui.begin_confirmation();
        ui.overlays.push_back(view.opened);
        shot(operation);
        const auto frame = view.widget("sheet.frame").rect;
        const auto heading = view.widget("sheet.title").rect;
        require(heading.left == frame.left + 24 && heading.top == frame.top + 22 &&
                std::abs(view.widget("proxy.backup.detail").rect.top - heading.bottom - 10) < .1f,
                "backup confirmations share native dialog margins and heading gap");
        const auto focus = view.host.scene.focus_order();
        require(focus.size() == 2 && focus.front()->id == key + "Cancel" &&
                focus.back()->id == key + "Confirm" && focus.front()->rect.left == focus.back()->rect.right + 8 &&
                !focus.front()->scrolls && !focus.back()->scrolls, "cancel first on the fixed backup action row");
        const auto revision = app.proxy_config_revision();
        const auto old_confirm = focus.back()->action;
        view.click(key + "Cancel");
        require(ui.overlays.empty(), "backup cancellation dismisses its own confirmation");
        old_confirm();
        require(app.proxy_config_revision() == revision && app.proxy_config_has_backup() &&
                app.proxy_config_preview().ready && app.proxy_config_preview().changed,
            "a delayed confirmation after cancellation preserves both the backup and pending preview");
        view.layout(460, 520);
    }
    select_direct_format(view.context, 0);
    const auto previous = app.proxy_config_revision();
    stale(); stale_save();
    require(previous == app.proxy_config_revision() && !app.proxy_config_preview().ready, "stale file actions rejected");
    OfflineProxyGallery::result(app, false);
    shot("pass", "compat.table.campus.direct");
    require(view.widget("compat.verdict").text == T("direct.pass.title"), "both paths reachable");
    OfflineProxyGallery::result(app, true);
    shot("timeout", "compat.table.campus.direct", true);
    require(view.widget("compat.verdict").text == T("direct.only.title"), "system path failure remains visible");
    const auto check_footer = [&] {
        const auto& scene = view.host.scene;
        const auto& pane = scene.layers.front();
        const auto& verdict = view.widget("compat.verdict");
        const auto& note = view.widget("proxy.footer.status");
        const auto& test = view.widget("proxy.test");
        const auto& r = note.rect;
        require(pane.scroll == 0 && verdict.rect.top >= pane.viewport.bottom &&
                pane.viewport.bottom - pane.viewport.top >= 160 && !note.scrolls && !test.scrolls &&
                note.text == verdict.text && note.role == Role::none && verdict.role == Role::status &&
                r.top >= pane.viewport.bottom && r.bottom <= scene.compact_footer_bottom &&
                (r.right + 8 <= test.rect.left || r.bottom + 8 <= test.rect.top) &&
                view.canvas.measure(note.text, note.style, r.right - r.left).height <= r.bottom - r.top + .5f,
                "a result below the fold stays readable by the action without moving focus or duplicating the status node");
    };
    view.render("gallery-proxy-timeout-short", 460, 480);
    check_footer();
    view.render("gallery-proxy-timeout-large", 360, 520, false, 192, 1.5f);
    check_footer();
    view.layout(460, 1800);
    require(!view.host.scene.find("proxy.footer.status"), "a fully visible verdict needs no footer reminder");
    view.render("gallery-proxy-large-360", 360, 520, false, 144, 1.35f, false, "compat.table.campus.direct");
    check_rules();
    ui.tool = "settings";
    ui.page = Page::settings;
    ui.settings_tab = 0;
    ui.begin_confirmation();
    ui.overlays = {"settingsDirty"};
    shot("dirty");
    view.click("settings.dirty.cancel");
    require(ui.overlays.empty(), "cancel preserves edits");
}

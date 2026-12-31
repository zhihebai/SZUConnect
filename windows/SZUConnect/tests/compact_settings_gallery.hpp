#pragma once

#include <algorithm>
#include <cmath>
#include <string>

static_assert(compact_menu_info_anchor("records.filter", "records"));
static_assert(compact_menu_info_anchor("records.export", "recordDiagnostics"));
static_assert(compact_menu_info_anchor("network.more", "proxyModes"));
static_assert(compact_menu_info_anchor("network.more", "probe"));
static_assert(!compact_menu_info_anchor("records.filter", "probe"));
static_assert(compact_menu_info_anchor("records.export", "records"));
static_assert(!compact_menu_info_anchor("network.more", "recordDiagnostics"));
static_assert(!compact_menu_info_anchor("settings.proxyAssistant", "proxyModes"));

void emit_settings_menus(View& owner, Services& services) {
    View view(owner.context.app, owner.context.hwnd, owner.imaging, owner.output);
    view.ui.page = Page::settings;
    view.ui.tool = "settings";
    view.ui.anchored = false;
    view.layout(460, 430);
    require(view.context.app.offline_smoke(), "isolated settings menu host");
    const auto capture = [&](const std::string& key, const std::string& name) {
        bool captured = false;
        struct Reset {
            ~Reset() { set_settings_menu_capture({}); }
        } reset;
        set_settings_menu_capture([&](HMENU menu) {
            menu_evidence::capture(view, menu, name);
            captured = true;
        });
        view.click(key);
        require(captured && view.opened.empty(), "previewed menu without dispatch " + key);
    };
    capture("guard.area", "menu-settings-area");
    capture("memory.manage." + services.id, "menu-settings-network");
    capture(std::string("memory.manage.") + kGuardLegacyId, "menu-settings-network-legacy");
    view.click("settings.tab.1");
    view.layout(460, 530);
    capture("probe.mode", "menu-settings-probe");
    capture("internet.presets", "menu-settings-sites");
    view.click("settings.tab.2");
    view.layout(460, 558);
    capture("appearance", "menu-settings-appearance");
}

void emit_info_gallery(View& view, const std::string& topic) {
    stage = "info popover " + topic;
    const auto title = T("info." + topic + ".title");
    const auto body = T("info." + topic + ".body");
    require(!title.empty() && !body.empty() && translated_text(title) && translated_text(body),
        "translated popover content");
    constexpr float dpi = 192, width = 360;
    auto& canvas = view.canvas;
    canvas.set_dpi(dpi);
    canvas.set_text_scale(1);
    InfoPopover info(view.host.window);
    require(info.layout_for_testing(title, body, dpi, width, 0), "offscreen popover layout");
    const auto height = info.height_for_testing();
    const auto& scene = info.host_scene();
    const auto& layer = scene.layers.front();
    require(scene.find("info.title") && scene.find("info.close") && scene.find("info.body") &&
            layer.content_height <= layer.viewport.bottom - layer.viewport.top + .5f, "full popover text fits");
    const auto* heading = scene.find("info.title");
    const auto* text = scene.find("info.body");
    require(text->live && text->text == body && text->rect.left == heading->rect.left &&
            text->rect.left == 48 && heading->rect.right + 8 <= scene.find("info.close")->rect.left &&
            text->rect.bottom + 16 <= height + .01f, "info column and accessible explanation fit beside the close target");
    float bottom = 0;
    for (const auto& w : scene.widgets) {
        if (w.kind != Kind::text || !w.scrolls) continue;
        require(w.role == Role::none && w.rect.left == text->rect.left && w.rect.right <= text->rect.right &&
                (bottom == 0 || w.rect.top >= bottom + 9.99f), "one visual paragraph per block, without duplicate speech");
        bottom = w.rect.bottom;
    }
    require(bottom == text->rect.bottom, "last paragraph remains readable");
    ComPtr<IWICBitmap> image;
    checked(view.imaging->CreateBitmap(static_cast<UINT>(width * 2), static_cast<UINT>(height * 2),
        GUID_WICPixelFormat32bppBGR, WICBitmapCacheOnLoad, &image), "popover bitmap");
    require(canvas.attach_bitmap(view.host.window, dpi, image.Get()) && canvas.begin(), "popover bitmap target");
    info.paint_for_testing(canvas);
    require(canvas.end(), "paint isolated popover");
    ++frames;
    write_png(view.imaging, image.Get(), view.output / ("gallery-info-" + topic + ".png"));
}

void emit_settings_gallery(View& view, Services& services) {
    auto& ui = view.ui;
    auto& app = view.context.app;
    const int probes = services.probes, system = services.system_probes;
    require(app.offline_smoke() && !view.output.empty() && app.website_targets().empty(), "isolated settings gallery");
    ui.tool = "settings";
    ui.page = Page::settings;
    ui.anchored = false;
    const auto show = [&](const std::string& name, const std::string& anchor = {}, float scale = 1, bool dark = false) {
        view.render("gallery-settings-" + name + "-460", 460, anchor.empty() ? 0.f : 430.f, dark, 192, scale, false, anchor);
    };
    const auto choose = [&](const char* id, UINT command) {
        set_settings_menu_selection(command);
        view.click(id);
    };
    show("login");
    view.click("account.change");
    show("login-edit");
    view.click("account.discard");
    view.layout(460, 500);
    view.click("wifi.autoJoin");
    show("wifi-find");
    require(view.widget("wifi.autoJoin").checked && !view.widget("wifi.powerOn").checked,
        "search does not grant permission to turn on Wi-Fi");
    view.click("wifi.powerOn");
    show("wifi-power");
    require(view.widget("wifi.powerOn").checked, "the power permission is explicit");
    const auto manage = "memory.manage." + services.id;
    choose(manage.c_str(), 5);
    show("wifi-no-target");
    require(app.wifi_selection_required() && view.widget("wifi.selection.detail").role == Role::status,
        "a warning explains when all eligible networks are excluded");
    choose(manage.c_str(), 5);
    view.layout(460, 430);
    const auto stale = view.widget("wifi.powerOn").action;
    view.click("wifi.autoJoin");
    view.layout(460, 430);
    require(!view.host.scene.find("wifi.powerOn") && !app.wifi_preferences().power_on,
        "disabling search hides and revokes radio permission");
    view.click("wifi.autoJoin");
    view.layout(460, 430);
    stale();
    require(!view.widget("wifi.powerOn").checked && !app.wifi_preferences().power_on,
        "re-enabling search cannot restore a previous grant");
    view.click("wifi.autoJoin");
    view.layout(460, 430);
    view.click("settings.tab.1");
    show("detection-quick");
    require(!view.host.scene.find("internet.strategy"), "no website route without websites");
    choose("internet.presets", 1);
    view.layout(460, 430);
    choose("internet.presets", 2);
    show("websites-presets");
    require(!view.widget("internet.enabled.website-1").checked && !view.widget("internet.enabled.website-2").checked,
        "adding presets does not start any checks");
    view.click("internet.enabled.website-1");
    view.layout(460, 430);
    ui.internet_url = L"https://library.example/";
    view.layout(460, 500);
    view.click("internet.add");
    show("websites-custom");
    require(view.widget("probe.mode").text == T("fluent.mode.complete") && view.widget("internet.enabled.website-3").checked &&
            view.widget("internet.strategy").text == T("settings.form.system"), "manual sites use full checks and the default system route");
    choose("probe.mode", 1);
    show("websites-quick");
    require(view.widget("internet.presets.detail").text == T("internet.quickSkips"), "quick check scope is explicit");
    choose("probe.mode", 2);
    view.layout(460, 430);
    choose("internet.strategy", 2);
    show("websites-direct");
    require(view.widget("internet.strategy").text == T("settings.access.direct") && !app.website_follow_system_proxy() &&
            view.widget("internet.strategy.scope").text.find(T("website.strategy.direct.detail")) != std::wstring::npos,
        "bypass is limited to selected sites");
    show("websites-large", "home.websites", 1.5f);
    show("access-large", "internet.strategy.heading", 1.5f, true);
    view.click("settings.proxyAssistant");
    require(view.opened == "proxyAssistant", "proxy setup entry");
    view.opened.clear();
    ui.internet_url = L"https://library.example/";
    view.layout(460, 500);
    view.click("internet.add");
    show("websites-duplicate");
    require(!view.widget("internet.error").text.empty() && app.website_targets().size() == 3, "duplicate preserves targets");
    ui.internet_url.clear();
    ui.internet_error.clear();
    view.click("settings.tab.2");
    const auto check_replay = [&] {
        const auto& replay = view.widget("settings.tutorial");
        const auto& label = view.widget("settings.tutorial.label");
        const auto& help = view.widget("settings.help");
        const auto finish = T("guide.finish.body");
        require(finish.find(T("tutorial.finish")) != finish.npos && finish.find(replay.name) != finish.npos,
                "the final guide names its actual button and names the direct settings path");
        require(replay.first && !help.first && replay.role == Role::button && replay.enabled && replay.focusable &&
                replay.control == CompactControl::row_button && replay.name == T("fluent.help.beginner") &&
                replay.name == label.text && label.color == "textPrimary" && help.name == T("fluent.help") &&
                replay.rect.left == help.rect.left && replay.rect.right == help.rect.right &&
                replay.rect.bottom == help.rect.top && replay.rect.bottom - replay.rect.top >= 48 &&
                label.rect.top >= replay.rect.top && label.rect.bottom <= replay.rect.bottom,
                "tutorial uses the first accessible full-width settings row before help");
    };
    show("general");
    check_replay();
    const auto replay = view.widget("settings.tutorial").action;
    ui.tutorial_step = guide_step("finish");
    ui.overlays.push_back("accountDelete");
    replay();
    require(view.opened.empty() && ui.tutorial_step == guide_step("finish"), "a stale replay cannot replace a confirmation");
    ui.overlays.clear();
    view.click("settings.tutorial");
    require(view.opened == "tutorial" && ui.tutorial_step == 1, "general opens the guide at the first step");
    view.opened.clear();
    choose("appearance", 3);
    show("general-dark", {}, 1, true);
    check_replay();
    require(view.widget("appearance").text == T("settings.appearance.dark") && !view.widget("settings.uninstall").enabled &&
            !view.widget("settings.updates.check").enabled, "no online integrations during gallery rendering");
    choose("appearance", 2);
    show("general-appearance", "settings.launch", 1.5f);
    show("general-data", "settings.tutorial", 1.5f);
    check_replay();
    for (const auto* topic : {"area", "probe", "websiteStrategy", "memory", "records", "recordDiagnostics", "networkComparison", "proxyModes",
                              "addressResolution", "networkSharing"})
        emit_info_gallery(view, topic);
    require(probes == services.probes && system == services.system_probes && !services.system_sites && !services.direct_sites &&
            !services.save_attempts && !services.erase_attempts && !services.launch_attempts &&
            !services.evidence().fake_auth_submissions && !services.evidence().fake_wifi_calls,
        "gallery never connects, submits, changes credentials or touches startup");
}

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <string>
#include <utility>

void compact_disclosure_checks(View& source) {
    stage = "disclosures on the settings, help and about surfaces";
    View view(source.context.app, source.host.window, source.imaging, source.output);
    auto& scene = view.host.scene;
    WidgetMotion travel;
    const auto layout = [&](double now, bool same) {
        view.layout(view.ui.tool == "about" ? 320.f : 460.f, 600);
        std::map<std::string, std::pair<float, float>> spots;
        for (const auto& w : scene.widgets) if (!w.anchor.empty()) {
            auto [i, added] = spots.try_emplace(w.anchor, w.rect.top, w.rect.bottom);
            if (!added) {
                i->second.first = std::min(i->second.first, w.rect.top);
                i->second.second = std::max(i->second.second, w.rect.bottom);
            }
        }
        for (const auto& [key, box] : spots) travel.place(key, box.first, box.second);
        travel.settle(now, true, same);
    };
    const auto draw = [&](double now) {
        travel.begin(now, true);
        for (auto& w : scene.widgets) {
            w.look = {};
            travel.follow(w.anchor, w.look, w.control == CompactControl::card);
        }
        return travel.end();
    };
    view.ui.anchored = false;
    view.ui.tool = "settings";
    view.ui.page = Page::settings;
    layout(0, false);
    view.click("settings.guard.disclosure");
    layout(1, true);
    require(draw(1) && !view.widget("status.campusVerification").look.readable(
                view.widget("status.campusVerification").rect.bottom), "guard text waits for space in the card");
    require(!draw(1.4) && view.widget("status.campusVerification").look.readable(
                view.widget("status.campusVerification").rect.bottom), "guard text finishes without a lingering clock");
    view.click("settings.guard.disclosure");
    layout(2, true);
    view.hidden("status.campusVerification");

    view.ui = {};
    view.ui.compact = true;
    view.ui.tool = "help";
    layout(3, false);
    const float start = view.widget("help.faqTitle").rect.top;
    const float row_start = view.widget("help.faq.autoLogin").rect.top;
    view.click("help.quickStart.disclosure");
    layout(4, true);
    const auto& heading = view.widget("help.faqTitle");
    const auto& first = view.widget("help.faq.autoLogin");
    require(draw(4), "opening quick start moves the FAQ group");
    require(std::abs(heading.rect.top + heading.look.dy - start) < .05f &&
            std::abs(first.rect.top + first.look.dy - row_start) < .05f,
            "FAQ heading and first row start at their original positions");
    require(heading.look.dy == first.look.dy && heading.rect.top - first.rect.top == start - row_start,
            "FAQ heading keeps its spacing to the first row, offsets " +
            std::to_string(heading.look.dy) + "/" + std::to_string(first.look.dy));
    require(draw(4.09) && heading.look.dy < 0 && heading.look.dy == first.look.dy &&
            heading.rect.top + heading.look.dy > start, "FAQ heading follows its group during expansion");

    view.ui.help_search = L"邮箱";
    view.ui.collapsed_help_matches = {"contact"};
    layout(5, false);
    view.click("help.faq.contact");
    layout(6, true);
    require(draw(6), "opening a nested feedback answer");
    const auto example = view.host.node("about.feedback.example");
    auto invoke = pattern<IInvokeProvider>(example.Get(), UIA_InvokePatternId);
    UiaRect bounds{};
    checked(example->get_BoundingRectangle(&bounds), "initial feedback action bounds");
    require(bounds.height == 0 && FAILED(invoke->Invoke()) && view.host.pending.empty(),
            "a tucked-away feedback action cannot be invoked by a retained node");
    require(!draw(6.5), "feedback expansion settles");
    checked(example->get_BoundingRectangle(&bounds), "revealed feedback action bounds");
    require(bounds.height > 0 && SUCCEEDED(invoke->Invoke()) && view.host.pending == "about.feedback.example",
            "the same provider becomes actionable when the complete button fits");
    view.click("about.feedback.example");
    layout(7, true);
    require(view.widget("about.feedback.example.arrow").checked &&
            view.widget("about.feedback.example.body").anchor == "help.faq.contact.body",
            "the inner disclosure arrow and example retain the answer hierarchy");
    view.click("help.faq.contact");
    layout(7.1, true);
    require(FAILED(invoke->Invoke()), "a removed answer no longer has an active command");

    view.ui = {};
    view.ui.compact = true;
    view.ui.tool = "about";
    view.ui.licenses_expanded = true;
    layout(8, false);
    const std::string id = license_documents().front().id;
    view.click("about.license." + id);
    layout(9, true);
    const auto& license = view.widget("about.license.text." + id);
    require(draw(9.07) && license.look.clip_bottom > license.rect.top && license.look.clip_bottom < license.rect.bottom,
            "a long license is clipped to available height without a new text layout");
    view.click("about.license." + id);
    layout(9.08, true);
    view.hidden("about.license.copy." + id);
}

void compact_guide_checks(View& view, Services& services) {
    auto& ui = view.ui;
    auto& ctx = view.context;
    const auto old_ui = ui;
    const auto old_close = ctx.close;
    const auto old_opened = view.opened;
    const int probes = services.probes, system = services.system_probes;
    const int saves = services.save_attempts, erases = services.erase_attempts, launches = services.launch_attempts;
    require(ctx.app.offline_smoke() && ctx.app.settings().tutorial == "none", "new guide preference in fake storage");
    compact_disclosure_checks(view);
    int closes = 0;
    ctx.close = [&] { ++closes; ui.tutorial_visible = false; };
    const auto open = [&] {
        ui = {};
        ui.compact = ui.tutorial_visible = true;
        ui.tutorial_step = 1;
        ui.tutorial_entered_at = AppController::wall_now();
        focus_tutorial(ctx);
        view.layout(500, 560);
        view.note();
    };
    stage = "guide exit and stale actions";
    open();
    view.click("tutorial.next");
    view.layout(500, 560);
    view.note();
    const auto next = view.widget("tutorial.next").action;
    const auto close = view.widget("tutorial.close").action;
    ui.overlays.push_back("help");
    next();
    close();
    require(ui.tutorial_visible && ui.tutorial_step == 2 && !closes, "a guide cannot supersede a modal");
    ui.overlays.clear();
    view.click("tutorial.close");
    next();
    require(closes == 1 && !ui.tutorial_visible && ui.tutorial_step == 2 && ctx.app.settings().tutorial == "skipped",
            "closing mid-guide marks it skipped and discards stale navigation");

    open();
    close();
    require(ui.tutorial_visible && ui.tutorial_step == 1 && closes == 1, "reopening begins at the first step");
    view.click("tutorial.next");
    view.layout(500, 560);
    view.note();
    view.click("tutorial.back");
    require(ui.tutorial_step == 1 && ui.page == Page::connection, "back returns to the welcome step");
    static constexpr std::array targets{
        "", "home.signal", "home.signal", "status.headline", "records.filter", "home.network", "compact.more",
        "home.account", "guard.area", "guard.memory", "settings.automatic", "wifi.autoJoin",
        "probe.mode", "home.websites", "settings.proxyAssistant", "appearance", "settings.launch",
        "settings.taskbar", "settings.updates.auto", ""};
    static_assert(targets.size() == kGuideSteps.size());
    for (std::size_t i = 0; i != targets.size(); ++i) {
        stage = std::string("guide ") + kGuideSteps[i];
        require(ui.tutorial_visible && ui.tutorial_step == static_cast<int>(i + 1), "sequential guide position");
        view.layout(500, 560);
        if (i == 0) view.hidden("tutorial.target");
        else view.widget("tutorial.target");
        view.hidden("tutorial.coach.title");
        view.note();
        if (ui.tutorial_step == guide_step("marks"))
            for (const char* sample : {"online", "busy", "idle", "disconnected", "attention", "collapse"})
                require(view.widget(std::string("guide.symbol.") + sample).icon == std::string("tray.") + sample, "tray legend");
        const auto& title = view.widget("tutorial.coach.title").text;
        require(!title.empty() && title.find_first_of(L"0123456789") != 0,
                "each guide step relies on its single progress indicator");
        if (targets[i][0]) {
            view.click("tutorial.focus");
            if (ui.tutorial_step == guide_step("memory")) view.render("daily-guide-memory-500", 500, 560);
            else view.layout(500, 560);
            view.widget(targets[i]);
            require(ui.tutorial_step == static_cast<int>(i + 1), "focus keeps the current step");
            view.note();
        }
        view.click("tutorial.next");
    }
    require(!ui.tutorial_visible && closes == 2 && ctx.app.settings().tutorial == "completed", "guide completes once");
    open();
    view.click("tutorial.close");
    require(closes == 3 && ctx.app.settings().tutorial == "completed", "closing a replay preserves completion");
    require(services.probes == probes && services.system_probes == system && services.save_attempts == saves &&
            services.erase_attempts == erases && services.launch_attempts == launches &&
            !services.evidence().fake_auth_submissions && !services.evidence().fake_wifi_calls,
            "the guide never runs account, network or startup actions");
    ctx.close = old_close;
    ui = old_ui;
    view.opened = old_opened;
}

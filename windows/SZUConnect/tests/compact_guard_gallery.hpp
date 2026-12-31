#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

constexpr char kGuardLegacyId[] = "87654321";

void prepare_guard_gallery(Services& fake) {
    NetworkMemory memory("00112233445566778899aabbccddeeff");
    const auto now = AppController::wall_now();
    auto other = fake.wifi().descriptor;
    other.raw = {{"gw", "02:00:00:00:00:77"}, {"gwip", "192.0.2.129"}, {"net", "192.0.2.128/25"}};
    memory.remember(fake.wifi().descriptor, "teaching", true, false, now, fake.id);
    memory.remember(other, "teaching", true, false, now - 3600, kGuardLegacyId);
    NetworkLabels labels;
    labels.update_automatic(fake.id, fake.label());
    labels.update_automatic(kGuardLegacyId, {"SZU_WLAN", "wifi", std::nullopt, false});
    fake.files[L"network-memory.json"] = memory.encode();
    fake.files[L"network-labels.json"] = labels.encode();
}

void emit_control_materials(View& view, bool dark, bool contrast = false) {
    stage = contrast ? "gallery-controls-system" : dark ? "gallery-controls-dark" : "gallery-controls-light";
    constexpr UINT width = 432, height = 432, scale = 2;
    ComPtr<IWICBitmap> image;
    checked(view.imaging->CreateBitmap(width * scale, height * scale, GUID_WICPixelFormat32bppBGR,
        WICBitmapCacheOnLoad, &image), "control bitmap");
    auto& canvas = view.canvas;
    canvas.set_text_scale(1);
    require(canvas.attach_bitmap(view.host.window, 96.f * scale, image.Get()) && canvas.begin(), "control target");
    const auto palette = make_palette(dark, contrast);
    using design::State;
    constexpr std::array states{State::rest, State::hover, State::press, State::disabled};
    // Exercise the same dispatch used by the panel, including the text and glyph as one control.
    Scene scene;
    for (std::size_t i = 0; i < states.size(); ++i) {
        const float x = 16 + 104.f * static_cast<float>(i);
        const design::Feel feel(states[i]);
        const auto add = [&](const char* id, D2D1_RECT_F rect) -> Widget& {
            auto& w = scene.widgets.emplace_back();
            w.id = id;
            w.rect = rect;
            w.kind = Kind::button;
            w.control = CompactControl::button;
            w.button = ButtonStyle::plain;
            w.style = TextStyle::caption;
            w.color = "textSecondary";
            w.scrolls = false;
            w.enabled = feel.enabled;
            w.look.sampled = true;
            w.look.hover = feel.hover;
            w.look.press = feel.press;
            return w;
        };
        auto& time = add("home.refresh", D2D1::RectF(x, 352, x + 88, 384));
        time.text = T("compact.state.justNow");
        time.icon = "refresh";
        add("home.station.campus", D2D1::RectF(x, 392, x + 40, 409)).text = T("compact.home.campus");
        auto& close = add("settings.close", D2D1::RectF(x + 42, 384, x + 88, 416));
        close.group = "caption";
        close.icon = "x";
    }
    paint(canvas, palette, scene, {}, width, height, 0, palette.background);
    auto& kit = canvas.kit(palette);
    const auto colors = kit.colors();
    WidgetMotion travel;
    const auto sample = [&](double time, bool on, bool animate) {
        WidgetLook look;
        travel.begin(time, animate);
        travel.feel("sample", on, false, on ? 1. : 0., look);
        travel.end();
        return look;
    };
    sample(0, false, true);
    const auto first = sample(0, true, true);
    require(first.sampled && first.hover == 0 && first.knob_on == 0 && first.on_color == 0,
            "first hover frame preserves the actual zero progress");
    const auto halfway = sample(.0415, true, true);
    require(halfway.hover > .80f && halfway.hover < .81f && halfway.knob_hover < halfway.hover,
            "material responds along the CSS ease curve before the thumb reaches hover size");
    for (std::size_t i = 0; i < states.size(); ++i) {
        const float x = 16 + 104.f * static_cast<float>(i);
        const auto state = states[i];
        kit.button({x, 16, 88, 32}, T("action.save"), design::Fill::accent, state);
        kit.button({x, 60, 88, 32}, T("action.cancel"), design::Fill::standard, state);
        kit.combo({x, 104, 88, 32}, T("settings.form.auto"), state);
        kit.field({x, 148, 88, 32}, L"", T("account.accountLabel"), i == 1, i == 2, false, state);
        kit.icon_button({x, 192, 32, 32}, "eye", state);
        kit.toggle(x + 44, 198, 1, state);
        kit.toggle(x + 44, 236, 0, state);
        const design::Rect row{x, 266, 88, 36};
        kit.card(row);
        kit.card_row(row, state, true, true);
        kit.check(x + 10, 274, 1, state);
        kit.check(x + 54, 274, 0, state);
        const auto look = i == 0 ? first : sample(static_cast<double>(i) / 12, true, !contrast);
        if (i == 1 && !contrast)
            require(look.on_color == 1 && look.knob_on > .8 && look.knob_on < 1 &&
                    look.knob_hover > 0 && look.knob_hover < 1,
                    "switch finishes colour before thumb growth and travel");
        kit.toggle(x + 24, 316, look.knob_on, State::rest, look.on_color);
    }
    sample(1, false, true);
    const auto closing = sample(1.04, false, true);
    const auto reversed = sample(1.04, true, true);
    require(closing.on_color > 0 && closing.on_color < 1 &&
            std::abs(closing.on_color - reversed.on_color) < 1e-6 &&
            std::abs(closing.knob_on - reversed.knob_on) < 1e-6 &&
            std::abs(closing.knob_hover - reversed.knob_hover) < 1e-6,
            "reversal continues from the current switch colours, size and position");
    const auto quiet = sample(1.05, false, false);
    require(quiet.on_color == 0 && quiet.knob_on == 0 && quiet.knob_hover == 0,
            "reduced motion settles all switch channels immediately");
    kit.focus_ring({16, 60, 88, 32});
    canvas.set_text_scale(2);
    auto& enlarged = canvas.kit(palette);
    for (int n = 1; n <= 3; ++n) enlarged.step(22 + 104.f * static_cast<float>(n - 1), 236, n);
    require(canvas.end(), "paint native controls");
    canvas.set_text_scale(1);
    const auto pixel = [&](int x, int y) {
        WICRect rect{x * 2, y * 2, 1, 1};
        BYTE bgr[4]{};
        checked(image->CopyPixels(&rect, 4, 4, bgr), "sample control material");
        return RGB(bgr[2], bgr[1], bgr[0]);
    };
    const auto matches = [&](int x, int y, std::uint32_t rgba) {
        const auto actual = pixel(x, y);
        return std::abs(int(GetRValue(actual)) - int((rgba >> 24) & 255)) <= 1 &&
               std::abs(int(GetGValue(actual)) - int((rgba >> 16) & 255)) <= 1 &&
               std::abs(int(GetBValue(actual)) - int((rgba >> 8) & 255)) <= 1;
    };
    require(matches(62, 388, colors.window) && matches(166, 388, contrast ? colors.accent : 0xC42B1CFFu) &&
            matches(270, 388, contrast ? colors.accent : 0xB3271CFFu) && matches(374, 388, colors.window),
            "caption feedback uses the pressed red or system highlight without blending the desktop through it");
    if (contrast) {
        require(matches(24, 24, colors.accent) && matches(128, 68, colors.accent) &&
                matches(24, 68, colors.button) && matches(24, 148, colors.field_edge) &&
                matches(128, 179, colors.accent) && matches(13, 76, colors.focus),
                "high contrast uses system colours for active, outlined and focused controls");
        ++frames;
        write_png(view.imaging, image.Get(), view.output / (stage + ".png"));
        return;
    }
    require(matches(24, 24, colors.accent) && matches(128, 24, colors.accent_hover) &&
            matches(232, 24, colors.accent_press) && !matches(336, 24, colors.accent),
            "primary action distinguishes rest, hover, press and disabled");
    require(matches(128, 178, colors.accent) && matches(128, 179, colors.accent) &&
            matches(232, 178, colors.bad_text) && matches(232, 179, colors.bad_text) &&
            matches(128, 177, design::field_background(colors, true)) &&
            matches(24, 178, design::field_background(colors, false)),
            "focus and error stripes are two DIP and field interiors match native EDIT backgrounds");
    require(pixel(13, 76) != pixel(12, 76) && pixel(14, 76) != pixel(15, 76),
            "keyboard focus has a two-DIP outline and one-DIP inner separator");
    const auto muted = design::blend(colors.window, 0x808080FFu, .35);
    require(matches(382, 208, muted) && matches(402, 246, colors.window),
            "disabled switches retain a neutral on track and transparent off track");
    require(matches(150, 326, colors.accent) && matches(172, 326, colors.on_accent),
            "after 83ms the thumb contrasts with the track even while moving");
    const auto over = [](std::uint32_t surface, std::uint32_t tint) {
        return design::blend(surface, tint | 255u, (tint & 255u) / 255.);
    };
    require(matches(24, 179, over(design::field_background(colors, false), colors.field_edge_bottom)) &&
            matches(336, 179, over(design::field_background(colors, false), colors.field_edge_bottom)),
            "idle and disabled fields share one bottom edge, with no extra rim colour");
    const auto disabled_shade = std::abs(int(GetRValue(pixel(336, 24))) - int(GetRValue(pixel(336, 12))));
    require(disabled_shade >= 8 && disabled_shade <= 32,
            "disabled primary action stays visible without becoming a solid grey block");
    require(matches(36, 408, colors.window) && matches(140, 408, over(colors.window, colors.text3)) &&
            matches(244, 408, over(colors.window, colors.text3)) && matches(348, 408, colors.window),
            "only an active station link shows an underline");
    const auto ink_contrast = [&](int column, int from, int to) {
        const int x = 16 + column * 104;
        const int background = GetRValue(pixel(x + 6, 368));
        WICRect area{(x + from) * 2, 361 * 2, (to - from) * 2, 14 * 2};
        std::vector<BYTE> pixels(static_cast<std::size_t>(area.Width * area.Height * 4));
        checked(image->CopyPixels(&area, area.Width * 4, static_cast<UINT>(pixels.size()), pixels.data()),
                "read refresh control");
        int strongest = 0;
        for (std::size_t i = 2; i < pixels.size(); i += 4)
            strongest = std::max(strongest, std::abs(int(pixels[i]) - background));
        return strongest;
    };
    require(ink_contrast(1, 20, 46) > ink_contrast(0, 20, 46) + 10 &&
            ink_contrast(1, 52, 68) > ink_contrast(0, 52, 68) + 10,
            "refresh time and icon both gain contrast on hover");
    require(matches(83, 208, colors.accent) && matches(188, 208, colors.on_accent) &&
            matches(289, 208, colors.on_accent) && matches(304, 208, colors.on_accent) &&
            matches(287, 208, colors.accent_hover) && matches(306, 208, colors.accent_hover),
            "the checked thumb grows and stretches toward the off side without leaving the track");
    const auto card = over(colors.window, colors.card);
    const auto hover = design::blend(colors.button_hover & 0xFFFFFF00u, colors.button_hover, .55);
    const auto press = design::blend(colors.button_press & 0xFFFFFF00u, colors.button_press, .75);
    require(matches(60, 284, card) && matches(164, 284, over(card, hover)) &&
            matches(268, 284, over(card, press)) && matches(372, 284, card) &&
            matches(136, 196, over(colors.window, hover)) && matches(240, 196, over(colors.window, press)),
            "row and icon feedback keep their own underlying surface visible");
    require(std::abs(int(GetRValue(pixel(60, 284))) - int(GetRValue(pixel(164, 284)))) >= 6 &&
            std::abs(int(GetRValue(pixel(164, 284))) - int(GetRValue(pixel(268, 284)))) >= 4,
            "card hover is distinguishable from both rest and press in each theme");
    require(matches(128, 177, dark ? 0x1E1E1EFFu : 0xF9F9F9FFu) &&
            matches(24, 178, over(colors.flyout, colors.field)), "field fill follows its panel surface");
    require(pixel(232, 47) == pixel(232, 16) && pixel(232, 91) == pixel(232, 60),
            "pressed buttons have one even edge at the top and bottom");
    require(pixel(24, 16) == pixel(24, 47) && pixel(24, 104) == pixel(24, 135),
            "accent and combo controls have no extra lower shadow");
    ++frames;
    write_png(view.imaging, image.Get(), view.output / (stage + ".png"));
}

void emit_guard_gallery(View& view, Services& services) {
    emit_control_materials(view, false);
    emit_control_materials(view, true);
    emit_control_materials(view, false, true);
    stage = "guard gallery";
    auto& app = view.context.app;
    auto& ui = view.ui;
    require(app.offline_smoke() && app.current_network_record_id() == services.id &&
            app.can_edit_wifi_name(kGuardLegacyId) && app.remembered_networks().size() == 2,
        "guard gallery uses a current and a legacy Wi-Fi fixture");
    ui.page = Page::settings;
    ui.anchored = false;
    ui.tool = "settings";
    const auto sheet = [&](const char* name, const char* frame) {
        ui.begin_confirmation();
        ui.overlays.emplace_back(name);
        view.render(std::string("gallery-") + frame + "-460", 460, 430);
    };
    ui.settings_tab = 2;
    view.layout(460, 430);
    view.click("settings.deleteAccount");
    require(view.opened == "accountDelete", "delete button opens confirmation");
    sheet("accountDelete", "account-delete");
    require(view.widget("account.deleteConfirm").enabled, "saved fixture can be removed after confirmation");
    view.click("account.deleteCancel");
    require(!services.erase_attempts && app.snapshot().has_saved, "cancel preserves the saved fixture");

    ui.settings_tab = 0;
    for (bool wifi : {false, true}) {
        const std::string id = wifi ? kGuardLegacyId : services.id;
        ui.begin_network_edit(id, wifi, win::widen(wifi ? app.wifi_name(id) : app.network_name(id)));
        sheet(wifi ? "wifiName" : "memoryRename", wifi ? "wifi-name" : "memory-rename");
        require(view.widget("memory.name").role == Role::field && view.widget("memory.nameSave").enabled,
            "network editor is usable for the selected fixture");
        view.click("memory.nameCancel");
        ui.clear_network_edit();
    }
    view.layout(460, 430);
    set_settings_menu_selection(3);                                        // ⋯ 菜单里的“移除…”
    view.click("memory.manage." + services.id);
    require(view.opened == "memoryForget" && ui.network_name_id == services.id, "selected row requests confirmation");
    sheet("memoryForget", "memory-forget-current");
    require(view.widget("memory.forgetTarget").text.find(T("memory.currentConnection")) != std::wstring::npos &&
            view.widget("memory.forgetConfirm").enabled, "same-name confirmation distinguishes the current network");
    const auto old_cancel = view.widget("memory.forgetCancel").action;
    view.click("memory.forgetCancel");

    view.layout(460, 430);
    view.click("settings.guard.disclosure");
    view.layout(460, 430);
    view.click("memory.forgetAll");
    require(view.opened == "memoryForgetAll", "forget all requests its own confirmation");
    sheet("memoryForgetAll", "memory-forget-all");
    require(view.widget("memory.forgetAllConfirm").enabled, "forget-all confirmation is available");
    old_cancel();
    require(ui.overlays.size() == 1 && ui.overlays.back() == "memoryForgetAll",
        "a previous single-network cancellation cannot close the remove-all dialog");
    const auto old_cancel_all = view.widget("memory.forgetAllCancel").action;
    ++ui.confirmation_serial;
    view.canvas.set_text_scale(2.f);
    view.layout(320, 430);
    old_cancel_all();
    require(ui.overlays.size() == 1 && ui.overlays.back() == "memoryForgetAll",
        "a previous cancellation cannot close a subsequent remove-all confirmation");
    {
        const auto focus = view.host.scene.focus_order();
        require(focus.size() == 2 && focus.front()->id == "memory.forgetAllCancel" &&
                focus.back()->id == "memory.forgetAllConfirm" && focus.front()->rect.top > focus.back()->rect.top,
            "stacked remove-all buttons keep Cancel first for keyboard activation");
    }
    view.canvas.set_text_scale(1.f);
    view.layout(460, 430);
    view.click("memory.forgetAllCancel");
    require(ui.overlays.empty() && app.remembered_networks().size() == 2, "cancel preserves both network fixtures");

    app.forget_all_networks();
    const auto guard = [&](const char* name) {
        view.render(std::string("gallery-guard-") + name + "-460", 460, 430, false, 192, 1, false, "settings.guard.disclosure");
        require(!view.host.scene.find("guard.revoke") && !view.host.scene.find("guard.forget") &&
                view.widget("guard.memory.info").control == CompactControl::button &&
                !view.host.scene.find("guard.readiness") && view.widget("status.campusVerification").kind == Kind::text, "compact guard has inline status and one management path");
    };
    guard("pending");
    require(!app.snapshot().remembered && view.widget("guard.once").enabled && view.widget("guard.remember").enabled,
        "first use offers temporary trust or verification");
    const auto initial_area = app.snapshot().area;
    require(app.set_area(CampusArea::dormitory), "fixture selects the dormitory entry");
    guard("dormitory");
    require(view.widget("guard.memory.state").text == T("compact.home.insecure"),
        "a temporary grant shows the dormitory warning before trust");
    require(app.set_area(initial_area), "restore the fixture area");
    view.layout(460, 430);
    view.click("guard.once");
    guard("temporary");
    require(app.snapshot().trusted && !app.snapshot().remembered && !view.host.scene.find("guard.once") &&
            view.widget("guard.memory.state").text == T("memory.sessionTrusted"), "temporary trust is explained without saving");
    view.click("guard.pause");
    guard("paused");
    require(app.snapshot().paused && view.widget("guard.banner").text == T("compact.hold.userPaused.title") &&
            view.widget("guard.banner.detail").text.find(T("hold.scope.sticky")) != std::wstring::npos &&
            view.widget("guard.pause").text == T("compact.state.resume"), "pause explains the recovery action");
    require(app.set_area(CampusArea::automatic), "automatic area before allowing this network");
    view.layout(460, 430);
    view.click("guard.remember");
    wifiruntime::wait_for([&] { app.on_changed(); return !app.snapshot().busy && app.snapshot().remembered; });
    guard("allowed");
    const auto rows = app.remembered_networks();
    require(app.snapshot().paused && app.snapshot().area == CampusArea::automatic && rows.size() == 1 &&
            rows.front().area.empty() && rows.front().proof_teaching && rows.front().proof_dormitory &&
            !view.host.scene.find("guard.remember") && !view.host.scene.find("guard.chooseArea"),
            "allowing a verified network needs no entry choice and does not resume login");
    require(!services.evidence().fake_auth_submissions && !services.save_attempts && !services.erase_attempts &&
            !services.launch_attempts && app.snapshot().has_saved, "gallery never submits credentials or changes startup");
}

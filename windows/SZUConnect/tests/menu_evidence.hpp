#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace menu_evidence {

struct Item {
    UINT command;
    bool separator, disabled, selected, primary;
    std::wstring label, shortcut;
};

std::vector<Item> read_items(HMENU list) {
    const int count = GetMenuItemCount(list);
    require(count > 0 && count <= 64, "bounded native menu");
    std::vector<Item> items;
    for (int i = 0; i < count; ++i) {
        wchar_t label[512]{};
        MENUITEMINFOW info{sizeof(info)};
        info.fMask = MIIM_ID | MIIM_FTYPE | MIIM_STATE | MIIM_STRING;
        info.dwTypeData = label;
        info.cch = 512;
        require(GetMenuItemInfoW(list, static_cast<UINT>(i), TRUE, &info) && info.cch < 511, "read native item");
        const bool separator = (info.fType & MFT_SEPARATOR) != 0;
        require(separator || *label, "named native action");
        const std::wstring value(label);
        const auto tab = value.find(L'\t');
        items.push_back({info.wID, separator, (info.fState & MFS_DISABLED) != 0, (info.fState & MFS_CHECKED) != 0,
            (info.fState & MFS_DEFAULT) != 0, value.substr(0, tab), tab == std::wstring::npos ? L"" : value.substr(tab + 1)});
    }
    return items;
}

// Use the application's own drawing surface for a preview of the native menu data.
void save(View& view, const std::vector<Item>& items, const std::string& name) {
    require(view.context.app.offline_smoke() && !view.output.empty() && !items.empty(), "isolated native menu preview");
    std::FILE* file = nullptr;
    require(!_wfopen_s(&file, (view.output / (name + ".tsv")).c_str(), L"wbx") && file, "new menu evidence");
    std::unique_ptr<std::FILE, decltype(&std::fclose)> stream(file, &std::fclose);
    std::fprintf(file, "index\tcommand\tseparator\tdisabled\tchecked\tdefault\ttext\tshortcut\n");
    Canvas canvas;
    require(canvas.init(), "menu text factory");
    canvas.set_dpi(192);
    constexpr float text_left = 38, text_right = 16;
    float width = 216, height = 6;
    const auto style = [](const Item& item) { return item.primary ? TextStyle::body_strong : TextStyle::body; };
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        std::fprintf(file, "%zu\t%u\t%d\t%d\t%d\t%d\t%s\t%s\n", i, item.command, item.separator,
            item.disabled, item.selected, item.primary, win::narrow(item.label).c_str(), win::narrow(item.shortcut).c_str());
        height += item.separator ? 5 : 32;
        if (item.separator) continue;
        const float keys = item.shortcut.empty() ? 0.f : 24 + canvas.measure(item.shortcut, TextStyle::body, 500).width;
        width = std::max(width, std::ceil(text_left + text_right + 2 + keys + canvas.measure(item.label, style(item), 500).width));
    }
    require(std::fflush(file) == 0 && !std::ferror(file), "menu metadata saved");
    ComPtr<IWICBitmap> image;
    checked(view.imaging->CreateBitmap(static_cast<UINT>(width * 2), static_cast<UINT>(height * 2),
        GUID_WICPixelFormat32bppBGR, WICBitmapCacheOnLoad, &image), "menu bitmap");
    require(canvas.attach_bitmap(view.host.window, 192, image.Get()) && canvas.begin(), "menu bitmap target");
    canvas.clear(D2D1::ColorF(0xfafafau));
    float y = 4;
    for (const auto& item : items) {
        if (item.separator) {
            canvas.line(0, y + 1.5f, width, y + 1.5f, D2D1::ColorF(0xddddddU), 1);
            y += 5;
            continue;
        }
        const auto ink = D2D1::ColorF(item.disabled ? 0x898989U : 0x171717U);
        if (item.selected) canvas.icon("check", {9, y + 8, 24, y + 23}, ink);
        float right = width - text_right;
        if (!item.shortcut.empty()) {
            const auto left = right - std::ceil(canvas.measure(item.shortcut, TextStyle::caption, 500).width) - 1;
            canvas.text_single_line(item.shortcut, TextStyle::caption, {left, y, right, y + 30}, D2D1::ColorF(0x595959U));
            right = left - 14;
        }
        canvas.text_single_line(item.label, style(item), {text_left, y, right, y + 30}, ink);
        y += 32;
    }
    require(canvas.end(), "paint native menu data");
    write_png(view.imaging, image.Get(), view.output / (name + ".png"));
    ++frames;
}

void capture(View& view, HMENU menu, const std::string& name) { save(view, read_items(menu), name); }

thread_local bool shifted = false;
thread_local std::vector<Item> tracked;
SHORT WINAPI key_state(int key) { return shifted && key == VK_SHIFT ? static_cast<SHORT>(-1) : 0; }
UINT inspect(HMENU list, UINT, int, int, HWND) { tracked = read_items(list); return 0; }

void panels(View& view) {
    auto& app = view.context.app;
    require(app.offline_smoke() && !view.output.empty(), "isolated menu host");
    TrayApi api;
    api.track = inspect;
    api.key_state = key_state;
    Tray tray(api);
    tray.bind(app);
    const auto snapshot = app.snapshot();
    for (const bool full : {false, true}) {
        shifted = full;
        tracked.clear();
        (void)tray.show_more(view.host.window, snapshot, 0, 0, false, false);
        require(tracked.size() == 12 && tracked[0].command == (full ? kCmdFull : kCmdCheck) &&
                tracked[1].command == kCmdLogin && tracked[2].separator, "panel has exactly two top actions");
        save(view, tracked, full ? "menu-panel-shift" : "menu-panel");
    }
    shifted = false;
    tracked.clear();
    (void)tray.show_menu(view.host.window, snapshot, 0, 0);
    require(tracked.size() == 14 && tracked.front().command == kCmdOpen && tracked[1].separator &&
            tracked[2].command == kCmdCheck && tracked[5].command == kCmdHistory && tracked[6].command == kCmdDetails,
            "hidden tray menu leads with Show and follows the panel order");
    save(view, tracked, "menu-tray");
    tracked.clear();
    tray.show_checks(view.host.window, snapshot, 0, 0);
    require(tracked.size() == 2 && tracked[0].command == kCmdCheck && tracked[1].command == kCmdFull,
            "timestamp has both check options");
    save(view, tracked, "menu-when");
    tracked.clear();
    int captured = 0;
    test_history_menus(view.context, [&](HMENU list, const char* name) {
        const auto items = read_items(list);
        const auto action = [&](UINT command, const char* key) {
            require(std::any_of(items.begin(), items.end(), [&](const Item& item) {
                return item.command == command && !item.disabled && item.label == T(key);
            }), std::string(name) + " " + key);
        };
        const std::string_view kind(name);
        if (kind == "menu-network-details") {
            action(5, "info.proxyModes.title");
            action(6, "info.probe.title");
        } else if (kind == "menu-history-export") {
            action(1, "action.copyDiagnostics");
            action(2, "action.exportDiagnostics");
            action(4, "info.recordDiagnostics.title");
            action(5, "info.records.title");
        } else {
            const bool failures = kind == "menu-history-failures";
            require(items.size() == (failures ? 5u : 3u) && items[failures ? 1 : 0].selected &&
                    (!failures || (!items[4].disabled && items[4].selected)), "history filter states");
        }
        save(view, items, name);
        ++captured;
    });
    require(captured == 4, "native filters, export and details");
}

}  // namespace menu_evidence

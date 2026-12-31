#include "compact_settings.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <string_view>
#include <utility>

#include "compact_home.hpp"
#include "fluent.hpp"
#include "installation.hpp"
#include "dialog_window.hpp"
#include "menu_flyout.hpp"
#include "record_feedback.hpp"
#include "shared_copy.hpp"
#include "shared_tokens.hpp"
#include "szu_design.hpp"

namespace szu::app {

#ifdef SZU_VIEW_TESTING
static thread_local std::function<void(HMENU)> capture_settings_menu;

static thread_local UINT select_settings_item = 0;

void set_settings_menu_selection(UINT command) {
    select_settings_item = command;
}

void set_settings_menu_capture(std::function<void(HMENU)> capture) {
    capture_settings_menu = std::move(capture);
}
#endif

namespace {

constexpr int kLogin = 0, kDetection = 1, kGeneral = 2;
constexpr TextStyle kLabel = TextStyle::body;
constexpr float kControl = design::size::control_height;
constexpr float kLine = design::size::field_action;
constexpr float kRowGap = 12;
constexpr float kInlineGap = 7;

bool settings_active(const ViewContext& ctx, int index) {
    return ctx.ui.page == Page::settings && ctx.ui.settings_tab == index && ctx.ui.overlays.empty();
}

bool site_input_error(std::string_view error) {
    return error.starts_with("website.error.") || error == "internet.duplicateOrLimit";
}

void switch_tab(ViewContext& ctx, int index) {
    if (index == ctx.ui.settings_tab || !settings_active(ctx, ctx.ui.settings_tab)) return;
    ctx.ui.show_password = false;
    if (ctx.ui.settings_tab == kDetection && site_input_error(ctx.ui.internet_error)) ctx.ui.internet_error.clear();
    if (ctx.ui.settings_tab == kLogin && ctx.app.snapshot().unsaved_changes)
        return ctx.open("settingsTab." + std::to_string(index));
    if (ctx.ui.tutorial_visible && ctx.show_guide_step)
        return ctx.show_guide_step(first_settings_guide_step(index));
    ctx.ui.settings_edit_account = false;
    ctx.ui.settings_tab = index;
    ctx.ui.home_focus = "page.start";
    ctx.refresh();
}

float field_height(Builder& b) {
    return std::max(kControl, std::round(b.canvas().line_height(kLabel)) + 12);
}

float label_width(Builder& b, const std::wstring& label, TextStyle style = kLabel) {
    return std::ceil(b.measure_text(label, style, 10000).width);
}

float selector_width(Builder& b, const std::wstring& label) {
    constexpr float chrome = design::size::combo_padding;
    return std::max(104.f, label_width(b, label) + chrome);
}

void control(Builder& b, Widget w, float height, float width = 0) {
    w.rect = D2D1::RectF(b.left(), b.y(), b.left() + (width <= 0 ? b.width() : std::min(width, b.width())), b.y() + height);
    if (w.name.empty()) w.name = w.text;
    w.focusable = true;
    w.radius = design::size::control_radius;
    b.add(std::move(w));
    b.gap(height);
}

// 避免末行只剩一两个字。仅调整文字宽度，保留原有高度和控件点击范围。
void balance_card_text(Builder& b, std::size_t start) {
    auto& widgets = b.scene().widgets;
    for (auto i = start; i < widgets.size(); ++i) {
        auto& w = widgets[i];
        if (w.kind != Kind::text || w.id.empty() || w.anchor.empty() || w.text.find(L'\n') != w.text.npos) continue;
        const bool title = w.style == kLabel && w.id == w.anchor && !w.id.starts_with("internet.name.");
        if (!title && w.style != TextStyle::caption) continue;
        const float line = b.canvas().line_height(w.style);
        const float height = w.rect.bottom - w.rect.top;
        if (height <= line + 1 || height > 3 * line + 1) continue;
        const float single = b.measure_text(w.text, w.style, 10000).width;
        const float lines = height > 2 * line + 1 ? 3.f : 2.f;
        for (const float ratio : {1.2f, 1.4f, 1.6f}) {
            const float candidate = std::ceil(single * ratio / lines);
            if (candidate >= w.rect.right - w.rect.left || candidate <= 0) break;
            if (b.measure_text(w.text, w.style, candidate).height > height + .01f) continue;
            w.rect.right = w.rect.left + candidate;
            break;
        }
    }
}

void card_note(Builder& b, const std::wstring& text, const char* color, Role role, const char* id) {
    Builder note(b.scene(), b.canvas(), b.layer(), b.left() + 1, b.width() - 2, b.y() + 7);
    if (note.text(text, TextStyle::caption, color, role, id) > 0 && role == Role::status)
        note.scene().widgets.back().live = true;
    b.set_y(note.y());
}

float action_width(Builder& b, const ButtonSpec& action) {
    if (action.label.empty()) return kControl;
    return label_width(b, action.label) + 2 * design::size::button_pad;
}

void action_button(Builder& b, ButtonSpec action, std::wstring name = {}, float min_width = 0) {
    const auto width = std::max(min_width, action_width(b, action));
    const bool icon = action.label.empty();
    Widget w;
    w.kind = Kind::button;
    w.control = CompactControl::button;
    w.role = Role::button;
    w.style = kLabel;
    w.id = std::move(action.id);
    w.name = std::move(name);
    w.text = std::move(action.label);
    w.button = action.style;
    w.icon = std::move(action.icon);
    w.action = std::move(action.action);
    w.enabled = action.enabled;
    control(b, std::move(w), icon ? kLine : field_height(b), width);
}

void settings_button_row(Builder& b, SettingsCard& card, const CardRow& row, ButtonSpec action) {
    // 中文按钮末尾的省略号按一个全角字留位，兼顾系统字体中较宽的字形。
    const std::wstring_view label = action.label;
    float text = label_width(b, action.label);
    if (label.ends_with(L'…')) {
        const float em = b.canvas().font_metrics(kLabel).size;
        const float prefix = b.measure_text(label.substr(0, label.size() - 1), kLabel, 10000).width;
        text = std::max(text, std::ceil(prefix + em));
    }
    const float width = text + 2 * design::size::button_pad + (action.icon == "external-link" ? 18.f : 0.f);
    card.row(row, width, field_height(b), [&](Builder& end) {
        action_button(end, std::move(action), {}, width);
    });
}

void action_row(Builder& b, const std::vector<ButtonSpec>& actions, float min_width = 0) {
    const float gap = min_width > 0 ? 8.f : kInlineGap;
    if (min_width > 0) {
        // 大字号下优先让“保存”和“取消”保持同一行。
        float needed = -gap;
        for (const auto& spec : actions) needed += gap + std::max(min_width, action_width(b, spec));
        if (actions.size() == 3 && needed > b.width()) {
            action_row(b, {actions[0], actions[1]}, min_width);
            b.gap(gap);
            action_button(b, actions[2], {}, min_width);
            return;
        }
        if (needed > b.width()) min_width = 0;
    }
    std::vector<float> widths;
    std::vector<std::function<void(Builder&)>> cells;
    for (const auto& spec : actions) {
        widths.push_back(std::max(min_width, action_width(b, spec)));
        cells.emplace_back([spec, min_width](Builder& cell) { action_button(cell, spec, {}, min_width); });
    }
    b.row(std::move(cells), std::move(widths), gap, 1);
}

// 行尾图标右移时保留完整的方形点击区。
void row_icon_button(Builder& end, ButtonSpec action, std::wstring name) {
    action_button(end, std::move(action), std::move(name));
    auto& rect = end.scene().widgets.back().rect;
    rect.left += 4;
    rect.right += 4;
    rect.bottom = rect.top + kControl;
}

void editor(Builder& b, std::string id, const std::wstring& name, bool secret, bool editable, bool error = false) {
    Widget w;
    // 换页动画期间由场景绘制输入框，静止时交给原生控件。
    if (id == "internet.url") w.detail = T("internet.addPlaceholder");
    if (id == "account.password") w.group = "passwordWithEye";
    w.id = std::move(id);
    w.kind = Kind::field;
    w.role = Role::field;
    w.name = name;
    w.secret = secret;
    w.field_error = error;
    w.enabled = editable;
    w.compact = true;
    control(b, std::move(w), field_height(b));
}

bool login_page_active(const ViewContext& ctx) {
    return settings_active(ctx, kLogin) && !ctx.app.read_only();
}

UINT settings_menu_choice(ViewContext& ctx, HMENU menu) {
    struct MenuOwner {
        HMENU handle;
        ~MenuOwner() { DestroyMenu(handle); }
    } owner{menu};
#ifdef SZU_VIEW_TESTING
    if (select_settings_item) return std::exchange(select_settings_item, 0u);
    if (capture_settings_menu) {
        capture_settings_menu(menu);
        return 0;
    }
#endif
    if (ctx.app.offline_smoke()) return 0;
    POINT point{};
    RECT frame{};
    GetWindowRect(ctx.hwnd, &frame);
    if (!GetCursorPos(&point) || !PtInRect(&frame, point))
        point = {(frame.left + frame.right) / 2, (frame.top + frame.bottom) / 2};
    SetForegroundWindow(ctx.hwnd);
    return popup_menu(ctx.hwnd, menu, TPM_RETURNCMD | TPM_NONOTIFY, point);
}

UINT choice_menu(ViewContext& ctx, const std::vector<std::wstring>& labels, int selected) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return 0;
    for (UINT i = 0; i < labels.size(); ++i)
        AppendMenuW(menu, MF_STRING | (static_cast<int>(i) == selected ? MF_CHECKED : 0), i + 1, labels[i].c_str());
    return settings_menu_choice(ctx, menu);
}

void combo(Builder& b, ViewContext& ctx, std::string id, std::wstring name, std::vector<std::wstring> labels,
           int selected, bool enabled, std::function<void(int)> select) {
    Widget w;
    w.id = std::move(id);
    w.kind = Kind::button;
    w.control = CompactControl::combo;
    w.role = Role::button;
    w.style = kLabel;
    w.text = labels[selected];
    w.name = std::move(name) + L"，" + w.text;
    w.enabled = enabled;
    w.action = [&ctx, labels, selected, select, enabled, tab = ctx.ui.settings_tab] {
        if (!enabled || !settings_active(ctx, tab)) return;
        const auto choice = choice_menu(ctx, labels, selected);
        if (choice >= 1 && choice <= labels.size() && static_cast<int>(choice) - 1 != selected && settings_active(ctx, tab))
            select(static_cast<int>(choice) - 1);
    };
    w.step = [select, selected, enabled, count = static_cast<int>(labels.size())](int step) {
        if (enabled) select((selected + (step > 0 ? 1 : -1) + count) % count);
    };
    control(b, std::move(w), field_height(b));
}

bool editing_account(const ViewContext& ctx, const EngineSnapshot& snap) {
    return ctx.ui.settings_edit_account || !snap.has_saved || snap.unsaved_changes ||
           ctx.app.credential_read_failed() || ctx.app.account_area_review_required();
}

std::string saved_feedback_id(std::uint64_t generation) {
    return "settings.account.saved." + std::to_string(generation);
}

void account_rows(Builder& b, SettingsCard& card, ViewContext& ctx, const EngineSnapshot& snap) {
    const bool editable = !ctx.app.read_only();
    const bool complete = editable && snap.draft_complete && !snap.busy && !snap.sleeping;
    const bool unavailable = ctx.app.credential_read_failed();
    const bool review = ctx.app.account_area_review_required();
    const auto draft = ctx.app.draft_revision();
    CardRow head{"home.account", "person", T("fluent.account")};
    if (!editing_account(ctx, snap)) {
        const bool just_saved = ctx.ui.account_feedback == "account.savedDone" && snap.generation &&
            !ctx.pending_area(snap) && ctx.ui.copied == saved_feedback_id(*snap.generation);
        head.detail = just_saved ? T("account.savedDone") : F("fluent.account.detail", {{"account", snap.saved_account_hint}});
        head.detail_id = "account.feedback";
        head.detail_role = Role::status;
        settings_button_row(b, card, head, {"account.change", T("settings.form.change"), ButtonStyle::secondary,
            [&ctx, generation = snap.generation, draft] {
                const auto now = ctx.app.snapshot();
                if (!login_page_active(ctx) || editing_account(ctx, now) ||
                    now.generation != generation || draft != ctx.app.draft_revision()) return;
                ctx.ui.settings_edit_account = true;
                ctx.ui.show_password = false;
                ctx.ui.account_feedback.clear();
                ctx.ui.home_focus = "account.account";
                ctx.refresh();
            }, "", editable});
    } else {
        if (!snap.has_saved && !unavailable && !review && ctx.ui.account_feedback.empty()) {
            head.detail = T("settings.account.saveFirst");
            head.detail_id = "account.feedback";
            head.detail_role = Role::status;
        }
        card.row(head);
        card.body("home.account.form", design::size::row_indent, 2, 14, [&](Builder& f) {
            // Align the row origin so both edges of the password button round consistently.
            f.set_y(std::round(f.y()));
            const auto account = T("account.accountLabel"), password = T("account.passwordLabel");
            const float labels = std::max(label_width(f, account, TextStyle::caption), label_width(f, password, TextStyle::caption)) + 2;
            card_field(f, account, labels, [&](Builder& field) {
                editor(field, "account.account", account, false, editable);
            });
            f.gap(8);
            card_field(f, password, labels, [&](Builder& field) {
                field.row({[&](Builder& input) {
                    editor(input, "account.password", password, !ctx.ui.show_password, editable);
                }, [&](Builder& eye) {
                    eye.gap((field_height(eye) - kLine) / 2);
                    action_button(eye, {"account.show", L"", ButtonStyle::plain, [&ctx, draft, shown = ctx.ui.show_password] {
                    if (!login_page_active(ctx) || !editing_account(ctx, ctx.app.snapshot()) ||
                        draft != ctx.app.draft_revision() || ctx.ui.show_password != shown) return;
                    if (!ctx.app.offline_smoke() && (!IsWindowVisible(ctx.hwnd) || GetForegroundWindow() != ctx.hwnd)) return;
                    ctx.ui.show_password = !shown;
                    ctx.refresh();
                }, ctx.ui.show_password ? "eye-off" : "eye", editable},
                        T(ctx.ui.show_password ? "action.hidePassword" : "action.showPassword"));
                    // 右侧 34 DIP 中留出 4 DIP 文字间隔、28 DIP 方形按钮和 2 DIP 边距。
                    auto& reveal = eye.scene().widgets.back().rect;
                    reveal.left = reveal.right - kLine;
                }}, {0, design::size::field_action_space}, 0, 80);
            });
            f.gap(8);
            Builder tail(f.scene(), f.canvas(), f.layer(), f.left() + labels + 12, f.width() - labels - 12, f.y());
            const bool save = complete && !unavailable && (snap.unsaved_changes || review);
            const bool discard = editable && (snap.unsaved_changes || (snap.has_saved && !review));
            std::vector<ButtonSpec> actions{
                {"account.save", T("action.save"), ButtonStyle::primary, [&ctx, draft, review, save, epoch = snap.epoch, area = snap.area, generation = snap.generation] {
                        const auto now = ctx.app.snapshot();
                        if (save && draft == ctx.app.draft_revision() && review == ctx.app.account_area_review_required() &&
                            area == now.area && epoch == now.epoch && generation == now.generation) compact_settings_save_account(ctx);
                    }, "", save},
                {"account.discard", T("action.cancel"), ButtonStyle::secondary, [&ctx, draft, discard] {
                    if (discard && draft == ctx.app.draft_revision()) compact_settings_discard_account(ctx);
                }, "", discard}};
            const auto displayed = compact_status(ctx.app, snap, status::present(status::input_from(snap)));
            const bool once = snap.unsaved_changes && !review && !ctx.pending_area(snap) &&
                              (displayed.offers("loginForm") || displayed.offers("login"));
            const bool can_remember = once && snap.can_login_and_remember && snap.last_report && !snap.last_report->online();
            if (can_remember) {
                actions.front().label = T("compact.login.save");
                actions.front().style = ButtonStyle::secondary;
            }
            const auto login_button = [&](bool remember) {
                actions.push_back({remember ? "account.loginRemember" : "account.loginOnce",
                    T(remember ? "compact.login.remember" : can_remember ? "compact.login.once" : "action.loginOnce"),
                    remember ? ButtonStyle::primary : ButtonStyle::secondary, [&ctx, remember, revision = displayed.revision, area = snap.area, generation = snap.generation, draft] {
                        if (!login_page_active(ctx) || draft != ctx.app.draft_revision()) return;
                        const auto current = ctx.app.snapshot();
                        const auto fresh = compact_status(ctx.app, current, status::present(status::input_from(current)));
                        ctx.ui.show_password = false;
                        if (fresh.revision != revision || current.area != area || current.generation != generation ||
                            ctx.pending_area(current) || ctx.app.account_area_review_required() ||
                            !current.unsaved_changes || !compact_can_login_once(current, fresh) ||
                            (remember && !current.can_login_and_remember)) {
                            ctx.ui.account_feedback = "compact.home.changed";
                            return ctx.refresh();
                        }
                        ctx.ui.account_feedback.clear();
                        if (remember) ctx.app.login_and_remember(AppController::LoginOrigin::settings);
                        else ctx.app.login_once(AppController::LoginOrigin::settings);
                        ctx.refresh();
                    },
                    "", complete && compact_can_login_once(snap, displayed)});
            };
            if (once) login_button(false);
            if (can_remember) login_button(true);
            const auto before_feedback = tail.scene().widgets.size();
            if (unavailable) {
                tail.text(T("settings.account.readFailed"), TextStyle::caption, "warning", Role::status, "account.feedback");
            } else if (review && ctx.ui.account_feedback != "account.saveFailed") {
                tail.text(T("compact.home.reviewArea"), TextStyle::caption, "warning", Role::status, "account.feedback");
            } else if (!ctx.ui.account_feedback.empty() && ctx.ui.account_feedback != "account.savedDone") {
                const auto key = !snap.has_saved && ctx.ui.account_feedback == "account.saveFailed"
                    ? "compact.home.saveFailed" : ctx.ui.account_feedback;
                tail.text(F(key, {{"store", U("app.store")}}), TextStyle::caption,
                    key == "account.deleted" ? "success" : "danger", Role::status, "account.feedback");
            }
            if (tail.scene().widgets.size() > before_feedback) {
                tail.scene().widgets.back().live = true;
                tail.gap(8);
            }
            if (can_remember) {
                action_row(tail, {actions[0], actions[1]}, 80);
                tail.gap(8);
                action_row(tail, {actions[2], actions[3]}, 80);
            } else action_row(tail, actions, 80);
            if (once) {
                tail.gap(6);
                tail.text(T(can_remember ? "compact.login.hint" : "settings.account.once"), TextStyle::caption);
            }
            f.set_y(tail.y());
        });
    }
    constexpr std::array choices{CampusArea::automatic, CampusArea::teaching, CampusArea::dormitory};
    const std::vector<std::wstring> areas{T("settings.form.auto"), T("area.teaching.title"), T("area.dormitory.title")};
    const auto current = snap.area == CampusArea::teaching ? 1 : snap.area == CampusArea::dormitory ? 2 : 0;
    CardRow area{"settings.area", "door", T("settings.form.area")};
    if (ctx.pending_area(snap)) {
        const auto pending = (ctx.panel ? *ctx.panel : ctx.ui).home_form_area;
        area.detail = F("settings.area.pending", {{"area", U("area." + std::string(to_string(pending)) + ".title")}});
        area.detail_id = "settings.area.pending";
        area.detail_color = "warning";
        area.detail_role = Role::status;
    } else if (snap.area == CampusArea::dormitory || (snap.dormitory_required && snap.can_login_and_remember)) {
        area.detail = T("fluent.area.dormitory");
        area.detail_id = "settings.area.warning";
        area.detail_color = "warning";
        area.detail_role = Role::status;
    }
    card.row(area, selector_width(b, areas[current]), field_height(b), [&](Builder& end) {
        combo(end, ctx, "guard.area", T("settings.form.area"), areas, current,
            editable && ctx.app.settings_writable() && !snap.busy && !snap.sleeping, [&ctx, draft, choices, epoch = snap.epoch, area = snap.area, generation = snap.generation](int index) {
                const auto now = ctx.app.snapshot();
                if (!login_page_active(ctx) || now.epoch != epoch || now.area != area ||
                    now.generation != generation || draft != ctx.app.draft_revision()) return;
                if (ctx.pending_area(now)) return ctx.open("reviewPanelArea");
                compact_select_login_area(ctx, choices[index], now, draft);
            });
    });
}

void manage_network(ViewContext& ctx, const std::string& id) {
    if (!login_page_active(ctx) || ctx.ui.settings_network_selection != id) return;
    const auto epoch = ctx.app.snapshot().epoch;
    const bool wifi = ctx.app.can_edit_wifi_name(id);
    const auto records_before = ctx.app.remembered_networks();
    const auto record = std::find_if(records_before.begin(), records_before.end(), [&](const auto& item) { return item.id == id; });
    if (records_before.empty() || (!id.empty() && record == records_before.end())) return;
    const auto shown = id.empty() ? std::string{} : ctx.app.network_name(id);
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    if (record != records_before.end()) {
        const auto header = (record->area.empty() ? L"" : T("memory.entry." + record->area) + L"，") +
            F("memory.verified", {{"date", stamp_text(record->verified)}});
        AppendMenuW(menu, MF_STRING | MF_DISABLED, 0, header.c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    const auto candidates = ctx.app.wifi_candidates();
    const auto target = std::find_if(candidates.begin(), candidates.end(), [&](const auto& item) { return item.id == id; });
    const bool findable = target != candidates.end() && !ctx.app.wifi_unreadable();
    const bool chosen = findable && ctx.app.wifi_selected(id);
    const auto ssid = findable ? target->ssid : std::string{};
    const auto wifi_revision = ctx.app.wifi_revision();
    if (findable) {
        AppendMenuW(menu, MF_STRING | (chosen ? MF_CHECKED : 0) | (ctx.app.settings_writable() ? 0 : MF_GRAYED), 5,
                    T("fluent.network.keep").c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING, 1, T("fluent.network.remark").c_str());
    if (wifi) AppendMenuW(menu, MF_STRING, 2, T("wifiRecovery.windows.manualSSID").c_str());
    AppendMenuW(menu, MF_STRING, 3, T("fluent.network.remove").c_str());
    set_menu_glyph(menu, 5, "f.wifi");
    set_menu_glyph(menu, 1, "f.pen");
    set_menu_glyph(menu, 2, "f.info");
    set_menu_glyph(menu, 3, "f.bin");
    const UINT choice = settings_menu_choice(ctx, menu);
    if (choice != 1 && !(choice == 2 && wifi) && choice != 3 && !(choice == 5 && findable)) return;
    if (!login_page_active(ctx) || ctx.app.snapshot().epoch != epoch || ctx.ui.settings_network_selection != id) return;
    const auto records = ctx.app.remembered_networks();
    if (id.empty() || ctx.app.network_name(id) != shown || std::none_of(records.begin(), records.end(), [&](const auto& item) {
        return item.id == id && item.created == record->created;
    })) return;
    if (choice == 1) return compact_settings_rename_network(ctx, id);
    if (choice == 3) {
        ctx.ui.network_name_id = id;
        ctx.ui.network_forget_epoch.reset();
        return ctx.open("memoryForget");
    }
    if (choice == 5) {
        if (!ctx.app.settings_writable() || ctx.app.wifi_unreadable() || wifi_revision != ctx.app.wifi_revision() ||
            ssid != ctx.app.wifi_name(id) || chosen != ctx.app.wifi_selected(id)) return;
        ctx.app.set_wifi_selected(id, !chosen);
        return ctx.refresh();
    }
    if (!ctx.app.can_edit_wifi_name(id)) return;
    ctx.ui.begin_network_edit(id, true, win::widen(ctx.app.wifi_name(id)));
    ctx.open("wifiName");
}

struct SavedNetworks {
    std::vector<MemoryRecord> records;
    std::optional<std::string> current;
    std::map<std::string, std::size_t> counts;

    explicit SavedNetworks(const AppController& app)
        : records(app.remembered_networks()), current(app.current_network_record_id()) {
        for (const auto& record : records) ++counts[app.network_name(record.id)];
    }

};

bool same_record(const AppController& app, const std::string& id, double created, const std::string& name) {
    const auto records = app.remembered_networks();
    return app.network_name(id) == name && std::any_of(records.begin(), records.end(), [&](const auto& record) {
        return record.id == id && record.created == created;
    });
}

void network_row(Builder&, SettingsCard& card, ViewContext& ctx, const MemoryRecord& record, const wifi::Network* target,
                 bool current, bool duplicate) {
    const auto& app = ctx.app;
    const auto& id = record.id;
    const auto name = win::widen(app.network_display_name(id));
    const auto area = record.area.empty() ? L"" : L"，" + T("area." + record.area + ".title");
    const auto verified = F("memory.verified", {{"date", stamp_text(record.verified)}});
    const bool find = target && !app.wifi_unreadable() && app.wifi_preferences().auto_join && app.wifi_selected(id);
    const auto kind = app.network_kind(id);
    const auto type = find ? T("fluent.network.found") : T("memory.kind." + kind);
    CardRow row{"memory.name." + id, kind == "ethernet" ? "wired" : "wifi", name};
    row.title_role = Role::text;
    row.detail_id = "memory.detail." + id;
    // 用确认时间和登录入口区分同名网络。
    row.detail = current ? type + L"，" + T("memory.currentConnection") : type;
    if (duplicate) row.detail += L"，" + verified + area;
    if (target && name != win::widen(target->ssid)) row.detail += L"，" + T("settings.networks.original") + L" " + win::widen(target->ssid);
    card.row(row, kControl, kControl, [&](Builder& end) {
        row_icon_button(end, {"memory.manage." + id, L"", ButtonStyle::plain,
            [&ctx, id, created = record.created, shown = app.network_name(id)] {
                if (!login_page_active(ctx) || !same_record(ctx.app, id, created, shown)) return;
                ctx.ui.settings_network_selection = id;
                manage_network(ctx, id);
            }, "more", !app.read_only()}, F("fluent.network.more", {{"name", win::narrow(name)}}));
    });
}

void heading_link(Builder& side, const std::string& id, const std::wstring& text, bool enabled,
                  std::function<void()> action) {
    const auto h = std::max(20.f, side.canvas().line_height(TextStyle::body)) + 2;
    Widget link;
    link.kind = Kind::button;
    link.control = CompactControl::link;
    link.role = Role::button;
    link.button = ButtonStyle::link;
    link.style = TextStyle::body;
    link.center = link.focusable = true;
    link.enabled = enabled;
    link.id = id;
    link.text = link.name = text;
    link.action = std::move(action);
    link.rect = D2D1::RectF(side.left(), side.y() - 3, side.left() + side.width(), side.y() + h + 3);
    side.add(std::move(link));
    side.gap(h);
}

void network_card(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const SavedNetworks& saved,
                  const std::vector<wifi::Network>& targets) {
    const auto& app = ctx.app;
    const auto& records = saved.records;
    const auto candidate = [&](const std::string& id) -> const wifi::Network* {
        const auto it = std::find_if(targets.begin(), targets.end(), [&](const auto& t) { return t.id == id; });
        return it == targets.end() ? nullptr : &*it;
    };
    if (std::none_of(records.begin(), records.end(), [&](const auto& record) { return record.id == ctx.ui.settings_network_selection; }))
        ctx.ui.settings_network_selection.clear();
    const bool removable = records.size() > 1 && !snap.memory_unreadable && !app.read_only();
    const auto clear = T("fluent.network.removeAll");
    SettingsCard card(b, "settings.memory", T("settings.networks"),
        removable ? label_width(b, clear, TextStyle::body) + 8 : 0.f, [&](Builder& side) {
            heading_link(side, "memory.forgetAll", clear, removable,
                [&ctx, epoch = snap.epoch, records = saved.records] {
                    if (!login_page_active(ctx)) return;
                    const auto current = ctx.app.snapshot();
                    if (current.memory_unreadable || current.epoch != epoch) return;
                    const auto now = ctx.app.remembered_networks();
                    if (std::equal(records.begin(), records.end(), now.begin(), now.end(), [](const auto& a, const auto& b) {
                        return a.id == b.id && a.created == b.created;
                    })) ctx.open("memoryForgetAll");
                });
        });
    if (snap.memory_unreadable) {
        CardRow broken{"settings.memoryUnreadable.row", "wifi", T("memory.unreadable")};
        broken.title_role = Role::status;
        card.row(broken);
        return;
    }
    const bool offer = (!snap.remembered || snap.needs_network_memory_update) &&
        snap.network_available && snap.can_remember && !app.read_only();
    if (records.empty() && !offer) {
        CardRow empty{"settings.networks.empty", "wifi", T("settings.form.none"), T("fluent.network.none")};
        empty.title_role = Role::text;
        card.row(empty);
    }
    for (const auto& record : records)
        network_row(b, card, ctx, record, candidate(record.id), saved.current == record.id, saved.counts.at(app.network_name(record.id)) > 1);
    if (offer && ctx.ui.settings_guard_expanded) {
        const auto shown = compact_status(ctx.app, snap, status::present(status::input_from(snap)));
        CardRow current{"settings.guard.remember.row", "globe", T("compact.history.currentPath"), shown.network};
        current.title_role = Role::text;
        card.row(current);
    } else if (offer) {
        const auto shown = compact_status(ctx.app, snap, status::present(status::input_from(snap)));
        const bool login = shown.offers("loginRemember") && compact_can_login_once(snap, shown);
        CardRow add{"settings.guard.remember.row", "plus", T(login ? "compact.login.remember" : "fluent.network.allow"), shown.network};
        add.title_role = Role::link;
        card.button(add, "settings.guard.remember", add.title, [&ctx, login, revision = shown.revision, epoch = snap.epoch, area = snap.area, generation = snap.generation, draft = app.draft_revision()] {
                    const auto current = ctx.app.snapshot();
                    if (!login_page_active(ctx) || ctx.ui.settings_guard_expanded || current.epoch != epoch ||
                        current.area != area || current.generation != generation || draft != ctx.app.draft_revision() ||
                        current.busy || current.sleeping || !current.can_remember || !current.network_available ||
                        (current.remembered && !current.needs_network_memory_update)) return;
                    if (ctx.pending_area(current) || ctx.app.account_area_review_required()) return ctx.open("reviewPanelArea");
                    if (login) {
                        const auto fresh = compact_status(ctx.app, current, status::present(status::input_from(current)));
                        if (fresh.revision == revision && fresh.offers("loginRemember") && compact_can_login_once(current, fresh))
                            ctx.app.login_and_remember(AppController::LoginOrigin::settings);
                        return ctx.refresh();
                    }
                    ctx.ui.settings_guard_expanded = true;
                    ctx.ui.home_focus = "guard.memory";
                    ctx.app.remember_network();
                    ctx.refresh();
                }, "", !snap.busy && !snap.sleeping);
    }
    CardRow guard{"settings.guard.row", "shield", T("settings.guard.title")};
    guard.title_role = Role::text;
    card.button(guard, "settings.guard.disclosure", T("settings.guard.title") + L"，" +
        T(ctx.ui.settings_guard_expanded ? "disclosure.expanded" : "disclosure.collapsed"), [&ctx, expanded = ctx.ui.settings_guard_expanded] {
                if (!settings_active(ctx, kLogin) || ctx.ui.settings_guard_expanded != expanded) return;
                ctx.ui.settings_guard_expanded = !expanded;
                // 正文高于视口时仍需保留可见的收起按钮。
                ctx.ui.home_focus = "settings.guard.disclosure";
                ctx.refresh();
            }, "down", true, ctx.ui.settings_guard_expanded);
    if (ctx.ui.settings_guard_expanded)
        card.body("settings.guard.body", 50, 0, 14, [&](Builder& inner) {
            build_inline_guard(inner, ctx, snap);
        });
    card.finish();
    if (saved.counts.size() != records.size())
        card_note(b, T("settings.form.twins"), "textSecondary", Role::text, "memory.sameNameDetail");
    if (std::any_of(records.begin(), records.end(), [&](const auto& record) { return !app.network_name_known(record.id); }))
        card_note(b, T("memory.legacyName"), "textSecondary", Role::text, "memory.legacyName");
}

bool can_repair(const AppController& app, const EngineSnapshot& snap) {
    return snap.recovery_unreadable && !snap.read_only && !snap.busy && !snap.sleeping &&
           !app.system_connectivity_running() && !app.wifi_searching() && app.can_repair_recovery();
}

void recovery_options(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    if (ctx.app.read_only() || snap.read_only || (!snap.recovery_write_failed && !snap.repair_only())) return;
    const bool broken = snap.recovery_write_failed;
    const bool waiting = snap.cooldown_remaining.value_or(0) > 0;
    const char* detail = broken ? (snap.recovery_unreadable ? "compact.state.journal" : "compact.state.writeFailed") :
        waiting ? "compact.recovery.wait" : snap.mode == MonitoringMode::observe ? "compact.recovery.manual" :
        snap.unsaved_changes ? "compact.home.finishDraft" : !snap.has_saved ? "ready.account.missing" :
        snap.online ? "compact.recovery.whenNeeded" : "compact.recovery.verify";
    b.text(T(detail), TextStyle::caption, broken ? "danger" : "warning", Role::status, "settings.recovery.detail");
    if (!broken) return;
    b.text(T("compact.recovery.paused"), TextStyle::caption, "textSecondary", Role::status, "settings.recovery.paused");
    if (!snap.recovery_unreadable) return;
    if (!ctx.app.can_repair_recovery()) {
        b.text(T("compact.recovery.unavailable"), TextStyle::caption, "textSecondary", Role::status, "settings.recovery.unavailable");
        return;
    }
    b.gap(tokens::kSpaceXs);
    const bool enabled = can_repair(ctx.app, snap);
    action_button(b, {"settings.recovery.repair", T("compact.recovery.repair"), ButtonStyle::secondary,
        [&ctx, enabled, generation = snap.generation, epoch = snap.epoch, area = snap.area, mode = snap.mode,
         draft = ctx.app.draft_revision()] {
            const auto current = [&] {
                if (!login_page_active(ctx) || !IsWindowVisible(ctx.hwnd) || IsIconic(ctx.hwnd) ||
                    !IsWindowEnabled(ctx.hwnd) || GetForegroundWindow() != ctx.hwnd) return false;
                const auto state = ctx.app.snapshot();
                return generation == state.generation && epoch == state.epoch && area == state.area &&
                       mode == state.mode && draft == ctx.app.draft_revision() && can_repair(ctx.app, state);
            };
            if (!enabled || ctx.app.offline_smoke() || !current()) return;
            const auto title = T("compact.recovery.repair");
            if (!confirm_dialog(ctx.hwnd, {title, T("compact.recovery.confirm"), T("fluent.dialog.repair")})) return;
            const bool done = current() && ctx.app.repair_recovery();
            ctx.refresh();
            if (login_page_active(ctx) && IsWindowVisible(ctx.hwnd) && !IsIconic(ctx.hwnd) && IsWindowEnabled(ctx.hwnd) &&
                GetForegroundWindow() == ctx.hwnd)
                confirm_dialog(ctx.hwnd, {title, T(done ? "compact.recovery.done" : "compact.recovery.failed"), {}});
        }, "", enabled});
    b.gap(tokens::kSpaceXs);
}

void disconnect_card(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const std::vector<wifi::Network>& targets) {
    const auto& app = ctx.app;
    const bool editable = !app.read_only() && app.settings_writable();
    const bool recover = !snap.read_only && snap.mode == MonitoringMode::recover && snap.has_saved;
    const bool pending = ctx.pending_area(snap) || app.account_area_review_required();
    const bool ready = snap.has_saved && (!snap.unsaved_changes || pending) && !snap.busy;
    const bool readable = !app.wifi_unreadable();
    const auto preferences = app.wifi_preferences();
    const bool joined = readable && preferences.auto_join;
    SettingsCard card(b, "home.guard", T("settings.disconnect"));

    CardRow automatic{"settings.automatic.row", "key", T("compact.home.autoLogin")};
    automatic.title_role = Role::text;
    if (editable && !pending && !recover && snap.unsaved_changes && !app.credential_read_failed()) {
        automatic.detail = T("compact.home.finishDraft");
        automatic.detail_color = "warning";
    }
    card.toggle(automatic, "settings.automatic", T("compact.home.autoLogin"), recover, [&ctx, recover, pending, epoch = snap.epoch, mode = snap.mode, generation = snap.generation,
             draft = ctx.app.draft_revision()] {
                const auto now = ctx.app.snapshot();
                if (!login_page_active(ctx) || !ctx.app.settings_writable() || now.sleeping || now.epoch != epoch ||
                    now.mode != mode || now.generation != generation || ctx.app.draft_revision() != draft) return;
                if (!recover && pending != (ctx.pending_area(now) || ctx.app.account_area_review_required())) return ctx.refresh();
                if (!recover && pending) return ctx.open("reviewAutomaticArea");
                if (ctx.app.set_auto_login(!recover) && !recover) ctx.ui.home_denied_epoch.reset();
                ctx.refresh();
            },
        editable && !snap.sleeping && (recover || ready));
    if (!app.read_only() && !snap.read_only && (snap.recovery_write_failed || snap.repair_only()))
        card.body("settings.automatic.row", 50, -4, 12, [&](Builder& inner) { recovery_options(inner, ctx, snap); });

    CardRow find{"wifi.autoJoin.row", "wifi", T("fluent.find"), T("fluent.find.detail")};
    find.title_role = Role::text;
    bool permission = false;
    if (!readable) {
        find.detail = T("wifiRecovery.unreadable");
        find.detail_id = "settings.wifiUnreadable";
        find.detail_color = "warning";
        find.detail_role = Role::status;
    } else if (app.wifi_selection_required()) {
        find.detail = T(targets.empty() ? "wifiRecovery.selectionRequired.noNetworks" : "settings.form.required");
        find.detail_id = "wifi.selection.detail";
        find.detail_color = joined ? "warning" : "textSecondary";
        find.detail_role = Role::status;
    } else if (joined && !recover && !snap.recovery_write_failed && !snap.recovery_repaired) {
        find.detail = T("settings.wifi.needsAuto");
        find.detail_id = "wifi.status";
        find.detail_color = "warning";
        find.detail_role = Role::status;
    } else if (joined) {
        const auto status = app.wifi_status();
        if (status != "connected" && status != "disabled" &&
            !(status == "paused" && (snap.recovery_write_failed || snap.recovery_repaired))) {
            permission = status == "permissionRequired";
            find.detail = T("wifiRecovery.status." + status);
            find.detail_id = "wifi.status";
            find.detail_color = status == "failed" || permission ? "warning" : "textSecondary";
            find.detail_role = Role::status;
        }
    }
    card.toggle(find, "wifi.autoJoin", T("fluent.find"), joined, [&ctx, joined, revision = app.wifi_revision()] {
        if (!login_page_active(ctx) || !ctx.app.settings_writable() || ctx.app.wifi_unreadable() ||
            revision != ctx.app.wifi_revision() || ctx.app.wifi_preferences().auto_join != joined) return;
        ctx.app.set_wifi_auto_join(!joined);
        ctx.refresh();
    },
        editable && readable && (joined || !targets.empty()));
    if (joined) {
        card.body("wifi.powerOn.row", design::size::row_indent, -3, 9, [&](Builder& inner) {
            Widget power;
            power.id = "wifi.powerOn";
            power.kind = Kind::toggle;
            power.control = CompactControl::checkbox;
            power.role = Role::toggle;
            power.style = TextStyle::body;
            power.text = T("fluent.power");
            power.checked = preferences.power_on;
            power.enabled = editable;
            power.action = [&ctx, enabled = preferences.power_on, revision = app.wifi_revision()] {
                if (!login_page_active(ctx) || !ctx.app.settings_writable() || ctx.app.wifi_unreadable() ||
                    revision != ctx.app.wifi_revision() || ctx.app.wifi_preferences().power_on != enabled) return;
                ctx.app.set_wifi_power_on(!enabled);
                ctx.refresh();
            };
            const auto width = std::ceil(inner.measure_text(power.text, power.style, 10000).width) +
                design::size::check + design::size::check_label_gap + 4;
            const auto height = std::max(design::size::check_row, std::ceil(inner.canvas().line_height(power.style)) + 8);
            control(inner, std::move(power), height, width);
        });
    }
    if (permission)
        card.body("wifi.autoJoin.row", 50, -6, 12, [&](Builder& inner) {
            inner.text(T("wifiRecovery.windows.permission"), TextStyle::caption, "warning");
        });
    const bool searching = app.wifi_searching();
    if (readable && editable && (searching || app.can_retry_wifi_search()))
        card.body("wifi.autoJoin.row", 50, -2, 12, [&](Builder& inner) {
            action_button(inner, {searching ? "wifi.cancel" : "wifi.retry",
                T(searching ? "settings.wifi.cancel" : "settings.wifi.retry"), ButtonStyle::secondary, [&ctx, searching, revision = app.wifi_revision()] {
                if (!login_page_active(ctx) || revision != ctx.app.wifi_revision() || ctx.app.wifi_searching() != searching) return;
                if (searching) ctx.app.cancel_wifi_search();
                else ctx.app.retry_wifi_search();
                ctx.refresh();
            }, ""});
        });
}

void login_settings(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    if (ctx.ui.home_focus == "home.guard" || ctx.ui.home_focus == "guard.memory") ctx.ui.settings_guard_expanded = true;
    {
        SettingsCard card(b, "settings.account");
        account_rows(b, card, ctx, snap);
    }
    card_gap(b);
    const auto targets = ctx.app.wifi_candidates();
    disconnect_card(b, ctx, snap, targets);
    card_gap(b);
    network_card(b, ctx, snap, SavedNetworks(ctx.app), targets);
}

void site_error(ViewContext& ctx, const std::string& key) {
    ctx.ui.internet_error = key;
    ctx.refresh();
}

bool can_edit_sites(ViewContext& ctx) {
    if (ctx.app.read_only() || ctx.ui.page != Page::settings || ctx.ui.settings_tab != kDetection ||
        !ctx.ui.overlays.empty()) return false;
    if (!ctx.app.snapshot().busy) return true;
    site_error(ctx, "internet.settingsBusy");
    return false;
}

void save_sites(ViewContext& ctx, const std::vector<WebsiteTarget>& targets, bool enable_complete, bool clear_input = false) {
    if (!ctx.app.replace_website_targets(targets, enable_complete)) {
        const auto& error = ctx.app.website_configuration_error();
        return site_error(ctx, error.empty() ? "internet.settingsWriteFailed" : error);
    }
    ctx.ui.internet_error.clear();
    if (clear_input) {
        ctx.ui.internet_url.clear();
        ctx.ui.clear_internet_input = true;
        if (targets.size() == WebsiteTarget::maximum_count) ctx.ui.home_focus.clear();
    }
    ctx.refresh();
}

void add_site(ViewContext& ctx, const std::string& input, bool manual) {
    if (!can_edit_sites(ctx)) return;
    if (manual) ctx.ui.home_focus = "internet.url";
    const auto normalized = website::normalize(input);
    if (!normalized.ok()) return site_error(ctx, "website.error." + normalized.error);
    const auto canonical = validated_website_targets({{"new", normalized.url, manual}});
    if (!canonical || canonical->empty()) return site_error(ctx, "website.error.invalid");
    const auto& url = canonical->front().url;
    auto next = ctx.app.website_targets();
    if (next.size() >= WebsiteTarget::maximum_count ||
        std::any_of(next.begin(), next.end(), [&](const auto& site) { return site.url == url; }))
        return site_error(ctx, "internet.duplicateOrLimit");

    for (std::size_t n = 1; n <= WebsiteTarget::maximum_count; ++n) {
        const auto id = "website-" + std::to_string(n);
        if (std::any_of(next.begin(), next.end(), [&](const auto& site) { return site.id == id; })) continue;
        next.push_back({id, url, manual});
        return save_sites(ctx, next, manual, manual);
    }
    site_error(ctx, "internet.duplicateOrLimit");
}

void change_site(ViewContext& ctx, const WebsiteTarget& target, bool remove) {
    if (!can_edit_sites(ctx)) return;
    auto next = ctx.app.website_targets();
    const auto entry = std::find_if(next.begin(), next.end(), [&](const auto& site) {
        return site.id == target.id && site.url == target.url && site.enabled == target.enabled;
    });
    if (entry == next.end()) return;
    if (remove) next.erase(entry);
    else entry->enabled = !target.enabled;
    save_sites(ctx, next, !remove && !target.enabled);
}

void preset_menu(ViewContext& ctx) {
    if (!can_edit_sites(ctx)) return;
    const auto& targets = ctx.app.website_targets();
    if (targets.size() >= WebsiteTarget::maximum_count) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    std::vector<std::string> options;
    for (const auto& preset : links::kWebsitePresets) {
        const bool present = std::any_of(targets.begin(), targets.end(), [&](const auto& site) { return site.url == preset.url; });
        options.emplace_back(present ? std::string{} : std::string(preset.url));
        AppendMenuW(menu, MF_STRING | (present ? MF_GRAYED : 0), options.size(),
            T(preset.key == "baidu" ? "settings.form.baidu" : "settings.form.tencent").c_str());
    }
    const auto choice = settings_menu_choice(ctx, menu);
    if (choice && choice <= options.size() && !options[choice - 1].empty())
        add_site(ctx, options[choice - 1], false);
}

void website_row(SettingsCard& card, ViewContext& ctx, const WebsiteTarget& target, bool editable) {
    const auto url = win::widen(target.url);
    const auto label = url.starts_with(L"https://") && url.find(L'/', 8) == url.size() - 1 ? url.substr(8, url.size() - 9) : url;
    const auto id = "internet.name." + target.id;
    // 仅网址列允许换行，保持两侧控件居中对齐。
    card.body(id, design::size::row_left, 0, 0, [&](Builder& inner) {
        constexpr float box = design::size::check_row, gap = 12;
        const float width = std::max(1.f, inner.width() - box - kControl - 2 * gap + 4);
        const float text_h = inner.measure_text(label, kLabel, width).height;
        const float h = std::max(design::size::row, std::ceil(text_h) + 14);
        const float cy = inner.y() + h / 2;
        Builder lead(inner.scene(), inner.canvas(), inner.layer(), inner.left(), box, cy - box / 2);
        Widget check;
        check.id = "internet.enabled." + target.id;
        check.kind = Kind::toggle;
        check.control = CompactControl::checkbox;
        check.role = Role::toggle;
        check.style = kLabel;
        check.name = url;
        check.checked = target.enabled;
        check.enabled = editable;
        check.action = [&ctx, target] { change_site(ctx, target, false); };
        control(lead, std::move(check), box);
        Builder words(inner.scene(), inner.canvas(), inner.layer(), inner.left() + box + gap, width, cy - text_h / 2);
        words.text(label, kLabel, "textPrimary", Role::text, id);
        Builder end(inner.scene(), inner.canvas(), inner.layer(), inner.left() + inner.width() - kControl, kControl, cy - kControl / 2);
        row_icon_button(end, {"internet.remove." + target.id, L"", ButtonStyle::plain,
            [&ctx, target] { change_site(ctx, target, true); }, "x", editable}, T("internet.remove") + L" " + url);
        inner.gap(h);
    }, true);
}

void site_card(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    const auto& app = ctx.app;
    const auto& targets = app.website_targets();
    const bool editable = !snap.busy && !app.read_only();
    const bool room = targets.size() < WebsiteTarget::maximum_count;
    const auto& configuration_error = app.website_configuration_error();
    SettingsCard card(b, "home.websites", T("internet.targets.title"));
    for (const auto& target : targets) website_row(card, ctx, target, editable);
    const auto has_text = [&ctx] {
        return ctx.ui.internet_url.find_first_not_of(L" \r\n\t\u3000") != std::wstring::npos;
    };
    const bool clear = !room && !ctx.ui.internet_url.empty();
    if (room || clear) {
        const bool typed = has_text();
        const auto label = clear ? T("internet.clearDraft") : typed ? T("fluent.sites.add") : T("fluent.sites.presets");
        const float width = !clear && !typed ? selector_width(b, label) : label_width(b, label) + 2 * design::size::button_pad;
        const auto inset = std::max(7.f, (design::size::row - field_height(b)) / 2);
        card.body("internet.add.row", design::size::row_left, inset, inset, [&](Builder& inner) {
            inner.row({[&](Builder& field) {
                editor(field, "internet.url", T("internet.addLabel"), false, !ctx.app.read_only(),
                       !ctx.ui.internet_url.empty() && site_input_error(ctx.ui.internet_error));
            }, [&](Builder& add) {
                if (clear) {
                    card_buttons(add, {{"internet.clearDraft", label, ButtonStyle::secondary, [&ctx, shown = ctx.ui.internet_url] {
                        if (ctx.app.read_only() || !settings_active(ctx, kDetection) || ctx.ui.internet_url != shown ||
                            ctx.app.website_targets().size() < WebsiteTarget::maximum_count) return;
                        ctx.ui.internet_url.clear();
                        ctx.ui.internet_error.clear();
                        ctx.ui.clear_internet_input = true;
                        ctx.refresh();
                    }, "", !app.read_only()}});
                } else if (typed) {
                    card_buttons(add, {{"internet.add", label, ButtonStyle::secondary, [&ctx, has_text] {
                        if (has_text()) add_site(ctx, win::narrow(ctx.ui.internet_url), true);
                    }, "", editable}});
                } else {
                    Widget menu;
                    menu.id = "internet.presets";
                    menu.kind = Kind::button;
                    menu.control = CompactControl::combo;
                    menu.role = Role::button;
                    menu.style = kLabel;
                    menu.text = label;
                    menu.name = T("internet.presets.title");
                    menu.enabled = editable;
                    menu.action = [&ctx] { preset_menu(ctx); };
                    control(add, std::move(menu), field_height(add));
                }
            }}, {0, width}, 8, 80);
        }, true);
    }
    if (!targets.empty()) {
        const bool system = app.website_follow_system_proxy();
        const std::vector<std::wstring> modes{T("settings.form.system"), T("settings.access.direct")};
        CardRow access{"internet.strategy.heading", "globe", T("settings.access"), T("settings.form.scope")};
        access.detail_id = "internet.strategy.scope";
        if (!system) access.detail += L"。" + T("website.strategy.direct.detail");
        card.row(access, selector_width(b, modes[system ? 0 : 1]), field_height(b), [&](Builder& end) {
            combo(end, ctx, "internet.strategy", T("settings.access"), modes, system ? 0 : 1, !snap.busy && !app.read_only(), [&ctx, system](int index) {
                    if (!settings_active(ctx, kDetection) || ctx.app.read_only() || ctx.app.snapshot().busy ||
                        ctx.app.website_targets().empty() || ctx.app.website_follow_system_proxy() != system) return;
                    ctx.app.set_website_proxy(index == 0);
                    ctx.refresh();
                });
        });
    }
    card.finish();
    if (!configuration_error.empty() && configuration_error != ctx.ui.internet_error)
        card_note(b, T(configuration_error), "warning", Role::status, "internet.configuration");
    if (!ctx.ui.internet_error.empty()) card_note(b, T(ctx.ui.internet_error), "danger", Role::status, "internet.error");
    // 输入框与错误提示无法同时显示时，优先保留原生输入框，避免回车后失焦。
    if (ctx.ui.home_focus == "internet.url" && ctx.ui.overlays.empty()) {
        if (const auto* field = b.scene().find("internet.url")) {
            auto& pane = b.scene().pane(*field);
            const auto* error = b.scene().find("internet.error");
            const auto bottom = error ? error->rect.bottom : field->rect.bottom;
            if (bottom - pane.scroll > pane.viewport.bottom) {
                const auto available = pane.viewport.bottom - pane.viewport.top;
                const auto margin = std::clamp((available - (bottom - field->rect.top)) / 2, 0.f, 16.f);
                pane.scroll = std::min(bottom - pane.viewport.bottom + margin, field->rect.top - pane.viewport.top);
            }
            ctx.ui.home_focus.clear();
        }
    }
    const auto checked = std::count_if(targets.begin(), targets.end(), [](const auto& site) { return site.enabled; });
    if (snap.probe_mode == ProbeMode::quick && checked)
        card_note(b, T("internet.quickSkips"), "textSecondary", Role::text, "internet.presets.detail");
    else if (checked > 3 && ctx.ui.internet_error.empty() && configuration_error.empty())
        card_note(b, T("settings.form.manySites"), "textSecondary", Role::text, "internet.manySites");
    else if (targets.empty() && ctx.ui.internet_error.empty())
        card_note(b, T("fluent.sites.empty"), "textSecondary", Role::text, "home.websites.summary");
}

void detection_settings(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    const auto& app = ctx.app;
    {
        SettingsCard card(b, "settings.checks");
        const bool quick = snap.probe_mode == ProbeMode::quick;
        const auto select = [&ctx, quick](int index) {
        if (!settings_active(ctx, kDetection)) return;
        const auto now = ctx.app.snapshot();
        if (now.busy || quick != (now.probe_mode == ProbeMode::quick)) return;
        ctx.app.set_probe(index == 0 ? ProbeMode::quick : ProbeMode::complete);
        ctx.refresh();
    };
        CardRow mode{"settings.probe", "gauge", T("settings.method"), T(quick ? "fluent.mode.quickDetail" : "fluent.mode.completeDetail")};
        const auto shown = T(quick ? "fluent.mode.quick" : "fluent.mode.complete");
        card.row(mode, selector_width(b, shown), field_height(b), [&](Builder& end) {
            combo(end, ctx, "probe.mode", T("settings.method"), {T("settings.form.quick"), T("settings.form.complete")},
                  quick ? 0 : 1, !snap.busy, select);
            end.scene().widgets.back().text = shown;
        });
        const bool enabled = app.settings().background_checks;
        CardRow background{"settings.background.row", "clock", T("fluent.background")};
        background.title_role = Role::text;
        card.toggle(background, "settings.background", T("fluent.background"), enabled, [&ctx, enabled] {
            if (!settings_active(ctx, kDetection) || ctx.app.settings().background_checks != enabled ||
                ctx.app.read_only() || !ctx.app.settings_writable()) return;
            ctx.app.set_background_checks(!enabled);
            ctx.refresh();
        },
            !app.read_only() && app.settings_writable());
    }
    card_gap(b);
    site_card(b, ctx, snap);
    card_gap(b);
    SettingsCard card(b, "settings.proxy", T("settings.proxy.title"));
    const auto& net = app.network();
    const bool tunnel = snap.tunnel || net.tunnel.tunnel || net.path.tunnel;
    const auto& proxy = app.proxy_summary().state;
    CardRow direct{"settings.proxy.row", "route", T("compact.caption.direct"),
        T(tunnel ? "fluent.direct.tunnel" : proxy == "on" ? "fluent.direct.proxy" : proxy == "off" && net.tunnel_known ? "direct.off" : "fluent.direct.unknown")};
    direct.title_role = Role::text;
    card.button(direct, "settings.proxyAssistant", T("settings.form.proxy"), [&ctx] {
            if (settings_active(ctx, kDetection)) ctx.open("proxyAssistant");
        });
}

void release_panel(SettingsCard& card, ViewContext& ctx, const std::wstring& message) {
    const auto& ui = ctx.ui;
    const auto title = F("settings.updates.notes", {{"version", win::narrow(ui.update_version)}});
    CardRow notes{"settings.updates.row", "dl", title,
                  ui.update_notes.empty() ? T("settings.updates.noNotes") : ui.update_notes};
    notes.detail_id = "settings.updates.notes";
    card.row(notes);
    card.body(notes.id, design::size::row_indent, 0, 12, [&](Builder& inner) {
        const bool blocked = ui.copied == "update.installUnsaved" || ui.copied == "update.installBusy";
        inner.text(message, TextStyle::caption, blocked ? "warning" : "textSecondary", Role::status, "settings.updates.status");
        inner.gap(8);
        const bool ready = !ctx.app.read_only() && !ui.update_version.empty() && !ui.update_checking && !ui.update_installing;
        const auto run = [&ctx, shown = ui.update_version, offer = ui.update_offer_id](bool install) {
            const auto& now = ctx.ui;
            if (!settings_active(ctx, kGeneral) || ctx.app.read_only() || !now.update_available ||
                now.update_checking || now.update_installing || shown.empty() ||
                shown != now.update_version || offer != now.update_offer_id) return;
            if (install) {
                if (now.update_can_install && ctx.install_update && !now.tutorial_visible)
                    ctx.install_update(shown, offer);
            } else if (!ctx.app.offline_smoke()) ctx.open("releasePage");
        };
        std::vector<ButtonSpec> buttons;
        if (ui.update_can_install || ui.update_installing) {
            const bool enabled = ready && ui.update_can_install && ctx.install_update && !ui.tutorial_visible;
            buttons.push_back({"settings.updates.install", T(ui.update_installing ? "settings.updates.installing" :
                               "settings.updates.install"), ButtonStyle::primary,
                               [run, enabled] { if (enabled) run(true); }, "", enabled});
        }
        buttons.push_back({"settings.updates.open", T("settings.form.release"), ButtonStyle::secondary,
                           [run] { run(false); }, "", ready && !ctx.app.offline_smoke()});
        action_row(inner, buttons);
    });
}

void general_settings(Builder& b, ViewContext& ctx) {
    const auto& app = ctx.app;
    {
        SettingsCard card(b, "settings.basics");
        const std::vector<std::wstring> looks{T("settings.appearance.system"), T("settings.appearance.light"), T("settings.appearance.dark")};
        const auto current = app.settings().appearance;
        const int look = current == Appearance::system ? 0 : current == Appearance::light ? 1 : 2;
        card.row({"settings.appearance", "half", T("settings.appearance.title")}, selector_width(b, looks[look]), field_height(b), [&](Builder& end) {
            combo(end, ctx, "appearance", T("settings.appearance.title"), looks, look, true, [&ctx, current](int index) {
                  if (!settings_active(ctx, kGeneral) || current != ctx.app.settings().appearance) return;
                  ctx.app.set_appearance(index == 0 ? Appearance::system : index == 1 ? Appearance::light : Appearance::dark);
                  ctx.refresh();
              });
        });
        const bool on = app.launch_enabled();
        CardRow launch{"settings.launch.label", "radio", T("settings.form.launch")};
        launch.title_role = Role::text;
        if (app.notice() == "error.launchUpdate" || (on && !app.launch_approved())) {
            const bool failed = app.notice() == "error.launchUpdate";
            launch.detail = T(failed ? "error.launchUpdate" : "error.launchApproval");
            launch.detail_id = failed ? "settings.launch.error" : "settings.launch.approval";
            launch.detail_color = "warning";
            launch.detail_role = Role::status;
        }
        card.toggle(launch, "settings.launch", T("settings.form.launch"), on, [&ctx, on] {
            if (!settings_active(ctx, kGeneral) || ctx.app.read_only() || ctx.app.launch_enabled() != on) return;
            ctx.app.set_launch(!on);
            ctx.refresh();
        }, !app.read_only());
        CardRow pin{"settings.taskbar.label", "pin", T("settings.form.taskbar")};
        pin.detail_id = "settings.taskbar.detail";
        settings_button_row(b, card, pin, {"settings.taskbar", T("fluent.pin"), ButtonStyle::secondary, [&ctx] {
            if (settings_active(ctx, kGeneral) && !ctx.app.offline_smoke()) ctx.open("taskbarSettings");
        }, "external-link", !app.offline_smoke()});
        CardRow notify{"settings.notifications.label", "bell", T("fluent.notify")};
        notify.title_role = Role::text;
        card.toggle(notify, "settings.notifications", T("fluent.notify"), ctx.ui.notifications_enabled, [&ctx] {
            if (settings_active(ctx, kGeneral) && !ctx.app.read_only() && !ctx.app.offline_smoke() &&
                ctx.ui.update_preferences_writable) ctx.open("toggleNotifications");
        },
            !app.read_only() && !app.offline_smoke() && ctx.ui.update_preferences_writable);
    }
    // Leave the full hit area on all six help rows, even in a compact window.
    constexpr float section_gap = 16.f;
    b.gap(section_gap);
    {
        const bool enabled = !app.read_only() && !app.offline_smoke();
        const bool checking = ctx.ui.update_checking && !ctx.ui.update_background_checking;
        const auto test = T("update.test");
        const auto test_width = label_width(b, test) + 8;
        SettingsCard card(b, "settings.updates", T("fluent.group.update"),
            test_width, [&](Builder& side) {
                // 通知回执放在标题栏的空隙里，不占用版本说明的行高。
                if (!ctx.ui.test_notice_feedback.empty()) {
                    const auto result = T(ctx.ui.test_notice_feedback);
                    const auto width = label_width(b, result, TextStyle::caption) + 2;
                    const auto top = side.y() + (std::max(20.f, b.canvas().line_height(TextStyle::body)) + 2 -
                                                 b.canvas().line_height(TextStyle::caption)) / 2;
                    Builder feedback(b.scene(), b.canvas(), b.layer(), side.left() - width - 8, width, top);
                    feedback.text(result, TextStyle::caption, "textSecondary", Role::status, "settings.updates.testResult");
                    b.scene().widgets.back().live = true;
                }
                heading_link(side, "settings.updates.test", test, enabled, [&ctx] {
                    if (settings_active(ctx, kGeneral) && !ctx.app.read_only() && !ctx.app.offline_smoke())
                        ctx.open("testUpdateNotice");
                });
            });
        CardRow version{"settings.updates.row", "dl", T("app.name"),
            ctx.ui.update_message.empty() ? F("fluent.version", {{"version", kVersion}}) : ctx.ui.update_message};
        if (!ctx.ui.update_installing && ctx.ui.copied.starts_with("update.")) version.detail = T(ctx.ui.copied);
        version.title_role = Role::text;
        version.detail_id = "settings.updates.status";
        version.detail_role = Role::status;
        if (ctx.ui.update_available) {
            release_panel(card, ctx, version.detail);
        } else {
            settings_button_row(b, card, version, {"settings.updates.check",
                T(checking ? "settings.updates.checking" : "settings.updates.check"), ButtonStyle::secondary, [&ctx] {
                    if (!ctx.app.read_only() && !ctx.app.offline_smoke() && settings_active(ctx, kGeneral) &&
                        (!ctx.ui.update_checking || ctx.ui.update_background_checking)) ctx.open("checkUpdates");
                }, "", enabled && !checking});
        }
        CardRow automatic{"settings.updates.auto.row", "redo", T("settings.updates.auto")};
        automatic.title_role = Role::text;
        card.toggle(automatic, "settings.updates.auto", T("settings.updates.auto"), ctx.ui.updates_enabled, [&ctx] {
                if (settings_active(ctx, kGeneral) && !ctx.app.read_only() && !ctx.app.offline_smoke() &&
                    ctx.ui.update_preferences_writable) ctx.open("toggleUpdates");
            },
            enabled && ctx.ui.update_preferences_writable);
    }
    b.gap(section_gap);
    SettingsCard card(b, "settings.data", T("fluent.group.more"));
    CardRow tutorial{"settings.tutorial.label", "show", T("fluent.help.beginner")};
    tutorial.title_role = Role::text;
    card.button(tutorial, "settings.tutorial", tutorial.title, [&ctx] {
        if (!settings_active(ctx, kGeneral)) return;
        ctx.ui.tutorial_step = 1;
        ctx.open("tutorial");
    });
    CardRow help{"settings.help.label", "help", T("fluent.help")};
    help.title_role = Role::text;
    card.button(help, "settings.help", help.title, [&ctx] { if (settings_active(ctx, kGeneral)) ctx.open("help"); });
    CardRow about{"settings.about.label", "info", T("about.title")};
    about.title_role = Role::text;
    card.button(about, "settings.about", T("about.title"), [&ctx] { if (settings_active(ctx, kGeneral)) ctx.open("about"); });

    const bool exporting = app.diagnostics_export_running();
    const auto& feedback = app.diagnostics_export_feedback();
    CardRow report{"settings.export.row", "share", T("fluent.report"), feedback.empty() ? L"" : T(feedback)};
    report.title_role = Role::text;
    if (!feedback.empty()) {
        report.detail_id = "settings.export.feedback";
        report.detail_role = Role::status;
        report.detail_color = record_feedback_color(feedback);
    }
    const auto go = T(exporting ? "records.cancelExport" : "fluent.report.go");
    settings_button_row(b, card, report, {"settings.export", go, ButtonStyle::secondary,
        [&ctx, exporting, revision = app.diagnostics_export_revision()] {
            if (ctx.ui.page != Page::settings || ctx.ui.settings_tab != kGeneral || !ctx.ui.overlays.empty() ||
                ctx.app.diagnostics_export_picking() || ctx.app.diagnostics_export_revision() != revision ||
                ctx.app.diagnostics_export_running() != exporting) return;
            export_record_report(ctx);
            ctx.refresh();
        }, "", !app.diagnostics_export_picking()});
    CardRow account{"settings.deleteAccount.row", "person", T("fluent.savedAccount")};
    account.title_role = Role::text;
    if (ctx.ui.account_feedback == "account.deleted") {
        account.detail = T("account.deleted");
        account.detail_id = "settings.deleteAccount.feedback";
        account.detail_role = Role::status;
        account.detail_color = "success";
    } else if (!app.snapshot().has_saved) account.detail = T("fluent.savedAccount.none");
    settings_button_row(b, card, account, {"settings.deleteAccount", T("fluent.delete"), ButtonStyle::secondary, [&ctx] {
        if (!settings_active(ctx, kGeneral) || !ctx.app.can_delete_account()) return;
        ctx.ui.account_feedback.clear();
        ctx.ui.show_password = false;
        ctx.open("accountDelete");
    }, "", app.can_delete_account()});
    CardRow uninstall{"settings.uninstall.row", "bin", T("fluent.uninstall")};
    uninstall.title_role = Role::text;
    if (!ctx.ui.uninstall_feedback.empty()) {
        uninstall.detail = T(ctx.ui.uninstall_feedback);
        uninstall.detail_id = "settings.uninstall.feedback";
        uninstall.detail_role = Role::status;
        uninstall.detail_color = "danger";
    }
    settings_button_row(b, card, uninstall, {"settings.uninstall", T("fluent.uninstall.go"), ButtonStyle::secondary, [&ctx] {
        if (!settings_active(ctx, kGeneral) || ctx.app.read_only() || ctx.app.offline_smoke()) return;
        ctx.ui.uninstall_feedback = open_uninstaller().error_key;
        ctx.refresh();
    }, "", !app.read_only() && !app.offline_smoke()});
}

}  // namespace

std::function<void(ViewContext&, const std::string&)> compact_network_first_click(const ViewContext& ctx, const std::string& widget) {
    constexpr std::string_view prefix = "memory.name.";
    if (!widget.starts_with(prefix) || !login_page_active(ctx) || ctx.ui.network_edit_pending()) return {};
    const auto id = widget.substr(prefix.size());
    const auto records = ctx.app.remembered_networks();
    const auto record = std::find_if(records.begin(), records.end(), [&](const auto& item) { return item.id == id; });
    if (id.empty() || record == records.end()) return {};
    const bool was_selected = ctx.ui.settings_network_selection == id;
    return [widget, id, was_selected, created = record->created, name = ctx.app.network_name(id),
            epoch = ctx.app.snapshot().epoch](ViewContext& view, const std::string& hit) {
        if (hit != widget || !login_page_active(view) || view.ui.network_edit_pending() ||
            (was_selected ? !view.ui.settings_network_selection.empty() : view.ui.settings_network_selection != id)) return;
        const auto state = view.app.snapshot();
        if (epoch != state.epoch || state.memory_unreadable || !same_record(view.app, id, created, name)) return;
        view.ui.settings_network_selection = id;
        compact_settings_rename_network(view, id);
    };
}

void compact_settings_rename_network(ViewContext& ctx, const std::string& id) {
    if (!login_page_active(ctx) || id.empty() || ctx.ui.network_edit_pending() ||
        ctx.ui.settings_network_selection != id || ctx.app.snapshot().memory_unreadable) return;
    const auto records = ctx.app.remembered_networks();
    if (std::none_of(records.begin(), records.end(), [&](const auto& item) { return item.id == id; })) return;
    ctx.ui.begin_network_edit(id, false, ctx.app.network_name_known(id) ? win::widen(ctx.app.network_name(id)) : L"");
    ctx.open("memoryRename");
}

bool compact_settings_save_account(ViewContext& ctx) {
    const auto state = ctx.app.snapshot();
    if (!login_page_active(ctx) || ctx.app.credential_read_failed() ||
        (!state.unsaved_changes && !ctx.app.account_area_review_required()) ||
        !state.draft_complete || state.busy || state.sleeping) return false;
    if (ctx.pending_area(state)) {
        ctx.open("reviewPanelArea");
        return false;
    }
    ctx.ui.show_password = false;
    const auto result = ctx.app.save_account();
    switch (result) {
        case ConnectionEngine::SaveResult::saved:
        case ConnectionEngine::SaveResult::unchanged: {
            const auto saved = ctx.app.snapshot();
            const bool confirmed = result == ConnectionEngine::SaveResult::saved && saved.generation &&
                !ctx.app.account_area_review_required() && !ctx.pending_area(saved) && ctx.app.notice() != "compact.state.checkAuto";
            ctx.ui.account_feedback = confirmed ? "account.savedDone" : "";
            // 复用窗口的两秒反馈计时器。标记仅含保存代次，过期后原位恢复脱敏摘要。
            if (confirmed) {
                ctx.ui.home_focus = "page.start";
                if (ctx.copied) ctx.copied(saved_feedback_id(*saved.generation));
            }
            ctx.ui.settings_edit_account = false;
            ctx.refresh();
            return true;
        }
        case ConnectionEngine::SaveResult::invalid: ctx.ui.account_feedback = "account.invalid"; break;
        case ConnectionEngine::SaveResult::failed: ctx.ui.account_feedback = "account.saveFailed"; break;
    }
    ctx.refresh();
    return false;
}

void compact_settings_discard_account(ViewContext& ctx) {
    if (!login_page_active(ctx) || !editing_account(ctx, ctx.app.snapshot())) return;
    ctx.ui.show_password = false;
    ctx.ui.settings_edit_account = false;
    if (ctx.app.snapshot().unsaved_changes) ctx.app.discard_draft();
    ctx.ui.reload_account_inputs = true;
    ctx.ui.account_feedback.clear();
    ctx.refresh();
}

void compact_settings_action(Builder& b, ButtonSpec action, std::wstring name) {
    action_button(b, std::move(action), std::move(name));
}

void compact_settings_actions(Builder& b, const std::vector<ButtonSpec>& actions) {
    action_row(b, actions);
}

void compact_select_login_area(ViewContext& ctx, CampusArea choice, const EngineSnapshot& shown, std::uint64_t draft) {
    if (!login_page_active(ctx) || !ctx.app.settings_writable() || choice == shown.area) return;
    const auto current = ctx.app.snapshot();
    if (current.busy || current.sleeping || current.epoch != shown.epoch || current.area != shown.area ||
        current.generation != shown.generation || draft != ctx.app.draft_revision() || ctx.pending_area(current))
        return ctx.refresh();
    if (current.unsaved_changes) {
        auto& panel = ctx.panel ? *ctx.panel : ctx.ui;
        panel.begin_home_area(current);
        panel.home_form_area = choice;
        ++panel.home_form_generation;
        ctx.ui.show_password = false;
        return ctx.open("reviewPanelArea");
    }
    ctx.app.set_area(choice);
    ctx.refresh();
}

void build_compact_settings_tabs(Builder& b, ViewContext& ctx) {
    const std::array labels{T("settings.tabs.login"), T("settings.tabs.detection"), T("settings.tabs.general")};
    constexpr std::array icons{"key", "activity", "settings"};
    constexpr float gap = 2, chrome = 2 * design::size::tab_pad + design::size::icon + 8;
    const auto height = std::max(design::size::tab_height, std::ceil(b.canvas().line_height(kLabel)) + 8);
    // 按选中时的粗体字宽预留空间，避免切换时相邻选项卡移位。
    std::array<float, 3> widths{};
    float total = 2 * gap;
    for (std::size_t i = 0; i < labels.size(); ++i) total += widths[i] = label_width(b, labels[i], TextStyle::body_strong) + chrome;
    if (total > b.width()) widths.fill((b.width() - 2 * gap) / 3);
    float left = b.left();
    D2D1_RECT_F mark{};
    for (int index = kLogin; index <= kGeneral; ++index) {
        const float width = widths[static_cast<std::size_t>(index)];
        Widget tab;
        tab.kind = Kind::nav;
        tab.control = CompactControl::tab;
        tab.style = kLabel;
        tab.button = ButtonStyle::plain;
        tab.rect = D2D1::RectF(left, b.y(), left + width, b.y() + height);
        tab.id = "settings.tab." + std::to_string(index);
        tab.group = "settings.tab";
        tab.text = tab.name = labels[static_cast<std::size_t>(index)];
        tab.icon = icons[static_cast<std::size_t>(index)];
        tab.color = "textSecondary";
        tab.role = Role::tab;
        tab.focusable = true;
        tab.checked = ctx.ui.settings_tab == index;
        tab.enabled = ctx.ui.overlays.empty();
        tab.radius = tokens::kRadiusSmall;
        tab.action = [&ctx, index] { switch_tab(ctx, index); };
        tab.step = [&ctx, index](int delta) { switch_tab(ctx, (index + delta + 3) % 3); };
        if (tab.checked) {
            const float x = left + (width - design::size::tab_underline_w) / 2, y = b.y() + height - design::size::tab_underline_h - 1;
            mark = D2D1::RectF(x, y, x + design::size::tab_underline_w, y + design::size::tab_underline_h);
        }
        b.add(std::move(tab));
        left += width + gap;
    }
    Widget pill;
    pill.kind = Kind::panel;
    pill.control = CompactControl::pill;
    // 指示条不加入 group，避免方向键将其当作选项卡。
    pill.rect = mark;
    b.add(std::move(pill));
    b.gap(height);
}

void build_compact_settings(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const status::Presentation&) {
    if (!ctx.app.settings_writable()) {
        b.text(T("error.settingsUnreadable"), kLabel, "warning", Role::status, "settings.unreadable");
        b.gap(kRowGap);
    }
    if (ctx.app.read_only()) {
        b.text(T("settings.readOnlyLaunch"), TextStyle::caption, "warning", Role::status, "settings.readOnly");
        b.gap(tokens::kSpaceS);
    }
    const auto first = b.scene().widgets.size();
    switch (ctx.ui.settings_tab) {
        case kGeneral: general_settings(b, ctx); break;
        case kDetection: detection_settings(b, ctx, snap); break;
        default: login_settings(b, ctx, snap); break;
    }
    balance_card_text(b, first);
}

}  // namespace szu::app

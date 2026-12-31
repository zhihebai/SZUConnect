// 深大随连 Windows 设计参数。只有数值，没有绘制，也不包含 Windows 头文件。
// 单位：长度为 DIP，时间为秒，颜色为 0xRRGGBBAA。
#pragma once
#include <cstdint>

namespace szu::design {

// ---------------------------------------------------------------- 尺寸
namespace size {
// 面板与窗口
inline constexpr float panel_width = 360;        // 托盘浮窗，和系统的快捷设置同宽。字号放大时按 文字比例 × 360，再受工作区限制
inline constexpr float panel_radius = 8;         // DWMWCP_ROUND
inline constexpr float panel_gap = 12;           // 离任务栏和屏幕边缘的距离（Windows 11 系统浮窗的惯例）
inline constexpr float split_width = 660;        // 窗口达到这个宽度，历史与详情并排
inline constexpr float wide_width = 780;         // 点最大化按钮时的宽度
inline constexpr int settings_width = 460, settings_height = 620, direct_width = settings_width, direct_height = 530;
inline constexpr int tool_limit = 800, help_width = settings_width, help_height = 600, about_width = 320, about_height = 318;
inline constexpr float dialog_width = 368, toast_width = 364;
inline constexpr float titlebar = 32, caption_button_width = 46, taskbar = 48;
inline constexpr float detach_distance = 18;     // 拖过 18 DIP 脱离托盘，之前有阻力
// 面板内部，自上而下
inline constexpr float pad = 20;                 // 左右留白，所有文字对齐到这里
inline constexpr float header_top = 15, header_top_window = 6, title_line = 28, subtitle_line = 17;
inline constexpr float line_gap = 5, line_area = 44, line_y = 20, line_below = 11, line_below_history = 7;   // 线在 44 高的区域里，y = 20；下面再留 11
inline constexpr float line_start = 34, line_end = 26;          // 第一站的 x；右端圆点离右边的距离
inline constexpr float history_left = 6, history_spare = 44;     // 时间轴从 x = 6 画起，总长 = 宽 − 44
inline constexpr float names_height = 16, names_gap = 12, bar_height = 48, bar_right = 14;     // 底栏 48，露出亚克力本身；上面的内容再盖一层 layer
inline constexpr float more_right = 12, more_top = 12, more_top_window = 36;                  // “⋯” 按钮 32 × 32
inline constexpr float station_row = 34, history_row = 29, dense_row = 26, strip_height = 40, history_max = 264;
// 控件
inline constexpr float control_height = 32, control_radius = 4, button_pad = 11, field_pad = 10, icon = 16, icon_button = 32;
inline constexpr float field_action = 28, field_action_padding = 2, field_action_space = field_action + 2 * field_action_padding + 2;
inline constexpr float combo_left = 12, combo_gap = 14, combo_arrow = 10, combo_right = 11;
inline constexpr float combo_padding = combo_left + combo_gap + combo_arrow + combo_right;
inline constexpr float toggle_w = 40, toggle_h = 20, knob = 12, knob_hover = 14, knob_press_w = 17, knob_press_h = 14, toggle_label_gap = 12;
inline constexpr float check = 20, check_radius = 4, check_glyph = 12, check_row = 28, check_label_gap = 8;
inline constexpr float radio_dot = 12, radio_dot_hover = 14, radio_dot_press = 10;
inline constexpr float menu_item = 32, menu_icon_column = 28, menu_min_width = 216, menu_item_margin_x = 4, menu_item_margin_y = 2, menu_pad_y = 2, menu_radius = panel_radius, menu_text_pad = 11, menu_check_column = 24;
inline constexpr float tab_height = 40, tab_pad = 12, tab_underline_w = 20, tab_underline_h = 3;
inline constexpr float list_row = 36, list_tools = 36, accent_bar_w = 3, accent_bar_h = 16;
inline constexpr float focus_outer = 2, focus_inner = 1, focus_offset = 1;
// 设置行：图标 20，标题 14，说明 12，控件在右。同组合成一张卡，行间一条细线
inline constexpr float row = 48, row_two = 60, row_left = 16, row_right = 14, row_icon = 20, row_gap = 14, row_indent = 50, card_radius = 6, group_gap = 20, group_head = 27;
inline constexpr float page_left = 20, page_right = 20, page_top = 12, page_bottom = 24, foot = 64;
// 设置页表单（旧）
inline constexpr float form_label = 84, form_gap_x = 16, form_gap_y = 12, form_inner = 4, form_left = 24, form_right = 28, form_top = 18, form_bottom = 24, form_label_top = 6;
}  // namespace size

// ---------------------------------------------------------------- 字级。只有三档，不要再加
namespace type {
inline constexpr float title = 20, title_line = 28;      // 半粗。状态、对话框标题
inline constexpr float ask = 16, ask_line = 22;          // 半粗。需要用户选择时的标题
inline constexpr float body = 14, body_line = 20;        // 按钮、开关、列表、设置
inline constexpr float caption = 12, caption_line = 17;  // 副标题、站名、时间、说明
inline constexpr int regular = 400, strong = 600;
}  // namespace type

// ---------------------------------------------------------------- 时间
namespace time {
inline constexpr double faster = 0.083, fast = 0.167, normal = 0.250;   // WinUI 三档
inline constexpr double page = 0.300, pill = 0.333, expand = 0.333, menu = 0.250, dialog = 0.250;   // 换页、指示条、展开、菜单、对话框
inline constexpr double resize = 0.340;                                 // 面板往上长、站展开
inline constexpr double fade = 0.240;                                   // 文字换新
inline constexpr double open = 0.590, close = 0.390, contact = 0.78;    // 托盘展开与收回，行程 78% 接住
inline constexpr double tooltip_delay = 0.520, flare = 0.900, wave = 0.700;
}  // namespace time

// ---------------------------------------------------------------- 颜色
struct Colors {
    std::uint32_t text, text2, text3;                  // 主、次、弱
    std::uint32_t hair;                                // 分隔线
    std::uint32_t flyout, window, dialog;              // 不透明回退、窗口底、对话框底
    std::uint32_t field, field_focus, fill, fill_press;
    std::uint32_t ok, ok_text, warn, warn_text, bad, bad_text;
    std::uint32_t accent, accent_hover, accent_press, on_accent, accent_text, accent_off, on_accent_off;
    std::uint32_t button, button_hover, button_press, button_edge, button_edge_hover, accent_edge;
    std::uint32_t field_edge, field_edge_bottom, ring, box, focus, focus_inner, flyout_edge;
    std::uint32_t bar, card, card_edge, foot, notice, menu;
};
// 默认强调色是 Windows 蓝。真机请读 UISettings 的 AccentDark1（浅色）与 AccentLight2（深色）替换 accent*。
inline constexpr Colors kLight{
    0x000000E4, 0x0000009E, 0x00000072, 0x00000014, 0xF9F9F9FF, 0xF3F3F3FF, 0xFAFAFBFF,
    0xFFFFFFDB, 0xFFFFFFFF, 0x0000000A, 0x00000006, 0x28A745FF, 0x0F7B0FFF, 0xEE8500FF, 0x9D5D00FF, 0xD9342BFF, 0xC42B1CFF,
    0x0067C0FF, 0x1975C5FF, 0x3183CAFF, 0xFFFFFFFF, 0x003E92FF, 0x00000037, 0xFFFFFFFF,
    0xFFFFFF5C, 0x9ACBFF30, 0x4D82AE38, 0x2945611F, 0x285B8C38, 0xFFFFFF24,
    0x0000000F, 0x00000072, 0x00000072, 0x00000006, 0x000000E4, 0xFFFFFFB3, 0x00000017,
    0x00000007, 0xFFFFFFB3, 0x0000000F, 0xE4E4E4FF, 0xEE85001C, 0xFBFBFBFF};
inline constexpr Colors kDark{
    0xFFFFFFFF, 0xFFFFFFC8, 0xFFFFFF8B, 0xFFFFFF15, 0x2B2B2BFF, 0x202020FF, 0x2C2C2CFF,
    0xFFFFFF10, 0x1E1E1EFF, 0xFFFFFF0F, 0xFFFFFF0B, 0x30D158FF, 0x6CCB5FFF, 0xFF9F0AFF, 0xFCE100FF, 0xFF5A50FF, 0xFF99A4FF,
    0x4CC2FFFF, 0x47B1E8FF, 0x42A1D2FF, 0x000000FF, 0x99EBFFFF, 0xFFFFFF28, 0xFFFFFF87,
    0xD3E8FF14, 0xBADFFF26, 0xA8D6FF0E, 0xDBEDFF1A, 0xD2E9FF36, 0xFFFFFF2B,
    0xFFFFFF12, 0xFFFFFF8B, 0xFFFFFF8B, 0x0000001A, 0xFFFFFFFF, 0x000000B3, 0x00000080,
    0x00000030, 0xFFFFFF0D, 0x0000001A, 0x1A1A1AFF, 0xFF9F0A1F, 0x2C2C2CFF};
// 高对比：不用上面两套。text/边框=COLOR_WINDOWTEXT，底=COLOR_WINDOW，选中=COLOR_HIGHLIGHT/HIGHLIGHTTEXT，
// 按钮=COLOR_BTNFACE/BTNTEXT，禁用=COLOR_GRAYTEXT，链接=COLOR_HOTLIGHT。圆点仍用实心/空心区分，不靠颜色。

}  // namespace szu::design

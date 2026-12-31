// 自绘菜单：Windows 11 的亚克力浮层，带图标，深浅色都对。
// 用法和 TrackPopupMenuEx 一样：照常拼好 HMENU，返回选中的命令号，0 表示没选。菜单怎么拼、选中后做什么都不用改。
// 高对比主题、带子菜单、或窗口建不起来时，自动退回系统菜单。
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace szu::app {

UINT popup_menu(HWND owner, HMENU menu, UINT flags, POINT at);

/// 给一项配图标。name 是 szu_icons.inc 里的名字（带 f. 前缀），必须是静态字符串。
void set_menu_glyph(HMENU menu, UINT command, const char* name);

/// 主窗口在主题、文字大小、动效设置变化时告诉菜单一声。
struct MenuStyle {
    bool dark = false, high_contrast = false, acrylic = false, motion = true;
    float text_scale = 1;
};
void set_menu_style(const MenuStyle& style);
const MenuStyle& menu_style();   // 确认小窗也用同一份

/// 菜单从哪个控件打开。主窗口在执行控件动作前设好，动作做完自动还原。
/// 下拉框：菜单和它等宽，选中项正好盖在它上面；其余按钮：右对齐，出现在下方，放不下就翻到上方。
class MenuAnchor {
public:
    MenuAnchor(HWND window, RECT screen, bool combo, bool keyboard, bool leading = false);
    ~MenuAnchor();
    MenuAnchor(const MenuAnchor&) = delete;
    MenuAnchor& operator=(const MenuAnchor&) = delete;
};

}  // namespace szu::app

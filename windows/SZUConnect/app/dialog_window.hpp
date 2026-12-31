// 独立确认窗与内嵌对话框共用按钮顺序，确认在左，取消在右。
// 像 MessageBox 一样停在这里等结果，期间主窗口不可操作。默认焦点在取消，回车不会误触执行。
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

namespace szu::app {

struct DialogText {
    std::wstring title, body;
    std::wstring action;       // 执行按钮。空着就只有一个“好”
    bool primary = false;      // 执行按钮用不用强调色。退出、撤销这类要想一想的留 false
};
/// 返回 true 表示点了执行按钮。窗口建不起来时退回系统消息框。
bool confirm_dialog(HWND owner, const DialogText& text);

#ifdef SZU_VIEW_TESTING
struct DialogPaintEvidence {
    unsigned frames = 0, exit_frames = 0;
    float first_opacity = 1, first_zoom = 1, first_background = 1;
    float opacity = 1, zoom = 1, background = 1, exit_from = 0;
    bool exiting = false;
    bool composed = false, clock_running = false, limited = false, monotonic = true;
};
DialogPaintEvidence dialog_paint_for_testing(HWND window);
bool save_dialog_for_testing(HWND window, const wchar_t* filename);
#endif

}  // namespace szu::app

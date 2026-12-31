#pragma once

#include <string_view>

#include "views.hpp"

namespace szu::app {

// Copy feedback belongs to one window. An export started in any window
// supersedes it even when the picker fails before a worker is started.
inline void copy_record_summary(ViewContext& ctx) {
    ctx.ui.records_copy_revision = ctx.app.diagnostics_export_revision();
    ctx.ui.records_feedback = ctx.app.copy_diagnostics(ctx.hwnd) ? "records.copyDone" : "records.copyFailed";
    ctx.ui.copy_notice = UiState::CopyNotice::records;
}

inline void export_record_report(ViewContext& ctx) {
    const auto revision = ctx.app.diagnostics_export_revision();
    if (ctx.app.diagnostics_export_running()) ctx.app.cancel_diagnostics_export();
    else ctx.app.export_diagnostics(ctx.hwnd);
    if (revision != ctx.app.diagnostics_export_revision()) ctx.ui.records_feedback.clear();
}

inline bool current_record_copy(const ViewContext& ctx) {
    return !ctx.ui.records_feedback.empty() && !ctx.app.diagnostics_export_picking() &&
        !ctx.app.diagnostics_export_running() && ctx.ui.records_copy_revision == ctx.app.diagnostics_export_revision();
}

inline const char* record_feedback_color(std::string_view key) {
    if (key == "records.copyFailed" || key == "records.exportFailed") return "warning";
    if (key == "records.copyDone" || key == "records.exportDone") return "success";
    return "textSecondary";
}

}  // namespace szu::app

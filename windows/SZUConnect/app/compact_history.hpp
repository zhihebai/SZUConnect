#pragma once
#include "views.hpp"
#include "link_motion.hpp"
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace szu::app {

constexpr bool compact_menu_info_anchor(std::string_view id, std::string_view topic) {
    return (id == "records.filter" && topic == "records") ||
        (id == "records.export" && (topic == "recordDiagnostics" || topic == "records")) ||
        (id == "network.more" && (topic == "proxyModes" || topic == "probe"));
}

std::wstring configure_history_line(ViewContext& ctx, motion::LineInput& input);
void build_history_axis(Builder& b, const UiState& ui, float y);
int compact_initial_station(const CompactStatus& display, const EngineSnapshot& snapshot);
void compact_station(ViewContext& ctx, int station);
struct HistoryPreview {
    std::optional<std::size_t> sample;
    std::optional<motion::Id> gap;
};
HistoryPreview history_preview(const UiState& ui, const motion::Timeline& shown, double x, double width);
std::string select_history_gap(UiState& ui, motion::Id gap);
bool close_history_layer(UiState& ui);
bool compact_site_preflight(const AppController& app, const EngineSnapshot& snapshot, const InternetCheckReport& report);
#ifdef SZU_VIEW_TESTING
void test_history_menus(ViewContext& ctx, const std::function<void(HMENU,const char*)>& capture);
void test_revoke_menu(ViewContext& ctx, const std::function<bool(bool,bool)>& choose,
                      const std::function<bool()>& confirm);
void test_site_preflight_menu(ViewContext& ctx, const std::function<bool(bool)>& choose,
                              const std::function<bool()>& confirm);
#endif
std::optional<double> next_history_change(const UiState& ui, double now);
struct HistoryToolbar {
    std::size_t first = 0, end = 0;
    float bottom = 0, minimum_list = 0;
    void pin_if_room(Scene& scene, float footer) const;
};
HistoryToolbar build_compact_history(Builder& b, ViewContext& ctx, double now = AppController::wall_now());
void build_compact_network(Builder& b, ViewContext& ctx, const EngineSnapshot& snapshot, const status::Presentation& presentation);

}  // namespace szu::app

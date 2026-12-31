#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "views.hpp"

namespace szu::app {

#ifdef SZU_VIEW_TESTING
void set_settings_menu_selection(UINT command);
void set_settings_menu_capture(std::function<void(HMENU)> capture);
#endif

bool compact_settings_save_account(ViewContext& ctx);
void compact_settings_discard_account(ViewContext& ctx);
void compact_settings_rename_network(ViewContext& ctx, const std::string& id);
std::function<void(ViewContext&, const std::string&)> compact_network_first_click(const ViewContext& ctx, const std::string& widget);
void compact_settings_action(Builder& b, ButtonSpec action, std::wstring name = {});
void compact_settings_actions(Builder& b, const std::vector<ButtonSpec>& actions);
void compact_select_login_area(ViewContext& ctx, CampusArea choice, const EngineSnapshot& shown, std::uint64_t draft);
void build_compact_settings_tabs(Builder& b, ViewContext& ctx);
void build_compact_settings(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const status::Presentation& p);

}  // namespace szu::app

#pragma once

namespace szu::app {
class Builder;
struct ViewContext;

void build_help_search(Builder& b, ViewContext& ctx);
void build_compact_help(Builder& b, ViewContext& ctx, bool include_search = true);
void build_compact_about(Builder& b, ViewContext& ctx);
}  // namespace szu::app

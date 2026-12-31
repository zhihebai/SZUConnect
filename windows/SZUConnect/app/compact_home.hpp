#pragma once

#include "views.hpp"

namespace szu::app {

void compact_check(ViewContext& ctx, const CompactRevision& revision, bool cancel, bool full = false, bool immediate = false);
bool compact_can_login_once(const EngineSnapshot& snap, const CompactStatus& state);
bool compact_defer_account_edits(ViewContext& ctx);
void compact_review_pending_area(ViewContext& ctx, bool enable);
void compact_login(ViewContext& ctx, AppController::LoginOrigin origin = AppController::LoginOrigin::panel);
void fit_compact_station_group(Scene& scene, float height, bool animating);
void finish_compact_home(Builder& b, ViewContext& ctx, const EngineSnapshot& snap);
void compact_resume(ViewContext& ctx);
void compact_release_tls(ViewContext& ctx);
int compact_detach_inset(Canvas& canvas, const Scene& scene, float width);
void build_compact_toolbar(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const status::Presentation& presentation);
struct CompactPanes {
    bool fixed_header = false;
    bool history = false;
    bool network = false;
};
CompactPanes build_compact_home(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const status::Presentation& presentation);

}

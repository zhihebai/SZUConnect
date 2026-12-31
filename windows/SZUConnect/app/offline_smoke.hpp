#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "runtime.hpp"
#include "canvas.hpp"
#include "smoke_options.hpp"
namespace szu::app {
inline constexpr std::array<const char*, 24> kSmokeFrameLabels{
    "home", "home-dark", "home-large", "details", "details-dark", "history", "history-search", "split-560", "split-680",
    "login", "detection", "general", "login-large", "help", "help-search", "about", "licenses", "proxy", "network-short",
    "home-125", "home-150", "home-175", "home-200", "login-max"};
inline constexpr std::size_t kSmokeBitmapBudgetBytes = 48 * 1024 * 1024;
inline constexpr std::size_t kSmokeBitmapHeaderBytes = 54;
struct SmokeFrame {
    std::string page;
    unsigned width = 0, height = 0, dpi = 96, ink = 0;
    float text_scale = 1;
    bool dark = false;
    std::vector<std::uint8_t> bmp;
};
struct SmokeTraySample {
    SmokeFrame layer;
    std::string step;
    double elapsed_ms = 0, expansion = 0;
    unsigned width = 0, height = 0, clip_width = 0, clip_height = 0, alpha = 255;
    unsigned layer_alpha = 0;
    bool visible = false, layered = false, opening = false, running = false;
};
struct SmokeTrayTrace {
    struct HandoffFrame {
        double elapsed_ms;
        unsigned layer_alpha;
        bool host_masked;
    };
    bool requested = false, completed = false, masked_before_show = true;
    unsigned shows = 0, positions = 0, sizes = 0;
    std::vector<SmokeTraySample> samples;
    std::vector<HandoffFrame> handoff;
};
struct SmokeResult {
    bool window_created = false, canvas_initialized = false, clean_shutdown = false, fake_auth_passed = false;
    int render_frames = 0, scene_widgets = 0, checked_layouts = 0;
    int interaction_checks = 0, native_edits = 0, tools_checked = 0, press_cycles = 0;
    int window_presentations_checked = 0, hidden_frames_prepared = 0;
    int background_change_messages = 0, background_model_updates = 0, background_latest_presentations = 0;
    unsigned background_change_rebuilds = 0;
    int background_uia_blocks = 0, background_uia_visible_invocations = 0;
    std::vector<std::string> native_painted_pages;
    std::vector<SmokeFrame> visual_frames;
    SmokeTrayTrace tray_trace;
    std::string failure;
};
class SmokeReceipt {
public:
    explicit SmokeReceipt(const std::wstring& path);
    ~SmokeReceipt();
    bool valid() const { return file_ != INVALID_HANDLE_VALUE; }
    const std::string& error() const { return error_; }
    bool finish(const SmokeResult& result, const RuntimeEvidence* evidence);
private:
    HANDLE file_ = INVALID_HANDLE_VALUE;
    std::vector<HANDLE> parents_;
    std::wstring frame_prefix_;
    std::string error_;
};
}  // namespace szu::app

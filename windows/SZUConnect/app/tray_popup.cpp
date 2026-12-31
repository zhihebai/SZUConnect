#include "tray_popup.hpp"
#include "window_frame.hpp"

#include "canvas.hpp"
#include "szu_kit.hpp"
#include "scene.hpp"
#include "theme.hpp"

#include <d2d1.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace szu::app {
using Microsoft::WRL::ComPtr;

namespace {
// Animation is the only cache consumer. Never keep widget labels or callbacks.
std::size_t surface_key(const Scene& scene) {
    std::size_t key = scene.widgets.size();
    const auto add = [&](const auto& value) {
        key ^= std::hash<std::decay_t<decltype(value)>>{}(value) + 0x9e3779b9U + (key << 6) + (key >> 2);
    };
    if (scene.signal_input) {
        const auto& signal = *scene.signal_input;
        add(signal.tone); add(signal.position); add(signal.attachment); add(signal.result);
        add(signal.details); add(signal.station); add(signal.history != nullptr);
        add(signal.lift); add(signal.width); add(signal.visible);
        add(signal.busy); add(signal.probing); add(signal.selected); add(signal.marker);
        if (signal.history) {
            add(signal.history->gaps.size());
            for (const auto& gap : signal.history->gaps) {
                add(gap.id); add(gap.first); add(gap.last);
            }
        }
    }
    for (const auto& item : scene.widgets) {
        if (item.kind == Kind::field || item.secret) return 0;
        const auto rect = scene.visible_rect(item);
        add(item.kind); add(item.id); add(item.text); add(item.detail); add(item.icon);
        add(item.enabled); add(item.checked); add(item.color); add(item.tone);
        add(rect.left); add(rect.top); add(rect.right); add(rect.bottom);
    }
    return key;
}

bool client_frame(HWND host, RECT& rect) {
    POINT origin{};
    if (!GetClientRect(host, &rect) || IsRectEmpty(&rect) || !ClientToScreen(host, &origin)) return false;
    OffsetRect(&rect, origin.x, origin.y);
    return true;
}

LRESULT CALLBACK glass_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
        case WM_NCHITTEST: return HTTRANSPARENT;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            const auto dc = BeginPaint(window, &ps);
            FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            EndPaint(window, &ps);
            return 0;
        }
    }
    return DefWindowProcW(window, message, wp, lp);
}
}  // namespace

struct TrayPopup::Surface {
    HWND host = nullptr, layer = nullptr, glass = nullptr;
    RECT glass_clip{};
    void frame_decoration(bool hidden) {
        // Explicitly rounded windows keep a full-size shadow even with a region.
        const auto corners = hidden ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
        DwmSetWindowAttribute(host, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners);
        // The host owns its border policy across the entire attachment.
        const DWMNCRENDERINGPOLICY policy = hidden ? DWMNCRP_DISABLED : DWMNCRP_USEWINDOWSTYLE;
        DwmSetWindowAttribute(host, DWMWA_NCRENDERING_POLICY, &policy, sizeof policy);
    }
    void retire_glass() {
        if (glass) DestroyWindow(std::exchange(glass, nullptr));
        glass_clip = {};
    }
    // Bound the input-transparent blur to the moving ink.
    // Never copy screen pixels. The real host retains input and accessibility.
    // The host returns to its normal band as soon as it hides. Its outgoing
    // animation must keep the icon visible over the taskbar until it lands.
    static HWND empty_layer(DWORD topmost = WS_EX_TOPMOST) {
        const DWORD flags = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | topmost;
        return CreateWindowExW(flags, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    bool prepare_glass() {
        if (!acrylic) return false;
        if (glass) return true;
        const DWORD flags = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_TOPMOST;
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"SZUConnect.TransientGlass";
        cls.lpfnWndProc = glass_proc;
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        glass = CreateWindowExW(flags, cls.lpszClassName, L"", WS_POPUP, origin.x, origin.y, 1, 1,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!glass) return false;
        const int rounded = 2;
        const COLORREF border = DWMWA_COLOR_NONE;
        DwmSetWindowAttribute(glass, DWMWA_WINDOW_CORNER_PREFERENCE, &rounded, sizeof rounded);
        DwmSetWindowAttribute(glass, DWMWA_BORDER_COLOR, &border, sizeof border);
        const BOOL enabled = TRUE;
        DwmSetWindowAttribute(glass, DWMWA_TRANSITIONS_FORCEDISABLED, &enabled, sizeof enabled);
        const MARGINS margins{-1,-1,-1,-1};
        return set_panel_blur(glass, true) && SUCCEEDED(DwmExtendFrameIntoClientArea(glass, &margins));
    }
    bool project_glass(const motion::TrayPose& pose, bool stage) {
        if (!glass) return false;
        // The compositor can paint the backdrop outside a window region. Bound
        // the HWND itself to this frame, including when the panel reverses.
        const auto& r = pose.clip;
        RECT next{LONG(std::ceil(r.left)), LONG(std::ceil(r.top)),
                  LONG(std::floor(r.left + r.width)), LONG(std::floor(r.top + r.height))};
        if (layout.work.width > 0 && layout.work.height > 0) {
            const auto& w = layout.work;
            const RECT work{LONG(w.left), LONG(w.top), LONG(w.left + w.width), LONG(w.top + w.height)};
            if (!IntersectRect(&next, &next, &work)) next = {};
        }
        if (IsRectEmpty(&next)) {
            glass_clip = {};
            if (IsWindowVisible(glass)) ShowWindow(glass, SW_HIDE);
            return true;
        }
        if (EqualRect(&glass_clip, &next) && IsWindowVisible(glass)) return true;
        const int width = next.right - next.left, height = next.bottom - next.top;
        const UINT keep = stage || IsWindowVisible(glass) ? SWP_NOZORDER : 0;
        const HWND behind = masked && IsWindowVisible(host) ? host : layer;
        if (!SetWindowPos(glass, behind, next.left, next.top, width, height,
                          SWP_NOACTIVATE | SWP_NOOWNERZORDER | keep | (stage ? 0 : SWP_SHOWWINDOW))) return false;
        glass_clip = next;
        UpdateWindow(glass);
        return true;
    }
    RECT client{}, mask{};
    std::optional<motion::TrayPose> pending_input;
    bool seed_ready = false;
    bool submit_shadow = false;
    bool restore_blur = false, masked = false, presented = false, handed_off = false, native_ready = false;
    BYTE layer_alpha = 255;
    std::size_t key = 0;
    motion::TrayLayout layout{};
    POINT origin{};
    SIZE size{};
    HDC dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ old_bitmap = nullptr;
    bool shadow_cached = false, glyph_cached = false;
    float density = 1;
    D2D1_COLOR_F background{};
    std::uint32_t shell_ink = 0;
    design::TrayMark mark;
    design::SignalLine signal;
    design::FlightInput flight{};
    motion::LineInput input{};
    struct Band { double top, bottom; };
    std::vector<Band> labels;
    bool relay = false, acrylic = false, host_blur_ready = false;
    bool mixed_theme = false;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<ID2D1DCRenderTarget> target;
    ComPtr<ID2D1Bitmap> content;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<IDWriteFactory> write;
    std::unique_ptr<design::Kit> kit;

    ~Surface() {
        retire_glass();
        unmask();
        if (layer && IsWindow(layer)) DestroyWindow(layer);
        kit.reset();
        target.Reset();
        if (old_bitmap && old_bitmap != HGDI_ERROR) SelectObject(dc, old_bitmap);
        if (dc) DeleteDC(dc);
        if (dib) DeleteObject(dib);
    }

    bool submit(BYTE alpha) {
        POINT source{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
        if (!UpdateLayeredWindow(layer, nullptr, &origin, &size, dc, &source, 0, &blend, ULW_ALPHA)) return false;
        layer_alpha = alpha;
        presented = true;
        return true;
    }

    void unmask() {
        if (!masked) return;
        masked = false;
        pending_input.reset();
        if (!IsWindow(host)) return;
        SetWindowRgn(host, nullptr, FALSE);
        frame_decoration(false);
        if (std::exchange(restore_blur, false)) set_panel_blur(host, true);
        mask = {};
    }

    bool cover(const motion::TrayPose& pose) {
        if (!masked) {
            if (GetWindowLongPtrW(host, GWL_EXSTYLE) & WS_EX_LAYERED) return false;
            masked = true;
            // The native client stays in place for keyboard and hit testing.
            // Draw it clear until the two frames align to a physical pixel.
            restore_blur = acrylic && set_panel_blur(host, false);
            frame_decoration(true);
            InvalidateRect(host, nullptr, FALSE);
        }
        RECT r{};
        if (!GetWindowRect(host, &r)) return false;
        const auto& p = pose.clip;
        const RECT next{static_cast<LONG>(std::floor(p.left)) - r.left, static_cast<LONG>(std::floor(p.top)) - r.top,
                        static_cast<LONG>(std::ceil(p.left + p.width)) - r.left,
                        static_cast<LONG>(std::ceil(p.top + p.height)) - r.top};
        if (EqualRect(&mask, &next)) return true;
        // Some of the initial flight is entirely over the taskbar. Only the
        // intersection with the host changes what Windows can hit or draw.
        if (!IsRectEmpty(&mask)) {
            const RECT bounds{0, 0, r.right - r.left, r.bottom - r.top};
            RECT before{}, after{};
            IntersectRect(&before, &bounds, &mask);
            IntersectRect(&after, &bounds, &next);
            if (EqualRect(&before, &after)) return true;
        }
        HRGN region = CreateRectRgnIndirect(&next);
        if (!region) return false;
        if (!SetWindowRgn(host, region, FALSE)) { DeleteObject(region); return false; }
        mask = next;
        return true;
    }

    bool allocate(const Canvas& canvas) {
        const auto box = motion::tray_projection_bounds(layout);
        origin = {static_cast<LONG>(box.left), static_cast<LONG>(box.top)};
        size = {static_cast<LONG>(box.width), static_cast<LONG>(box.height)};
        if (!make_bitmap()) return false;
        const RECT bounds{0, 0, size.cx, size.cy};
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        d2d = canvas.drawing_factory();
        write = canvas.text_factory();
        return d2d && write && SUCCEEDED(d2d->CreateDCRenderTarget(&props, &target)) &&
            SUCCEEDED(target->BindDC(dc, &bounds)) && SUCCEEDED(target->CreateSolidColorBrush(background, &brush));
    }

    bool make_bitmap() {
        if (size.cx <= 0 || size.cy <= 0 || size.cx > 4096 || size.cy > 4096 ||
            static_cast<std::uint64_t>(size.cx) * size.cy > 4 * 1024 * 1024) return false;
        BITMAPINFO info{};
        auto& h = info.bmiHeader;
        h.biSize = sizeof h;
        h.biWidth = size.cx;
        h.biHeight = -size.cy;
        h.biPlanes = 1;
        h.biBitCount = 32;
        h.biCompression = BI_RGB;
        dc = CreateCompatibleDC(nullptr);
        void* bits = nullptr;
        dib = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dc || !dib || !bits) return false;
        old_bitmap = SelectObject(dc, dib);
        return old_bitmap && old_bitmap != HGDI_ERROR;
    }

    void create_kit(const Palette& palette, float text_scale) {
        kit = std::make_unique<design::Kit>(target.Get(), write.Get(), palette.dark ? design::kDark : design::kLight,
                                            palette.dark, design::Fonts{}, text_scale);
    }

    bool compose(Canvas& canvas, const Scene& scene, const Palette& palette, float dpi, float text_scale, float spin) {
        if (!kit) create_kit(palette, text_scale);
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmap> pixels;
        const UINT w = client.right - client.left, h = client.bottom - client.top;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &pixels))) return false;
        if (!canvas.attach_bitmap(host, dpi, pixels.Get())) return false;
        canvas.set_compact_type(true);
        canvas.set_text_scale(text_scale);
        canvas.defer_signal(relay);
        if (!canvas.begin()) return false;
        paint(canvas, acrylic ? palette.on_glass() : palette, scene, {}, w / density, h / density, spin, D2D1_COLOR_F{});
        return canvas.end() && SUCCEEDED(target->CreateBitmapFromWicBitmap(pixels.Get(), nullptr, &content));
    }

    void prepare_signal(const Scene& scene) {
        flight = motion::tray_input(layout);
        if (!layout.has_symbol || !scene.signal_input || !scene.signal_input->visible) return;
        const auto* widget = scene.find("home.signal");
        if (!widget || widget->layer != scene.top_layer()) return;
        const auto rect = scene.visible_rect(*widget);
        const auto view = scene.viewport(*widget);
        if (rect.top < (widget->scrolls ? view.top : 0) || (rect.top + 35) * density > client.bottom - client.top ||
            (widget->scrolls && rect.top + 35 > view.bottom)) return;
        input = *scene.signal_input;
        signal = still_signal(input);
        flight.line_top = rect.top;
        relay = true;
        if (!input.history && !input.details && flight.panel_h <= 174) return;
        for (const auto& item : scene.widgets) {
            if (item.text.empty()) continue;
            auto row = scene.visible_rect(item);
            if (item.scrolls) {
                const auto clip = scene.viewport(item);
                row.top = std::max(row.top, clip.top);
                row.bottom = std::min(row.bottom, clip.bottom);
            }
            if (row.bottom > row.top) labels.push_back({row.top, row.bottom});
        }
    }

    design::FlightFrame frame(motion::TrayProgress progress) const {
        if (!relay) return design::panel_frame(progress.pose(), flight);
        auto result = design::compose(progress.pose(), flight, mark, signal);
        // A busy icon can have a solid dot while the network still has an open socket.
        // Always preserve the exact shell glyph at rest and the live panel at handoff.
        const bool solid = signal.at == design::Break::ok && signal_tone(input) == design::Tone::ok;
        if (mark.solid() != solid || result.filled != solid) {
            const double fill = design::lerp(double(solid), double(mark.solid()), result.ink);
            const double shell = mark.solid() ? mark.dot : mark.ring + .5 * mark.ring_pen;
            result.filled = fill >= .5;
            result.socket_radius = design::lerp(4.95 * result.scale, shell, result.ink);
            if (fill > 0 && fill < 1) result.socket_fill = fill;
            else if (!result.filled) result.socket_radius -= .5 * result.ring_pen;
        }
        result.focused_station = input.station;
        if (input.station == 2) result.socket_radius += result.settle * result.scale;
        return result;
    }

    D2D1_RECT_F relative_rect(const motion::Bounds& box) const {
        return D2D1::RectF(static_cast<float>(box.left - origin.x), static_cast<float>(box.top - origin.y),
            static_cast<float>(box.left + box.width - origin.x), static_cast<float>(box.top + box.height - origin.y));
    }

    // Only suppress rows actually crossed by the uncropped strand. The rest of
    // the cached panel keeps its normal text timing in both directions.
    struct Mask { float top = 0, bottom = 0, opacity = 1; };
    Mask crossing(const design::FlightFrame& current, const D2D1_RECT_F& panel) const {
        if (labels.empty() || current.text_opacity <= 0 || current.settle > 0) return {};
        const auto radius = current.socket_radius + (current.filled ? 0. : current.ring_pen / 2);
        double low = current.socket.y - radius, high = current.socket.y + radius;
        const double pen = current.pen / 2;
        for (const auto& q : current.strand) {
            low = std::min(low, q.y - pen);
            high = std::max(high, q.y + pen);
        }
        if (signal.loose()) {
            low = std::min(low, current.strand.back().y - current.tip_radius);
            high = std::max(high, current.strand.back().y + current.tip_radius);
        }
        const auto k = density * current.scale;
        const auto first = (low * density - origin.y - panel.top - 1) / k;
        const auto last = (high * density - origin.y - panel.top + 1) / k;
        Mask result{panel.bottom, panel.top};
        for (const auto& row : labels) {
            const auto gap = std::max(first - row.bottom, row.top - last);
            if (gap >= 4) continue;
            result.top = std::min(result.top, static_cast<float>(panel.top + row.top * k));
            result.bottom = std::max(result.bottom, static_cast<float>(panel.top + row.bottom * k));
            result.opacity = std::min(result.opacity, static_cast<float>(design::ease(gap, 0, 4)));
        }
        return result;
    }

    // Explorer keeps the source icon until .005 (TrayGlyphs::get). On a
    // straight launch the panel is then below half an 8-bit alpha step.
    // A reversal can carry the extent back ahead of the fading material.
    static constexpr double glyph_threshold = .005;
    static bool resting_glyph(motion::TrayProgress progress) {
        return progress.expand < glyph_threshold && progress.opacity < .5 / 255.;
    }

    bool draw(motion::TrayProgress progress, bool native_base) {
        presented = false;
        glyph_cached = false;
        // Once the native client owns the panel, its shadow has fixed geometry.
        // Only the layered-window alpha fades. The cache belongs to this DIB,
        // so a new layout starts empty and every content draw invalidates it.
        const bool cache_shadow = native_base && progress.opacity == 1;
        if (cache_shadow && shadow_cached) return true;
        shadow_cached = false;
        if (!native_base && resting_glyph(progress)) {
            // At rest the whole image is the exact tray glyph. Keep the full
            // clear on reversal, but skip all panel drawing and line sampling.
            target->BeginDraw();
            target->SetTransform(D2D1::Matrix3x2F::Identity());
            target->Clear(D2D1::ColorF(0, 0, 0, 0));
            if (relay) {
                target->SetTransform(D2D1::Matrix3x2F::Scale(density, density) *
                    D2D1::Matrix3x2F::Translation(-static_cast<float>(origin.x), -static_cast<float>(origin.y)));
                kit->tray(mark, {flight.icon_x - 8, flight.icon_y - 8}, shell_ink, mark.wave);
            }
            glyph_cached = SUCCEEDED(target->EndDraw());
            return glyph_cached;
        }
        const auto current = native_base
            ? design::panel_frame(cache_shadow ? design::kOpen : progress.pose(), flight)
            : frame(progress);
        if (!native_base && !content && current.text_opacity > 0) return false;
        const auto pose = motion::tray_pose(layout, current);
        const auto rect = relative_rect(native_base ? layout.panel : pose.clip);
        const auto radius = static_cast<float>(std::min({current.radius * density * pose.scale,
                                                       pose.clip.width / 2, pose.clip.height / 2}));
        const auto round = D2D1::RoundedRect(rect, radius, radius);
        const auto opacity = static_cast<float>(current.panel_opacity);
        target->BeginDraw();
        target->SetTransform(D2D1::Matrix3x2F::Identity());
        target->Clear(D2D1::ColorF(0, 0, 0, 0));
        const bool clip_to_work = layout.work.width > 0 && layout.work.height > 0;
        if (clip_to_work) target->PushAxisAlignedClip(relative_rect(layout.work), D2D1_ANTIALIAS_MODE_ALIASED);
        if (opacity > 0) {
            const float step = static_cast<float>(density * current.scale);
            for (float width : {5.f, 2.f}) {
                const auto b = width * step * .5f;
                const auto shade = D2D1::RectF(rect.left - b, rect.top - b,
                                               rect.right + b, rect.bottom + b);
                brush->SetColor(D2D1::ColorF(0, 0, 0, opacity * .048f));
                target->DrawRoundedRectangle(D2D1::RoundedRect(shade, radius + b, radius + b), brush.Get(), 2 * b);
            }
        }
        // Compositing two copies of the tint would brighten the handoff.
        // Once the client is painted, the projection owns only its fading shadow.
        if (native_base) {
            if (clip_to_work) target->PopAxisAlignedClip();
            if (FAILED(target->EndDraw())) return false;
            shadow_cached = cache_shadow;
            return true;
        }
        auto tint = background;
        tint.a *= opacity;
        brush->SetColor(tint);
        target->FillRoundedRectangle(round, brush.Get());
        const auto alpha = static_cast<float>(current.panel_opacity * current.text_opacity);
        if (alpha > 0) {
            const auto inner = D2D1::RectF(rect.left, rect.top + radius, rect.right, rect.bottom - radius);
            const auto inset = D2D1::RectF(rect.left + radius, rect.top, rect.right - radius, rect.bottom);
            const auto crossing_rows = crossing(current, rect);
            const auto slice = [&](const D2D1_RECT_F& portion, float factor) {
                if (portion.top >= portion.bottom || portion.left >= portion.right || factor <= 0) return;
                target->PushAxisAlignedClip(portion, D2D1_ANTIALIAS_MODE_ALIASED);
                target->DrawBitmap(content.Get(), rect, alpha * factor,
                                   D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                target->PopAxisAlignedClip();
            };
            const auto image = [&](D2D1_RECT_F portion) {
                if (crossing_rows.opacity >= 1 || portion.bottom <= crossing_rows.top || portion.top >= crossing_rows.bottom)
                    return slice(portion, 1);
                slice({portion.left, portion.top, portion.right, crossing_rows.top}, 1);
                slice({portion.left, std::max(portion.top, crossing_rows.top), portion.right,
                       std::min(portion.bottom, crossing_rows.bottom)}, crossing_rows.opacity);
                slice({portion.left, crossing_rows.bottom, portion.right, portion.bottom}, 1);
            };
            image(inner);
            image(D2D1::RectF(inset.left, rect.top, inset.right, inner.top));
            image(D2D1::RectF(inset.left, inner.bottom, inset.right, rect.bottom));
        }
        if (clip_to_work) target->PopAxisAlignedClip();
        if (relay) {
            const bool docked = current.settle > 0;
            if (docked) target->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_ALIASED);
            const auto screen = D2D1::Matrix3x2F::Scale(density, density) *
                D2D1::Matrix3x2F::Translation(-static_cast<float>(origin.x), -static_cast<float>(origin.y));
            const auto cuts = history_cuts(input, current.settle);
            const auto stroke = [&](std::uint32_t ink) {
                target->SetTransform(screen);
                kit->flight(current, signal, signal_tone(input), ink, cuts);
            };
            if (mixed_theme && !docked && opacity >= .5f) {
                // Keep both parts legible while the line and socket cross the
                // edge at different times. The two clips never overpaint.
                const auto bands = motion::tray_ink_bands(layout);
                const auto portion = [&](motion::Bounds band, std::uint32_t ink) {
                    if (band.width <= 0 || band.height <= 0) return;
                    target->SetTransform(D2D1::Matrix3x2F::Identity());
                    target->PushAxisAlignedClip(relative_rect(band), D2D1_ANTIALIAS_MODE_ALIASED);
                    stroke(ink);
                    target->PopAxisAlignedClip();
                };
                portion(bands.shell, shell_ink);
                portion(bands.panel, kit->colors().text);
            } else stroke(shell_ink);
            if (input.history && docked) {
                const auto k = static_cast<float>(current.k);
                target->SetTransform(D2D1::Matrix3x2F::Scale(k, k * static_cast<float>(current.settle)) *
                    D2D1::Matrix3x2F::Translation(static_cast<float>(current.origin.x),
                        static_cast<float>(current.origin.y + signal.y * current.k * (1 - current.settle))) * screen);
                paint_history_marks(*kit, input);
            }
            if (docked) target->PopAxisAlignedClip();
        }
        return SUCCEEDED(target->EndDraw());
    }
};

TrayPopup::TrayPopup() = default;
TrayPopup::~TrayPopup() {
    for (auto window : {standby_, standby_glass_})
        if (window && GetWindowLongPtrW(window, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(this))
            DestroyWindow(window);
}
void TrayPopup::warm_up(HWND host, const Canvas& resources, const Palette& palette) {
    if (!host || !needs_warm_up()) return;
    // Only unused, hidden 1x1 windows survive idle. Never retain a panel image.
    if (!standby_) {
        standby_ = Surface::empty_layer();
        if (standby_) SetWindowLongPtrW(standby_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    }
    if (!standby_glass_ && resources.has_backdrop() && !palette.high_contrast) {
        // Build the blur host at rest. It remains hidden, with no scene or text.
        Surface glass;
        glass.host = host;
        glass.acrylic = true;
        if (glass.prepare_glass()) {
            standby_glass_ = std::exchange(glass.glass, nullptr);
            SetWindowLongPtrW(standby_glass_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        }
    }
    if (initialized_) return;
    initialized_ = true;
    // Load the software renderer once while idle, without showing any HWND
    // or reading the panel. All pixels and targets die with this small probe.
    Surface probe;
    probe.host = host;
    probe.client = {0, 0, 64, 24};
    probe.layout.panel = {0, 0, 64, 24};
    Canvas scratch;
    if (!scratch.init(&resources) || !probe.allocate(scratch)) return;
    Scene empty;
    empty.panel = true;
    empty.layers.front().viewport = D2D1::RectF(0, 0, 64, 24);
    if (!probe.compose(scratch, empty, palette, 96, 1, 0)) return;
    probe.target->BeginDraw();
    probe.target->Clear(D2D1::ColorF(0, 0, 0, 0));
    probe.kit->text(L"Wi-Fi", {}, {0, 0, 64, 24}, 0xffffffffu);
    probe.target->EndDraw();
}
std::optional<D2D1_POINT_2F> TrayPopup::project_hit(POINT client, motion::TrayProgress progress) const {
    if (!surface_ || progress.expand < .9 || progress.opacity * progress.pose().text() < .5) return std::nullopt;
    const auto& s = *surface_;
    const auto pose = motion::tray_pose(s.layout, progress);
    const double dx = s.client.left + client.x - pose.clip.left, dy = s.client.top + client.y - pose.clip.top;
    if (dx < 0 || dy < 0 || dx >= pose.clip.width || dy >= pose.clip.height) return std::nullopt;
    return D2D1::Point2F(static_cast<float>(dx / (s.density * pose.scale)), static_cast<float>(dy / (s.density * pose.scale)));
}
bool TrayPopup::align_opening() {
    if (!surface_ || !surface_->masked || !surface_->layer) return true;
    if (surface_->pending_input) {
        // ShowWindow and the synchronous paint can refresh the scene.
        // Cover the latest pose only after the visible client was cleared.
        for (int attempt = 0; attempt < 2 && !surface_->seed_ready; ++attempt) {
            RedrawWindow(surface_->host, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
            if (!surface_ || !surface_->pending_input) return true;
        }
        if (!surface_->seed_ready) return false;
        const auto pose = *surface_->pending_input;
        surface_->pending_input.reset();
        if (!surface_->cover(pose)) return false;
    }
    if (!surface_ || !surface_->masked || !surface_->layer) return true;
    const auto& s = *surface_;
    // Raising the host can put its input surface above the projected image.
    // Reorder once on explicit activation, never from the animation clock.
    constexpr UINT flags = SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    // project_glass establishes z-order when the prewarmed HWND first
    // becomes visible. A visible glass on a reversal needs alignment now.
    return SetWindowPos(s.layer, HWND_TOPMOST, 0, 0, 0, 0, flags) &&
           (!s.glass || !IsWindowVisible(s.glass) || SetWindowPos(s.glass, s.host, 0, 0, 0, 0, flags));
}

void TrayPopup::reveal() { if (surface_) surface_->unmask(); }
void TrayPopup::reset() { surface_.reset(); }
void TrayPopup::native_painted() {
    if (surface_ && surface_->pending_input && IsWindowVisible(surface_->host)) surface_->seed_ready = true;
    if (!surface_ || !surface_->handed_off || surface_->native_ready) return;
    auto& s = *surface_;
    s.native_ready = !s.submit_shadow || s.submit(255);
}

bool TrayPopup::covered() const { return surface_ && surface_->masked; }
bool TrayPopup::handed_off() const { return surface_ && surface_->handed_off; }
bool TrayPopup::motion_glass_visible() const {
    if (!surface_ || !surface_->glass || !IsWindowVisible(surface_->glass)) return false;
    RECT actual{};
    return GetWindowRect(surface_->glass, &actual) && EqualRect(&actual, &surface_->glass_clip);
}

BYTE TrayPopup::layer_alpha() const { return surface_ ? surface_->layer_alpha : 0; }
UINT TrayPopup::edge() const { return surface_ ? static_cast<UINT>(surface_->layout.edge) : ABE_BOTTOM; }

bool TrayPopup::matches_layout(HWND host, const motion::TrayLayout& layout) const {
    RECT client{};
    return surface_ && host == surface_->host && client_frame(host, client) && EqualRect(&surface_->client, &client) &&
        surface_->layout.origin == layout.origin && surface_->layout.edge == layout.edge &&
        surface_->layout.work == layout.work && surface_->layout.density == layout.density &&
        surface_->layout.has_symbol == layout.has_symbol;
}

bool TrayPopup::matches(HWND host, const motion::TrayLayout& layout, const Scene& scene) const {
    return matches_layout(host, layout) && surface_->key == surface_key(scene);
}

bool TrayPopup::refresh(HWND host, const motion::TrayLayout& layout, const Scene& scene, const Palette& palette,
                        bool taskbar_dark, float dpi, float text_scale, float spin, motion::TrayProgress progress,
                        const Canvas* resources) {
    if (!matches_layout(host, layout)) return false;
    const bool reversing_close = surface_->presented && !surface_->masked && !handed_off();
    if (reversing_close && IsWindowVisible(host)) return false;
    if (!reversing_close && surface_->key == surface_key(scene)) return true;
    // Keep the native mask and frozen tray glyph until a replacement frame is
    // ready. prepare() applies the same field and privacy checks as first paint.
    TrayPopup next;
    if (!next.prepare(host, layout, scene, palette, surface_->mark, taskbar_dark, dpi, text_scale, spin, surface_->acrylic, resources))
        return false;
    if (!surface_->presented) {
        surface_.swap(next.surface_);
        return true;
    }
    std::swap(next.surface_->layer, surface_->layer);
    std::swap(next.surface_->glass, surface_->glass);
    next.surface_->glass_clip = surface_->glass_clip;
    std::swap(next.surface_->masked, surface_->masked);
    std::swap(next.surface_->restore_blur, surface_->restore_blur);
    std::swap(next.surface_->mask, surface_->mask);
    std::swap(next.surface_->pending_input, surface_->pending_input);
    std::swap(next.surface_->seed_ready, surface_->seed_ready);
    next.surface_->host_blur_ready = surface_->host_blur_ready;
    next.surface_->handed_off = surface_->handed_off;
    next.surface_->native_ready = surface_->native_ready;
    next.surface_->layer_alpha = surface_->layer_alpha;
    surface_.swap(next.surface_);
    // start_popup will submit the new pixels with the reversed pose and set
    // the host's input mask before ShowWindow. Never present a stale generation.
    if (reversing_close) return true;
    if (handed_off()) RedrawWindow(host, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    return show_frame(progress, true);
}

bool TrayPopup::prepare(HWND host, motion::TrayLayout layout, const Scene& scene, const Palette& palette,
                        design::TrayMark mark, bool taskbar_dark, float dpi, float text_scale, float spin, bool acrylic,
                        const Canvas* resources, bool defer_content) {
    if (!host || !scene.signal_input || palette.high_contrast || scene.top_layer() != 0 || !std::isfinite(dpi) || dpi < 48 || dpi > 768 ||
        std::any_of(scene.widgets.begin(), scene.widgets.end(), [](const Widget& w) { return w.kind == Kind::field || w.secret; }))
        return false;
    initialized_ = true;
    auto next = std::make_unique<Surface>();
    auto& out = *next;
    if (!client_frame(host, out.client)) return false;
    const auto& c = out.client;
    out.host = host;
    out.key = surface_key(scene);
    out.density = dpi / 96;
    out.layout = motion::tray_at_panel(layout.origin, layout.edge,
        {double(c.left), double(c.top), double(c.right - c.left), double(c.bottom - c.top)}, dpi, layout.has_symbol, layout.work);
    out.acrylic = acrylic && !palette.high_contrast;
    out.background = scene.backdrop(palette, out.acrylic);
    out.shell_ink = taskbar_dark ? 0xffffffffu : 0x1b1b1bffu;
    out.mixed_theme = taskbar_dark != palette.dark;
    out.mark = mark;
    out.prepare_signal(scene);
    Canvas scratch;
    if (!scratch.init(resources) || !out.allocate(scratch)) return false;
    if (defer_content) out.create_kit(palette, text_scale);
    else if (!out.compose(scratch, scene, palette, dpi, text_scale, spin)) return false;
    surface_ = std::move(next);
    return true;
}

bool TrayPopup::needs_content() const {
    return surface_ && !surface_->content;
}

bool TrayPopup::prepare_content(const Scene& scene, const Palette& palette, float dpi, float scale, float spin,
                                const Canvas& resources) {
    if (!needs_content() || !scene.signal_input || scene.top_layer() != 0 || palette.high_contrast ||
        std::any_of(scene.widgets.begin(), scene.widgets.end(), [](const Widget& w) { return w.kind == Kind::field || w.secret; }) ||
        surface_->key != surface_key(scene)) return false;
    Canvas scratch;
    return scratch.init(&resources) && surface_->compose(scratch, scene, palette, dpi, scale, spin);
}

bool TrayPopup::show_frame(motion::TrayProgress progress, bool opening,
                           std::optional<motion::TrayProgress> backdrop, FlightTiming* trace) {
    if (!surface_) return false;
    auto* timing = trace && !trace->frames ? &trace->first : nullptr;
    auto& s = *surface_;
    if (!s.layer) {
        const auto take = [this](HWND& slot) -> HWND {
            if (!slot) return nullptr;
            const auto window = std::exchange(slot, nullptr);
            if (GetWindowLongPtrW(window, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this)) return nullptr;
            if (!(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
                DestroyWindow(window);
                return nullptr;
            }
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            return window;
        };
        s.layer = take(standby_);
        if (!s.layer) s.layer = Surface::empty_layer();
        if (s.acrylic && !s.glass) s.glass = take(standby_glass_);
        if (!s.layer) return false;
    }
    if (timing) timing->surface = motion_clock();
    const bool shadow_only = s.handed_off && s.native_ready;
    if (!opening) s.handed_off = s.native_ready = s.host_blur_ready = false;
    // Do not attach an invisible blur surface to the icon-only frame.
    // For a closing frame, create it before placing both windows in z-order.
    if (s.acrylic && !s.handed_off && progress.opacity > .16 && !s.prepare_glass()) {
        s.retire_glass();
        s.acrylic = false;
        s.background.a = 1;
    }
    // A reverse may reuse a visible layer that was raised on activation.
    // Place it behind the host before submitting the full closing image.
    const bool stage = !opening && IsWindowVisible(s.host);
    constexpr UINT keep = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (stage) {
        const UINT place = keep | (shadow_only ? SWP_HIDEWINDOW : 0);
        if (!SetWindowPos(s.layer, s.host, 0, 0, 0, 0, place)) return false;
        // Hidden glass joins the layer in the visibility batch below.
        if (s.glass && IsWindowVisible(s.glass) && !SetWindowPos(s.glass, s.layer, 0, 0, 0, 0, keep)) return false;
    }
    const auto weight = opening ? motion::tray_layer_weight(s.layout, progress) : 1.;
    const auto linear = static_cast<BYTE>(std::lround(weight * 255));
    const bool transfer = opening && !s.handed_off && s.masked && !s.pending_input &&
                          IsWindowVisible(s.host) && linear < 255;
    if (opening && !s.handed_off && !transfer) {
        const auto pose = motion::tray_pose(s.layout, progress);
        // A reversed client can retain its first visible region at handoff.
        if (s.pending_input) {
            s.pending_input = pose;
        } else if (!s.masked && progress.expand > 0 && !IsWindowVisible(s.host)) {
            s.pending_input = pose;
            s.seed_ready = false;
            // The tray icon itself may be entirely outside the host. Give
            // the first visible paint one real pixel on the nearest edge.
            const auto x = std::clamp(std::floor(s.layout.origin.x), double(s.client.left), double(s.client.right - 1));
            const auto y = std::clamp(std::floor(s.layout.origin.y), double(s.client.top), double(s.client.bottom - 1));
            if (!s.cover({{x, y, 1, 1}, 1})) return false;
        } else if (!s.cover(pose)) return false;
    }
    if (timing) timing->mask = motion_clock();
    // Establish the client backdrop under the still moving content before
    // swapping the text. Only the last three physical pixels need this overlap.
    if (opening && s.masked && !s.pending_input && s.restore_blur && !transfer && progress.expand > .97 &&
        motion::tray_remaining(s.layout, progress) <= 3) {
        if (set_panel_blur(s.host, true)) {
            s.restore_blur = false;
            s.host_blur_ready = true;
        }
    }
    if (transfer) {
        // Prepare the shadow before presenting the client. No CPU painting
        // between the native paint and the projection's content removal.
        auto* times = trace ? &trace->handoff : nullptr;
        if (times) times->start = motion_clock();
        if (!s.draw(progress, true)) return false;
        if (times) times->shadow = motion_clock();
        s.unmask();
        s.submit_shadow = true;
        s.handed_off = true;
        // Let DWM consume the last clipped transparent frame before either
        // surface changes its tint. At this point the remaining travel is subpixel.
        if (times) {
            times->unmasked = motion_clock();
            times->flush = s.acrylic;
        }
        if (s.acrylic) DwmFlush();
        if (times) times->synced = motion_clock();
        RedrawWindow(s.host, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME);
        s.submit_shadow = false;
        if (times) times->painted = motion_clock();
        if (!s.native_ready) return false;
    } else if (s.handed_off && !s.native_ready) {
        RedrawWindow(s.host, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME);
    }
    const bool native_base = s.handed_off && s.native_ready;
    const bool blur = s.acrylic && !native_base && !s.host_blur_ready && progress.opacity > .16;
    if (blur) {
        const auto pose = motion::tray_pose(s.layout, backdrop.value_or(progress));
        if (!s.project_glass(pose, stage)) {
            s.retire_glass();
            s.acrylic = false;
            s.background.a = 1;
        }
    } else if (s.glass && IsWindowVisible(s.glass)) {
        // Keep the hidden surface available for immediate reversals. Destroy it
        // after the fade, outside the first native frame's rendering budget.
        ShowWindow(s.glass, SW_HIDE);
    }
    // Reuse only pixels already submitted by this surface. The host's
    // clipping, clear, ordering and visibility must still follow every pose.
    const bool reuse = !native_base && s.presented && s.glyph_cached && s.layer_alpha == 255 &&
                       Surface::resting_glyph(progress);
    if (!transfer && !reuse && !s.draw(progress, native_base)) return false;
    if (timing) timing->drawn = motion_clock();
    if (!transfer && !reuse && !s.submit(native_base ? linear : 255)) return false;
    if (timing) timing->uploaded = motion_clock();
    // Raise the outgoing surfaces once, in the same batch that hides the
    // input host. Further position changes keep their existing z-order.
    if (!stage && !IsWindowVisible(s.layer)) ShowWindow(s.layer, SW_SHOWNOACTIVATE);
    if (stage) {
        auto batch = BeginDeferWindowPos(3);
        const auto queue = [&](HWND window, HWND after, UINT action) {
            if (batch) batch = DeferWindowPos(batch, window, after, 0, 0, 0, 0, keep | action);
        };
        queue(s.layer, HWND_TOPMOST, SWP_SHOWWINDOW);
        if (blur && s.glass && !IsRectEmpty(&s.glass_clip)) queue(s.glass, s.layer, SWP_SHOWWINDOW);
        queue(s.host, nullptr, SWP_NOZORDER | SWP_HIDEWINDOW);
        if (!batch || !EndDeferWindowPos(batch)) return false;
        if (blur && s.glass) UpdateWindow(s.glass);
    }
    if (timing) timing->visible = motion_clock();
    if (trace) {
        ++trace->frames;
        if (reuse) ++trace->reused;
        if (opening && !trace->glyph_release && progress.expand >= Surface::glyph_threshold)
            trace->glyph_release = motion_clock();
    }
    return true;
}

namespace {
bool behind_window(HWND window, HWND cover) {
    if (!IsWindowVisible(cover)) return false;
    for (int i = 0; i < 2048 && window; ++i) {
        window = GetWindow(window, GW_HWNDPREV);
        if (window == cover) return true;
    }
    return false;
}
}  // namespace

bool TrayPopup::place_cover_for_smoke(HWND host, HWND cover, const TrayPopup* reversing) {
    RECT panel{}, actual{}, overlap{};
    if (!GetWindowRect(host, &panel) || IsRectEmpty(&panel)) return false;
    // Bring an ordinary overlapping window to the front of its own band.
    // Do not adjust the product windows to manufacture the expected order.
    if (!SetWindowPos(cover, HWND_TOP, panel.left, panel.top, panel.right - panel.left, panel.bottom - panel.top,
                      SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW) ||
        !GetWindowRect(cover, &actual) || !IntersectRect(&overlap, &actual, &panel) ||
        (GetWindowLongPtrW(cover, GWL_EXSTYLE) & WS_EX_TOPMOST) || !behind_window(cover, host)) return false;
    return !reversing || !reversing->cover_error_for_smoke(cover);
}

const char* TrayPopup::cover_error_for_smoke(HWND cover) const {
    if (!surface_ || !IsWindowVisible(surface_->layer)) return "trayClosingLayerMissing";
    const auto& s = *surface_;
    const auto passive = [](HWND window) {
        constexpr DWORD flags = WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW;
        return (GetWindowLongPtrW(window, GWL_EXSTYLE) & flags) == flags &&
               GetForegroundWindow() != window && GetCapture() != window;
    };
    if (!passive(s.layer)) return "trayClosingLayerBand";
    if (!behind_window(cover, s.layer)) return "trayClosingLayerObscured";
    if (s.glass && IsWindowVisible(s.glass)) {
        if (!passive(s.glass)) return "trayClosingGlassBand";
        if (!behind_window(cover, s.glass) || !behind_window(s.glass, s.layer)) return "trayClosingGlassObscured";
    }
    return nullptr;
}

bool TrayPopup::read_smoke_frame(HWND host, UINT& width, UINT& height, std::vector<std::uint8_t>& pixels) const {
    width = height = 0;
    pixels.clear();
    wchar_t name[64]{};
    if (!surface_ || host != surface_->host || GetWindowThreadProcessId(host, nullptr) != GetCurrentThreadId() ||
        !GetClassNameW(host, name, 64) || std::wstring_view(name) != L"SZUConnect.OfflineSmoke.MainWindow.v1") return false;
    const auto& s = *surface_;
    RECT bounds{};
    if (!s.presented || !s.layer || !IsWindowVisible(s.layer) || !GetWindowRect(s.layer, &bounds) ||
        bounds.left != s.origin.x || bounds.top != s.origin.y ||
        bounds.right - bounds.left != s.size.cx || bounds.bottom - bounds.top != s.size.cy) return false;
    // Only the top-down BGRA bitmap already submitted by the isolated host.
    BITMAP bitmap{};
    if (!GdiFlush() || !GetObjectW(s.dib, sizeof bitmap, &bitmap) || !bitmap.bmBits ||
        bitmap.bmWidthBytes != s.size.cx * 4 || bitmap.bmBitsPixel != 32) return false;
    const auto* data = static_cast<const std::uint8_t*>(bitmap.bmBits);
    pixels.assign(data, data + std::size_t(bitmap.bmWidthBytes) * s.size.cy);
    if (s.layer_alpha != 255) {
        for (auto& channel : pixels)
            channel = static_cast<std::uint8_t>((unsigned(channel) * s.layer_alpha + 127) / 255);
    }
    width = static_cast<UINT>(s.size.cx);
    height = static_cast<UINT>(s.size.cy);
    return true;
}

#ifdef SZU_VIEW_TESTING
bool TrayPopup::has_relay_for_testing() const { return surface_ && surface_->relay; }
design::FlightFrame TrayPopup::flight_for_testing(motion::TrayProgress progress) const {
    return surface_ ? surface_->frame(progress) : design::FlightFrame{};
}
motion::Point TrayPopup::origin_for_testing() const {
    return {double(surface_->origin.x), double(surface_->origin.y)};
}

bool TrayPopup::frame_for_testing(motion::TrayProgress progress, IWICImagingFactory* imaging, IWICBitmap** image) {
    if (!surface_ || !imaging || !image || !surface_->draw(progress, false)) return false;
    GdiFlush();
    return SUCCEEDED(imaging->CreateBitmapFromHBITMAP(surface_->dib, nullptr, WICBitmapUsePremultipliedAlpha, image));
}
#endif
}  // namespace szu::app

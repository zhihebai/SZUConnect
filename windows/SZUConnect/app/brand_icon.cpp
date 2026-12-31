#include "brand_icon.hpp"
#include "compact_motion.hpp"

#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "../resources/resource.h"

namespace szu::app {

namespace {
struct OwnedIcon {
    HICON handle = nullptr;
    explicit OwnedIcon(HICON icon) : handle(icon) {}
    ~OwnedIcon() { if (handle) DestroyIcon(handle); }
    OwnedIcon(const OwnedIcon&) = delete;
    OwnedIcon& operator=(const OwnedIcon&) = delete;
};

Microsoft::WRL::ComPtr<ID2D1Bitmap> about_bitmap(IWICImagingFactory* factory, ID2D1RenderTarget* target,
                                                const D2D1_BITMAP_PROPERTIES& properties, int pixels) {
    using Microsoft::WRL::ComPtr;
    const auto module = GetModuleHandleW(nullptr);
    const auto resource = FindResourceW(module, MAKEINTRESOURCEW(IDR_ABOUT_ICON), RT_RCDATA);
    if (!resource) return {};
    const auto size = SizeofResource(module, resource);
    const auto data = LoadResource(module, resource);
    auto* bytes = data ? static_cast<BYTE*>(LockResource(data)) : nullptr;
    if (!bytes || !size) return {};

    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converted;
    if (FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(bytes, size)) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(factory->CreateFormatConverter(&converted)) ||
        FAILED(converted->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom))) return {};

    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<ID2D1Bitmap> bitmap;
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(converted.Get(), pixels, pixels, WICBitmapInterpolationModeFant)) ||
        FAILED(target->CreateBitmapFromWicBitmap(scaler.Get(), &properties, &bitmap))) return {};
    return bitmap;
}

void draw_tray_mark(const design::TrayMark& mark, motion::Drawing& drawing) {
    const auto points = mark.strand();
    drawing.begin({points.front().x, points.front().y}, {motion::Ink::tray, 1, design::TrayMark::pen});
    for (std::size_t i = 1; i < points.size(); ++i) drawing.line({points[i].x, points[i].y});
    drawing.circle({design::TrayMark::dot_x, mark.y()}, mark.solid() ? design::TrayMark::dot : design::TrayMark::ring,
                   {motion::Ink::tray, 1, design::TrayMark::ring_pen}, !mark.solid());
}

void draw_collapse(motion::Drawing& drawing, double alpha, UINT edge) {
    const auto point = [edge](double x, double y) -> motion::Point {
        switch (edge) {
            case ABE_LEFT:  return {16 - y, x};
            case ABE_TOP:   return {x, 16 - y};
            case ABE_RIGHT: return {y, x};
            default:        return {x, y};
        }
    };
    drawing.begin(point(4, 6.2), {motion::Ink::tray, alpha, design::TrayMark::pen});
    drawing.line(point(8, 10.2));
    drawing.line(point(12, 6.2));
}
}  // namespace

bool BrandIcon::draw(ID2D1RenderTarget* target, const D2D1_RECT_F& rect, float dpi) {
    if (!target || !std::isfinite(dpi) || dpi <= 0.0f ||
        !std::isfinite(rect.left) || !std::isfinite(rect.top) ||
        !std::isfinite(rect.right) || !std::isfinite(rect.bottom) ||
        rect.right <= rect.left || rect.bottom <= rect.top) return false;

    const double width = static_cast<double>(rect.right) - rect.left;
    const double height = static_cast<double>(rect.bottom) - rect.top;
    const int pixels = static_cast<int>(std::clamp(std::ceil(std::max(width, height) * dpi / 96.0), 1.0, 512.0));
    if (!bitmap_ || target_.Get() != target || dpi_ != dpi || pixel_size_ != pixels) {
        reset();
        Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(factory.GetAddressOf())))) return false;
        const auto properties = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
        if (width > 24) bitmap_ = about_bitmap(factory.Get(), target, properties, pixels);
        if (!bitmap_) {
            const OwnedIcon icon{static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP),
                                                              IMAGE_ICON, pixels, pixels, 0))};
            if (!icon.handle) return false;
            Microsoft::WRL::ComPtr<IWICBitmap> source;
            Microsoft::WRL::ComPtr<IWICFormatConverter> converted;
            if (FAILED(factory->CreateBitmapFromHICON(icon.handle, &source)) ||
                FAILED(factory->CreateFormatConverter(&converted)) ||
                FAILED(converted->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                             nullptr, 0.0, WICBitmapPaletteTypeCustom)) ||
                FAILED(target->CreateBitmapFromWicBitmap(converted.Get(), &properties, &bitmap_))) return false;
        }
        target_ = target;
        dpi_ = dpi;
        pixel_size_ = pixels;
    }
    target->DrawBitmap(bitmap_.Get(), &rect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, nullptr);
    return true;
}

void BrandIcon::reset() {
    bitmap_.Reset();
    target_.Reset();
    dpi_ = 0.0f;
    pixel_size_ = 0;
}

struct TrayGlyphs::Renderer {
    Microsoft::WRL::ComPtr<IWICBitmap> image;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> target;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> stroke;
    motion::Drawing drawing;

    bool init(int size) {
        Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(wic.GetAddressOf()))) ||
            FAILED(wic->CreateBitmap(size, size, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &image)) ||
            FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf()))) return false;
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        const auto caps = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                     D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        if (FAILED(factory->CreateWicBitmapRenderTarget(image.Get(), &props, &target)) ||
            FAILED(factory->CreateStrokeStyle(caps, nullptr, 0, &stroke)) ||
            FAILED(target->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &brush))) return false;
        const float scale = size / static_cast<float>(design::TrayMark::box);
        target->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
        return true;
    }

    HICON render(const design::TrayMark& mark, bool dark, int size, bool arrow, unsigned alpha, UINT edge) {
        drawing.clear();
        if (arrow) draw_collapse(drawing, alpha / 255., edge);
        else draw_tray_mark(mark, drawing);
        const SignalColors colors{D2D1::ColorF(dark ? 0xffffffu : 0x1b1b1bu)};
        target->BeginDraw();
        target->Clear(D2D1::ColorF(0, 0, 0, 0));
        const bool drawn = render_motion(factory.Get(), target.Get(), brush.Get(), stroke.Get(), nullptr, drawing, colors);
        if (FAILED(target->EndDraw()) || !drawn) return nullptr;

        BITMAPINFO bitmap{};
        bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap.bmiHeader.biWidth = size;
        bitmap.bmiHeader.biHeight = -size;
        bitmap.bmiHeader.biPlanes = 1;
        bitmap.bmiHeader.biBitCount = 32;
        void* pixels = nullptr;
        HBITMAP color = CreateDIBSection(nullptr, &bitmap, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!color) return nullptr;
        HICON icon = nullptr;
        if (pixels && SUCCEEDED(image->CopyPixels(nullptr, size * 4, size * size * 4, static_cast<BYTE*>(pixels)))) {
            // When the entire frame is clear, the shell may fall back to the monochrome AND mask.
            std::array<BYTE, 128 * 128 / 8> mask_bits{};
            if (arrow && !alpha) mask_bits.fill(0xff);
            if (HBITMAP mask = CreateBitmap(size, size, 1, 1, mask_bits.data())) {
                ICONINFO info{TRUE, 0, 0, mask, color};
                icon = CreateIconIndirect(&info);
                DeleteObject(mask);
            }
        }
        DeleteObject(color);
        return icon;
    }
};

design::TrayMark TrayGlyphs::for_state(std::string_view state) noexcept {
    if (state == "online") return {design::Mark::ok};
    if (state == "busy") return {design::Mark::busy};
    if (state == "attention") return {design::Mark::cut};
    if (state == "disconnected") return {design::Mark::none};
    return {design::Mark::idle};
}

void TrayGlyphs::draw_sample(std::string_view state, motion::Drawing& drawing) {
    if (state == "collapse") draw_collapse(drawing, 1, ABE_BOTTOM);
    else draw_tray_mark(for_state(state), drawing);
}

TrayGlyphs::TrayGlyphs() = default;
TrayGlyphs::~TrayGlyphs() { clear(); }

HICON TrayGlyphs::get(std::string_view state, bool dark, int pixel_size, bool animate, double now,
                      double collapse, UINT edge) {
    const int size = std::clamp(pixel_size, 12, 128);
    if (size != size_ || dark != dark_) {
        clear();
        size_ = size;
        dark_ = dark;
    }
    const bool arrow = std::isfinite(collapse) && collapse >= .005;
    const auto alpha = arrow ? static_cast<unsigned>(std::lround(design::Pose{collapse}.chevron() * 255)) : 0u;
    mark_ = for_state(state);
    const bool active = mark_.kind == design::Mark::busy && animate && !limit_motion() && std::isfinite(now);
    if (!active) wave_time_ = 0;
    else if (running_ && collapse == 0 && now > last_tick_) wave_time_ += now - last_tick_;
    last_tick_ = now;
    running_ = active && !arrow;
    unsigned slot = 0;
    switch (mark_.kind) {
        case design::Mark::ok: slot = 1; break;
        case design::Mark::cut: slot = 2; break;
        case design::Mark::none: slot = 3; break;
        case design::Mark::idle: break;
        case design::Mark::busy: {
            const auto phase = motion::Wave::index(wave_time_);
            mark_.wave = 2.2 * (1 - 2. * phase / motion::Wave::half_cycle);
            slot = wave_start + static_cast<unsigned>(phase);
            break;
        }
    }

    HICON& icon = icons_[arrow ? chevron : slot];
    if (icon && (!arrow || (chevron_alpha_ == alpha && chevron_edge_ == edge))) return icon;
    if (!renderer_) {
        renderer_ = std::make_unique<Renderer>();
        if (!renderer_->init(size)) renderer_.reset();
    }
    HICON next = renderer_ ? renderer_->render(mark_, dark, size, arrow, alpha, edge) : nullptr;
    if (!next) {
        renderer_.reset();
        running_ = false;
        if (arrow) return get(state, dark, size, false, now);
        const unsigned fallback = slot >= wave_start ? 4 : slot;
        const auto id = IDI_TRAY_BASE + fallback * 2 + (dark ? 1 : 0);
        next = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(id),
                                             IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
    }
    if (!next) return icon;
    if (icon) DestroyIcon(icon);
    icon = next;
    ready_ = true;
    if (arrow) {
        chevron_alpha_ = alpha;
        chevron_edge_ = edge;
    }
    return icon;
}

void TrayGlyphs::clear() noexcept {
    mark_ = {design::Mark::idle};
    wave_time_ = last_tick_ = 0;
    running_ = ready_ = false;
    renderer_.reset();
    for (auto& icon : icons_) {
        if (icon) DestroyIcon(icon);
        icon = nullptr;
    }
}

}  // namespace szu::app

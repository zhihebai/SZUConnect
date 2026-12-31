#pragma once

#include "canvas.hpp"

#include <cstdio>
#include <string_view>
#include <vector>

namespace nativepixels {
class Surface {
    Microsoft::WRL::ComPtr<IWICBitmap> bitmap_;
public:
    szu::app::Canvas canvas;
    bool init(HWND window, float dpi, float text_scale = 1) {
        RECT client{};
        Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
        if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0 ||
            FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateBitmap(client.right, client.bottom, GUID_WICPixelFormat32bppBGR,
                WICBitmapCacheOnLoad, bitmap_.ReleaseAndGetAddressOf())) ||
            !canvas.init() || !canvas.attach_bitmap(window, dpi, bitmap_.Get())) return false;
        canvas.set_text_scale(text_scale);
        return true;
    }
    COLORREF pixel(int x, int y) const {
        const WICRect region{x, y, 1, 1};
        BYTE p[4]{};
        if (!bitmap_ || FAILED(bitmap_->CopyPixels(&region, 4, 4, p))) return CLR_INVALID;
        return RGB(p[2], p[1], p[0]);
    }
    std::vector<COLORREF> capture(float scale, D2D1_RECT_F area) const {
        const int x = static_cast<int>(area.left * scale), y = static_cast<int>(area.top * scale);
        const WICRect region{x, y, static_cast<int>(area.right * scale) - x, static_cast<int>(area.bottom * scale) - y};
        if (!bitmap_ || region.Width <= 0 || region.Height <= 0) return {};
        std::vector<BYTE> bytes(static_cast<std::size_t>(region.Width) * region.Height * 4);
        if (FAILED(bitmap_->CopyPixels(&region, region.Width * 4, static_cast<UINT>(bytes.size()), bytes.data()))) return {};
        std::vector<COLORREF> result;
        result.reserve(bytes.size() / 4);
        for (std::size_t i = 0; i < bytes.size(); i += 4)
            result.push_back(RGB(bytes[i + 2], bytes[i + 1], bytes[i]));
        return result;
    }
};

class Desktop {
    bool requested_ = false;
    bool unavailable_ = false;
    unsigned samples_ = 0;
public:
    bool parse(int argc, char** argv) {
        if (argc == 1) {
            std::puts("Live desktop pixel sampling NOT TESTED. Use --screen-pixels on a visible, unlocked desktop.");
            return true;
        }
        requested_ = argc == 2 && std::string_view(argv[1]) == "--screen-pixels";
        return requested_;
    }
    bool visible(HWND window, int x, int y) {
        if (!requested_ || unavailable_) return false;
        POINT point{x, y}, cursor{};
        if (IsWindowVisible(window) && GetCursorPos(&cursor) && ClientToScreen(window, &point) &&
            WindowFromPoint(point) == window) return true;
        unavailable_ = true;
        std::puts("Live desktop pixels NOT TESTED. Input desktop or unobscured test window unavailable.");
        return false;
    }
    bool readable(bool copied) {
        if (copied) { ++samples_; return true; }
        unavailable_ = true;
        std::puts("Live desktop pixels NOT TESTED. Native pixel read failed.");
        return false;
    }
    int finish(int failures) const {
        if (failures) return 1;
        if (unavailable_) return 77;
        if (requested_ && !samples_) {
            std::puts("Live desktop pixels NOT TESTED. No samples collected.");
            return 77;
        }
        if (requested_) std::puts("Live desktop pixel assertions passed.");
        return 0;
    }
};
}  // namespace nativepixels

#pragma once

#include "scene.hpp"

namespace szu::app {

bool draw_home_control(Canvas& canvas, const Palette& palette, const Widget& widget,
                       const D2D1_RECT_F& rect, bool hovered, bool pressed, float spin);

}

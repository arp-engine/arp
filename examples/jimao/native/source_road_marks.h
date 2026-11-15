#pragma once
#include "source_canvas.h"

namespace arp::jimao::native {
// Pb recipe: ground mark RGB are paint masks and tire marks, never sRGB color.
class SourceRoadMarks final {
public:
    static void paint(SourceCanvas&);
};
} // namespace arp::jimao::native

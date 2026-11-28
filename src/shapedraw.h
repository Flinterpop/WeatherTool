// The Map tab's shapefile layers drawn into a picture the map's size, a
// slice at a time. Drawn whole in one paint, a redraw after a zoom froze the
// map: ~120 ms for seven layers (2 million points) at zoom 5, most of it GDI+
// smoothing tens of thousands of short lines, which a thinner pen or plainer
// joins barely changed. Drawn on a thread of its own it did not run beside
// the window's drawing but in turns with it, GDI+ letting one thread draw at
// a time: the map's text and tiles waited 15-40 ms a paint (all measured 28
// Nov 2026). So each paint draws on for a few milliseconds, and the window
// shows the last picture, moved or scaled, until the new one is finished.
#pragma once

#include "config.h"
#include "gdiplus_inc.h"
#include "shapes.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace wt {

// What a picture shows, and where.
struct ShapeView {
    int      z = -1;
    float    scale = 0.0f;
    int      w = 0, h = 0;
    double   ox = 0.0, oy = 0.0;   // the map's origin in the picture, in pixels
    uint64_t version = 0;          // of the layers, their colours and order
    bool SameButOrigin(const ShapeView& o) const {
        return z == o.z && scale == o.scale && w == o.w && h == o.h && version == o.version;
    }
    bool Same(const ShapeView& o) const { return SameButOrigin(o) && ox == o.ox && oy == o.oy; }
};

// A picture to draw: the view, and the layers bottom first, each the copy to
// draw at the view's zoom (shapes::ForZoom). The layers must not change while
// the painter is Busy: Drop it first.
struct ShapeJob {
    ShapeView view;
    std::array<const shapes::Layer*, kMaxShapeLayers> layers{};
    std::array<uint32_t, kMaxShapeLayers> rgb{};
    size_t count = 0;
};

class ShapePainter {
public:
    // Starts a picture of `job`, dropping one under way. False if there is no memory for it.
    bool Begin(const ShapeJob& job);
    // Draws on for about `budgetMs`; true when the picture is finished (Take it).
    bool Continue(double budgetMs);
    bool Busy() const { return g_ != nullptr; }
    const ShapeView& View() const { return job_.view; }
    std::unique_ptr<Gdiplus::Bitmap> Take();   // the finished picture; null if none
    void Drop();                               // the picture under way, if any

private:
    struct Where {   // how far the picture has got
        size_t layer = 0;
        int    copy = 0;      // of the world, east-west
        size_t record = 0;
        bool   started = false;   // copy is set for this layer
    };
    bool DrawLayerSome(int64_t end);

    ShapeJob                           job_;
    std::unique_ptr<Gdiplus::Bitmap>   bmp_;
    std::unique_ptr<Gdiplus::Graphics> g_;
    Where                              at_;
    bool                               done_ = false;
    std::vector<Gdiplus::PointF>       pts_;   // scratch, kept between slices
};

} // namespace wt

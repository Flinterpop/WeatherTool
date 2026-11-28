#include "shapedraw.h"

#include "slippy.h"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace wt {
namespace {

using namespace Gdiplus;

// Points in a path drawn in one call: large enough that the calls cost
// little (a road layer of 100,000 short segments in one path draws about
// nine times faster than a call for each, measured 28 Nov 2026), small enough
// that a slice ends near its budget.
constexpr INT    kPathPoints   = 8192;
constexpr size_t kRecordsCheck = 4096;   // records between looks at the clock when few are drawn

int64_t Ticks() {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

int64_t TicksPerMs() {
    static const int64_t perMs = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return std::max<int64_t>(1, f.QuadPart / 1000);
    }();
    return perMs;
}

bool NearView(const PointF& a, const PointF& b, const RectF& v) {
    return std::max(a.X, b.X) >= v.X && std::min(a.X, b.X) <= v.X + v.Width && std::max(a.Y, b.Y) >= v.Y &&
           std::min(a.Y, b.Y) <= v.Y + v.Height;
}

// One line part into `path`: only the stretches near the view (GDI+ is slow
// with, and can refuse, points far off it), and a point within a pixel of
// the one kept before it is left out.
void AddLinePart(GraphicsPath& path, const float* xy, uint32_t count, double sx, double oy, double world, const RectF& view,
                 std::vector<PointF>& run) {
    assert(xy != nullptr && world > 0.0);
    run.clear();
    auto flush = [&] {
        if (run.size() >= 2) {
            path.StartFigure();
            path.AddLines(run.data(), static_cast<INT>(run.size()));
        }
        run.clear();
    };
    PointF prev;
    for (uint32_t k = 0; k < count; ++k) {
        const PointF p(static_cast<REAL>(sx + xy[2 * k] * world), static_cast<REAL>(oy + xy[2 * k + 1] * world));
        if (k > 0 && NearView(prev, p, view)) {
            if (run.empty()) { run.push_back(prev); }
            if (k + 1 == count || std::fabs(p.X - run.back().X) >= 1.0f || std::fabs(p.Y - run.back().Y) >= 1.0f) { run.push_back(p); }
        } else if (k > 0) {
            flush();
        }
        prev = p;
    }
    flush();
}

// One polygon ring into `path`, thinned the same way; a ring under a pixel
// across adds nothing.
void AddRing(GraphicsPath& path, const float* xy, uint32_t count, double sx, double oy, double world, std::vector<PointF>& pts) {
    assert(xy != nullptr && world > 0.0);
    pts.clear();
    for (uint32_t k = 0; k < count; ++k) {
        const PointF p(static_cast<REAL>(sx + xy[2 * k] * world), static_cast<REAL>(oy + xy[2 * k + 1] * world));
        if (!pts.empty() && std::fabs(p.X - pts.back().X) < 1.0f && std::fabs(p.Y - pts.back().Y) < 1.0f) { continue; }
        pts.push_back(p);
    }
    if (pts.size() >= 3) { path.AddPolygon(pts.data(), static_cast<INT>(pts.size())); }
}

} // namespace

bool ShapePainter::Begin(const ShapeJob& job) {
    assert(job.view.w > 0 && job.view.h > 0 && job.view.scale > 0.0f && job.count <= job.layers.size());
    Drop();
    job_ = job;
    bmp_ = std::make_unique<Bitmap>(job.view.w, job.view.h, PixelFormat32bppPARGB);
    if (bmp_->GetLastStatus() != Ok) {
        bmp_.reset();
        return false;
    }
    g_ = std::make_unique<Graphics>(bmp_.get());
    g_->Clear(Color(0, 0, 0, 0));
    g_->SetSmoothingMode(SmoothingModeAntiAlias);
    g_->SetPixelOffsetMode(PixelOffsetModeHalf);
    return true;
}

bool ShapePainter::Continue(double budgetMs) {
    assert(budgetMs > 0.0);
    if (g_ == nullptr) { return done_; }
    const int64_t end = Ticks() + static_cast<int64_t>(budgetMs * static_cast<double>(TicksPerMs()));
    while (at_.layer < job_.count) {
        if (!DrawLayerSome(end)) { return false; }
        ++at_.layer;
        at_.started = false;
        if (at_.layer < job_.count && Ticks() >= end) { return false; }
    }
    g_.reset();
    done_ = true;
    return true;
}

std::unique_ptr<Bitmap> ShapePainter::Take() {
    if (!done_) { return nullptr; }
    done_ = false;
    return std::move(bmp_);
}

void ShapePainter::Drop() {
    g_.reset();
    bmp_.reset();
    done_ = false;
    at_ = Where{};
}

// The layer at_.layer, from where it got to, in each copy of the world the
// view shows (it repeats east-west). Its shapes are gathered into one path,
// drawn whenever it grows past kPathPoints and at the end. False when the
// clock passed `end` first; at_ says where to go on.
bool ShapePainter::DrawLayerSome(int64_t end) {
    assert(g_ != nullptr && at_.layer < job_.count && job_.layers[at_.layer] != nullptr);
    const shapes::Layer& layer = *job_.layers[at_.layer];
    const ShapeView& v = job_.view;
    const uint32_t rgb = job_.rgb[at_.layer];
    const double world = slippy::WorldSize(v.z) * static_cast<double>(v.scale);   // the world across, on screen
    const RectF r(0.0f, 0.0f, static_cast<REAL>(v.w), static_cast<REAL>(v.h));
    const auto R = static_cast<BYTE>(rgb >> 16), G = static_cast<BYTE>(rgb >> 8), B = static_cast<BYTE>(rgb);
    Pen pen(Color(255, R, G, B), 1.5f * v.scale);
    pen.SetLineJoin(LineJoinRound);
    SolidBrush fill(Color(48, R, G, B));
    SolidBrush dot(Color(255, R, G, B));
    const REAL rad = 2.5f * v.scale;
    const double pad = 8.0 * static_cast<double>(v.scale) / world;   // a line's width and a dot, as world fractions
    const double fx0 = -v.ox / world - pad, fx1 = (r.Width - v.ox) / world + pad;
    const double fy0 = -v.oy / world - pad, fy1 = (r.Height - v.oy) / world + pad;
    const RectF view(-64.0f, -64.0f, r.Width + 128.0f, r.Height + 128.0f);
    auto seen = [&](const shapes::Box& b, double shift) {
        return b.x0 + shift <= fx1 && b.x1 + shift >= fx0 && b.y0 <= fy1 && b.y1 >= fy0;
    };
    GraphicsPath path(FillModeAlternate);   // a polygon's holes stay holes
    auto draw = [&] {
        if (path.GetPointCount() == 0) { return; }
        if (layer.kind == shapes::Kind::Point) {
            g_->FillPath(&dot, &path);
        } else {
            if (layer.kind == shapes::Kind::Polygon) { g_->FillPath(&fill, &path); }
            g_->DrawPath(&pen, &path);
        }
        path.Reset();
        path.SetFillMode(FillModeAlternate);
    };
    const int c0 = static_cast<int>(std::floor(fx0)) - 1, c1 = static_cast<int>(std::floor(fx1));
    if (!at_.started) {
        at_.copy = c0;
        at_.record = 0;
        at_.started = true;
    }
    for (; at_.copy <= c1 && at_.copy - c0 < 4; ++at_.copy, at_.record = 0) {
        if (!seen(layer.box, at_.copy)) { continue; }
        const double sx = v.ox + at_.copy * world;
        for (; at_.record < layer.records.size(); ++at_.record) {
            if (at_.record % kRecordsCheck == kRecordsCheck - 1 && Ticks() >= end) {
                draw();
                return false;   // this record is drawn next time
            }
            const shapes::Record& rec = layer.records[at_.record];
            if (!seen(rec.box, at_.copy)) { continue; }
            for (uint32_t pi = rec.firstPart; pi < rec.firstPart + rec.partCount; ++pi) {
                const shapes::Part& part = layer.parts[pi];
                const float* xy = layer.xy.data() + 2 * size_t{ part.first };
                if (layer.kind == shapes::Kind::Line) {
                    AddLinePart(path, xy, part.count, sx, v.oy, world, view, pts_);
                } else if (layer.kind == shapes::Kind::Polygon) {
                    AddRing(path, xy, part.count, sx, v.oy, world, pts_);
                } else {
                    for (uint32_t q = 0; q < part.count; ++q) {
                        path.AddEllipse(static_cast<REAL>(sx + xy[2 * q] * world) - rad, static_cast<REAL>(v.oy + xy[2 * q + 1] * world) - rad,
                                        2.0f * rad, 2.0f * rad);
                    }
                }
            }
            if (path.GetPointCount() > kPathPoints) {   // between shapes, so a polygon's rings stay together
                draw();
                if (Ticks() >= end) {
                    ++at_.record;
                    return false;
                }
            }
        }
    }
    draw();
    return true;
}

} // namespace wt

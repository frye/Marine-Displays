#pragma once
// AIS movement vectors: course/speed projections that scale with the radar
// range. Plain C++ (no Arduino/LVGL) so the geometry can be tested on the host.

#include "ais_range_presets.h"
#include "ais_targets.h"
#include "dirty_rects.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

namespace ais_vector {

// Every target shares one projection time per range. Indexed by stored range
// ID, like ais_range_presets; times grow with range so 10 kn stays readable.
struct Horizon {
    uint16_t seconds;
    const char* label;
};

static const Horizon horizons[] = {
    {15,   "VECT 15 s"},    // 0.1 NM
    {60,   "VECT 1 min"},   // 0.5 NM
    {120,  "VECT 2 min"},   // 1 NM
    {180,  "VECT 3 min"},   // 2 NM
    {480,  "VECT 8 min"},   // 5 NM
    {900,  "VECT 15 min"},  // 10 NM
    {1800, "VECT 30 min"},  // 20 NM
    {30,   "VECT 30 s"}     // 0.25 NM
};
static_assert(sizeof(horizons) / sizeof(horizons[0])
              == sizeof(ais_range_presets) / sizeof(ais_range_presets[0]),
              "one vector horizon per AIS range preset");

constexpr uint16_t MAX_HORIZON_S = 1800;
constexpr float MIN_VISIBLE_PX = 3.0f;  // shorter lines beyond the bow are omitted
constexpr float TICK_HALF_PX = 3.0f;
constexpr float CHEVRON_BACK_PX = 4.0f;
constexpr float CHEVRON_HALF_PX = 3.0f;
constexpr float KNOT_MS = AIS_NM_TO_METRES / 3600.0f;

// Unknown stored IDs fall back exactly as ais_range_preset() does.
inline const Horizon& horizon(uint8_t range_id) {
    return horizons[ais_range_preset(range_id) - ais_range_presets];
}

struct Plot {
    float cx, cy, radius;  // plot circle, pixels
    float range_m;         // distance represented by the radius
    float rotation_deg;    // head-up reference; 0 for north-up
    float horizon_s;
    float bow_px;          // distance from target centre to its bow
};

enum class End : uint8_t { None, Tick, Chevron };

// A drawable vector: one line from the bow plus an optional end marker.
// Tick: segment m[0]-m[1]. Chevron: m[0]-m[1]-m[2], apex m[1].
struct Vector {
    bool shown;
    End end;
    int16_t x1, y1, x2, y2;
    int16_t mx[3], my[3];

    bool operator==(const Vector& o) const { return memcmp(this, &o, sizeof(*this)) == 0; }

    dirty_rects::Rect bounds() const {
        if (!shown) return {0, 0, -1, -1};
        dirty_rects::Rect r = {x1 < x2 ? x1 : x2, y1 < y2 ? y1 : y2,
                               x1 > x2 ? x1 : x2, y1 > y2 ? y1 : y2};
        int n = end == End::Tick ? 2 : end == End::Chevron ? 3 : 0;
        for (int i = 0; i < n; ++i)
            r = dirty_rects::join(r, {mx[i], my[i], mx[i], my[i]});
        return r;
    }
};

// Distances along unit direction (dx, dy) from (ox, oy), relative to the circle
// centre, where the line enters and leaves a circle of radius r. False if it misses.
inline bool chord(float ox, float oy, float dx, float dy, float r, float* in, float* out) {
    float along = ox * dx + oy * dy;
    float disc = along * along - (ox * ox + oy * oy - r * r);
    if (disc < 0.0f) return false;
    *in = -along - sqrtf(disc);
    *out = -along + sqrtf(disc);
    return true;
}

inline bool inside(const Plot& p, int x, int y, float r) {
    float dx = x - p.cx, dy = y - p.cy;
    return dx * dx + dy * dy <= r * r;
}

// Projects reported COG/SOG for the shared horizon from target centre (x, y).
// Returns an empty vector for anything that isn't a current, confirmed mover.
inline Vector project(const Plot& p, float x, float y, ais::Motion motion, bool lost,
                      float cog, float sog_kn) {
    Vector v;
    memset(&v, 0, sizeof(v));
    if (lost || motion != ais::Motion::Moving) return v;
    if (!isfinite(cog) || cog < 0.0f || cog >= 360.0f) return v;
    if (!isfinite(sog_kn) || sog_kn <= 0.0f) return v;
    if (!isfinite(p.range_m) || p.range_m <= 0.0f || !isfinite(p.rotation_deg)
        || !(p.radius > 0.0f) || !(p.horizon_s > 0.0f) || !isfinite(x) || !isfinite(y))
        return v;

    const float rad = (cog - p.rotation_deg) * 0.017453292519943295f;
    const float dx = sinf(rad), dy = -cosf(rad);  // screen y grows downwards
    const float nx = -dy, ny = dx;
    const float ox = x - p.cx, oy = y - p.cy;

    // Keep rounded points one pixel inside the ring so no pixel leaves the plot.
    const float clip_r = p.radius - 1.0f;
    float entry, edge;
    if (!chord(ox, oy, dx, dy, clip_r, &entry, &edge) || edge <= 0.0f) return v;
    // A target on the outermost pixel ring may have its bow just outside, so
    // start no earlier than where the line enters the plot.
    const float length = sog_kn * KNOT_MS * p.horizon_s / p.range_m * p.radius;
    const bool clipped = length > edge;
    float end = clipped ? edge : length;
    float start = entry > p.bow_px ? entry : p.bow_px;
    if (end - start < MIN_VISIBLE_PX) return v;

    auto rx = [](float f) { return (int16_t)lroundf(f); };
    auto fits = [&](float px, float py) {
        return inside(p, rx(p.cx + px), rx(p.cy + py), clip_r);
    };
    // Rounding can push an end up to 0.7 px past clip_r; pull it back along the
    // line (never outward) so the whole Bresenham line stays inside the plot.
    while (end > start && !fits(ox + end * dx, oy + end * dy)) end -= 0.25f;
    while (start < end && !fits(ox + start * dx, oy + start * dy)) start += 0.25f;
    if (end - start < MIN_VISIBLE_PX) return v;

    v.shown = true;
    v.x1 = rx(p.cx + (ox + start * dx));
    v.y1 = rx(p.cy + (oy + start * dy));
    v.x2 = rx(p.cx + (ox + end * dx));
    v.y2 = rx(p.cy + (oy + end * dy));

    if (!clipped) {
        float ex = ox + end * dx, ey = oy + end * dy;
        float ax = ex + TICK_HALF_PX * nx, ay = ey + TICK_HALF_PX * ny;
        float bx = ex - TICK_HALF_PX * nx, by = ey - TICK_HALF_PX * ny;
        if (fits(ax, ay) && fits(bx, by)) {
            v.end = End::Tick;
            v.mx[0] = rx(p.cx + ax); v.my[0] = rx(p.cy + ay);
            v.mx[1] = rx(p.cx + bx); v.my[1] = rx(p.cy + by);
        }
        return v;
    }

    // Continuation chevron: slide the apex back from the edge until its arms
    // fit, but never behind the bow. No room means no marker, not a longer line.
    for (float apex = end; apex - CHEVRON_BACK_PX >= start; apex -= 0.5f) {
        float ax = ox + apex * dx, ay = oy + apex * dy;
        float bx = ax - CHEVRON_BACK_PX * dx, by = ay - CHEVRON_BACK_PX * dy;
        float lx = bx + CHEVRON_HALF_PX * nx, ly = by + CHEVRON_HALF_PX * ny;
        float qx = bx - CHEVRON_HALF_PX * nx, qy = by - CHEVRON_HALF_PX * ny;
        if (!fits(ax, ay) || !fits(lx, ly) || !fits(qx, qy)) continue;
        v.end = End::Chevron;
        v.mx[0] = rx(p.cx + lx); v.my[0] = rx(p.cy + ly);
        v.mx[1] = rx(p.cx + ax); v.my[1] = rx(p.cy + ay);
        v.mx[2] = rx(p.cx + qx); v.my[2] = rx(p.cy + qy);
        break;
    }
    return v;
}

template <typename F>
void raster_line(int x0, int y0, int x1, int y1, F&& plot) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = -(y1 > y0 ? y1 - y0 : y0 - y1), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        plot(x0, y0);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

// Rasterizes the line and marker, passing on only pixels inside the plot circle.
template <typename F>
void raster(const Plot& p, const Vector& v, F&& plot) {
    if (!v.shown) return;
    auto clipped = [&](int x, int y) { if (inside(p, x, y, p.radius)) plot(x, y); };
    raster_line(v.x1, v.y1, v.x2, v.y2, clipped);
    int n = v.end == End::Tick ? 2 : v.end == End::Chevron ? 3 : 0;
    for (int i = 0; i + 1 < n; ++i)
        raster_line(v.mx[i], v.my[i], v.mx[i + 1], v.my[i + 1], clipped);
}

} // namespace ais_vector

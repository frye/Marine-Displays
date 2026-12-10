#include "ais_range_presets.h"
#include "ais_vector.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using ais_vector::Plot;
using ais_vector::Vector;

static const float CX = 240.0f, CY = 240.0f, R = 210.0f, BOW = 8.0f;

static Plot plot_for(uint8_t id, float rotation = 0.0f) {
    return {CX, CY, R, ais_range_preset(id)->nautical_miles * AIS_NM_TO_METRES, rotation,
            (float)ais_vector::horizon(id).seconds, BOW};
}

static Vector moving(const Plot& p, float x, float y, float cog, float sog) {
    return ais_vector::project(p, x, y, ais::Motion::Moving, false, cog, sog);
}

static float end_distance(const Vector& v, float x, float y) {
    return std::hypot(v.x2 - x, v.y2 - y);
}

// Every rasterized pixel must be inside the plot and inside the reported bounds,
// without relying on the drawing filter.
static void assert_pixels_inside(const Plot& p, const Vector& v) {
    dirty_rects::Rect b = v.bounds();
    auto check = [&](int x, int y) {
        assert(ais_vector::inside(p, x, y, p.radius));
        assert(x >= b.x1 && x <= b.x2 && y >= b.y1 && y <= b.y2);
    };
    ais_vector::raster_line(v.x1, v.y1, v.x2, v.y2, check);
    int n = v.end == ais_vector::End::Tick ? 2 : v.end == ais_vector::End::Chevron ? 3 : 0;
    for (int i = 0; i + 1 < n; ++i)
        ais_vector::raster_line(v.mx[i], v.my[i], v.mx[i + 1], v.my[i + 1], check);
}

static void test_vector_horizons() {
    const uint16_t seconds[] = {15, 30, 60, 120, 180, 480, 900, 1800};
    const char* labels[] = {"VECT 15 s", "VECT 30 s", "VECT 1 min", "VECT 2 min",
                            "VECT 3 min", "VECT 8 min", "VECT 15 min", "VECT 30 min"};
    const float ten_knot_px[] = {87.5f, 70.0f, 70.0f, 70.0f, 52.5f, 56.0f, 52.5f, 52.5f};
    for (size_t i = 0; i < 8; ++i) {
        uint8_t id = ais_range_options[i];
        assert(ais_vector::horizon(id).seconds == seconds[i]);
        assert(ais_vector::horizon(id).seconds <= ais_vector::MAX_HORIZON_S);
        assert(std::strcmp(ais_vector::horizon(id).label, labels[i]) == 0);
        Vector v = moving(plot_for(id), CX, CY, 0.0f, 10.0f);
        assert(v.shown && v.end == ais_vector::End::Tick);
        assert(v.x1 == 240 && v.y1 == 232 && v.x2 == 240);
        assert(std::fabs(end_distance(v, CX, CY) - ten_knot_px[i]) <= 1.0f);
    }
    // Unknown stored IDs use the same 5 NM fallback as the range itself.
    assert(&ais_vector::horizon(8) == &ais_vector::horizon(AIS_RANGE_5NM));
    assert(&ais_vector::horizon(255) == &ais_vector::horizon(AIS_RANGE_5NM));
}

static void test_vector_scale_and_rotation() {
    Plot p = plot_for(AIS_RANGE_1NM);
    float base = end_distance(moving(p, CX, CY, 0.0f, 5.0f), CX, CY);
    assert(std::fabs(base - 35.0f) <= 1.0f);
    assert(std::fabs(end_distance(moving(p, CX, CY, 0.0f, 10.0f), CX, CY) - 2 * base) <= 1.0f);
    Plot wide = p;
    wide.range_m *= 2;  // same horizon, twice the range: half the pixels
    assert(std::fabs(end_distance(moving(wide, CX, CY, 0.0f, 10.0f), CX, CY) - base) <= 1.0f);

    Vector east = moving(p, CX, CY, 90.0f, 10.0f);
    assert(east.y1 == 240 && east.y2 == 240 && east.x1 == 248 && std::abs(east.x2 - 310) <= 1);
    Vector diag = moving(p, CX, CY, 45.0f, 10.0f);
    assert(std::abs(diag.x2 - 289) <= 1 && std::abs(diag.y2 - 191) <= 1);
    // Head-up: a target on own heading points straight up; one on own heading
    // plus 90 points right, matching how target positions are rotated.
    assert(moving(plot_for(AIS_RANGE_1NM, 90.0f), CX, CY, 90.0f, 10.0f)
           == moving(p, CX, CY, 0.0f, 10.0f));
    assert(moving(plot_for(AIS_RANGE_1NM, 90.0f), CX, CY, 180.0f, 10.0f) == east);
    assert(moving(plot_for(AIS_RANGE_1NM, 270.0f), CX, CY, 0.0f, 10.0f) == east);
}

static void test_vector_clipping() {
    Plot p = plot_for(AIS_RANGE_1NM);
    Vector out = moving(p, CX, 80.0f, 0.0f, 20.0f);  // 140 px wanted, 49 px of room
    assert(out.shown && out.end == ais_vector::End::Chevron);
    assert(out.x2 == 240 && out.y2 == 31 && out.my[1] <= out.my[0]);
    assert_pixels_inside(p, out);

    Vector in = moving(p, CX, 40.0f, 180.0f, 100.0f);  // crosses the whole plot
    assert(in.shown && in.end == ais_vector::End::Chevron && in.y2 == 449);
    assert_pixels_inside(p, in);

    Vector near_edge = moving(p, CX, 34.0f, 0.0f, 10.0f);  // < 3 px beyond the bow
    assert(!near_edge.shown);
    Vector tangent = moving(p, CX + 209.0f, CY, 0.0f, 10.0f);
    assert(!tangent.shown);
    Vector chord = moving(p, CX + 200.0f, CY, 0.0f, 20.0f);
    assert(chord.shown && chord.end == ais_vector::End::Chevron);
    assert_pixels_inside(p, chord);

    // Sweep positions, courses and speeds: nothing escapes the plot and an
    // unclipped vector is never stretched.
    int shown = 0;
    for (uint8_t id : ais_range_options) {
        Plot q = plot_for(id, 37.0f);
        for (int r = 0; r <= 210; r += 15)
            for (int b = 0; b < 360; b += 30)
                for (int c = 0; c < 360; c += 15)
                    for (float sog : {0.5f, 3.0f, 12.0f, 40.0f}) {
                        float rad = b * 0.0174533f;
                        int x = (int)(CX + r * std::sin(rad)), y = (int)(CY - r * std::cos(rad));
                        Vector v = moving(q, x, y, (float)c, sog);
                        if (!v.shown) continue;
                        ++shown;
                        assert_pixels_inside(q, v);
                        float want = sog * ais_vector::KNOT_MS * q.horizon_s / q.range_m * R;
                        assert(end_distance(v, x, y) <= want + 1.0f);
                        if (v.end == ais_vector::End::Tick)
                            assert(std::fabs(end_distance(v, x, y) - want) <= 1.0f);
                        assert(end_distance(v, x, y) - BOW >= ais_vector::MIN_VISIBLE_PX - 1.0f);
                    }
    }
    assert(shown > 1000);
}

// Rounded endpoints just inside the ring once let Bresenham step one pixel out,
// e.g. (55,141)-(51,149) passed through (54,142). Endpoints now stay within
// radius - 1 so the unfiltered line cannot leave the plot.
static void test_vector_ring_edge() {
    Plot p = plot_for(AIS_RANGE_20NM);
    assert(!ais_vector::inside(p, 54, 142, R));
    bool old_escaped = false;
    ais_vector::raster_line(55, 141, 51, 149, [&](int x, int y) {
        if (!ais_vector::inside(p, x, y, R)) old_escaped = true;
    });
    assert(old_escaped);

    auto endpoint_ok = [&](int x, int y) { return ais_vector::inside(p, x, y, R - 1.0f); };
    int shown = 0;
    for (int r = 195; r <= 209; ++r)
        for (int b = 0; b < 360; ++b)
            for (int c = 0; c < 360; c += 3) {
                float rad = b * 0.0174533f;
                float x = std::round(CX + r * std::sin(rad)), y = std::round(CY - r * std::cos(rad));
                Vector v = moving(p, x, y, (float)c, 40.0f);
                if (!v.shown) continue;
                ++shown;
                assert(endpoint_ok(v.x1, v.y1) && endpoint_ok(v.x2, v.y2));
                int n = v.end == ais_vector::End::Tick ? 2 : v.end == ais_vector::End::Chevron ? 3 : 0;
                for (int i = 0; i < n; ++i) assert(endpoint_ok(v.mx[i], v.my[i]));
                assert_pixels_inside(p, v);
            }
    assert(shown > 10000);
}

static void test_vector_short_and_unavailable() {
    Plot p = plot_for(AIS_RANGE_20NM);  // 5.25 px per knot
    assert(!moving(p, CX, CY, 0.0f, 1.9f).shown);   // 10 px: 2 px beyond the bow
    Vector just = moving(p, CX, CY, 0.0f, 2.2f);    // 11.55 px
    assert(just.shown && std::fabs(end_distance(just, CX, CY) - 11.55f) <= 1.0f);

    Plot one = plot_for(AIS_RANGE_1NM);
    assert(!ais_vector::project(one, CX, CY, ais::Motion::Moving, true, 0.0f, 10.0f).shown);
    for (ais::Motion m : {ais::Motion::Stationary, ais::Motion::Unknown, ais::Motion::Unconfirmed})
        assert(!ais_vector::project(one, CX, CY, m, false, 0.0f, 10.0f).shown);
    for (float cog : {NAN, INFINITY, -1.0f, 360.0f})
        assert(!moving(one, CX, CY, cog, 10.0f).shown);
    for (float sog : {NAN, INFINITY, -1.0f, 0.0f})
        assert(!moving(one, CX, CY, 0.0f, sog).shown);
    Plot bad = one;
    bad.range_m = 0.0f;
    assert(!moving(bad, CX, CY, 0.0f, 10.0f).shown);
    assert(moving(one, CX, CY, 0.0f, 0.0f).bounds().empty());
}

int main() {
    const char* expected_labels[] = {
        "0.1 NM", "0.25 NM", "0.5 NM", "1 NM",
        "2 NM", "5 NM", "10 NM", "20 NM"
    };
    const uint8_t expected_ids[] = {0, 7, 1, 2, 3, 4, 5, 6};
    const size_t option_count = sizeof(ais_range_options) / sizeof(ais_range_options[0]);
    assert(option_count == sizeof(expected_labels) / sizeof(expected_labels[0]));
    float previous_range = 0.0f;
    for (size_t i = 0; i < option_count; ++i) {
        uint8_t id = static_cast<uint8_t>(ais_range_options[i]);
        assert(id == expected_ids[i]);
        const AisRangePreset* preset = ais_range_preset(id);
        assert(std::strcmp(preset->label, expected_labels[i]) == 0);
        assert(preset->nautical_miles > previous_range);
        previous_range = preset->nautical_miles;
        assert(ais_range_step(id, true) == expected_ids[i > 0 ? i - 1 : 0]);
        assert(ais_range_step(id, false) == expected_ids[i + 1 < option_count ? i + 1 : i]);
    }

    const float previous_ranges[] = {0.1f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 20.0f};
    const uint8_t previous_rings[] = {5, 5, 5, 4, 5, 5, 4};
    for (uint8_t id = 0; id < 7; ++id) {
        const AisRangePreset* preset = ais_range_preset(id);
        assert(std::fabs(preset->nautical_miles - previous_ranges[id]) < 0.0001f);
        assert(preset->ring_count == previous_rings[id]);
    }

    const AisRangePreset* selected = ais_range_preset(AIS_RANGE_0_25NM);
    assert(std::strcmp(selected->label, "0.25 NM") == 0);
    assert(selected->ring_count == 5);
    const float range_m = selected->nautical_miles * AIS_NM_TO_METRES;
    assert(std::fabs(range_m - 463.0f) < 0.001f);
    assert(std::fabs(selected->nautical_miles / selected->ring_count - 0.05f) < 0.0001f);

    float fraction = -1.0f;
    assert(ais_range_project(0.24f * AIS_NM_TO_METRES, range_m, &fraction));
    assert(std::fabs(fraction - 0.96f) < 0.0001f);
    assert(ais_range_project(range_m, range_m, &fraction));
    assert(std::fabs(fraction - 1.0f) < 0.0001f);
    assert(!ais_range_project(0.26f * AIS_NM_TO_METRES, range_m, &fraction));
    assert(ais_range_preset(8) == ais_range_preset(AIS_RANGE_5NM));
    assert(ais_range_preset(255) == ais_range_preset(AIS_RANGE_5NM));
    assert(ais_range_step(255, true) == AIS_RANGE_2NM);
    assert(ais_range_step(255, false) == AIS_RANGE_10NM);

    uint8_t range_id = AIS_RANGE_0_1NM;
    for (size_t i = 1; i < option_count; ++i) {
        range_id = ais_range_step(range_id, false);
        assert(range_id == expected_ids[i]);
    }
    assert(ais_range_step(range_id, false) == range_id);
    for (size_t i = option_count - 1; i > 0; --i) {
        range_id = ais_range_step(range_id, true);
        assert(range_id == expected_ids[i - 1]);
    }
    assert(ais_range_step(range_id, true) == range_id);

    test_vector_horizons();
    test_vector_scale_and_rotation();
    test_vector_clipping();
    test_vector_ring_edge();
    test_vector_short_and_unavailable();

    std::puts("AIS range selection, compatibility and projection tests passed");
    return 0;
}

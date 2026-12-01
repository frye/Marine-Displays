// Host tests for AIS vessel selection and CPA/TCPA:
//   c++ -std=c++17 -I ESP32-S3_Square_Display-NMEA/src tools/test_ais_select.cpp -o test_ais_select
#include "ais_select.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

using namespace ais_select;

static bool near(float a, float b, float tol) { return fabsf(a - b) <= tol; }

static void test_moving_threshold() {
    assert(!is_moving(0.0f));
    assert(!is_moving(0.2f));
    assert(is_moving(0.21f));
    assert(!is_moving(NAN));
}

static void test_cpa_head_on() {
    // Target 2 NM north, both closing at 5 kn: meet in 12 minutes.
    Cpa c = cpa_tcpa(0.0f, 2.0f, 0.0f, 5.0f, 180.0f, 5.0f);
    assert(c.valid && c.closing);
    assert(near(c.cpa_nm, 0.0f, 0.01f));
    assert(near(c.tcpa_min, 12.0f, 0.05f));
}

static void test_cpa_crossing() {
    // Own ship stopped; target 1 NM north, 1 NM west, heading east at 6 kn.
    Cpa c = cpa_tcpa(-1.0f, 1.0f, NAN, 0.0f, 90.0f, 6.0f);
    assert(c.valid && c.closing);
    assert(near(c.cpa_nm, 1.0f, 0.01f));
    assert(near(c.tcpa_min, 10.0f, 0.05f));
}

static void test_cpa_diverging_and_unknown() {
    // Target 1 NM north and moving away: CPA is now.
    Cpa c = cpa_tcpa(0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 4.0f);
    assert(c.valid && !c.closing);
    assert(near(c.cpa_nm, 1.0f, 0.001f) && c.tcpa_min == 0.0f);
    // Same speed and course: range never changes.
    c = cpa_tcpa(0.5f, 0.0f, 45.0f, 6.0f, 45.0f, 6.0f);
    assert(c.valid && !c.closing);
    // Moving target without a course cannot be predicted.
    c = cpa_tcpa(0.0f, 1.0f, 0.0f, 0.0f, NAN, 4.0f);
    assert(!c.valid);
    // Own speed unknown.
    c = cpa_tcpa(0.0f, 1.0f, 0.0f, NAN, 180.0f, 4.0f);
    assert(!c.valid);
}

static Plotted pl(uint32_t mmsi, int x, int y, float range_m, bool moving, bool lost = false) {
    Plotted p = {mmsi, (int16_t)x, (int16_t)y, range_m, moving, lost};
    return p;
}

static void test_selection() {
    Plotted p[4] = {pl(4, 0, 0, 900, true), pl(1, 0, 0, 100, false),
                    pl(3, 0, 0, 500, false, true), pl(2, 0, 0, 300, true)};
    sort_by_range(p, 4);
    assert(p[0].mmsi == 1 && p[1].mmsi == 2 && p[2].mmsi == 3 && p[3].mmsi == 4);

    // Nearest moving vessel wins over a nearer stationary one.
    assert(p[default_pick(p, 4)].mmsi == 2);
    Plotted still[2] = {pl(7, 0, 0, 400, false), pl(8, 0, 0, 200, false)};
    assert(default_pick(still, 2) == 1);
    // Lost moving targets are not preferred.
    Plotted lost[2] = {pl(7, 0, 0, 400, false), pl(8, 0, 0, 200, true, true)};
    assert(default_pick(lost, 2) == 1);
    assert(default_pick(p, 0) == -1);

    assert(find(p, 4, 3) == 2 && find(p, 4, 99) == -1);
    assert(step(0, 4, 1) == 1 && step(3, 4, 1) == 0 && step(0, 4, -1) == 3);
    assert(step(-1, 4, 1) == 0 && step(-1, 4, -1) == 3 && step(0, 0, 1) == -1);

    // Vessel last seen at 450 m: 500 m is the closest replacement.
    assert(p[replacement(p, 4, 450)].mmsi == 3);
    assert(replacement(p, 0, 450) == -1);
}

static void test_hit_test() {
    Plotted p[2] = {pl(1, 100, 100, 1, false), pl(2, 120, 100, 2, false)};
    assert(hit_test(p, 2, 112, 100, 24) == 1);
    assert(hit_test(p, 2, 104, 102, 24) == 0);
    assert(hit_test(p, 2, 200, 200, 24) == -1);
}

int main() {
    test_moving_threshold();
    test_cpa_head_on();
    test_cpa_crossing();
    test_cpa_diverging_and_unknown();
    test_selection();
    test_hit_test();
    printf("test_ais_select: all passed\n");
    return 0;
}

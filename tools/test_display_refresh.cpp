// Host test: compile with ESP32-S3_Square_Display-NMEA\src on the include path.
#include "display_refresh.h"
#include <assert.h>
#include <stdio.h>

using namespace display_refresh;

static void test_bursts_use_latest_position() {
    Gate gate;
    AisPlot previous = {};
    AisPlot latest = {47.0f, -122.0f, 90.0f, 2};
    int paints = 0;
    for (uint32_t now = 0; now <= 1000; now += 10) {
        latest.lat = 47.0f + now * 0.00001f;
        if (!gate.due(now)) continue;
        if (paints == 0 || latest.differs(previous)) {
            previous = latest;
            ++paints;
        }
        gate.commit(now);
    }
    assert(paints == 6); // Initial frame, then one per 200 ms, not one per input.
    assert(previous.lat == latest.lat);
    assert(!latest.differs(previous));
}

static void test_deadline_wrap_and_recreation() {
    Gate gate;
    gate.commit(UINT32_MAX - 99);
    assert(!gate.due(99));
    assert(gate.due(100));
    gate.commit(100);
    assert(!gate.due(299));
    assert(gate.due(300));
    gate = {};
    assert(gate.due(101)); // A newly created screen must paint immediately.
}

static void test_ais_plot_changes() {
    AisPlot previous = {47.0f, -122.0f, 359.9f, 2};
    AisPlot next = previous;
    next.heading = 0.1f;
    assert(!next.differs(previous));
    next.heading = 0.5f;
    assert(next.differs(previous));
    next = previous;
    next.lat += 0.00001f;
    assert(next.differs(previous));
    next = previous;
    next.lon += 0.00002f;
    assert(next.differs(previous));
    next = previous;
    next.range++;
    assert(next.differs(previous));
    next = previous;
    next.heading = NAN;
    assert(next.differs(previous));
    previous.heading = NAN;
    assert(!next.differs(previous));
    next.lat = NAN;
    assert(next.differs(previous));
    previous.lat = NAN;
    assert(!next.differs(previous));
    next.heading = 90.0f; // Heading/COG fallback becomes available again.
    assert(next.differs(previous));
}

static void test_anchor_map_changes() {
    AnchorPlot previous = {47.0f, -122.0f, 90.0f, NAN, NAN, 30.0f, false, 5000, 1};
    AnchorPlot next = previous;
    assert(!next.differs(previous));
    next.track_ms += 5000;
    assert(next.differs(previous)); // Includes a full track ring wrapping.
    next = previous;
    next.track_count = 0;
    assert(next.differs(previous));
    next = previous;
    next.radius = 35.0f;
    assert(next.differs(previous));
    next = previous;
    next.armed = true;
    assert(next.differs(previous));
    next = previous;
    next.anchor_lat = 47.0f;
    next.anchor_lon = -122.0f;
    assert(next.differs(previous));
    previous = next;
    next.cog += 1.0f;
    assert(next.differs(previous));
    next = previous;
    next.lat = NAN;
    assert(next.differs(previous));
    previous = next;
    assert(!next.differs(previous)); // Repeated GPS loss must not repaint.
}

int main() {
    test_bursts_use_latest_position();
    test_deadline_wrap_and_recreation();
    test_ais_plot_changes();
    test_anchor_map_changes();
    puts("Display refresh tests passed");
}

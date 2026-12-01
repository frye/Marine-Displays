// Host test: compile with ESP32-S3_Square_Display-NMEA\src on the include path.
#include "display_refresh.h"
#include "dirty_rects.h"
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

static void test_own_velocity_changes() {
    OwnVelocity previous = {359.9f, 5.0f};
    OwnVelocity next = previous;
    assert(!next.differs(previous));
    next.cog = 0.1f;
    assert(!next.differs(previous));
    next.cog = 10.0f;
    assert(next.differs(previous));
    next = previous;
    next.sog = 5.1f;
    assert(next.differs(previous));
    next = previous;
    next.sog = NAN;  // own SOG times out: CPA/TCPA must go to "--"
    assert(next.differs(previous));
    previous.sog = NAN;
    assert(!next.differs(previous));
    next.cog = NAN;
    assert(next.differs(previous));
}

struct Item {
    dirty_rects::Rect rect;
    int id;
    bool operator==(const Item& o) const { return id == o.id && rect.x1 == o.rect.x1
        && rect.y1 == o.rect.y1 && rect.x2 == o.rect.x2 && rect.y2 == o.rect.y2; }
};

static void test_unchanged_items_repaint_nothing() {
    Item items[] = {{{10, 10, 20, 20}, 1}, {{100, 100, 120, 110}, 2}};
    dirty_rects::Set<8> dirty(480, 480);
    dirty_rects::collect(dirty, items, 2, items, 2);
    assert(dirty.size() == 0 && dirty.area() == 0);
}

static void test_moved_item_dirties_old_and_new() {
    Item before[] = {{{10, 10, 20, 20}, 1}, {{300, 300, 310, 310}, 2}};
    Item after[]  = {{{40, 10, 50, 20}, 1}, {{300, 300, 310, 310}, 2}};
    dirty_rects::Set<8> dirty(480, 480);
    dirty_rects::collect(dirty, before, 2, after, 2);
    assert(dirty.size() == 2);
    assert(dirty.area() == 2 * 11 * 11);
    assert(!dirty.intersects(after[1].rect)); // The still target is left alone.
}

static void test_overlapping_neighbour_is_fully_covered() {
    // Target 1 moves onto part of still target 2; target 2 must be redrawn whole
    // onto restored background rather than half-erased.
    Item before[] = {{{0, 0, 9, 9}, 1}, {{15, 0, 30, 9}, 2}};
    Item after[]  = {{{10, 0, 19, 9}, 1}, {{15, 0, 30, 9}, 2}};
    dirty_rects::Set<8> dirty(480, 480);
    dirty_rects::collect(dirty, before, 2, after, 2);
    assert(dirty.contained(after[0].rect));
    assert(dirty.contained(after[1].rect));
    assert(dirty.contained(before[0].rect));
    for (size_t i = 0; i < dirty.size(); ++i)
        for (size_t j = i + 1; j < dirty.size(); ++j)
            assert(!dirty[i].intersects(dirty[j]));
}

static void test_rects_clip_and_overflow() {
    dirty_rects::Set<2> dirty(480, 480);
    dirty.add({-5, -5, 4, 4});
    assert(dirty[0].x1 == 0 && dirty[0].area() == 25);
    dirty.add({600, 600, 700, 700});
    assert(dirty.size() == 1); // Entirely off-canvas.
    dirty.add({100, 100, 101, 101});
    dirty.add({200, 200, 201, 201});
    assert(dirty.overflow()); // Caller falls back to a full repaint.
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
    test_own_velocity_changes();
    test_anchor_map_changes();
    test_unchanged_items_repaint_nothing();
    test_moved_item_dirties_old_and_new();
    test_overlapping_neighbour_is_fully_covered();
    test_rects_clip_and_overflow();
    puts("Display refresh tests passed");
}

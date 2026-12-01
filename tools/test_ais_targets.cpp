// Host tests for the AIS target store:
//   c++ -std=c++17 -I ESP32-S3_Square_Display-NMEA/src ESP32-S3_Square_Display-NMEA/src/ais_targets.cpp tools/test_ais_targets.cpp -o test_ais_targets
#include "ais_targets.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

using namespace ais;

static const float OWN_LAT = 47.6618f, OWN_LON = -122.3809f;
static const float NM = 1.0f / 60.0f;  // one nautical mile of latitude

static const Target* find(const TargetStore& s, uint32_t mmsi) {
    for (size_t i = 0; i < s.capacity(); ++i)
        if (s.at(i).mmsi == mmsi) return &s.at(i);
    return nullptr;
}

static void add(TargetStore& s, uint32_t mmsi, float nm_north, uint32_t now) {
    assert(s.update_position(mmsi, OWN_LAT + nm_north * NM, OWN_LON, 90, 1, now, OWN_LAT, OWN_LON));
}

static void test_lost_and_removed() {
    Target slots[4];
    TargetStore s(slots, 4);
    add(s, 1, 0.1f, 1000);
    const Target* t = find(s, 1);
    assert(s.state(*t, 1000 + LOST_AFTER_MS - 1) == State::Active);
    assert(s.state(*t, 1000 + LOST_AFTER_MS) == State::Lost);
    assert(s.state(*t, 1000 + REMOVE_AFTER_MS) == State::Expired);
    // A name report keeps a target known but does not refresh its position.
    assert(s.update_name(1, "ALPHA", 1000 + LOST_AFTER_MS));
    assert(s.state(*t, 1000 + LOST_AFTER_MS) == State::Lost);
    assert(!s.prune(1000 + REMOVE_AFTER_MS - 1));
    assert(s.prune(1000 + REMOVE_AFTER_MS));
    assert(!find(s, 1));
}

static void test_slow_reporter_survives() {
    Target slots[2];
    TargetStore s(slots, 2);
    // Class B / moored vessels report about every 3 minutes.
    for (uint32_t now = 0; now < 30UL * 60 * 1000; now += 180000) {
        add(s, 7, 0.2f, now);
        assert(s.state(*find(s, 7), now + 179999) == State::Active);
    }
}

static void test_snapshot_and_stream_aging() {
    Target slots[2];
    TargetStore s(slots, 2);
    assert(s.update_position(1, OWN_LAT, OWN_LON, 0, 0, 1000, OWN_LAT, OWN_LON, true));
    assert(s.update_name(1, "SNAPSHOT", 1000));
    add(s, 2, 0.1f, 1000);
    assert(s.state(*find(s, 1), 1000 + REMOVE_AFTER_MS) == State::Active);
    assert(s.state(*find(s, 2), 1000 + LOST_AFTER_MS) == State::Lost);
    assert(s.prune(1000 + REMOVE_AFTER_MS));
    assert(find(s, 1) && !find(s, 2));
    assert(strcmp(find(s, 1)->name, "SNAPSHOT") == 0);

    // A successful new snapshot replaces the old one.
    s.clear();
    assert(!find(s, 1));
    assert(s.update_position(3, OWN_LAT, OWN_LON, 0, 0, 1000 + REMOVE_AFTER_MS,
                             OWN_LAT, OWN_LON, true));
    // A later stream update of the same target resumes stream aging.
    add(s, 3, 0.1f, 1000 + REMOVE_AFTER_MS);
    assert(s.state(*find(s, 3), 1000 + REMOVE_AFTER_MS + LOST_AFTER_MS) == State::Lost);
}

static void test_lost_target_recovers() {
    Target slots[1];
    TargetStore s(slots, 1);
    add(s, 1, 0.1f, 0);
    assert(s.update_name(1, "ALPHA", 0));
    assert(s.state(*find(s, 1), LOST_AFTER_MS) == State::Lost);
    add(s, 1, 0.1f, LOST_AFTER_MS);
    assert(s.state(*find(s, 1), LOST_AFTER_MS) == State::Active);
    assert(strcmp(find(s, 1)->name, "ALPHA") == 0);
}

static void test_full_table_drops_furthest() {
    Target slots[3];
    TargetStore s(slots, 3);
    add(s, 1, 0.1f, 0);
    add(s, 2, 0.4f, 0);
    add(s, 3, 0.2f, 0);
    add(s, 4, 0.3f, 10);           // evicts the furthest (2)
    assert(!find(s, 2) && find(s, 4));
    assert(!s.update_position(5, OWN_LAT + 0.9f * NM, OWN_LON, 0, 0, 20, OWN_LAT, OWN_LON));
    assert(!find(s, 5));           // further than all stored: dropped
    assert(find(s, 1) && find(s, 3) && find(s, 4));
}

static void test_eviction_order() {
    Target slots[3];
    TargetStore s(slots, 3);
    add(s, 1, 0.5f, 0);
    add(s, 2, 0.1f, LOST_AFTER_MS);
    assert(s.update_name(3, "NAME ONLY", LOST_AFTER_MS));
    // Name-only entries go first...
    add(s, 4, 0.9f, LOST_AFTER_MS);
    assert(!find(s, 3) && find(s, 4));
    // A close lost target is retained when the new target is farther away.
    add(s, 5, 0.7f, LOST_AFTER_MS + 1);
    assert(find(s, 1) && find(s, 5) && !find(s, 4));
}

static void test_date_line_and_empty_store() {
    Target slots[2];
    TargetStore s(slots, 2);
    assert(s.update_position(1, 0, -179.9f, 0, 0, 0, 0, 179.9f));
    assert(s.update_position(2, 0, 179.0f, 0, 0, 0, 0, 179.9f));
    assert(s.update_position(3, 0, 179.5f, 0, 0, 1, 0, 179.9f));
    assert(find(s, 1) && !find(s, 2) && find(s, 3));
    TargetStore empty(nullptr, 0);
    assert(!empty.update_position(1, 0, 0, 0, 0, 0, NAN, NAN));
    assert(!empty.update_name(1, "X", 0));
}

static void test_expired_name_cannot_revive_position() {
    Target slots[1];
    TargetStore s(slots, 1);
    add(s, 1, 0.1f, 0);
    assert(s.update_name(1, "ALPHA", REMOVE_AFTER_MS));
    assert(find(s, 1) && !find(s, 1)->has_position);
}

static void test_name_never_displaces_position() {
    Target slots[2];
    TargetStore s(slots, 2);
    add(s, 1, 0.1f, 0);
    add(s, 2, 0.2f, 0);
    assert(!s.update_name(3, "LATE", 1));
    assert(find(s, 1) && find(s, 2) && !find(s, 3));
    assert(s.update_name(2, "BRAVO", 1));
    assert(strcmp(find(s, 2)->name, "BRAVO") == 0);
}

static void test_unknown_own_position_replaces_stalest() {
    Target slots[2];
    TargetStore s(slots, 2);
    add(s, 1, 0.1f, 100);
    add(s, 2, 0.5f, 200);
    assert(s.update_position(3, OWN_LAT, OWN_LON, 0, 0, 300, NAN, NAN));
    assert(!find(s, 1) && find(s, 2) && find(s, 3));
}

static void test_revision_and_wraparound() {
    Target slots[2];
    TargetStore s(slots, 2);
    uint32_t r = s.revision();
    uint32_t start = 0xFFFFFFFFu - 1000;  // millis() wraps after ~49 days
    add(s, 1, 0.1f, start);
    assert(s.revision() != r);
    assert(s.state(*find(s, 1), start + LOST_AFTER_MS) == State::Lost);
    r = s.revision();
    assert(s.update_name(1, "X", start));
    assert(s.update_name(1, "X", start + 1));
    assert(s.revision() == r + 1);  // repeated identical names don't force a redraw
}

int main() {
    test_lost_and_removed();
    test_slow_reporter_survives();
    test_snapshot_and_stream_aging();
    test_lost_target_recovers();
    test_full_table_drops_furthest();
    test_eviction_order();
    test_date_line_and_empty_store();
    test_expired_name_cannot_revive_position();
    test_name_never_displaces_position();
    test_unknown_own_position_replaces_stalest();
    test_revision_and_wraparound();
    puts("AIS target store tests passed");
    return 0;
}

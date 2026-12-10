// Host tests for the AIS target store:
//   c++ -std=c++17 -I ESP32-S3_Square_Display-NMEA/src ESP32-S3_Square_Display-NMEA/src/ais_targets.cpp tools/test_ais_targets.cpp -o test_ais_targets
#include "ais_targets.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>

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

static void test_motion_confirmation_and_spikes() {
    Target slots[2];
    TargetStore s(slots, 2);
    auto report = [&](float speed, uint32_t now) {
        assert(s.update_position(1, OWN_LAT, OWN_LON, 90, speed, now, OWN_LAT, OWN_LON));
        return find(s, 1)->motion;
    };
    assert(report(0, 0) == Motion::Unconfirmed);
    assert(report(0.2f, 1000) == Motion::Stationary);
    assert(report(0.5f, 2000) == Motion::Stationary); // override is strictly above 0.5
    assert(report(0.1f, 3000) == Motion::Stationary);
    assert(report(0.4f, 4000) == Motion::Stationary);
    assert(report(0.3f, 5000) == Motion::Stationary); // exact upper boundary resets evidence
    assert(report(0.4f, 6000) == Motion::Stationary);
    assert(report(0.4f, 7000) == Motion::Moving);
    assert(find(s, 1)->sog == 0.4f); // classification never substitutes the raw speed
    assert(report(0.25f, 8000) == Motion::Moving);
    assert(report(0.2f, 9000) == Motion::Moving);
    assert(report(0.1f, 10000) == Motion::Stationary);
    assert(report(NAN, 11000) == Motion::Unknown);
    assert(report(0, 12000) == Motion::Unknown);
    assert(report(0, 13000) == Motion::Stationary);
    assert(report(-1, 14000) == Motion::Unknown);
    assert(isnan(find(s, 1)->sog));
    assert(report(INFINITY, 15000) == Motion::Unknown);
    assert(report(0.4f, 16000) == Motion::Unknown);
    assert(report(0.4f, 17000) == Motion::Moving);
    assert(report(0.4f, 17000 + LOST_AFTER_MS) == Motion::Unconfirmed);
    assert(report(0.4f, 18000 + LOST_AFTER_MS) == Motion::Moving);
    s.reset_stream_motion();
    assert(report(0.4f, 19000 + LOST_AFTER_MS) == Motion::Unconfirmed);
    assert(report(0.51f, 20000 + LOST_AFTER_MS) == Motion::Moving);
    assert(strcmp(motion_label(find(s, 1)->motion), "UNDERWAY") == 0);
    assert(report(0, 21000 + LOST_AFTER_MS) == Motion::Moving);
    assert(report(0, 22000 + LOST_AFTER_MS) == Motion::Stationary);
}

static void test_hide_stationary_filter() {
    // Only vessels confirmed blue are hidden; grey ones might be moving.
    Target slots[1];
    TargetStore s(slots, 1);
    auto report = [&](float speed, uint32_t now) {
        assert(s.update_position(1, OWN_LAT, OWN_LON, 90, speed, now, OWN_LAT, OWN_LON));
    };
    auto hidden = [&](bool on) { return hidden_as_stationary(find(s, 1)->motion, on); };
    report(0.1f, 0);
    assert(!hidden(true));                   // one slow report: still grey
    report(0.1f, 1000);
    assert(hidden(true) && !hidden(false));  // blue, hidden only with the setting on
    // A moored boat that goes quiet stays hidden instead of reappearing orange.
    assert(s.state(*find(s, 1), 1000 + LOST_AFTER_MS) == State::Lost);
    assert(hidden(true));
    // Heard again after the loss it is unconfirmed, so back on the radar.
    report(0.1f, 2000 + LOST_AFTER_MS);
    assert(!hidden(true));
    report(0.1f, 3000 + LOST_AFTER_MS);
    assert(hidden(true));
    report(0.6f, 4000 + LOST_AFTER_MS);      // leaving the berth shows at once
    assert(!hidden(true));
    report(NAN, 5000 + LOST_AFTER_MS);
    assert(!hidden(true));                   // unknown speed stays visible
}

static void test_report_freshness_and_lifecycle() {
    Target slots[1];
    TargetStore s(slots, 1);
    auto report = [&](uint32_t id, uint32_t now, uint8_t second) {
        assert(s.update_position(id, OWN_LAT, OWN_LON, 90, 0.4f, now, NAN, NAN, false, second));
    };
    report(1, 1000, 1);
    report(1, 1100, 1); // identifiable duplicate, not a second confirmation
    assert(find(s, 1)->motion == Motion::Unconfirmed);
    assert(s.update_name(1, "NAME", 1500));
    assert(find(s, 1)->motion == Motion::Unconfirmed);
    report(1, 2000, 2);
    assert(find(s, 1)->motion == Motion::Moving);
    report(2, 3000, 3); // replacing a slot must not inherit motion
    assert(!find(s, 1) && find(s, 2)->motion == Motion::Unconfirmed);
    report(2, 183000, 3); // same UTC second in a later minute is a new report
    assert(find(s, 2)->motion == Motion::Moving);
    report(2, 183000 + REMOVE_AFTER_MS, 4);
    assert(find(s, 2)->motion == Motion::Unconfirmed);
    s.clear();
    uint32_t start = 0xFFFFFFFFu - 1000;
    report(3, start, 1);
    report(3, start + 2000, 2);
    assert(find(s, 3)->motion == Motion::Moving);
}

static void test_snapshot_motion_and_identity() {
    Target slots[4];
    TargetStore s(slots, 4);
    auto snap = [&](const char* key, float speed, uint64_t stamp, uint32_t now,
                    const char* source = "ais.receiver") {
        assert(s.update_snapshot(key, OWN_LAT, OWN_LON, 90, speed, stamp, source,
                                 now, OWN_LAT, OWN_LON, "TEST"));
    };
    s.begin_snapshot();
    snap("alpha", 0.4f, 1000, 0);
    snap("bravo", 0, 1000, 0);
    s.end_snapshot();
    uint32_t alpha = s.at(0).mmsi, bravo = s.at(1).mmsi;
    assert(alpha != bravo);
    s.begin_snapshot();
    snap("bravo", 0, 2000, 5000); // reversing enumeration does not swap histories
    snap("alpha", 0.4f, 1000, 5000); // cached SOG does not confirm motion
    s.end_snapshot();
    assert(find(s, bravo)->motion == Motion::Stationary);
    assert(find(s, alpha)->motion == Motion::Unconfirmed);
    snap("alpha", 0.4f, 900, 6000); // older source observation does not confirm
    assert(find(s, alpha)->motion == Motion::Unconfirmed);
    snap("alpha", 0.4f, 2000, 10000);
    assert(find(s, alpha)->motion == Motion::Moving);
    snap("alpha", 0.4f, 3000, 15000, "ais.other");
    assert(find(s, alpha)->motion == Motion::Unconfirmed);
    snap("alpha", 0.4f, 4000, 20000, "ais.other");
    assert(find(s, alpha)->motion == Motion::Moving);
    snap("alpha", 0.4f, 0, 25000, "ais.other");
    assert(find(s, alpha)->motion == Motion::Unconfirmed);
    snap("alpha", NAN, 0, 30000);
    assert(find(s, alpha)->motion == Motion::Unknown);
    snap("alpha", 0.6f, 0, 31000);
    assert(find(s, alpha)->motion == Motion::Moving);
    // Removing a snapshot entry must not remove native stream entries.
    add(s, 123456789, 0.1f, 31000);
    s.begin_snapshot();
    snap("alpha", 0, 5000, 35000);
    snap("urn:mrn:imo:mmsi:123456789", 5, 6000, 35000);
    s.end_snapshot();
    assert(find(s, alpha) && !find(s, bravo));
    assert(find(s, 123456789) && !find(s, 123456789)->snapshot);
    assert(find(s, 123456789)->sog == 1); // native stream wins, no poll double-counting
    char oversized[129];
    memset(oversized, 'a', 128); oversized[128] = 0;
    assert(!s.update_snapshot(oversized, OWN_LAT, OWN_LON, 0, 0, 1, "", 0, OWN_LAT, OWN_LON, ""));
}

static void test_speed_units_and_source_times() {
    assert(fabsf(speed_knots(1) - 1.9438445f) < 0.00001f);
    assert(speed_knots(0) == 0);
    assert(isnan(speed_knots(NAN)) && isnan(speed_knots(-1)));
    uint64_t t = observation_time_ms("2026-12-01T07:00:00.123Z");
    assert(t > 0);
    assert(t == observation_time_ms("2026-11-30T23:00:00.123-08:00"));
    assert(t == observation_time_ms("2026-12-01T08:00:00.123+01:00"));
    assert(observation_time_ms("2026-12-01T07:00:00Z") == t - 123);
    assert(observation_time_ms("2026-12-01T07:00:00.123456Z") == t);
    assert(observation_time_ms("2024-02-29T00:00:00Z") > 0);
    for (const char* invalid : {"", "2026-02-29T00:00:00Z", "2026-12-01T25:00:00Z",
                               "2026-12-01T07:00:00", "2026-12-01T07:00:00Zjunk",
                               "2026-12-01T07:00:00.+01:00"})
        assert(observation_time_ms(invalid) == 0);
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
    test_motion_confirmation_and_spikes();
    test_hide_stationary_filter();
    test_report_freshness_and_lifecycle();
    test_snapshot_motion_and_identity();
    test_speed_units_and_source_times();
    puts("AIS target store tests passed");
    return 0;
}

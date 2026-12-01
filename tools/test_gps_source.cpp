#include "gps_source.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <thread>

using namespace gps_source;

// Existing boundary tests use immediate delivery; delayed tests use the base
// overloads explicitly with separate event and processing times.
struct TestArbiter : gps_source::Arbiter {
    using gps_source::Arbiter::position;
    using gps_source::Arbiter::invalid_fix;
    using gps_source::Arbiter::field;
    using gps_source::Arbiter::invalidate_field;
    using gps_source::Arbiter::utc;
    using gps_source::Arbiter::invalidate_utc;
    void position(Source s, double lat, double lon, uint32_t t) {
        gps_source::Arbiter::position(s, lat, lon, t, t);
    }
    void invalid_fix(Source s, uint32_t t) {
        gps_source::Arbiter::invalid_fix(s, t, t);
    }
    void field(Source s, Field f, double v, uint32_t t) {
        gps_source::Arbiter::field(s, f, v, t, t);
    }
    void invalidate_field(Source s, Field f, uint32_t t) {
        gps_source::Arbiter::invalidate_field(s, f, t, t);
    }
    void utc(Source s, int64_t v, uint32_t t) {
        gps_source::Arbiter::utc(s, v, t, t);
    }
    void invalidate_utc(Source s, uint32_t t) {
        gps_source::Arbiter::invalidate_utc(s, t, t);
    }
};

static void modes_and_validation() {
    TestArbiter a;
    a.position(Source::Local, 1, 2, 0);
    assert(a.snapshot(0).source == Source::None);
    a.position(Source::Primary, -90, 180, 0);
    assert(a.snapshot(5000).source == Source::Primary);
    assert(a.snapshot(5001).source == Source::None);
    a.set_enabled(true);
    a.set_policy(Policy::LocalOnly);
    a.position(Source::Local, 90, -180, 5001);
    assert(a.snapshot(5001).source == Source::Local);
    a.position(Source::Primary, 3, 4, 5001);
    assert(a.snapshot(5001).source == Source::Local);
    a.position(Source::Local, 90.01, 0, 5002);
    assert(a.snapshot(5002).source == Source::None);
    a.position(Source::Local, 0, -180.01, 5003);
    assert(a.snapshot(5003).source == Source::None);
    a.position(Source::Local, NAN, 0, 5004);
    a.position(Source::Local, 0, std::numeric_limits<double>::infinity(), 5005);
    assert(a.snapshot(5005).source == Source::None);
    a.set_enabled(false);
    assert(a.snapshot(5005).source == Source::Primary);
    a.invalid_fix(Source::Primary, 5006);
    assert(a.snapshot(5006).source == Source::None);
    a.position(Source::None, 1, 2, 5006);
    assert(a.snapshot(5006).source == Source::None);
}

static void startup_and_timeout() {
    TestArbiter startup;
    startup.set_enabled(true);
    startup.position(Source::Local, 1, 2, 10);
    assert(startup.snapshot(10).source == Source::Local);
    assert(startup.snapshot(5010).source == Source::Local);
    assert(startup.snapshot(5011).source == Source::None);

    TestArbiter a;
    a.set_enabled(true);
    a.position(Source::Primary, 3, 4, 100);
    a.position(Source::Local, 1, 2, 100);
    assert(a.snapshot(5100).source == Source::Primary);
    a.field(Source::Primary, Field::Altitude, 10, 5101);
    a.utc(Source::Primary, 123, 5101);
    assert(a.snapshot(5101).source == Source::None);
    a.position(Source::Local, 5, 6, 115100);
    assert(a.snapshot(120099).source == Source::None);
    assert(a.snapshot(120100).source == Source::Local); // local age exactly 5000

    TestArbiter b;
    b.set_enabled(true);
    b.position(Source::Primary, 1, 2, 0);
    b.position(Source::Local, 3, 4, 114999);
    assert(b.snapshot(120000).source == Source::None);
    b.position(Source::Local, 3, 4, 120001);
    assert(b.snapshot(120001).source == Source::Local);

    TestArbiter c;
    c.set_enabled(true);
    c.position(Source::Primary, 1, 2, 0);
    c.invalid_fix(Source::Primary, 1);
    c.position(Source::Local, 3, 4, 119999);
    assert(c.snapshot(119999).source == Source::None);
    assert(c.snapshot(120000).source == Source::Local);

    TestArbiter d;
    d.set_enabled(true);
    d.position(Source::Primary, 1, 2, 0);
    d.position(Source::Local, 3, 4, 6000);
    assert(d.snapshot(6000).source == Source::None);
    d.position(Source::Primary, 5, 6, 6000);
    assert(d.snapshot(6000).source == Source::Primary);
    d.position(Source::Local, 3, 4, 120000);
    assert(d.snapshot(120000).source == Source::None);
    d.position(Source::Local, 3, 4, 126000);
    assert(d.snapshot(126000).source == Source::Local);
}

static void recovery() {
    Arbiter epochs;
    epochs.set_enabled(true);
    epochs.position(Source::Local, 1, 2, 0, 0);
    epochs.position(Source::Primary, 3, 4, 0, 0, true, 100);
    epochs.position(Source::Primary, 3, 4, 1000, 1000, true, 100);
    epochs.position(Source::Primary, 3, 4, 2000, 2000, true, 101);
    assert(epochs.snapshot(2000).source == Source::Local);
    epochs.position(Source::Primary, 3, 4, 3000, 3000, true, 102);
    assert(epochs.snapshot(3000).source == Source::Primary);

    TestArbiter a;
    a.set_enabled(true);
    a.position(Source::Local, 1, 2, 0);
    assert(a.snapshot(0).source == Source::Local);
    a.position(Source::Primary, 3, 4, 10);
    a.position(Source::Primary, 3, 4, 10);
    a.position(Source::Primary, 3, 4, 1009);
    assert(a.snapshot(1009).source == Source::Local);
    a.position(Source::Primary, 3, 4, 1010);
    a.position(Source::Primary, 3, 4, 2009);
    assert(a.snapshot(2009).source == Source::Local);
    a.position(Source::Primary, 3, 4, 2010);
    assert(a.snapshot(2010).source == Source::Primary);

    TestArbiter b;
    b.set_enabled(true);
    b.position(Source::Local, 1, 2, 0);
    b.position(Source::Primary, 3, 4, 0);
    b.position(Source::Primary, 3, 4, 1000);
    b.invalid_fix(Source::Primary, 1001);
    b.position(Source::Primary, 3, 4, 2000);
    b.position(Source::Primary, 3, 4, 3000);
    assert(b.snapshot(3000).source == Source::Local);
    b.position(Source::Primary, 3, 4, 4000);
    assert(b.snapshot(4000).source == Source::Primary);

    TestArbiter c;
    c.set_enabled(true);
    c.position(Source::Local, 1, 2, 0);
    c.position(Source::Primary, 3, 4, 0);
    c.position(Source::Primary, 3, 4, 5000);
    c.position(Source::Local, 1, 2, 6000);
    c.position(Source::Primary, 3, 4, 6000);
    assert(c.snapshot(6000).source == Source::Primary);

    TestArbiter d;
    d.set_enabled(true);
    d.position(Source::Local, 1, 2, 0);
    d.position(Source::Primary, 3, 4, 0);
    d.position(Source::Local, 1, 2, 5001);
    d.position(Source::Primary, 3, 4, 5001); // gap resets
    d.position(Source::Primary, 3, 4, 6001);
    assert(d.snapshot(6001).source == Source::Local);
    d.position(Source::Primary, 91, 4, 6002); // invalid pair resets
    d.position(Source::Primary, 3, 4, 7002);
    d.position(Source::Primary, 3, 4, 8002);
    assert(d.snapshot(8002).source == Source::Local);
    d.position(Source::Primary, 3, 4, 9002);
    assert(d.snapshot(9002).source == Source::Primary);

    TestArbiter e;
    e.set_enabled(true);
    e.position(Source::Local, 1, 2, 0);
    e.position(Source::Primary, 3, 4, 4000);
    assert(e.snapshot(5001).source == Source::None);
    e.position(Source::Primary, 3, 4, 5001);
    assert(e.snapshot(5001).source == Source::None);
    e.position(Source::Primary, 3, 4, 6001);
    assert(e.snapshot(6001).source == Source::Primary);

    TestArbiter f;
    f.set_enabled(true);
    f.position(Source::Local, 1, 2, 0);
    f.position(Source::Primary, 3, 4, 0);
    f.position(Source::Primary, 3, 4, 999);
    f.position(Source::Primary, 3, 4, 1998);
    assert(f.snapshot(1998).source == Source::Local);
    f.position(Source::Primary, 3, 4, 2998);
    assert(f.snapshot(2998).source == Source::Primary);
}

static void fields_and_switches() {
    TestArbiter a;
    a.set_enabled(true);
    a.position(Source::Primary, 10, 20, 0);
    a.field(Source::Primary, Field::Altitude, 12, 0);
    a.field(Source::Primary, Field::Satellites, 8, 1);
    a.utc(Source::Primary, 123456, 2);
    Snapshot p = a.snapshot(2);
    assert(p.position.latitude == 10 && p.position.longitude == 20);
    assert(p.altitude.valid && p.altitude.value == 12 && p.altitude.timestamp == 0);
    assert(p.satellites.valid && p.satellites.timestamp == 1);
    assert(p.utc.valid && p.utc.unix_ms == 123456 && p.utc.timestamp == 2);
    assert(!p.hdop.valid && !p.speed.valid && !p.course.valid);
    a.field(Source::Local, Field::Hdop, 0.8, 119999);
    a.position(Source::Local, 30, 40, 119999);
    assert(a.snapshot(119999).source == Source::None);
    Snapshot l = a.snapshot(120000);
    assert(l.source == Source::Local && l.position.latitude == 30);
    assert(l.hdop.valid && l.hdop.value == 0.8 && l.hdop.timestamp == 119999);
    assert(!l.altitude.valid && !l.satellites.valid && !l.utc.valid);
    a.field(Source::Local, Field::Speed, 5, 120000);
    a.field(Source::Local, Field::Course, NAN, 120000);
    a.utc(Source::Local, 42, 120000);
    a.invalidate_field(Source::Local, Field::Speed, 120001);
    a.invalidate_utc(Source::Local, 120001);
    l = a.snapshot(120001);
    assert(!l.speed.valid && !l.course.valid && !l.utc.valid);
    assert(a.snapshot(124999).hdop.valid);
    assert(!a.snapshot(125000).hdop.valid);
    assert(a.snapshot(125000).source == Source::None);

    TestArbiter b;
    b.field(Source::Primary, Field::Altitude, 100, 0);
    b.position(Source::Primary, 1, 2, 5000);
    assert(b.snapshot(5000).altitude.valid);
    Snapshot fresh = b.snapshot(5001);
    assert(fresh.source == Source::Primary && !fresh.altitude.valid);
}

static void rollover() {
    TestArbiter a;
    a.set_enabled(true);
    const uint32_t start = UINT32_MAX - 1000;
    a.position(Source::Primary, 1, 2, start);
    assert(a.snapshot(start + 5000u).source == Source::Primary);
    assert(a.snapshot(start + 5001u).source == Source::None);
    a.position(Source::Local, 3, 4, start + 119999u);
    assert(a.snapshot(start + 119999u).source == Source::None);
    assert(a.snapshot(start + 120000u).source == Source::Local);
    a.position(Source::Primary, 1, 2, start + 120000u);
    a.position(Source::Primary, 1, 2, start + 121000u);
    a.position(Source::Primary, 1, 2, start + 122000u);
    assert(a.snapshot(start + 122000u).source == Source::Primary);

    TestArbiter b;
    b.set_enabled(true);
    b.position(Source::Local, 1, 2, UINT32_MAX - 1500);
    b.position(Source::Primary, 3, 4, UINT32_MAX - 1500);
    b.position(Source::Primary, 3, 4, UINT32_MAX - 500);
    b.position(Source::Primary, 3, 4, 499);
    assert(b.snapshot(499).source == Source::Primary);
}

static void delayed_and_out_of_order() {
    TestArbiter a;
    a.set_enabled(true);
    a.position(Source::Primary, 11, 12, 5000, 5000);
    a.field(Source::Primary, Field::Altitude, 50, 5000, 5000);
    a.utc(Source::Primary, 77, 5000, 5000);
    a.position(Source::Local, 1, 2, 1000, 5000);
    a.field(Source::Local, Field::Altitude, 3, 1100, 5000);
    a.utc(Source::Local, 44, 1200, 5000);
    a.invalid_fix(Source::Local, 1300, 5000);
    a.invalidate_field(Source::Local, Field::Altitude, 1400, 5000);
    a.invalidate_utc(Source::Local, 1500, 5000);
    Snapshot p = a.snapshot(5000);
    assert(p.source == Source::Primary && p.position.timestamp == 5000);
    assert(p.altitude.valid && p.utc.valid);

    // Older processing times from concurrent callers do not re-age anything.
    a.position(Source::Local, 3, 4, 2000, 2000);
    p = a.snapshot(3000);
    assert(p.source == Source::Primary && p.position.latitude == 11);
    assert(p.altitude.valid && p.utc.valid);
    assert(a.snapshot(10001).source == Source::None);
    assert(a.snapshot(5000).source == Source::None); // no resurrection

    TestArbiter b;
    b.position(Source::Primary, 10, 20, 9000, 10000);
    b.position(Source::Primary, 80, 80, 8000, 10000);
    b.invalid_fix(Source::Primary, 8999, 10000);
    b.position(Source::Primary, 60, 60, 10001, 10000); // future
    b.field(Source::Primary, Field::Altitude, 1, 9000, 10000);
    b.field(Source::Primary, Field::Altitude, 2, 8000, 10000);
    b.invalidate_field(Source::Primary, Field::Altitude, 8999, 10000);
    b.utc(Source::Primary, 1, 9000, 10000);
    b.utc(Source::Primary, 2, 8000, 10000);
    b.invalidate_utc(Source::Primary, 8999, 10000);
    p = b.snapshot(10000);
    assert(p.position.latitude == 10 && p.position.timestamp == 9000);
    assert(p.altitude.valid && p.altitude.value == 1 && p.altitude.timestamp == 9000);
    assert(p.utc.valid && p.utc.unix_ms == 1 && p.utc.timestamp == 9000);
    b.invalid_fix(Source::Primary, 10000, 10000);
    b.position(Source::Primary, 30, 40, 9999, 10000);
    assert(b.snapshot(10000).source == Source::None);
    b.position(Source::Primary, 30, 40, 10001, 10001);
    b.invalidate_field(Source::Primary, Field::Altitude, 10001, 10001);
    b.field(Source::Primary, Field::Altitude, 42, 10000, 10001);
    b.invalidate_utc(Source::Primary, 10001, 10001);
    b.utc(Source::Primary, 42, 10000, 10001);
    p = b.snapshot(10001);
    assert(!p.altitude.valid && !p.utc.valid);

    TestArbiter c;
    c.set_enabled(true);
    c.position(Source::Primary, 1, 2, 1000, 7000); // already stale
    c.position(Source::Local, 3, 4, 7000, 7000);
    assert(c.snapshot(7000).source == Source::None);
    c.position(Source::Local, 3, 4, 120999, 120999);
    assert(c.snapshot(120999).source == Source::None);
    assert(c.snapshot(121000).source == Source::Local);

    TestArbiter d;
    d.set_enabled(true);
    d.position(Source::Local, 1, 2, 0, 0);
    d.position(Source::Primary, 3, 4, 1000, 3000);
    d.position(Source::Primary, 3, 4, 3000, 3000);
    d.position(Source::Primary, 3, 4, 2000, 3000); // rejected, not a third fix
    assert(d.snapshot(3000).source == Source::Local);
    d.position(Source::Primary, 3, 4, 4000, 4000);
    assert(d.snapshot(4000).source == Source::Primary);

    TestArbiter queued;
    queued.set_enabled(true);
    queued.position(Source::Local, 1, 2, 0, 0);
    queued.position(Source::Primary, 3, 4, 1000, 3000);
    queued.position(Source::Primary, 3, 4, 2000, 3000);
    queued.position(Source::Primary, 3, 4, 3000, 3000);
    assert(queued.snapshot(3000).source == Source::Primary);

    TestArbiter duplicates;
    duplicates.set_enabled(true);
    duplicates.position(Source::Local, 1, 2, 0, 0);
    duplicates.position(Source::Primary, 3, 4, 0, 0);
    duplicates.position(Source::Primary, 3, 4, 0, 1000);
    duplicates.position(Source::Primary, 3, 4, 0, 2000);
    assert(duplicates.snapshot(2000).source == Source::Local);

    TestArbiter e;
    e.set_enabled(true);
    e.position(Source::Primary, 1, 2, UINT32_MAX - 100, UINT32_MAX - 100);
    e.position(Source::Local, 3, 4, UINT32_MAX - 500, 300);
    assert(e.snapshot(300).source == Source::Primary);
    e.position(Source::Primary, 5, 6, 100, 300);
    e.position(Source::Primary, 7, 8, UINT32_MAX - 50, 300);
    assert(e.snapshot(300).position.latitude == 5);
}

static void disabled_discards_local() {
    TestArbiter a;
    a.position(Source::Local, 1, 2, 0, 0);
    a.field(Source::Local, Field::Altitude, 3, 0, 0);
    a.utc(Source::Local, 4, 0, 0);
    a.set_policy(Policy::LocalOnly);
    a.set_enabled(true);
    assert(a.snapshot(0).source == Source::None);
    a.position(Source::Local, 1, 2, 1, 1);
    Snapshot local = a.snapshot(1);
    assert(local.source == Source::Local && !local.altitude.valid && !local.utc.valid);
    a.field(Source::Local, Field::Altitude, 3, 2, 2);
    a.set_enabled(false);
    a.position(Source::Local, 7, 8, 3, 3);
    a.set_enabled(true);
    assert(a.snapshot(3).source == Source::None);
    a.position(Source::Local, 9, 10, 4, 4);
    local = a.snapshot(4);
    assert(local.source == Source::Local && local.position.latitude == 9);
    assert(!local.altitude.valid);
}

static void waiting_for_fallback() {
    TestArbiter a;
    assert(!a.snapshot(0).waiting_for_fallback);
    a.position(Source::Primary, 1, 2, 0, 0);
    a.set_enabled(true);
    assert(!a.snapshot(5000).waiting_for_fallback);
    Snapshot waiting = a.snapshot(5001);
    assert(waiting.source == Source::None && waiting.waiting_for_fallback);
    assert(a.snapshot(119999).waiting_for_fallback);
    Snapshot expired = a.snapshot(120000);
    assert(expired.source == Source::None && !expired.waiting_for_fallback);
    a.set_policy(Policy::LocalOnly);
    assert(!a.snapshot(120000).waiting_for_fallback);

    TestArbiter b;
    b.set_enabled(true);
    b.position(Source::Primary, 1, 2, 0, 0);
    b.invalid_fix(Source::Primary, 1, 1);
    assert(!b.snapshot(1).waiting_for_fallback);
    assert(b.snapshot(5001).waiting_for_fallback);
    b.set_enabled(false);
    assert(!b.snapshot(5001).waiting_for_fallback);
}

static void concurrent_sources() {
    TestArbiter a;
    a.set_enabled(true);
    auto update = [&a](Source s) {
        for (unsigned i = 0; i <= 2000; ++i) {
            double value = static_cast<double>(i) / 100;
            a.position(s, value, value, i, 2000);
            a.field(s, Field::Altitude, value, i, 2000);
        }
    };
    std::thread primary(update, Source::Primary);
    std::thread local(update, Source::Local);
    primary.join();
    local.join();
    Snapshot p = a.snapshot(2000);
    assert(p.source == Source::Primary && p.position.latitude == 20);
    assert(p.altitude.valid && p.altitude.value == 20);
    a.set_policy(Policy::LocalOnly);
    Snapshot l = a.snapshot(2000);
    assert(l.source == Source::Local && l.position.latitude == 20);
    assert(l.altitude.valid && l.altitude.value == 20);
}

int main() {
    modes_and_validation();
    startup_and_timeout();
    recovery();
    fields_and_switches();
    rollover();
    delayed_and_out_of_order();
    disabled_discards_local();
    waiting_for_fallback();
    concurrent_sources();
    std::puts("gps_source tests passed");
}

#pragma once

#include <stdint.h>
#include <mutex>

// Standalone position arbiter. All times are injected monotonic milliseconds.
// Ingestion takes event and processing times, in that order. Both use the same
// monotonic clock modulo 2^32; events must not be in the future or delayed by
// 2^31 ms or more. Calls must advance processing time at least once per 2^31
// ms. Concurrent calls may arrive in either order; older processing times are
// clamped to the latest observed time. UTC is data, not an arbitration clock.
namespace gps_source {

enum class Source { None, Primary, Local };
enum class Policy { LocalOnly, PrimaryWithLocalFallback };
enum class Field { Altitude, Satellites, Hdop, Speed, Course };

struct Number {
    double value = 0;
    uint32_t timestamp = 0;
    bool valid = false;
};

struct Time {
    int64_t unix_ms = 0;
    uint32_t timestamp = 0;
    bool valid = false;
};

struct Position {
    double latitude = 0;
    double longitude = 0;
    uint32_t timestamp = 0;
    bool valid = false;
};

struct Snapshot {
    Source source = Source::None;
    // True only when the primary is stale and the fallback delay blocks local.
    bool waiting_for_fallback = false;
    Position position;
    Number altitude, satellites, hdop, speed, course;
    Time utc;
};

class Arbiter {
public:
    static constexpr uint32_t FreshMs = 5000;
    static constexpr uint32_t FallbackMs = 120000;
    static constexpr uint32_t RecoverySpacingMs = 1000;

    // Disabled by default: only the primary is eligible. Configuration
    // changes reset recovery hysteresis. Disabling discards local data and
    // ignores local updates until re-enabled. Public methods are synchronized.
    void set_enabled(bool enabled);
    void set_policy(Policy policy);

    // A bad coordinate pair is treated exactly like invalid_fix(). During
    // fallback, qualifying primary fixes must be 1000..5000 ms apart;
    // faster fixes update the position but not the recovery streak/timer.
    // Source::None is ignored. Every update is independent of every other
    // field; use invalidate_field/utc for explicitly missing data. Older
    // events are rejected independently for position and each field; events
    // with equal timestamps are applied in processing order.
    void position(Source source, double latitude, double longitude,
                  uint32_t event_ms, uint32_t now_ms,
                  bool epoch_valid = false, uint32_t epoch = 0);
    void invalid_fix(Source source, uint32_t event_ms, uint32_t now_ms);
    void field(Source source, Field field, double value, uint32_t event_ms, uint32_t now_ms);
    void invalidate_field(Source source, Field field, uint32_t event_ms, uint32_t now_ms);
    void utc(Source source, int64_t unix_ms, uint32_t event_ms, uint32_t now_ms);
    void invalidate_utc(Source source, uint32_t event_ms, uint32_t now_ms);

    // Positions and associated fields expire independently after 5000 ms.
    // Invalid/stale fields are returned invalid, including all fields of a
    // missing source. This gives consumers explicit invalidation on switches.
    Snapshot snapshot(uint32_t now);

private:
    struct Data {
        Position position;
        Number altitude, satellites, hdop, speed, course;
        Time utc;
        bool position_seen = false;
        bool field_seen[5] = {};
        bool utc_seen = false;
    };
    std::mutex mutex_;
    Data primary_, local_;
    bool clock_seen_ = false;
    uint32_t clock_ = 0;
    bool enabled_ = false;
    Policy policy_ = Policy::PrimaryWithLocalFallback;
    bool primary_seen_ = false;
    bool fallback_ready_ = false;
    uint32_t last_primary_ = 0;
    bool in_fallback_ = false;
    unsigned recovery_count_ = 0;
    uint32_t recovery_time_ = 0;
    bool recovery_epoch_valid_ = false;
    uint32_t recovery_epoch_ = 0;

    Data* data(Source source);
    static Number* number(Data& data, Field field);
    uint32_t processing_time(uint32_t now);
    void write_field(Source source, Field field, double value, bool valid,
                     uint32_t event_ms, uint32_t now_ms);
    void write_utc(Source source, int64_t unix_ms, bool valid,
                   uint32_t event_ms, uint32_t now_ms);
    void advance(uint32_t now);
    Source select(uint32_t now);
};

} // namespace gps_source

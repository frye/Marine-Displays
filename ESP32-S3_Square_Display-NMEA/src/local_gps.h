#pragma once

#include <stdint.h>
#include <nmea0183.h>

enum class LocalGpsEventType { Position, InvalidPosition, Value, Datetime };

struct LocalGpsEvent {
    LocalGpsEventType type = LocalGpsEventType::Value;
    uint32_t timestamp = 0;
    nmea0183::Field field = nmea0183::Field::Count;
    double value = 0, latitude = 0, longitude = 0; // nmea0183 SI units; position in degrees.
    char datetime[32] = {};
};

struct LocalGpsStatus {
    bool enabled = false, started = false;
    uint32_t started_ms = 0, last_sentence_ms = 0;
    bool communicating = false; // Ever received a supported GPS sentence this run, even no-fix.
    // accepted counts supported checksummed GPS sentences (not emitted events).
    // queue_overflow counts dropped events; uart_overflow counts observed
    // FIFO/ring overflows or driver-event saturation, not exact lost bytes.
    uint32_t accepted = 0, bad = 0, queue_overflow = 0, uart_overflow = 0;
    char error[96] = {}; // Latest failure; latched until the next start.
};

// Explicit opt-in only. UART1, RX GPIO43, 38400 8N1; TX is never routed or written.
// Idempotent; false stops/joins the task and discards queued events. A fresh true
// resets status/counters. Concurrent start/stop attempts return false.
bool local_gps_start(bool enabled);
// Thread-safe, nonblocking FIFO (32 events, drop-newest on overflow). Timestamps
// are decoder receive times in monotonic milliseconds, NOT time of pop; UART
// buffering/scheduling latency is included. Consumers must apply their own age
// and source arbitration policy, including InvalidPosition events.
bool local_gps_pop(LocalGpsEvent& event);
LocalGpsStatus local_gps_status();

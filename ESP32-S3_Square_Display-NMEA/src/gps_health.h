#pragma once

#include <stdint.h>

namespace gps_health {

enum class Warning { None, Unavailable, WaitingForFix, Error };

inline Warning warning(bool enabled, bool started, bool failed, uint32_t started_ms,
                       bool communicated, uint32_t last_sentence_ms, bool fresh_fix,
                       uint32_t now) {
    if (!enabled) return Warning::None;
    if (failed || !started) return Warning::Error;
    if ((!communicated && now - started_ms >= 10000) ||
        (communicated && now - last_sentence_ms >= 10000))
        return Warning::Unavailable;
    if (communicated && !fresh_fix) return Warning::WaitingForFix;
    return Warning::None;
}

inline const char* text(Warning warning) {
    switch (warning) {
        case Warning::Unavailable: return "Connected GPS unavailable - check power/wiring";
        case Warning::WaitingForFix: return "Connected GPS waiting for fix";
        case Warning::Error: return "Connected GPS error - see Network status";
        default: return "";
    }
}

} // namespace gps_health

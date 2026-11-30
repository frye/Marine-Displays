#pragma once

#include <stdint.h>

namespace nmea0183 {
class RetryTimer {
public:
    void schedule(uint32_t now, uint32_t delay) { started_ = now; delay_ = delay; }
    void reset() { delay_ = 0; }
    bool waiting(uint32_t now) {
        if (!delay_) return false;
        if (now - started_ < delay_) return true;
        reset();
        return false;
    }

private:
    uint32_t started_ = 0;
    uint32_t delay_ = 0;
};
} // namespace nmea0183

#include "../ESP32-S3_Square_Display-NMEA/src/gps_health.h"
#include <cassert>
#include <cstdint>
#include <cstdio>

int main() {
    using gps_health::warning;
    using gps_health::Warning;
    assert(warning(false, false, true, 0, false, 0, false, 10000) == Warning::None);
    assert(warning(true, true, false, 100, false, 0, false, 10099) == Warning::None);
    assert(warning(true, true, false, 100, false, 0, false, 10100) == Warning::Unavailable);
    assert(warning(true, true, false, 100, true, 500, false, 501) == Warning::WaitingForFix);
    assert(warning(true, true, false, 100, true, 500, true, 10499) == Warning::None);
    assert(warning(true, true, false, 100, true, 500, true, 10500) == Warning::Unavailable);
    assert(warning(true, true, false, 100, true, 10501, true, 10501) == Warning::None);
    assert(warning(true, false, true, 100, false, 0, false, 100) == Warning::Error);
    assert(warning(true, true, false, UINT32_MAX - 100, false, 0, false, 9899) == Warning::Unavailable);
    std::puts("GPS warning tests passed");
}

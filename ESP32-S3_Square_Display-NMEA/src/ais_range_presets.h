#pragma once

#include <stdbool.h>
#include <stdint.h>

// These values are persisted in ScreenConfig.graph_time_range.
typedef enum {
    AIS_RANGE_0_1NM  = 0,
    AIS_RANGE_0_5NM  = 1,
    AIS_RANGE_1NM    = 2,
    AIS_RANGE_2NM    = 3,
    AIS_RANGE_5NM    = 4,
    AIS_RANGE_10NM   = 5,
    AIS_RANGE_20NM   = 6,
    AIS_RANGE_0_25NM = 7
} AisRange;

typedef struct {
    float nautical_miles;
    uint8_t ring_count;
    const char* label;
} AisRangePreset;

#define AIS_NM_TO_METRES 1852.0f

// Indexed by stored ID; selector order is defined separately below.
static const AisRangePreset ais_range_presets[] = {
    {0.1f,  5, "0.1 NM"},
    {0.5f,  5, "0.5 NM"},
    {1.0f,  5, "1 NM"},
    {2.0f,  4, "2 NM"},
    {5.0f,  5, "5 NM"},
    {10.0f, 5, "10 NM"},
    {20.0f, 4, "20 NM"},
    {0.25f, 5, "0.25 NM"}
};

static const AisRange ais_range_options[] = {
    AIS_RANGE_0_1NM, AIS_RANGE_0_25NM, AIS_RANGE_0_5NM, AIS_RANGE_1NM,
    AIS_RANGE_2NM, AIS_RANGE_5NM, AIS_RANGE_10NM, AIS_RANGE_20NM
};

static inline const AisRangePreset* ais_range_preset(uint8_t id) {
    if (id >= sizeof(ais_range_presets) / sizeof(ais_range_presets[0]))
        id = AIS_RANGE_5NM;
    return &ais_range_presets[id];
}

static inline uint8_t ais_range_step(uint8_t id, bool zoom_in) {
    if (id >= sizeof(ais_range_presets) / sizeof(ais_range_presets[0]))
        id = AIS_RANGE_5NM;
    const unsigned count = sizeof(ais_range_options) / sizeof(ais_range_options[0]);
    for (unsigned i = 0; i < count; ++i) {
        if (ais_range_options[i] != id) continue;
        if (zoom_in && i > 0) return ais_range_options[i - 1];
        if (!zoom_in && i + 1 < count) return ais_range_options[i + 1];
        return id;
    }
    return id;
}

static inline bool ais_range_project(float distance_m, float range_m, float* fraction) {
    if (distance_m > range_m) return false;
    *fraction = distance_m / range_m;
    return true;
}

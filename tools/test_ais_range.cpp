#include "ais_range_presets.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

int main() {
    const char* expected_labels[] = {
        "0.1 NM", "0.25 NM", "0.5 NM", "1 NM",
        "2 NM", "5 NM", "10 NM", "20 NM"
    };
    const uint8_t expected_ids[] = {0, 7, 1, 2, 3, 4, 5, 6};
    const size_t option_count = sizeof(ais_range_options) / sizeof(ais_range_options[0]);
    assert(option_count == sizeof(expected_labels) / sizeof(expected_labels[0]));
    float previous_range = 0.0f;
    for (size_t i = 0; i < option_count; ++i) {
        uint8_t id = static_cast<uint8_t>(ais_range_options[i]);
        assert(id == expected_ids[i]);
        const AisRangePreset* preset = ais_range_preset(id);
        assert(std::strcmp(preset->label, expected_labels[i]) == 0);
        assert(preset->nautical_miles > previous_range);
        previous_range = preset->nautical_miles;
        assert(ais_range_step(id, true) == expected_ids[i > 0 ? i - 1 : 0]);
        assert(ais_range_step(id, false) == expected_ids[i + 1 < option_count ? i + 1 : i]);
    }

    const float previous_ranges[] = {0.1f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 20.0f};
    const uint8_t previous_rings[] = {5, 5, 5, 4, 5, 5, 4};
    for (uint8_t id = 0; id < 7; ++id) {
        const AisRangePreset* preset = ais_range_preset(id);
        assert(std::fabs(preset->nautical_miles - previous_ranges[id]) < 0.0001f);
        assert(preset->ring_count == previous_rings[id]);
    }

    const AisRangePreset* selected = ais_range_preset(AIS_RANGE_0_25NM);
    assert(std::strcmp(selected->label, "0.25 NM") == 0);
    assert(selected->ring_count == 5);
    const float range_m = selected->nautical_miles * AIS_NM_TO_METRES;
    assert(std::fabs(range_m - 463.0f) < 0.001f);
    assert(std::fabs(selected->nautical_miles / selected->ring_count - 0.05f) < 0.0001f);

    float fraction = -1.0f;
    assert(ais_range_project(0.24f * AIS_NM_TO_METRES, range_m, &fraction));
    assert(std::fabs(fraction - 0.96f) < 0.0001f);
    assert(ais_range_project(range_m, range_m, &fraction));
    assert(std::fabs(fraction - 1.0f) < 0.0001f);
    assert(!ais_range_project(0.26f * AIS_NM_TO_METRES, range_m, &fraction));
    assert(ais_range_preset(8) == ais_range_preset(AIS_RANGE_5NM));
    assert(ais_range_preset(255) == ais_range_preset(AIS_RANGE_5NM));
    assert(ais_range_step(255, true) == AIS_RANGE_2NM);
    assert(ais_range_step(255, false) == AIS_RANGE_10NM);

    uint8_t range_id = AIS_RANGE_0_1NM;
    for (size_t i = 1; i < option_count; ++i) {
        range_id = ais_range_step(range_id, false);
        assert(range_id == expected_ids[i]);
    }
    assert(ais_range_step(range_id, false) == range_id);
    for (size_t i = option_count - 1; i > 0; --i) {
        range_id = ais_range_step(range_id, true);
        assert(range_id == expected_ids[i - 1]);
    }
    assert(ais_range_step(range_id, true) == range_id);

    std::puts("AIS range selection, compatibility and projection tests passed");
    return 0;
}

// Host test for the AIS "Show vessel names" setting stored in ScreenConfig, and
// on the NMEA display "Hide stationary vessels" next to it.
// Build against either square display, for example:
//   c++ -std=c++17 -I ESP32-S3_Square_Display-NMEA/include tools/test_ais_names.cpp -o test_ais_names
//   c++ -std=c++17 -I ESP32-S3_Square_Display/include tools/test_ais_names.cpp -o test_ais_names
#include "screen_config_c_api.h"

#include <cassert>
#include <cstdio>
#include <cstring>

ScreenConfig* screen_configs = nullptr;

int main() {
    ScreenConfig cfg;
    std::memset(&cfg, 0, sizeof(cfg));

    // Saved configs from before the setting: names are off, whatever chart
    // type the screen had while it was a graph.
    for (uint8_t chart = GRAPH_CHART_LINE; chart <= GRAPH_CHART_SCATTER; ++chart) {
        cfg.graph_chart_type = chart;
        assert(!ais_show_names_cfg(&cfg));
    }

    cfg.graph_chart_type = GRAPH_CHART_SCATTER;
    ais_set_show_names_cfg(&cfg, 1);
    assert(ais_show_names_cfg(&cfg));
    assert((cfg.graph_chart_type & GRAPH_CHART_TYPE_MASK) == GRAPH_CHART_SCATTER);

    ais_set_show_names_cfg(&cfg, 0);
    assert(!ais_show_names_cfg(&cfg));
    assert(cfg.graph_chart_type == GRAPH_CHART_SCATTER);

#ifdef AIS_HIDE_STATIONARY_BIT
    // NMEA display only: "Hide stationary vessels" in bit 6, off in old configs
    // with or without names, and independent of names and the chart type.
    for (uint8_t chart = GRAPH_CHART_LINE; chart <= GRAPH_CHART_SCATTER; ++chart) {
        cfg.graph_chart_type = chart;
        assert(!ais_hide_stationary_cfg(&cfg));
        ais_set_show_names_cfg(&cfg, 1);
        assert(!ais_hide_stationary_cfg(&cfg));
    }
    cfg.graph_chart_type = GRAPH_CHART_BAR;
    ais_set_hide_stationary_cfg(&cfg, 1);
    ais_set_show_names_cfg(&cfg, 1);
    assert(ais_hide_stationary_cfg(&cfg) && ais_show_names_cfg(&cfg));
    assert((cfg.graph_chart_type & GRAPH_CHART_TYPE_MASK) == GRAPH_CHART_BAR);
    ais_set_show_names_cfg(&cfg, 0);
    assert(ais_hide_stationary_cfg(&cfg));
    ais_set_hide_stationary_cfg(&cfg, 0);
    assert(cfg.graph_chart_type == GRAPH_CHART_BAR);
    std::puts("AIS hide-stationary setting tests passed");
#endif

    std::puts("AIS show-names setting tests passed");
    return 0;
}

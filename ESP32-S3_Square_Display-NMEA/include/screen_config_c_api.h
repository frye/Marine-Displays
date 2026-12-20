// screen_config_c_api.h - C-friendly API for ScreenConfig
#ifndef SCREEN_CONFIG_C_API_H
#define SCREEN_CONFIG_C_API_H

#include "calibration_types.h" // For GaugeCalibrationPoint
#include <stdint.h>

// Avoid including C++-heavy headers here (UI C files include this header).
// If `NUM_SCREENS` is not defined by the build, default to 5.
#ifndef NUM_SCREENS
#define NUM_SCREENS 5
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Display type enumeration
typedef enum {
	DISPLAY_TYPE_GAUGE = 0,       // Traditional gauge with needles
	DISPLAY_TYPE_NUMBER = 1,      // Full screen number display
	DISPLAY_TYPE_DUAL = 2,        // Dual number display (top and bottom)
	DISPLAY_TYPE_QUAD = 3,        // Quad number display (4 quadrants)
	DISPLAY_TYPE_GAUGE_NUMBER = 4,// Gauge (top) + Number (center)
        DISPLAY_TYPE_GRAPH = 5,       // LVGL chart/graph display
        DISPLAY_TYPE_COMPASS = 6,     // Rotating compass display (heading)
        DISPLAY_TYPE_POSITION = 7,    // Lat/Lon + UTC time display
        DISPLAY_TYPE_AIS = 8,         // AIS radar display
        DISPLAY_TYPE_ATTITUDE = 9,    // Attitude (pitch/roll) indicator
        DISPLAY_TYPE_ANCHOR = 10,     // Anchor alarm with map view
        DISPLAY_TYPE_WIND = 11,       // Wind: apparent/true wind and drift
        DISPLAY_TYPE_TANKS = 12       // Tank levels: up to 6 columns
} DisplayType;

// Number display background type (uses bg_image field)
// bg_image = "" or "Default" -> transparent/default background
// bg_image = "/path/to/file.bin" -> bin file background
// bg_image = "Custom Color" -> use number_bg_color field

// Number display font size
typedef enum {
	NUMBER_FONT_SMALL = 0,     // 48pt (1x)
	NUMBER_FONT_MEDIUM = 1,    // 72pt (1.5x scale)
	NUMBER_FONT_LARGE = 2,     // 96pt (2x scale)
	NUMBER_FONT_XLARGE = 3,    // 120pt (2.5x scale)
	NUMBER_FONT_XXLARGE = 4    // 144pt (3x scale)
} NumberFontSize;

// Graph time range options
typedef enum {
	GRAPH_TIME_10S = 0,        // 10 seconds
	GRAPH_TIME_30S = 1,        // 30 seconds
	GRAPH_TIME_1M = 2,         // 1 minute
	GRAPH_TIME_5M = 3,         // 5 minutes
	GRAPH_TIME_10M = 4,        // 10 minutes
	GRAPH_TIME_30M = 5         // 30 minutes
} GraphTimeRange;

// Graph chart type
typedef enum {
	GRAPH_CHART_LINE = 0,      // Line chart
	GRAPH_CHART_BAR = 1,       // Bar/column chart
	GRAPH_CHART_SCATTER = 2    // Scatter plot
} GraphChartType;

typedef struct {
	GaugeCalibrationPoint cal[2][5]; // 2 gauges, 5 points each
	char icon_paths[2][128];         // 2 icons (top/bottom)
	uint8_t show_bottom;             // 1 = show bottom gauge/icon, 0 = hide (single gauge mode)
	char background_path[128];      // optional per-screen background image path
	uint8_t icon_pos[2];            // icon position per icon: 0=top,1=right,2=bottom,3=left
	float min[2][5];                 // min for each zone
	float max[2][5];                 // max for each zone
	char color[2][5][8];             // color hex for each zone
	int transparent[2][5];           // transparency for each zone
	int buzzer[2][5];                // buzzer enabled for each zone
	uint8_t display_type;            // DisplayType: 0=Gauge, 1=Number, 2=Dual
	// Number display settings (background uses background_path: empty/"Default"=default, bin path=file, "Custom Color"=use color)
	char number_bg_color[8];         // Hex color (e.g., "#FF0000") when background_path is "Custom Color"
	uint8_t number_font_size;        // NumberFontSize
	char number_font_color[8];       // Hex color for number text
	char number_path[128];           // Signal K path for number display
	// Dual display settings (top and bottom number displays)
	char dual_top_path[128];         // Signal K path for top display
	uint8_t dual_top_font_size;      // NumberFontSize for top display
	char dual_top_font_color[8];     // Hex color for top text
	char dual_bottom_path[128];      // Signal K path for bottom display
	uint8_t dual_bottom_font_size;   // NumberFontSize for bottom display
	char dual_bottom_font_color[8];  // Hex color for bottom text
	// Quad display settings (4 quadrant number displays)
	char quad_tl_path[128];          // Signal K path for top-left
	uint8_t quad_tl_font_size;       // NumberFontSize for top-left
	char quad_tl_font_color[8];      // Hex color for top-left
	char quad_tr_path[128];          // Signal K path for top-right
	uint8_t quad_tr_font_size;       // NumberFontSize for top-right
	char quad_tr_font_color[8];      // Hex color for top-right
	char quad_bl_path[128];          // Signal K path for bottom-left
	uint8_t quad_bl_font_size;       // NumberFontSize for bottom-left
	char quad_bl_font_color[8];      // Hex color for bottom-left
	char quad_br_path[128];          // Signal K path for bottom-right
	uint8_t quad_br_font_size;       // NumberFontSize for bottom-right
	char quad_br_font_color[8];      // Hex color for bottom-right
	// Gauge+Number display settings (top gauge + center number)
	char gauge_num_center_path[128]; // Signal K path for center number
	uint8_t gauge_num_center_font_size; // NumberFontSize for center number
	char gauge_num_center_font_color[8]; // Hex color for center number
	uint8_t graph_chart_type;         // GraphChartType for graph display (bit 7: AIS show names, bit 6: AIS hide stationary)
	uint8_t graph_time_range;         // GraphTimeRange for graph time window
	char graph_path_2[128];           // Signal K path for second graph series
	char graph_color_2[8];            // Hex color for second graph series
	// Position & Time display colours
	char pos_latlon_color[8];         // #RRGGBB for lat/lon value text
	char pos_time_color[8];           // #RRGGBB for time label text
	char pos_divider_color[8];        // #RRGGBB for divider lines
	// Add more fields as needed
} __attribute__((packed)) ScreenConfig;

// Expose the screen_configs array (NUM_SCREENS entries, in PSRAM) to C files
extern ScreenConfig* screen_configs;

// AIS screens keep "Show vessel names" in bit 7 of graph_chart_type and "Hide
// stationary vessels" in bit 6, like the AIS range in graph_time_range, so
// ScreenConfig keeps its saved size. Graph chart types only use 0-2, so a saved
// config without these settings reads as off.
#define AIS_SHOW_NAMES_BIT       0x80
#define AIS_HIDE_STATIONARY_BIT  0x40
#define GRAPH_CHART_TYPE_MASK    0x3F

static inline int ais_show_names_cfg(const ScreenConfig* cfg) {
	return (cfg->graph_chart_type & AIS_SHOW_NAMES_BIT) != 0;
}

static inline void ais_set_show_names_cfg(ScreenConfig* cfg, int on) {
	if (on) cfg->graph_chart_type |= AIS_SHOW_NAMES_BIT;
	else    cfg->graph_chart_type &= (uint8_t)~AIS_SHOW_NAMES_BIT;
}

static inline int ais_hide_stationary_cfg(const ScreenConfig* cfg) {
	return (cfg->graph_chart_type & AIS_HIDE_STATIONARY_BIT) != 0;
}

static inline void ais_set_hide_stationary_cfg(ScreenConfig* cfg, int on) {
	if (on) cfg->graph_chart_type |= AIS_HIDE_STATIONARY_BIT;
	else    cfg->graph_chart_type &= (uint8_t)~AIS_HIDE_STATIONARY_BIT;
}

// Tanks screens keep up to 6 tanks in fields the screen doesn't otherwise use,
// so ScreenConfig keeps its saved size:
//   source  quad_tl/tr/bl/br_path, dual_top_path, dual_bottom_path ("tank:<type>:<instance>", "" = unused)
//   warning min[] read as 6 floats, in % (outside 1-99 = default for the fluid)
//   manual capacity  max[] read as 6 floats, in litres (0 = only what the tank sends)
//   warning direction  quad_*_font_size, dual_*_font_size (TANK_WARN_*)
// The direction values don't overlap the font sizes (0-4) those fields hold
// on other screens. Names and full / empty levels are kept separately
// (tank_data.h), so they can't change how another display type looks.
#define TANK_SLOTS       6
#define TANK_WARN_AUTO   0x00   // from the fluid type: waste water high, fuel / water low
#define TANK_WARN_HIGH   0x10
#define TANK_WARN_LOW    0x20

static inline char* tank_slot_path(ScreenConfig* c, int i) {
	switch (i) {
		case 0: return c->quad_tl_path;  case 1: return c->quad_tr_path;
		case 2: return c->quad_bl_path;  case 3: return c->quad_br_path;
		case 4: return c->dual_top_path; default: return c->dual_bottom_path;
	}
}

static inline uint8_t* tank_slot_warn_dir(ScreenConfig* c, int i) {
	switch (i) {
		case 0: return &c->quad_tl_font_size;  case 1: return &c->quad_tr_font_size;
		case 2: return &c->quad_bl_font_size;  case 3: return &c->quad_br_font_size;
		case 4: return &c->dual_top_font_size; default: return &c->dual_bottom_font_size;
	}
}

static inline float tank_slot_warn_pct(const ScreenConfig* c, int i) { return c->min[i / 5][i % 5]; }
static inline void  tank_set_warn_pct(ScreenConfig* c, int i, float v) { c->min[i / 5][i % 5] = v; }
static inline float tank_slot_capacity_l(const ScreenConfig* c, int i) { return c->max[i / 5][i % 5]; }
static inline void  tank_set_capacity_l(ScreenConfig* c, int i, float v) { c->max[i / 5][i % 5] = v; }

// Clear the tank settings, for a screen that has just become a Tanks screen
// (the fields still hold the old screen's values).
static inline void tank_cfg_reset(ScreenConfig* c) {
	for (int i = 0; i < TANK_SLOTS; i++) {
		tank_slot_path(c, i)[0] = '\0';
		*tank_slot_warn_dir(c, i) = TANK_WARN_AUTO;
		tank_set_warn_pct(c, i, 0);
		tank_set_capacity_l(c, i, 0);
	}
}

#ifdef __cplusplus
}
#endif

#endif // SCREEN_CONFIG_C_API_H

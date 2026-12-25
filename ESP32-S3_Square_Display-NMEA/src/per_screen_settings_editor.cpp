#include "per_screen_settings_editor.h"

#include <Arduino.h>
#include <Preferences.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <limits>
#include <math.h>
#include <vector>

#include "ais_range_presets.h"
#include "attitude_display.h"
#include "network_setup.h"
#include "nmea2000_config.h"
#include "screen_config_c_api.h"
#include "signalk_config.h"
#include "tank_data.h"
#include "ui.h"
#include "ui_Settings.h"

extern GaugeCalibrationPoint (*gauge_cal)[2][5];
extern volatile bool g_pending_visual_apply;
extern volatile bool g_screens_need_apply[5];
extern bool apply_screen_visuals_for_one(int screen);

namespace {

enum class ValueType : uint8_t {
    String,
    GaugePath,
    CustomLabel,
    BitFlag,
    UInt8,
    Int,
    Float,
    TankAlarm,  // full / empty level, kept outside ScreenConfig (tank_data.h)
    TankColor
};

enum class ActionKind : uint8_t {
    Value,
    Page,
    DeviceAction
};

enum DeviceAction { CALIBRATE_LEVEL, CLEAR_LEVEL, RESET_TANK_READINGS };

enum class PageKind : uint8_t {
    Calibration,
    Zones,
    Zone
};

struct FieldAction;

struct Choice {
    String label;
    String text;
    int32_t number = 0;
    bool is_text = false;
    bool custom = false;
    FieldAction *owner = nullptr;
};

struct FieldAction {
    String label;
    size_t offset = 0;
    ValueType type = ValueType::String;
    ActionKind kind = ActionKind::Value;
    PageKind page = PageKind::Calibration;
    int index = 0;
    bool path_picker = false;
    bool color_picker = false;
    std::vector<Choice> choices;
};

struct ScreenDraft {
    ScreenConfig config;
    String labels[4];
    String gauge_paths[2];
    uint8_t tank_alarms[TANK_SLOTS];
    TankPalette tank_palette;
};

static lv_obj_t *s_editor = nullptr;
static lv_obj_t *s_content = nullptr;
static lv_obj_t *s_modal = nullptr;
static lv_obj_t *s_textarea = nullptr;
static FieldAction *s_keyboard_action = nullptr;
static ScreenDraft s_draft;
static ScreenDraft s_original;
// Tank fields as they were before the draft became a Tanks screen (see apply_choice)
static ScreenConfig s_pre_tanks;
static uint8_t s_pre_tanks_alarms[TANK_SLOTS];
static bool s_tanks_reset = false;
static std::vector<FieldAction> s_actions;
static int s_screen = 0;
static bool s_subpage = false;
static lv_coord_t s_list_scroll = 0;
static PageKind s_page_kind = PageKind::Calibration;
static int s_page_gauge = 0;
static int s_page_zone = 0;

static const char *kDisplayNames[] = {
    "Gauge", "Single Value", "Dual Value", "Quad Value", "Gauge + Value",
    "Graph", "Compass", "Position", "AIS", "Attitude", "Anchor Alarm", "Wind", "Tanks"
};
static const char *kFontNames[] = {
    "Small (48pt)", "Medium (72pt)", "Large (96pt)",
    "X-Large (120pt)", "XX-Large (144pt)"
};
static const char *kColorNames[] = {
    "#FFFFFF", "#000000", "#001020", "#69D7ED", "#00FF00",
    "#FF0000", "#FFAA00", "#64DCB4", "#324678"
};
static const char *kColorHex[] = {
    "#FFFFFF", "#000000", "#001020", "#69D7ED", "#00FF00",
    "#FF0000", "#FFAA00", "#64DCB4", "#324678"
};

static constexpr lv_coord_t kKeepScroll = -1;
static void render(lv_coord_t scroll_y = kKeepScroll);
static void open_picker(FieldAction *action);
static void open_keyboard(FieldAction *action);
static size_t string_capacity(const FieldAction &action);
static void show_device_action_confirmation(int action);

static lv_color_t color(uint32_t hex) { return lv_color_hex(hex); }

static lv_color_t swatch_text_color(uint32_t hex) {
    auto linear = [](uint32_t channel) {
        const float s = (channel & 0xFF) / 255.0f;
        return s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f);
    };
    const float luminance = 0.2126f * linear(hex >> 16) +
                            0.7152f * linear(hex >> 8) + 0.0722f * linear(hex);
    return luminance > 0.179f ? color(0x000000) : color(0xFFFFFF);
}

static void close_modal() {
    if (s_modal) lv_obj_del(s_modal);
    s_modal = nullptr;
    s_textarea = nullptr;
    s_keyboard_action = nullptr;
}

static void create_modal() {
    s_modal = lv_obj_create(s_editor);
    lv_obj_set_size(s_modal, 480, 480);
    lv_obj_set_pos(s_modal, 0, 0);
    lv_obj_set_style_bg_color(s_modal, color(0x171D24), 0);
    lv_obj_set_style_bg_opa(s_modal, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_modal, 0, 0);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_SCROLLABLE);
    night_mode_raise_editor_overlay();
}

static void style_button(lv_obj_t *button, bool primary = false) {
    lv_obj_set_style_bg_color(button, color(primary ? 0x174554 : 0x262D36), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(button, color(primary ? 0x69D7ED : 0x3A424C), 0);
    lv_obj_set_style_border_width(button, 2, 0);
    lv_obj_set_style_radius(button, 8, 0);
    lv_obj_set_style_text_color(button, color(0xF2F5F7), 0);
    lv_obj_set_style_text_font(button, &inter_24, 0);
    lv_obj_set_style_pad_all(button, 8, 0);
}

static lv_obj_t *make_button(lv_obj_t *parent, const char *text, int height,
                             bool primary = false) {
    lv_obj_t *button = lv_btn_create(parent);
    lv_obj_set_width(button, LV_PCT(100));
    lv_obj_set_height(button, height);
    style_button(button, primary);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(label, LV_PCT(100));
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(label, &inter_24, 0);
    lv_obj_center(label);
    return button;
}

static void set_string(size_t offset, const String &value, size_t capacity) {
    char *destination = reinterpret_cast<char *>(&s_draft.config) + offset;
    memset(destination, 0, capacity);
    strncpy(destination, value.c_str(), capacity - 1);
}

static String read_string(const FieldAction &action) {
    if (action.type == ValueType::GaugePath)
        return s_draft.gauge_paths[action.index];
    if (action.type == ValueType::CustomLabel)
        return s_draft.labels[action.index];
    if (action.type == ValueType::TankColor) {
        char hex[8];
        tank_format_color(s_draft.tank_palette.rgb[action.index], hex);
        return String(hex);
    }
    const char *source = reinterpret_cast<const char *>(&s_draft.config) + action.offset;
    return String(source);
}

static int32_t read_integer(const FieldAction &action) {
    if (action.type == ValueType::TankAlarm) return s_draft.tank_alarms[action.index];
    const uint8_t *base = reinterpret_cast<const uint8_t *>(&s_draft.config) + action.offset;
    if (action.type == ValueType::BitFlag) {
        uint8_t value;
        memcpy(&value, base, sizeof(value));
        return (value & (1u << action.index)) != 0;
    }
    if (action.type == ValueType::UInt8) {
        uint8_t value;
        memcpy(&value, base, sizeof(value));
        return value;
    }
    int value;
    memcpy(&value, base, sizeof(value));
    return value;
}

static float read_float(const FieldAction &action) {
    float value;
    memcpy(&value, reinterpret_cast<const uint8_t *>(&s_draft.config) + action.offset,
           sizeof(value));
    return value;
}

static void write_integer(const FieldAction &action, int32_t value) {
    if (action.type == ValueType::TankAlarm) {
        s_draft.tank_alarms[action.index] = (value >= 1 && value <= 99) ? static_cast<uint8_t>(value) : 0;
        return;
    }
    uint8_t *destination = reinterpret_cast<uint8_t *>(&s_draft.config) + action.offset;
    if (action.type == ValueType::BitFlag) {
        uint8_t current;
        memcpy(&current, destination, sizeof(current));
        uint8_t mask = static_cast<uint8_t>(1u << action.index);
        current = value ? static_cast<uint8_t>(current | mask)
                        : static_cast<uint8_t>(current & ~mask);
        memcpy(destination, &current, sizeof(current));
        return;
    }
    if (action.type == ValueType::UInt8) {
        uint8_t narrowed = static_cast<uint8_t>(value);
        memcpy(destination, &narrowed, sizeof(narrowed));
    } else {
        int narrowed = static_cast<int>(value);
        memcpy(destination, &narrowed, sizeof(narrowed));
    }
}

static void write_float(const FieldAction &action, float value) {
    memcpy(reinterpret_cast<uint8_t *>(&s_draft.config) + action.offset, &value,
           sizeof(value));
}

static void apply_text(FieldAction &action, const String &value) {
    if (action.type == ValueType::GaugePath) {
        s_draft.gauge_paths[action.index] = value;
    } else if (action.type == ValueType::CustomLabel) {
        s_draft.labels[action.index] = value;
    } else if (action.type == ValueType::TankColor) {
        if (!tank_parse_color(value.c_str(), s_draft.tank_palette.rgb[action.index]))
            Serial.println("[SCREEN EDITOR] Invalid tank color");
    } else {
        set_string(action.offset, value, string_capacity(action));
    }
}

static String field_value(const FieldAction &action, int precision = 3) {
    if (action.type == ValueType::String || action.color_picker || action.type == ValueType::GaugePath ||
        action.type == ValueType::CustomLabel)
        return read_string(action);
    if (action.type == ValueType::Float) {
        char buffer[24];
        snprintf(buffer, sizeof(buffer), "%.*g", precision, read_float(action));
        return String(buffer);
    }
    return String(read_integer(action));
}

static void add_action(const char *label, size_t offset, ValueType type,
                       std::vector<FieldAction> &fields, bool path = false,
                       bool is_color = false, int index = 0) {
    FieldAction action;
    action.label = label;
    action.offset = offset;
    action.type = type;
    action.path_picker = path;
    action.color_picker = is_color;
    action.index = index;
    fields.push_back(action);
}

static void add_device_action(const char *label, int action_id,
                              std::vector<FieldAction> &fields) {
    FieldAction action;
    action.label = label;
    action.kind = ActionKind::DeviceAction;
    action.index = action_id;
    fields.push_back(action);
}

static void add_page(const char *label, PageKind page, int gauge,
                     std::vector<FieldAction> &fields) {
    FieldAction action;
    action.label = label;
    action.kind = ActionKind::Page;
    action.page = page;
    action.index = gauge;
    fields.push_back(action);
}

static FieldAction &add_choice(const char *label, size_t offset, ValueType type,
                               std::vector<FieldAction> &fields) {
    add_action(label, offset, type, fields);
    return fields.back();
}

static void add_number_choice(FieldAction &action, const char *label, int32_t value) {
    Choice choice;
    choice.label = label;
    choice.number = value;
    action.choices.push_back(choice);
}

static void add_text_choice(FieldAction &action, const String &label, const String &value) {
    Choice choice;
    choice.label = label;
    choice.text = value;
    choice.is_text = true;
    action.choices.push_back(choice);
}

static void add_custom_choice(FieldAction &action, const char *label = "Enter custom value") {
    Choice choice;
    choice.label = label;
    choice.custom = true;
    action.choices.push_back(choice);
}

static void add_toggle(const char *label, size_t offset, std::vector<FieldAction> &fields) {
    FieldAction &action = add_choice(label, offset,
        offset == offsetof(ScreenConfig, show_bottom) ? ValueType::UInt8 : ValueType::Int, fields);
    add_number_choice(action, "Off", 0);
    add_number_choice(action, "On", 1);
}

static void add_bit_toggle(const char *label, size_t offset, int bit,
                           std::vector<FieldAction> &fields) {
    FieldAction &action = add_choice(label, offset, ValueType::BitFlag, fields);
    action.index = bit;
    add_number_choice(action, "Off", 0);
    add_number_choice(action, "On", 1);
}

static void add_font(const char *label, size_t offset, std::vector<FieldAction> &fields,
                     int max_font = 4) {
    FieldAction &action = add_choice(label, offset, ValueType::UInt8, fields);
    for (int i = 0; i <= max_font; ++i) add_number_choice(action, kFontNames[i], i);
}

static void add_color(const char *label, size_t offset, std::vector<FieldAction> &fields) {
    add_action(label, offset, ValueType::String, fields, false, true);
    FieldAction &stored = fields.back();
    for (size_t i = 0; i < sizeof(kColorNames) / sizeof(kColorNames[0]); ++i)
        add_text_choice(stored, kColorNames[i], kColorHex[i]);
    add_custom_choice(stored, "Enter hex color");
}

static void add_path(const char *label, size_t offset, std::vector<FieldAction> &fields) {
    add_action(label, offset, ValueType::String, fields, true);
}

static void add_screen_path(const char *label, int slot, std::vector<FieldAction> &fields) {
    add_action(label, static_cast<size_t>(slot), ValueType::GaugePath, fields, true, false, slot);
}

static void add_label(const char *label, int slot, std::vector<FieldAction> &fields) {
    add_action(label, static_cast<size_t>(slot), ValueType::CustomLabel, fields, false, false, slot);
}

static void add_numeric_alarm(const char *name, int gauge, int low_zone,
                              std::vector<FieldAction> &fields) {
    const int high_zone = low_zone + 1;
    const size_t min_offset = offsetof(ScreenConfig, min) + (gauge * 5 + low_zone) * sizeof(float);
    const size_t max_offset = offsetof(ScreenConfig, max) + (gauge * 5 + high_zone) * sizeof(float);
    const size_t low_enabled = offsetof(ScreenConfig, buzzer) + (gauge * 5 + low_zone) * sizeof(int);
    const size_t high_enabled = offsetof(ScreenConfig, buzzer) + (gauge * 5 + high_zone) * sizeof(int);
    char title[40];
    snprintf(title, sizeof(title), "%s low threshold", name);
    add_action(title, min_offset, ValueType::Float, fields);
    snprintf(title, sizeof(title), "%s low alarm", name);
    add_toggle(title, low_enabled, fields);
    snprintf(title, sizeof(title), "%s high threshold", name);
    add_action(title, max_offset, ValueType::Float, fields);
    snprintf(title, sizeof(title), "%s high alarm", name);
    add_toggle(title, high_enabled, fields);
}

static void add_data_field(const char *name, size_t path_offset, size_t size_offset,
                           size_t color_offset, int label_slot,
                           std::vector<FieldAction> &fields, int max_font = 4,
                           int alarm_gauge = -1, int alarm_low_zone = 1) {
    char label[48];
    snprintf(label, sizeof(label), "%s data field", name);
    add_path(label, path_offset, fields);
    if (size_offset != SIZE_MAX) {
        snprintf(label, sizeof(label), "%s font size", name);
        add_font(label, size_offset, fields, max_font);
    }
    if (color_offset != SIZE_MAX) {
        snprintf(label, sizeof(label), "%s font color", name);
        add_color(label, color_offset, fields);
    }
    if (label_slot >= 0) {
        snprintf(label, sizeof(label), "%s custom label", name);
        add_label(label, label_slot, fields);
    }
    if (alarm_gauge >= 0) add_numeric_alarm(name, alarm_gauge, alarm_low_zone, fields);
}

static std::vector<FieldAction> build_data_fields() {
    std::vector<FieldAction> fields;
    const ScreenConfig &cfg = s_draft.config;
    switch (cfg.display_type) {
        case DISPLAY_TYPE_GAUGE:
        case DISPLAY_TYPE_GAUGE_NUMBER:
            add_toggle("Show bottom gauge", offsetof(ScreenConfig, show_bottom), fields);
            add_screen_path("Top gauge data field", 0, fields);
            if (cfg.show_bottom) add_screen_path("Bottom gauge data field", 1, fields);
            if (cfg.display_type == DISPLAY_TYPE_GAUGE_NUMBER) {
                add_data_field("Center value", offsetof(ScreenConfig, gauge_num_center_path),
                    offsetof(ScreenConfig, gauge_num_center_font_size),
                    offsetof(ScreenConfig, gauge_num_center_font_color), 0, fields, 4, 1);
            }
            break;
        case DISPLAY_TYPE_NUMBER:
            add_data_field("Value", offsetof(ScreenConfig, number_path),
                offsetof(ScreenConfig, number_font_size), offsetof(ScreenConfig, number_font_color),
                0, fields, 4, 0);
            break;
        case DISPLAY_TYPE_DUAL:
            add_data_field("Top value", offsetof(ScreenConfig, dual_top_path),
                offsetof(ScreenConfig, dual_top_font_size), offsetof(ScreenConfig, dual_top_font_color),
                0, fields, 4, 0);
            add_data_field("Bottom value", offsetof(ScreenConfig, dual_bottom_path),
                offsetof(ScreenConfig, dual_bottom_font_size), offsetof(ScreenConfig, dual_bottom_font_color),
                1, fields, 4, 1);
            break;
        case DISPLAY_TYPE_QUAD: {
            const size_t paths[] = {offsetof(ScreenConfig, quad_tl_path), offsetof(ScreenConfig, quad_tr_path),
                offsetof(ScreenConfig, quad_bl_path), offsetof(ScreenConfig, quad_br_path)};
            const size_t sizes[] = {offsetof(ScreenConfig, quad_tl_font_size), offsetof(ScreenConfig, quad_tr_font_size),
                offsetof(ScreenConfig, quad_bl_font_size), offsetof(ScreenConfig, quad_br_font_size)};
            const size_t colors[] = {offsetof(ScreenConfig, quad_tl_font_color), offsetof(ScreenConfig, quad_tr_font_color),
                offsetof(ScreenConfig, quad_bl_font_color), offsetof(ScreenConfig, quad_br_font_color)};
            const char *names[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
            const int alarm_gauges[] = {0, 0, 1, 1};
            const int alarm_zones[] = {1, 3, 1, 3};
            for (int i = 0; i < 4; ++i)
                add_data_field(names[i], paths[i], sizes[i], colors[i], i, fields, 2,
                               alarm_gauges[i], alarm_zones[i]);
            break;
        }
        case DISPLAY_TYPE_GRAPH:
            add_path("Series 1 data field", offsetof(ScreenConfig, number_path), fields);
            add_label("Series 1 custom label", 0, fields);
            add_path("Series 2 data field", offsetof(ScreenConfig, graph_path_2), fields);
            add_label("Series 2 custom label", 1, fields);
            break;
        case DISPLAY_TYPE_COMPASS:
            add_path("Heading data field", offsetof(ScreenConfig, number_path), fields);
            add_data_field("Bottom left", offsetof(ScreenConfig, quad_bl_path),
                offsetof(ScreenConfig, quad_bl_font_size), offsetof(ScreenConfig, quad_bl_font_color),
                2, fields, 2);
            add_data_field("Bottom right", offsetof(ScreenConfig, quad_br_path),
                offsetof(ScreenConfig, quad_br_font_size), offsetof(ScreenConfig, quad_br_font_color),
                3, fields, 2);
            break;
        case DISPLAY_TYPE_POSITION:
        {
            FieldAction &format = add_choice("Coordinate format",
                offsetof(ScreenConfig, number_font_size), ValueType::UInt8, fields);
            add_number_choice(format, "Decimal degrees", 0);
            add_number_choice(format, "Degrees minutes seconds", 1);
            add_number_choice(format, "Degrees decimal minutes", 2);
            break;
        }
        case DISPLAY_TYPE_AIS: {
            FieldAction &range = add_choice("Radar range", offsetof(ScreenConfig, graph_time_range),
                                             ValueType::UInt8, fields);
            for (AisRange option : ais_range_options)
                add_number_choice(range, ais_range_preset(option)->label, option);
            break;
        }
        case DISPLAY_TYPE_ATTITUDE:
            break;
        case DISPLAY_TYPE_ANCHOR:
            add_path("Depth display", offsetof(ScreenConfig, number_path), fields);
            break;
        case DISPLAY_TYPE_TANKS:
            for (int i = 0; i < TANK_SLOTS; ++i) {
                static const char *names[TANK_SLOTS] = {"Tank 1", "Tank 2", "Tank 3", "Tank 4", "Tank 5", "Tank 6"};
                add_path(names[i], tank_slot_path(&s_draft.config, i) - (char *)&s_draft.config, fields);
            }
            break;
        case DISPLAY_TYPE_WIND:
            add_data_field("Bottom left", offsetof(ScreenConfig, quad_bl_path), SIZE_MAX,
                offsetof(ScreenConfig, quad_bl_font_color), 2, fields, 2);
            add_data_field("Bottom right", offsetof(ScreenConfig, quad_br_path), SIZE_MAX,
                offsetof(ScreenConfig, quad_br_font_color), 3, fields, 2);
            break;
    }
    return fields;
}

static std::vector<FieldAction> build_style_fields() {
    std::vector<FieldAction> fields;
    if (s_draft.config.display_type < DISPLAY_TYPE_AIS)
        add_path("Background image", offsetof(ScreenConfig, background_path), fields);
    switch (s_draft.config.display_type) {
        case DISPLAY_TYPE_NUMBER:
        case DISPLAY_TYPE_DUAL:
        case DISPLAY_TYPE_QUAD:
        case DISPLAY_TYPE_COMPASS:
        case DISPLAY_TYPE_GRAPH:
        case DISPLAY_TYPE_POSITION:
        case DISPLAY_TYPE_AIS:
        case DISPLAY_TYPE_WIND:
        case DISPLAY_TYPE_TANKS:
            add_color("Background color", offsetof(ScreenConfig, number_bg_color), fields);
            break;
        default:
            break;
    }
    if (s_draft.config.display_type == DISPLAY_TYPE_POSITION) {
        add_color("Latitude / longitude color", offsetof(ScreenConfig, pos_latlon_color), fields);
        add_color("Time color", offsetof(ScreenConfig, pos_time_color), fields);
        add_color("Divider color", offsetof(ScreenConfig, pos_divider_color), fields);
    } else if (s_draft.config.display_type == DISPLAY_TYPE_GRAPH) {
        add_color("Series 1 color", offsetof(ScreenConfig, number_font_color), fields);
        FieldAction &chart = add_choice("Chart type", offsetof(ScreenConfig, graph_chart_type),
                                       ValueType::UInt8, fields);
        add_number_choice(chart, "Line chart", GRAPH_CHART_LINE);
        add_number_choice(chart, "Bar chart", GRAPH_CHART_BAR);
        add_number_choice(chart, "Scatter plot", GRAPH_CHART_SCATTER);
        add_color("Series 2 color", offsetof(ScreenConfig, graph_color_2), fields);
    } else if (s_draft.config.display_type == DISPLAY_TYPE_TANKS) {
        for (int i = 0; i < TANK_COLOR_COUNT; ++i) {
            add_color(tank_color_labels[i], 0, fields);
            FieldAction &action = fields.back();
            action.type = ValueType::TankColor;
            action.index = i;
            char hex[8];
            tank_format_color(tank_default_palette.rgb[i], hex);
            add_text_choice(action, "Default", hex);
        }
    }
    return fields;
}

static std::vector<FieldAction> build_setup_fields() {
    std::vector<FieldAction> fields;
    const ScreenConfig &cfg = s_draft.config;
    switch (cfg.display_type) {
        case DISPLAY_TYPE_GAUGE:
        case DISPLAY_TYPE_GAUGE_NUMBER:
            add_page("Top gauge - 5-point calibration", PageKind::Calibration, 0, fields);
            add_page("Top gauge - alarm zones", PageKind::Zones, 0, fields);
            if (cfg.show_bottom) {
                add_page("Bottom gauge - 5-point calibration", PageKind::Calibration, 1, fields);
                add_page("Bottom gauge - alarm zones", PageKind::Zones, 1, fields);
            }
            for (int gauge = 0; gauge < 2; ++gauge) {
                char label[40];
                snprintf(label, sizeof(label), "%s gauge icon", gauge == 0 ? "Top" : "Bottom");
                add_action(label, offsetof(ScreenConfig, icon_paths) + gauge * 128,
                           ValueType::String, fields, true);
                snprintf(label, sizeof(label), "%s icon position", gauge == 0 ? "Top" : "Bottom");
                FieldAction &position = add_choice(label,
                    offsetof(ScreenConfig, icon_pos) + gauge, ValueType::UInt8, fields);
                add_number_choice(position, "Top", 0);
                add_number_choice(position, "Right", 1);
                add_number_choice(position, "Bottom", 2);
                add_number_choice(position, "Left", 3);
            }
            break;
        case DISPLAY_TYPE_GRAPH: {
            FieldAction &range = add_choice("Time range", offsetof(ScreenConfig, graph_time_range),
                                             ValueType::UInt8, fields);
            static const char *labels[] = {"10 seconds", "30 seconds", "1 minute",
                "5 minutes", "10 minutes", "30 minutes"};
            for (int i = 0; i < 6; ++i) add_number_choice(range, labels[i], i);
            break;
        }
        case DISPLAY_TYPE_AIS:
            add_bit_toggle("Show vessel names", offsetof(ScreenConfig, graph_chart_type), 7, fields);
            add_bit_toggle("Hide stationary vessels", offsetof(ScreenConfig, graph_chart_type), 6, fields);
            break;
        case DISPLAY_TYPE_ATTITUDE:
            add_device_action("Set current level reference", CALIBRATE_LEVEL, fields);
            add_device_action("Clear level reference", CLEAR_LEVEL, fields);
            break;
        case DISPLAY_TYPE_ANCHOR:
            break;
        case DISPLAY_TYPE_TANKS:
            add_device_action("Reset tank readings", RESET_TANK_READINGS, fields);
            for (int i = 0; i < TANK_SLOTS; ++i) {
                ScreenConfig *c = &s_draft.config;
                if (!tank_parse_path(tank_slot_path(c, i), NULL, NULL)) continue;
                char label[40];
                snprintf(label, sizeof(label), "Tank %d warns when", i + 1);
                FieldAction &dir = add_choice(label,
                    (size_t)((char *)tank_slot_warn_dir(c, i) - (char *)c), ValueType::UInt8, fields);
                add_number_choice(dir, "Auto (by fluid type)", TANK_WARN_AUTO);
                add_number_choice(dir, "Full", TANK_WARN_HIGH);
                add_number_choice(dir, "Low", TANK_WARN_LOW);
                snprintf(label, sizeof(label), "Tank %d warning %% (0 = auto)", i + 1);
                add_action(label, offsetof(ScreenConfig, min) + i * sizeof(float), ValueType::Float, fields);
                snprintf(label, sizeof(label), "Tank %d full/empty %% (0 = auto)", i + 1);
                add_action(label, 0, ValueType::TankAlarm, fields, false, false, i);
                snprintf(label, sizeof(label), "Tank %d capacity L (0 = from tank)", i + 1);
                add_action(label, offsetof(ScreenConfig, max) + i * sizeof(float), ValueType::Float, fields);
            }
            break;
        default:
            break;
    }
    return fields;
}

static bool is_tank_slot_offset(size_t offset) {
    for (int i = 0; i < TANK_SLOTS; ++i)
        if (offset == (size_t)(tank_slot_path(&s_draft.config, i) - (char *)&s_draft.config)) return true;
    return false;
}

static void add_shared_data_options(FieldAction &action) {
    add_text_choice(action, "None", "");
    if (s_draft.config.display_type == DISPLAY_TYPE_ANCHOR) {
        add_text_choice(action, "Water Depth", String(N2K_WATER_DEPTH));
        add_text_choice(action, "Depth Below Keel", String(N2K_DEPTH_BELOW_KEEL));
        add_text_choice(action, "Depth Offset", String(N2K_DEPTH_OFFSET));
        return;
    }
    for (const auto &option : get_screen_data_sources())
        add_text_choice(action, option.second, String(option.first));
}

static void configure_picker_options(FieldAction &action) {
    if (!action.choices.empty()) return;
    if (action.color_picker) {
        for (size_t i = 0; i < sizeof(kColorNames) / sizeof(kColorNames[0]); ++i)
            add_text_choice(action, kColorNames[i], kColorHex[i]);
        add_custom_choice(action, "Enter hex color");
        return;
    }
    if (action.path_picker) {
        if (action.offset == offsetof(ScreenConfig, background_path)) {
            add_text_choice(action, "Default", "");
            if (s_draft.config.display_type != DISPLAY_TYPE_GAUGE &&
                s_draft.config.display_type != DISPLAY_TYPE_GAUGE_NUMBER)
                add_text_choice(action, "Custom Color", "Custom Color");
            for (const String &asset : get_screen_background_assets())
                add_text_choice(action, asset, asset);
            String current = field_value(action);
            if (current.length() && current != "Custom Color")
                add_text_choice(action, current, current);
        } else if (s_draft.config.display_type == DISPLAY_TYPE_TANKS && is_tank_slot_offset(action.offset)) {
            add_text_choice(action, "None", "");
            uint8_t types[TANK_MAX_SEEN], insts[TANK_MAX_SEEN];
            const int seen = tank_data_seen(types, insts, TANK_MAX_SEEN);
            for (int k = 0; k < seen; ++k)
                add_text_choice(action, String(tank_type_name(types[k])) + " " + String(insts[k] + 1) + " (known)",
                                tank_make_path(types[k], insts[k]));
            static const uint8_t kTypes[] = {TANK_BLACK, TANK_GRAY, TANK_WATER, TANK_FUEL,
                                             TANK_GASOLINE, TANK_OIL, TANK_LIVEWELL};
            for (uint8_t ty : kTypes)
                for (uint8_t in = 0; in < 4; ++in)
                    add_text_choice(action, String(tank_type_name(ty)) + " " + String(in + 1),
                                    tank_make_path(ty, in));
            String current = field_value(action);
            if (current.length()) {
                bool listed = false;
                for (const Choice &choice : action.choices) listed |= choice.text == current;
                if (!listed) add_text_choice(action, current, current);
            }
            return;
        } else if (action.type == ValueType::GaugePath ||
                   action.offset == offsetof(ScreenConfig, number_path) ||
                   action.offset == offsetof(ScreenConfig, dual_top_path) ||
                   action.offset == offsetof(ScreenConfig, dual_bottom_path) ||
                   action.offset == offsetof(ScreenConfig, quad_tl_path) ||
                   action.offset == offsetof(ScreenConfig, quad_tr_path) ||
                   action.offset == offsetof(ScreenConfig, quad_bl_path) ||
                   action.offset == offsetof(ScreenConfig, quad_br_path) ||
                   action.offset == offsetof(ScreenConfig, gauge_num_center_path) ||
                   action.offset == offsetof(ScreenConfig, graph_path_2)) {
            add_shared_data_options(action);
            String current = field_value(action);
            if (current.length() && current != "0") {
                bool listed = false;
                for (const Choice &choice : action.choices) listed |= choice.text == current;
                if (!listed) add_text_choice(action, current, current);
            }
            if (s_draft.config.display_type == DISPLAY_TYPE_ANCHOR) return;
        } else {
            const size_t icon_start = offsetof(ScreenConfig, icon_paths);
            if (action.offset >= icon_start &&
                action.offset < icon_start + sizeof(s_draft.config.icon_paths)) {
                add_text_choice(action, "None", "");
                for (const String &asset : get_screen_icon_assets())
                    add_text_choice(action, asset, asset);
            } else {
                add_text_choice(action, "None", "");
            }
            String current = field_value(action);
            if (current.length()) add_text_choice(action, current, current);
        }
        add_custom_choice(action, "Enter custom path");
    }
}

static bool is_path_config_offset(size_t offset) {
    return offset == offsetof(ScreenConfig, background_path) ||
           offset == offsetof(ScreenConfig, number_path) ||
           offset == offsetof(ScreenConfig, dual_top_path) ||
           offset == offsetof(ScreenConfig, dual_bottom_path) ||
           offset == offsetof(ScreenConfig, quad_tl_path) ||
           offset == offsetof(ScreenConfig, quad_tr_path) ||
           offset == offsetof(ScreenConfig, quad_bl_path) ||
           offset == offsetof(ScreenConfig, quad_br_path) ||
           offset == offsetof(ScreenConfig, gauge_num_center_path) ||
           offset == offsetof(ScreenConfig, graph_path_2);
}

static size_t string_capacity(const FieldAction &action) {
    if (action.type == ValueType::GaugePath || action.type == ValueType::CustomLabel) return 128;
    if (action.offset == offsetof(ScreenConfig, number_bg_color) ||
        action.offset == offsetof(ScreenConfig, number_font_color) ||
        action.offset == offsetof(ScreenConfig, dual_top_font_color) ||
        action.offset == offsetof(ScreenConfig, dual_bottom_font_color) ||
        action.offset == offsetof(ScreenConfig, quad_tl_font_color) ||
        action.offset == offsetof(ScreenConfig, quad_tr_font_color) ||
        action.offset == offsetof(ScreenConfig, quad_bl_font_color) ||
        action.offset == offsetof(ScreenConfig, quad_br_font_color) ||
        action.offset == offsetof(ScreenConfig, gauge_num_center_font_color) ||
        action.offset == offsetof(ScreenConfig, graph_color_2) ||
        action.offset == offsetof(ScreenConfig, pos_latlon_color) ||
        action.offset == offsetof(ScreenConfig, pos_time_color) ||
        action.offset == offsetof(ScreenConfig, pos_divider_color) ||
        (action.offset >= offsetof(ScreenConfig, color) &&
         action.offset < offsetof(ScreenConfig, color) + sizeof(s_draft.config.color)))
        return 8;
    if (action.offset >= offsetof(ScreenConfig, icon_paths) &&
        action.offset < offsetof(ScreenConfig, icon_paths) + sizeof(s_draft.config.icon_paths))
        return 128;
    if (is_path_config_offset(action.offset)) return 128;
    return 8;
}

static void apply_choice(FieldAction &action, const Choice &choice) {
    if (choice.is_text) {
        apply_text(action, choice.text);
    } else {
        const bool type_change = action.offset == offsetof(ScreenConfig, display_type);
        const int32_t old_type = type_change ? read_integer(action) : 0;
        write_integer(action, choice.number);
        // The Tanks screen shares fields with other screens: clear them for a screen
        // becoming a Tanks screen, and put them back if it changes away again.
        if (type_change && choice.number != old_type) {
            if (choice.number == DISPLAY_TYPE_TANKS) {
                memcpy(&s_pre_tanks, &s_draft.config, sizeof(ScreenConfig));
                memcpy(s_pre_tanks_alarms, s_draft.tank_alarms, sizeof(s_pre_tanks_alarms));
                s_tanks_reset = true;
                tank_cfg_reset(&s_draft.config);
                memset(s_draft.tank_alarms, 0, sizeof(s_draft.tank_alarms));
            } else if (old_type == DISPLAY_TYPE_TANKS && s_tanks_reset) {
                for (int i = 0; i < TANK_SLOTS; ++i) {
                    memcpy(tank_slot_path(&s_draft.config, i), tank_slot_path(&s_pre_tanks, i), 128);
                    *tank_slot_warn_dir(&s_draft.config, i) = *tank_slot_warn_dir(&s_pre_tanks, i);
                    tank_set_warn_pct(&s_draft.config, i, tank_slot_warn_pct(&s_pre_tanks, i));
                    tank_set_capacity_l(&s_draft.config, i, tank_slot_capacity_l(&s_pre_tanks, i));
                }
                memcpy(s_draft.tank_alarms, s_pre_tanks_alarms, sizeof(s_pre_tanks_alarms));
                s_tanks_reset = false;
            }
        }
    }
}

static void open_subpage(PageKind page, int gauge, int zone = 0) {
    if (!s_subpage) s_list_scroll = lv_obj_get_scroll_y(s_content);
    s_subpage = true;
    s_page_kind = page;
    s_page_gauge = gauge;
    s_page_zone = zone;
    render(0);
}

static void on_value_row(lv_event_t *event) {
    FieldAction *action = static_cast<FieldAction *>(lv_event_get_user_data(event));
    if (!action) return;
    if (action->kind == ActionKind::Page) {
        open_subpage(action->page, action->index);
        return;
    }
    if (action->kind == ActionKind::DeviceAction) {
        show_device_action_confirmation(action->index);
        return;
    }
    configure_picker_options(*action);
    if (!action->choices.empty()) open_picker(action);
    else open_keyboard(action);
}

static void on_picker_choice(lv_event_t *event) {
    Choice *choice = static_cast<Choice *>(lv_event_get_user_data(event));
    if (!choice || !choice->label.length()) return;
    FieldAction *action = choice->owner;
    if (!action) return;
    if (choice->custom) {
        close_modal();
        open_keyboard(action);
        return;
    }
    apply_choice(*action, *choice);
    close_modal();
    render();
}

static void open_picker(FieldAction *action) {
    for (Choice &choice : action->choices) choice.owner = action;
    create_modal();

    lv_obj_t *title = lv_label_create(s_modal);
    lv_label_set_text_fmt(title, "%s", action->label.c_str());
    lv_obj_set_width(title, 400);
    lv_obj_set_pos(title, 16, 16);
    lv_obj_set_style_text_color(title, color(0xFFFFFF), 0);
    lv_obj_set_style_text_font(title, &inter_24, 0);

    lv_obj_t *list = lv_obj_create(s_modal);
    lv_obj_set_size(list, 448, 365);
    lv_obj_set_pos(list, 16, 58);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 7, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);

    for (Choice &choice : action->choices) {
        lv_obj_t *button = make_button(list, choice.label.c_str(), 72);
        lv_obj_add_event_cb(button, on_picker_choice, LV_EVENT_CLICKED, &choice);
        if (choice.is_text && action->color_picker && choice.text.length() == 7) {
            uint32_t hex = strtoul(choice.text.c_str() + 1, nullptr, 16);
            lv_obj_set_style_bg_color(button, color(hex), 0);
            lv_obj_set_style_text_color(lv_obj_get_child(button, 0), swatch_text_color(hex), 0);
        }
    }
    lv_obj_t *back = lv_btn_create(s_modal);
    lv_obj_set_size(back, 200, 56);
    lv_obj_align(back, LV_ALIGN_BOTTOM_MID, 0, -8);
    style_button(back);
    lv_obj_t *back_label = lv_label_create(back);
    lv_label_set_text(back_label, "Back");
    lv_obj_center(back_label);
    lv_obj_add_event_cb(back, [](lv_event_t *) {
        close_modal();
    }, LV_EVENT_CLICKED, nullptr);
}

static void finish_keyboard(bool save) {
    if (save && s_keyboard_action && s_textarea) {
        const String input = lv_textarea_get_text(s_textarea);
        FieldAction &action = *s_keyboard_action;
        if (action.type == ValueType::Float) {
            char *end = nullptr;
            const float value = strtof(input.c_str(), &end);
            if (end == input.c_str() || *end != '\0' || !isfinite(value)) {
                lv_textarea_set_placeholder_text(s_textarea, "Enter a valid finite number");
                return;
            }
            write_float(action, value);
        } else if (action.type == ValueType::UInt8 || action.type == ValueType::Int ||
                   action.type == ValueType::TankAlarm) {
            char *end = nullptr;
            const long value = strtol(input.c_str(), &end, 10);
            if (end == input.c_str() || *end != '\0' ||
                (action.type == ValueType::Int && action.label.indexOf("angle") >= 0 &&
                 (value < -360 || value > 360)) ||
                (action.type == ValueType::TankAlarm && (value < 0 || value > 99))) {
                lv_textarea_set_placeholder_text(s_textarea, "Enter a valid value");
                return;
            }
            write_integer(action, static_cast<int32_t>(value));
        } else if (action.color_picker) {
            String hex = input;
            if (hex.length() == 6 && hex[0] != '#') hex = "#" + hex;
            bool valid = hex.length() == 7 && hex[0] == '#';
            for (size_t i = 1; valid && i < 7; ++i)
                valid = isxdigit(static_cast<unsigned char>(hex[i]));
            if (!valid) {
                lv_textarea_set_placeholder_text(s_textarea, "Use #RRGGBB");
                return;
            }
            apply_text(action, hex);
        } else {
            apply_text(action, input);
        }
    }
    close_modal();
    render();
}

static void open_keyboard(FieldAction *action) {
    s_keyboard_action = action;
    create_modal();

    lv_obj_t *title = lv_label_create(s_modal);
    lv_label_set_text_fmt(title, "%s", action->label.c_str());
    lv_obj_set_width(title, 440);
    lv_obj_set_pos(title, 16, 10);
    lv_obj_set_style_text_color(title, color(0xFFFFFF), 0);
    lv_obj_set_style_text_font(title, &inter_24, 0);

    s_textarea = lv_textarea_create(s_modal);
    lv_obj_set_size(s_textarea, 448, 54);
    lv_obj_set_pos(s_textarea, 16, 42);
    lv_obj_set_style_text_font(s_textarea, &inter_24, 0);
    lv_obj_set_style_bg_color(s_textarea, color(0x0E151D), 0);
    lv_obj_set_style_text_color(s_textarea, color(0xFFFFFF), 0);
    if (action->type == ValueType::String || action->color_picker || action->type == ValueType::GaugePath ||
        action->type == ValueType::CustomLabel) {
        lv_textarea_set_text(s_textarea, read_string(*action).c_str());
    } else {
        lv_textarea_set_text(s_textarea,
            field_value(*action, std::numeric_limits<float>::max_digits10).c_str());
    }
    lv_textarea_set_one_line(s_textarea, true);

    lv_obj_t *keyboard = lv_keyboard_create(s_modal);
    lv_obj_set_size(keyboard, 448, 300);
    lv_obj_set_pos(keyboard, 16, 104);
    lv_keyboard_set_textarea(keyboard, s_textarea);
    bool numeric = action->type == ValueType::UInt8 || action->type == ValueType::Int ||
                   action->type == ValueType::Float || action->type == ValueType::TankAlarm;
    lv_keyboard_set_mode(keyboard, numeric ? LV_KEYBOARD_MODE_NUMBER : LV_KEYBOARD_MODE_TEXT_LOWER);

    lv_obj_t *cancel = lv_btn_create(s_modal);
    lv_obj_set_size(cancel, 200, 56);
    lv_obj_set_pos(cancel, 16, 414);
    style_button(cancel);
    lv_obj_t *cancel_label = lv_label_create(cancel);
    lv_label_set_text(cancel_label, "Cancel");
    lv_obj_center(cancel_label);
    lv_obj_add_event_cb(cancel, [](lv_event_t *) { finish_keyboard(false); },
                        LV_EVENT_CLICKED, nullptr);

    lv_obj_t *done = lv_btn_create(s_modal);
    lv_obj_set_size(done, 232, 56);
    lv_obj_set_pos(done, 232, 414);
    style_button(done, true);
    lv_obj_t *done_label = lv_label_create(done);
    lv_label_set_text(done_label, "Done");
    lv_obj_center(done_label);
    lv_obj_add_event_cb(done, [](lv_event_t *) { finish_keyboard(true); },
                        LV_EVENT_CLICKED, nullptr);
}

static void add_row(FieldAction &action) {
    String value;
    if (action.kind == ActionKind::Page) value = "Open  >";
    else if (action.kind == ActionKind::DeviceAction) value = "Confirm";
    else if (!action.choices.empty()) {
        if (action.type == ValueType::String || action.color_picker || action.type == ValueType::GaugePath ||
            action.type == ValueType::CustomLabel) {
            value = field_value(action);
        } else {
            const int32_t current = read_integer(action);
            value = String(current);
            for (const Choice &choice : action.choices)
                if (!choice.is_text && choice.number == current) { value = choice.label; break; }
        }
    } else {
        value = field_value(action);
        if (action.path_picker &&
            (action.type == ValueType::GaugePath ||
             (is_path_config_offset(action.offset) && action.offset != offsetof(ScreenConfig, background_path)))) {
            const auto field = n2k_field_from_stored(value);
            if (field != N2K_NONE) value = n2k_field_label(field);
            else if (!value.length() || value == "0") value = "None";
        }
    }

    lv_obj_t *button = lv_btn_create(s_content);
    lv_obj_set_size(button, 448, 72);
    style_button(button);
    lv_obj_add_event_cb(button, on_value_row, LV_EVENT_CLICKED, &action);

    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, action.label.c_str());
    lv_obj_set_width(label, 240);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_set_style_text_color(label, color(0xF2F5F7), 0);
    lv_obj_set_style_text_font(label, &inter_24, 0);

    lv_obj_t *value_label = lv_label_create(button);
    if (value.length() == 0) value = "Not set";
    lv_label_set_text(value_label, value.c_str());
    lv_obj_set_width(value_label, 174);
    lv_label_set_long_mode(value_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(value_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(value_label, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_set_style_text_color(value_label, color(0x69D7ED), 0);
    lv_obj_set_style_text_font(value_label, &inter_16, 0);
}

static void make_actions(const std::vector<FieldAction> &fields) {
    s_actions.clear();
    s_actions.reserve(96);
    for (const FieldAction &field : fields) s_actions.push_back(field);
    for (FieldAction &action : s_actions) {
        for (Choice &choice : action.choices) choice.owner = &action;
    }
}

static void add_section_title(const char *text, int y = 0) {
    lv_obj_t *label = lv_label_create(s_content);
    lv_label_set_text(label, text);
    lv_obj_set_width(label, 440);
    lv_obj_set_height(label, 34);
    lv_obj_set_style_text_color(label, color(0x69D7ED), 0);
    lv_obj_set_style_text_font(label, &inter_16, 0);
    if (y) lv_obj_set_y(label, y);
}

static std::vector<FieldAction> build_calibration_fields(int gauge) {
    std::vector<FieldAction> fields;
    static const char *names[] = {"Low end", "Point 2", "Midpoint", "Point 4", "High end"};
    for (int point = 0; point < 5; ++point) {
        char label[48];
        const size_t base = offsetof(ScreenConfig, cal) + (gauge * 5 + point) * sizeof(GaugeCalibrationPoint);
        snprintf(label, sizeof(label), "%s angle (degrees)", names[point]);
        add_action(label, base + offsetof(GaugeCalibrationPoint, angle), ValueType::Int, fields);
        snprintf(label, sizeof(label), "%s value (SI)", names[point]);
        add_action(label, base + offsetof(GaugeCalibrationPoint, value), ValueType::Float, fields);
    }
    return fields;
}

static std::vector<FieldAction> build_zone_fields(int gauge, int zone) {
    std::vector<FieldAction> fields;
    const size_t scalar = gauge * 5 + zone;
    char label[48];
    snprintf(label, sizeof(label), "Zone %d minimum", zone);
    add_action(label, offsetof(ScreenConfig, min) + scalar * sizeof(float), ValueType::Float, fields);
    snprintf(label, sizeof(label), "Zone %d maximum", zone);
    add_action(label, offsetof(ScreenConfig, max) + scalar * sizeof(float), ValueType::Float, fields);
    snprintf(label, sizeof(label), "Zone %d color", zone);
    add_color(label, offsetof(ScreenConfig, color) + scalar * sizeof(s_draft.config.color[0][0]), fields);
    snprintf(label, sizeof(label), "Zone %d transparency", zone);
    add_toggle(label, offsetof(ScreenConfig, transparent) + scalar * sizeof(int), fields);
    snprintf(label, sizeof(label), "Zone %d buzzer alarm", zone);
    add_toggle(label, offsetof(ScreenConfig, buzzer) + scalar * sizeof(int), fields);
    return fields;
}

static void on_zone_row(lv_event_t *event) {
    FieldAction *action = static_cast<FieldAction *>(lv_event_get_user_data(event));
    if (action) open_subpage(PageKind::Zone, s_page_gauge, action->index);
}

static void save_and_return();
static void cancel_request();

static constexpr lv_coord_t kContentTop = 54;
static constexpr lv_coord_t kListHeight = 352;
static constexpr lv_coord_t kSubpageHeight = 288;

static void render_footer() {
    lv_obj_t *back = lv_btn_create(s_editor);
    lv_obj_set_size(back, 448, 56);
    lv_obj_set_pos(back, 16, 350);
    style_button(back);
    lv_obj_t *back_label = lv_label_create(back);
    lv_label_set_text(back_label, "< Back");
    lv_obj_center(back_label);
    lv_obj_add_event_cb(back, [](lv_event_t *) {
        s_subpage = false;
        render(s_list_scroll);
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(back, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *save = lv_btn_create(s_editor);
    lv_obj_set_size(save, 218, 56);
    lv_obj_set_pos(save, 16, 414);
    style_button(save, true);
    lv_obj_t *save_label = lv_label_create(save);
    lv_label_set_text(save_label, "Save");
    lv_obj_center(save_label);
    lv_obj_add_event_cb(save, [](lv_event_t *) { save_and_return(); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *cancel = lv_btn_create(s_editor);
    lv_obj_set_size(cancel, 218, 56);
    lv_obj_set_pos(cancel, 246, 414);
    style_button(cancel);
    lv_obj_t *cancel_label = lv_label_create(cancel);
    lv_label_set_text(cancel_label, "Cancel");
    lv_obj_center(cancel_label);
    lv_obj_add_event_cb(cancel, [](lv_event_t *) { cancel_request(); }, LV_EVENT_CLICKED, nullptr);
}

static void add_group(const char *title, const std::vector<FieldAction> &fields,
                      size_t &next_action) {
    if (fields.empty()) return;
    add_section_title(title);
    for (size_t i = 0; i < fields.size(); ++i) add_row(s_actions[next_action++]);
}

static void render(lv_coord_t scroll_y) {
    if (!s_editor || s_modal) return;
    if (scroll_y == kKeepScroll) scroll_y = lv_obj_get_scroll_y(s_content);
    lv_obj_clean(s_content);
    s_actions.clear();
    lv_obj_t *heading = lv_obj_get_child(s_editor, 0);
    if (heading) {
        char text[64];
        if (s_subpage) {
            if (s_page_kind == PageKind::Calibration)
                snprintf(text, sizeof(text), "Screen %d - %s gauge calibration", s_screen + 1,
                         s_page_gauge == 0 ? "Top" : "Bottom");
            else if (s_page_kind == PageKind::Zones)
                snprintf(text, sizeof(text), "Screen %d - %s alarm zones", s_screen + 1,
                         s_page_gauge == 0 ? "Top" : "Bottom");
            else
                snprintf(text, sizeof(text), "Screen %d - Zone %d", s_screen + 1, s_page_zone);
        } else {
            snprintf(text, sizeof(text), "Screen %d settings", s_screen + 1);
        }
        lv_label_set_text(heading, text);
    }
    lv_obj_set_height(s_content, s_subpage ? kSubpageHeight : kListHeight);
    lv_obj_t *back = lv_obj_get_child(s_editor, 2);
    if (back) {
        if (s_subpage) lv_obj_clear_flag(back, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(back, LV_OBJ_FLAG_HIDDEN);
    }

    if (s_subpage) {
        if (s_page_kind == PageKind::Calibration) {
            std::vector<FieldAction> fields = build_calibration_fields(s_page_gauge);
            make_actions(fields);
            for (FieldAction &action : s_actions) add_row(action);
        } else if (s_page_kind == PageKind::Zones) {
            for (int zone = 1; zone <= 4; ++zone) {
                FieldAction page;
                page.label = String("Zone ") + String(zone);
                page.kind = ActionKind::Page;
                page.page = PageKind::Zone;
                page.index = zone;
                s_actions.push_back(page);
                lv_obj_t *button = make_button(s_content, page.label.c_str(), 72);
                lv_obj_add_event_cb(button, on_zone_row, LV_EVENT_CLICKED, &s_actions.back());
            }
        } else {
            std::vector<FieldAction> fields = build_zone_fields(s_page_gauge, s_page_zone);
            make_actions(fields);
            for (FieldAction &action : s_actions) add_row(action);
        }
    } else {
        std::vector<FieldAction> type_fields;
        FieldAction &type = add_choice("Display type", offsetof(ScreenConfig, display_type),
                                       ValueType::UInt8, type_fields);
        for (int i = 0; i <= DISPLAY_TYPE_TANKS; ++i) add_number_choice(type, kDisplayNames[i], i);
        const std::vector<FieldAction> data = build_data_fields();
        const std::vector<FieldAction> style = build_style_fields();
        const std::vector<FieldAction> setup = build_setup_fields();

        std::vector<FieldAction> all = type_fields;
        all.insert(all.end(), data.begin(), data.end());
        all.insert(all.end(), style.begin(), style.end());
        all.insert(all.end(), setup.begin(), setup.end());
        make_actions(all);

        size_t next_action = 0;
        add_row(s_actions[next_action++]);
        add_group("Data", data, next_action);
        add_group("Style", style, next_action);
        add_group("Setup", setup, next_action);
        if (!setup.empty() && s_draft.config.display_type == DISPLAY_TYPE_ATTITUDE) {
            lv_obj_t *note = lv_label_create(s_content);
            lv_label_set_text(note, "Level and Clear level are device-wide actions; screen Cancel cannot undo them.");
            lv_obj_set_width(note, 440);
            lv_obj_set_style_text_color(note, color(0xBBC7D0), 0);
        }
    }

    lv_obj_update_layout(s_content);
    lv_obj_scroll_to_y(s_content, scroll_y, LV_ANIM_OFF);
}

static void return_to_screen(bool saved) {
    lv_obj_t *target = s_screen == 0 ? ui_Screen1 : s_screen == 1 ? ui_Screen2 :
                       s_screen == 2 ? ui_Screen3 : s_screen == 3 ? ui_Screen4 : ui_Screen5;
    if (saved) {
        g_screens_need_apply[s_screen] = true;
        g_pending_visual_apply = true;
        refresh_signalk_subscriptions();
    }
    lv_scr_load_anim(target, LV_SCR_LOAD_ANIM_MOVE_BOTTOM, 300, 0, false);
}

static void save_and_return() {
    const auto result = save_screen_settings_draft(s_screen, s_draft.config,
                                                   s_draft.gauge_paths, s_draft.labels);
    if (result != ScreenSettingsSave::Saved) {
        lv_label_set_text(lv_obj_get_child(s_editor, 0),
            result == ScreenSettingsSave::RecoveryFailed ? "Storage recovery failed" : "Save failed - retry Save");
        return;
    }
    if (s_draft.config.display_type == DISPLAY_TYPE_TANKS) {
        if (memcmp(s_draft.tank_palette.rgb, s_original.tank_palette.rgb, sizeof(s_draft.tank_palette.rgb)) != 0 &&
            !tank_palette_set(s_screen, s_draft.tank_palette)) {
            lv_label_set_text(lv_obj_get_child(s_editor, 0), "Tank colors not saved - retry Save");
            return;
        }
        tank_alarms_set(s_screen, s_draft.tank_alarms);
    }
    return_to_screen(true);
}

static void show_discard_dialog() {
    create_modal();
    lv_obj_t *message = lv_label_create(s_modal);
    lv_label_set_text(message, "Discard all unsaved changes?");
    lv_obj_set_style_text_color(message, color(0xFFFFFF), 0);
    lv_obj_set_style_text_font(message, &inter_24, 0);
    lv_obj_align(message, LV_ALIGN_CENTER, 0, -48);
    lv_obj_t *discard = lv_btn_create(s_modal);
    lv_obj_set_size(discard, 210, 64);
    lv_obj_align(discard, LV_ALIGN_CENTER, 0, 48);
    style_button(discard);
    lv_obj_t *discard_label = lv_label_create(discard);
    lv_label_set_text(discard_label, "Discard");
    lv_obj_center(discard_label);
    lv_obj_add_event_cb(discard, [](lv_event_t *) {
        close_modal();
        return_to_screen(false);
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *keep = lv_btn_create(s_modal);
    lv_obj_set_size(keep, 210, 64);
    lv_obj_align(keep, LV_ALIGN_CENTER, 0, 124);
    style_button(keep, true);
    lv_obj_t *keep_label = lv_label_create(keep);
    lv_label_set_text(keep_label, "Keep editing");
    lv_obj_center(keep_label);
    lv_obj_add_event_cb(keep, [](lv_event_t *) {
        close_modal();
    }, LV_EVENT_CLICKED, nullptr);
}

static void show_device_action_confirmation(int action) {
    create_modal();

    lv_obj_t *message = lv_label_create(s_modal);
    lv_label_set_text(message, action == RESET_TANK_READINGS
        ? "Clear saved readings and chart history for all tanks? Tank settings are kept."
        : action == CALIBRATE_LEVEL ? "This changes the device-wide attitude level reference."
                                    : "This clears the device-wide attitude level reference.");
    lv_obj_set_width(message, 430);
    lv_obj_set_style_text_color(message, color(0xFFFFFF), 0);
    lv_obj_set_style_text_font(message, &inter_24, 0);
    lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(message, LV_ALIGN_CENTER, 0, -70);

    lv_obj_t *confirm = lv_btn_create(s_modal);
    lv_obj_set_size(confirm, 210, 64);
    lv_obj_align(confirm, LV_ALIGN_CENTER, 0, 20);
    style_button(confirm, true);
    lv_obj_t *confirm_label = lv_label_create(confirm);
    lv_label_set_text(confirm_label, "Confirm");
    lv_obj_center(confirm_label);
    if (action == RESET_TANK_READINGS) {
        lv_obj_add_event_cb(confirm, [](lv_event_t *event) {
            if (!tank_data_reset()) {
                lv_label_set_text(static_cast<lv_obj_t *>(lv_event_get_user_data(event)),
                                  "Could not clear tank readings. Confirm to retry or cancel.");
                return;
            }
            close_modal();
            render();
        }, LV_EVENT_CLICKED, message);
    } else {
        lv_obj_add_event_cb(confirm, [](lv_event_t *event) {
            auto selected_action = reinterpret_cast<intptr_t>(lv_event_get_user_data(event));
            if (selected_action == CALIBRATE_LEVEL) attitude_calibrate_level();
            else attitude_clear_calibration();
            close_modal();
            render();
        }, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(action)));
    }

    lv_obj_t *cancel = lv_btn_create(s_modal);
    lv_obj_set_size(cancel, 210, 64);
    lv_obj_align(cancel, LV_ALIGN_CENTER, 0, 96);
    style_button(cancel);
    lv_obj_t *cancel_label = lv_label_create(cancel);
    lv_label_set_text(cancel_label, "Cancel");
    lv_obj_center(cancel_label);
    lv_obj_add_event_cb(cancel, [](lv_event_t *) {
        close_modal();
    }, LV_EVENT_CLICKED, nullptr);
}

static bool has_unsaved_changes() {
    if (memcmp(&s_draft.config, &s_original.config, sizeof(ScreenConfig)) != 0)
        return true;
    for (int i = 0; i < 4; ++i)
        if (s_draft.labels[i] != s_original.labels[i]) return true;
    for (int i = 0; i < 2; ++i)
        if (s_draft.gauge_paths[i] != s_original.gauge_paths[i]) return true;
    return memcmp(s_draft.tank_alarms, s_original.tank_alarms, sizeof(s_draft.tank_alarms)) != 0 ||
           (s_draft.config.display_type == DISPLAY_TYPE_TANKS &&
            memcmp(s_draft.tank_palette.rgb, s_original.tank_palette.rgb, sizeof(s_draft.tank_palette.rgb)) != 0);
}

static void cancel_request() {
    if (has_unsaved_changes()) show_discard_dialog();
    else return_to_screen(false);
}

static void init_screen() {
    s_editor = lv_obj_create(nullptr);
    lv_obj_set_size(s_editor, 480, 480);
    lv_obj_clear_flag(s_editor, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_editor, [](lv_event_t *) { close_modal(); },
                        LV_EVENT_SCREEN_UNLOADED, nullptr);
    lv_obj_set_style_bg_color(s_editor, color(0x101418), 0);
    lv_obj_set_style_border_width(s_editor, 0, 0);

    lv_obj_t *heading = lv_label_create(s_editor);
    lv_label_set_text(heading, "Screen settings");
    lv_obj_set_size(heading, 448, 38);
    lv_obj_set_pos(heading, 16, 12);
    lv_obj_set_style_text_color(heading, color(0xFFFFFF), 0);
    lv_obj_set_style_text_font(heading, &inter_24, 0);

    s_content = lv_obj_create(s_editor);
    lv_obj_set_size(s_content, 448, kListHeight);
    lv_obj_set_pos(s_content, 16, kContentTop);
    lv_obj_set_style_bg_opa(s_content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_content, 0, 0);
    lv_obj_set_style_pad_all(s_content, 0, 0);
    lv_obj_set_style_pad_row(s_content, 7, 0);
    lv_obj_set_flex_flow(s_content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollbar_mode(s_content, LV_SCROLLBAR_MODE_AUTO);
    render_footer();
}

} // namespace

extern "C" void ui_screen_settings_editor_init(void) {
    if (!s_editor) init_screen();
}

extern "C" bool ui_screen_settings_editor_active(void) {
    return s_editor && lv_scr_act() == s_editor;
}

extern "C" lv_obj_t *ui_screen_settings_editor_screen(void) {
    return s_editor;
}

extern "C" void ui_screen_settings_editor_open(int screen_num) {
    if (screen_num < 1 || screen_num > NUM_SCREENS) return;
    if (!s_editor) init_screen();
    close_modal();
    s_screen = screen_num - 1;
    memcpy(&s_draft.config, &screen_configs[s_screen], sizeof(ScreenConfig));
    memcpy(&s_original.config, &screen_configs[s_screen], sizeof(ScreenConfig));
    s_draft.gauge_paths[0] = get_signalk_path_by_index(s_screen * 2);
    s_draft.gauge_paths[1] = get_signalk_path_by_index(s_screen * 2 + 1);
    s_original.gauge_paths[0] = s_draft.gauge_paths[0];
    s_original.gauge_paths[1] = s_draft.gauge_paths[1];
    for (int slot = 0; slot < 4; ++slot)
        s_original.labels[slot] = s_draft.labels[slot] = get_custom_label(s_screen, slot);
    for (int i = 0; i < TANK_SLOTS; ++i)
        s_original.tank_alarms[i] = s_draft.tank_alarms[i] = tank_alarm_get(s_screen, i);
    s_original.tank_palette = s_draft.tank_palette = tank_palette_get(s_screen);
    s_tanks_reset = false;
    s_subpage = false;
    s_list_scroll = 0;
    render(0);
    lv_scr_load_anim(s_editor, LV_SCR_LOAD_ANIM_MOVE_TOP, 300, 0, false);
}

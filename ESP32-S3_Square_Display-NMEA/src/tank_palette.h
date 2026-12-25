#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum TankColor : uint8_t {
    TANK_COLOR_WATER, TANK_COLOR_FUEL, TANK_COLOR_WASTE,
    TANK_COLOR_WARN, TANK_COLOR_ALARM, TANK_COLOR_COUNT
};

struct TankPalette {
    uint32_t rgb[TANK_COLOR_COUNT];
};

constexpr TankPalette tank_default_palette = {{0x3B9EFF, 0xFFD60A, 0x30A46C, 0xF76B15, 0xE5484D}};

constexpr const char* tank_color_labels[TANK_COLOR_COUNT] = {
    "Water color", "Fuel color", "Waste color", "Warning color", "Full / empty color"
};

inline bool tank_parse_color(const char* hex, uint32_t& rgb) {
    if (strlen(hex) != 7 || hex[0] != '#') return false;
    uint32_t value = 0;
    for (int i = 1; i < 7; ++i) {
        const char c = hex[i];
        unsigned digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else return false;
        value = (value << 4) | digit;
    }
    rgb = value;
    return true;
}

inline void tank_format_color(uint32_t rgb, char (&hex)[8]) {
    snprintf(hex, sizeof(hex), "#%06lX", static_cast<unsigned long>(rgb & 0xFFFFFF));
}

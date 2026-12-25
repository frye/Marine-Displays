#include "tank_palette.h"

#include <cassert>

int main() {
    TankPalette palette = tank_default_palette;
    auto& warning = palette.rgb[TANK_COLOR_WARN];
    assert(tank_parse_color("#00aB03", warning));
    assert(warning == 0x00AB03);
    char field[8];
    tank_format_color(warning, field);
    assert(strcmp(field, "#00AB03") == 0);

    assert(tank_parse_color("#000000", warning));
    assert(warning == 0);
    assert(!tank_parse_color("#00000", warning));
    assert(!tank_parse_color("#1000000", warning));
    assert(!tank_parse_color("1234567", warning));
    assert(!tank_parse_color("#+12345", warning));
    assert(!tank_parse_color("#ABCDEX", warning));
    assert(warning == 0);
}

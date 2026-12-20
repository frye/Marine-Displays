#pragma once
// tank_display.h — Tanks screen: one column per configured tank (1-6), grouped
// water, fuel, waste, with warning and full / empty lines and badges. Tapping a
// column opens that tank with its last 24 hours; tapping again (or 60 s) goes back.

#ifdef __cplusplus
extern "C" {
#endif

void tank_display_create(int screen_num);    // 0-4
void tank_display_destroy(int screen_num);
// Reads the screen's tank settings and the tank table; call every loop pass
// while the screen is shown.
void tank_display_update(int screen_num);

#ifdef __cplusplus
}
#endif

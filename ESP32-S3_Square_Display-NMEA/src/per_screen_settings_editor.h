#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void ui_screen_settings_editor_init(void);
void ui_screen_settings_editor_open(int screen_num);
bool ui_screen_settings_editor_active(void);

#ifdef __cplusplus
}
#endif

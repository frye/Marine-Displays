// c++ -std=c++17 -Itools/ota_stubs -I. tools/test_ota_display.cpp -o /tmp/test_ota_display
#include "shared/ota_display.h"
#include <iostream>

static int lock_depth;
static void lock() { assert(lock_depth++ == 0); }
static void unlock() { assert(--lock_depth == 0); }
static std::vector<bool> backlight;
static void set_backlight(bool on) { backlight.push_back(on); }

static lv_font_t label_font, value_font;
static const OtaDisplay::Style style{&label_font, &value_font, 7, 9, 24};

int main() {
    OtaDisplay display(style, lock, unlock);
    assert(display.begin());
    assert(display.busy());
    assert(active_screen != &original_screen);
    auto& lines = active_screen->children;
    assert(lines.size() == 2);
    assert(lines[0]->text == "Firmware upgrade in progress...");
    assert(lines[0]->font == &label_font && lines[0]->color == 9 && lines[0]->y == -24);
    assert(lines[1]->text == "Please wait");
    assert(lines[1]->font == &value_font && lines[1]->color == 9 && lines[1]->y == 24);
    assert(!lines[1]->wrap);
    assert(top_layer.hidden);
    assert(!timers_enabled);
    assert((calls == std::vector<std::string>{"load", "flush", "pause"}));
    auto* upgrade_screen = active_screen;
    calls.clear();
    assert(display.begin()); // The upload start reuses the already prepared screen.
    assert(active_screen == upgrade_screen);
    assert(calls.empty());

    display.finish(); // Failed or cancelled upload.
    assert(!display.busy());
    assert(active_screen == &original_screen);
    assert(!top_layer.hidden);
    assert(timers_enabled);
    assert((calls == std::vector<std::string>{"load", "resume", "flush"}));
    display.finish(); // Repeated cleanup is harmless.

    // Abandoned preparation expires; chunk activity extends the deadline.
    now_ms = UINT32_MAX - 10000;
    top_layer.hidden = true;
    assert(display.begin());
    now_ms += 29999;
    assert(display.busy());
    display.keep_alive();
    now_ms += 29999;
    assert(display.busy());
    ++now_ms;
    assert(!display.busy());
    assert(top_layer.hidden); // Preserve an already hidden overlay.
    assert(timers_enabled);
    assert(active_screen == &original_screen);

    fail_allocation = true;
    assert(!display.begin());
    assert(!display.busy());
    assert(timers_enabled);
    assert(lock_depth == 0);
    fail_allocation = false;
    assert(display.begin()); // Retry after failure.
    display.finish();

    // Backlit panels go dark before flashing and light up again if it fails.
    OtaDisplay lit(style, nullptr, nullptr, set_backlight);
    lit.blank();
    assert(backlight.empty()); // Nothing to blank without the upgrade screen.
    assert(lit.begin());
    lit.blank();
    lit.blank();
    assert((backlight == std::vector<bool>{false}));
    lit.finish();
    assert((backlight == std::vector<bool>{false, true}));
    lit.finish();
    assert(backlight.size() == 2);

    // Boards can replace the text and give the wrapped message its own font.
    lv_font_t small_font;
    OtaDisplay worded(style, nullptr, nullptr, nullptr, {"Title", "Long message", &small_font, 400});
    assert(worded.begin());
    auto& custom = active_screen->children;
    assert(custom[0]->text == "Title" && custom[0]->font == &label_font);
    assert(custom[1]->text == "Long message" && custom[1]->font == &small_font);
    assert(custom[1]->wrap && custom[1]->width == 400 && custom[1]->y == 24);
    worded.finish();
    std::cout << "OTA display lifecycle tests passed\n";
}

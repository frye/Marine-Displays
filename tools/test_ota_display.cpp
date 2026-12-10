// c++ -std=c++17 -Itools/ota_stubs -I. tools/test_ota_display.cpp -o /tmp/test_ota_display
#include "shared/ota_display.h"
#include <iostream>

static int lock_depth;
static void lock() { assert(lock_depth++ == 0); }
static void unlock() { assert(--lock_depth == 0); }

int main() {
    OtaDisplay display(lock, unlock);
    assert(display.begin());
    assert(display.busy());
    assert(active_screen != &original_screen);
    assert(active_screen->child->text == "Firmware upgrade in progress...\nPlease wait");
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
    std::cout << "OTA display lifecycle tests passed\n";
}

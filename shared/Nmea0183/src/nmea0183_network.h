#pragma once

#include "nmea0183.h"
#include <Arduino.h>
#include <WebServer.h>

namespace nmea0183 {
struct Settings {
    uint8_t mode = 0; // 0 = original firmware source, 1 = TCP client, 2 = UDP listener
    String host;
    uint16_t port = 0;
};
const Settings& settings();
bool enabled();
bool read_settings(WebServer& server, Settings& out, String& problem, bool n2k);
bool save_settings(const Settings& value);
String network_form(bool n2k, bool n2k_wifi = false);
String status_json();
bool start(Sink& sink);
void stop();
} // namespace nmea0183

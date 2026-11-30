#include "nmea0183_input.h"
#include <nmea0183_network.h>
#include "signalk_config.h"
#include "ais_display.h"
#include <math.h>

static portMUX_TYPE position_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t last_position = 0;
static bool received_position = false;

class Display0183Sink : public nmea0183::Sink {
public:
    void value(nmea0183::Field field, double v) override {
        const auto& m = nmea0183::mapping(field);
        ingest_nmea0183_value(m.path, v, m.unit, m.label);
    }
    void position(double lat, double lon) override {
        portENTER_CRITICAL(&position_mux);
        g_nav_latitude = lat; g_nav_longitude = lon;
        last_position = millis();
        received_position = true;
        portEXIT_CRITICAL(&position_mux);
    }
    void datetime(const char* iso) override {
        snprintf(g_sk_datetime, sizeof(g_sk_datetime), "%s", iso);
    }
    void ais(const nmea0183::AisReport& report) override {
        if (report.own) {
            if (report.position) {
                position(report.latitude, report.longitude);
                value(nmea0183::Field::Latitude, report.latitude);
                value(nmea0183::Field::Longitude, report.longitude);
                if (isfinite(report.cog)) value(nmea0183::Field::Cog, report.cog * PI / 180);
                if (isfinite(report.sog)) value(nmea0183::Field::Sog, report.sog * 1852 / 3600);
            }
            return;
        }
        if (report.position) ais_stream_update_position(report.mmsi, report.latitude, report.longitude, report.cog, report.sog);
        if (report.name[0]) ais_stream_update_name(report.mmsi, report.name);
    }
};

bool start_nmea0183_input() {
    init_nmea0183_sensor_input();
    if (!sensor_mutex) { Serial.println("[NMEA0183] Cannot allocate sensor mutex"); return false; }
    static Display0183Sink sink;
    return nmea0183::start(sink);
}

void poll_nmea0183_input() {
    if (!nmea0183::enabled() || !data_timeout_sec) return;
    portENTER_CRITICAL(&position_mux);
    if (received_position && millis() - last_position > static_cast<uint32_t>(data_timeout_sec) * 1000) {
        g_nav_latitude = g_nav_longitude = NAN;
    }
    portEXIT_CRITICAL(&position_mux);
}

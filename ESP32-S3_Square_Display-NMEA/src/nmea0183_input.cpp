#include "nmea0183_input.h"
#include <nmea0183_network.h>
#include "nmea2000_config.h"
#include "signalk_config.h"
#include "ais_display.h"
#include "gps_navigation.h"
#include <math.h>

static portMUX_TYPE position_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t last_position = 0;
static bool received_position = false;

class Display0183Sink : public nmea0183::Sink {
    uint32_t epoch_ = 0;
    bool epoch_valid_ = false;
public:
    void value(nmea0183::Field field, double v) override {
        using nmea0183::Field;
        const auto& m = nmea0183::mapping(field);
        if (gps_navigation_enabled()) {
            if (field == Field::Latitude || field == Field::Longitude) return;
            if (field == Field::Cog || field == Field::Sog || field == Field::Altitude ||
                field == Field::Satellites || field == Field::Hdop) {
                gps_primary_field(static_cast<N2kField>(m.n2k), v * m.n2k_scale);
                return;
            }
        }
        if (field == Field::HeadingTrue || field == Field::HeadingMagnetic)
            g_n2k_heading_true = field == Field::HeadingTrue;
        if (m.n2k) n2k_ingest_value(static_cast<N2kField>(m.n2k), v * m.n2k_scale);
        if (field == Field::Variation) n2k_ingest_value(N2K_MAGNETIC_VARIATION_HDG, v);
        if (field == Field::SeaTemperature) n2k_ingest_value(N2K_TEMPERATURE, v);
        if (field == Field::Pressure) n2k_ingest_value(N2K_BAROMETRIC_PRESSURE, v);
        if (field == Field::Sog) n2k_ingest_value(N2K_SPEED_GROUND, v);
    }
    void position(double lat, double lon) override {
        if (gps_navigation_enabled()) {
            gps_primary_position(lat, lon, epoch_valid_, epoch_);
            epoch_valid_ = false;
            return;
        }
        portENTER_CRITICAL(&position_mux);
        g_nav_latitude = lat; g_nav_longitude = lon;
        last_position = millis();
        received_position = true;
        portEXIT_CRITICAL(&position_mux);
    }
    void datetime(const char* iso) override {
        if (gps_navigation_enabled()) {
            gps_primary_datetime(iso);
            return;
        }
        snprintf(g_sk_datetime, sizeof(g_sk_datetime), "%s", iso);
    }
    void invalid_position(uint32_t) override {
        epoch_valid_ = false;
        if (gps_navigation_enabled()) gps_primary_invalid();
    }
    void position_epoch(uint32_t epoch, bool valid) override {
        epoch_ = epoch;
        epoch_valid_ = valid;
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
        if (report.position) ais_update_position_report(report.mmsi, report.latitude, report.longitude,
                                                       report.cog, report.sog, report.second);
        if (report.name[0]) ais_n2k_update_name(report.mmsi, report.name);
    }
    void ais_reset() override { ais_reset_stream_motion(); }
};

bool start_nmea0183_input() {
    init_sensor_mutex();
    if (!sensor_mutex) { Serial.println("[NMEA0183] Cannot allocate sensor mutex"); return false; }
    static Display0183Sink sink;
    return nmea0183::start(sink);
}

void poll_nmea0183_input() {
    if (gps_navigation_enabled()) return;
    if (!nmea0183::enabled() || !data_timeout_sec) return;
    portENTER_CRITICAL(&position_mux);
    if (received_position && millis() - last_position > static_cast<uint32_t>(data_timeout_sec) * 1000) {
        g_nav_latitude = g_nav_longitude = NAN;
    }
    portEXIT_CRITICAL(&position_mux);
}

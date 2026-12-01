#include "gps_navigation.h"

#include "gps_health.h"
#include "gps_source.h"
#include "local_gps.h"
#include "network_setup.h"
#include "signalk_config.h"
#include <nmea0183_network.h>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace {
using gps_source::Arbiter;
using gps_source::Field;
using gps_source::Number;
using gps_source::Snapshot;
using gps_source::Source;

Arbiter arbiter;
Snapshot selected;
Snapshot published;
bool enabled = false, primary_is_nmea0183 = false, published_once = false;
bool local_fix = false;
uint32_t local_fix_ms = 0;

bool field_for(N2kField field, Field& out) {
    switch (field) {
        case N2K_COG: out = Field::Course; return true;
        case N2K_SOG: out = Field::Speed; return true;
        case N2K_GNSS_ALTITUDE: out = Field::Altitude; return true;
        case N2K_GNSS_SATELLITES: out = Field::Satellites; return true;
        case N2K_GNSS_HDOP: out = Field::Hdop; return true;
        default: return false;
    }
}

bool parse_utc(const char* iso, int64_t& epoch_ms) {
    int year, month, day, hour, minute, second;
    if (!iso || sscanf(iso, "%d-%d-%dT%d:%d:%d", &year, &month, &day,
                       &hour, &minute, &second) != 6 ||
        year < 1980 || year > 2199 || month < 1 || month > 12 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59)
        return false;
    static const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (day < 1 || day > days[month - 1] + (month == 2 && leap ? 1 : 0)) return false;
    int y = year - (month <= 2);
    const int era = y / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned m = static_cast<unsigned>(month + (month > 2 ? -3 : 9));
    const unsigned doy = (153 * m + 2) / 5 + static_cast<unsigned>(day) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days_since_epoch = static_cast<int64_t>(era) * 146097 + doe - 719468;
    epoch_ms = ((days_since_epoch * 24 + hour) * 60 * 60 + minute * 60 + second) * 1000;
    return true;
}

bool different(const Number& a, const Number& b) {
    return a.valid != b.valid || (a.valid && (a.timestamp != b.timestamp || a.value != b.value));
}

void publish_number(N2kField field, const Number& current, const Number& previous, bool changed_source) {
    if (!changed_source && !different(current, previous)) return;
    if (current.valid) n2k_ingest_value(field, static_cast<float>(current.value));
    else n2k_invalidate_value(field);
}

void publish(const Snapshot& snapshot) {
    bool changed_source = !published_once || snapshot.source != published.source;
    bool position_changed = changed_source || snapshot.position.valid != published.position.valid ||
        (snapshot.position.valid &&
         (snapshot.position.timestamp != published.position.timestamp ||
          snapshot.position.latitude != published.position.latitude ||
          snapshot.position.longitude != published.position.longitude));
    if (position_changed) {
        g_nav_latitude = snapshot.position.valid ? snapshot.position.latitude : NAN;
        g_nav_longitude = snapshot.position.valid ? snapshot.position.longitude : NAN;
        if (snapshot.position.valid) {
            n2k_ingest_value(N2K_LATITUDE, snapshot.position.latitude);
            n2k_ingest_value(N2K_LONGITUDE, snapshot.position.longitude);
        } else {
            n2k_invalidate_value(N2K_LATITUDE);
            n2k_invalidate_value(N2K_LONGITUDE);
        }
    }
    publish_number(N2K_COG, snapshot.course, published.course, changed_source);
    publish_number(N2K_SOG, snapshot.speed, published.speed, changed_source);
    if (primary_is_nmea0183)
        publish_number(N2K_SPEED_GROUND, snapshot.speed, published.speed, changed_source);
    publish_number(N2K_GNSS_ALTITUDE, snapshot.altitude, published.altitude, changed_source);
    publish_number(N2K_GNSS_SATELLITES, snapshot.satellites, published.satellites, changed_source);
    publish_number(N2K_GNSS_HDOP, snapshot.hdop, published.hdop, changed_source);
    if (changed_source || snapshot.utc.valid != published.utc.valid ||
        (snapshot.utc.valid && (snapshot.utc.timestamp != published.utc.timestamp ||
                                snapshot.utc.unix_ms != published.utc.unix_ms))) {
        if (!snapshot.utc.valid) {
            g_sk_datetime[0] = 0;
        } else {
            time_t epoch = static_cast<time_t>(snapshot.utc.unix_ms / 1000);
            tm t;
            if (gmtime_r(&epoch, &t)) {
                if (!strftime(g_sk_datetime, sizeof(g_sk_datetime), "%Y-%m-%dT%H:%M:%S", &t))
                    g_sk_datetime[0] = 0;
            } else {
                g_sk_datetime[0] = 0;
            }
        }
    }
    published = snapshot;
    published_once = true;
}

void update_field(Source source, N2kField field, double value, uint32_t timestamp) {
    Field mapped;
    if (!field_for(field, mapped)) return;
    uint32_t now = millis();
    if (std::isfinite(value)) arbiter.field(source, mapped, value, timestamp, now);
    else arbiter.invalidate_field(source, mapped, timestamp, now);
}

void update_datetime(Source source, const char* text, uint32_t timestamp) {
    int64_t epoch_ms;
    bool valid = parse_utc(text, epoch_ms);
    uint32_t now = millis();
    if (valid) arbiter.utc(source, epoch_ms, timestamp, now);
    else arbiter.invalidate_utc(source, timestamp, now);
}
} // namespace

bool gps_navigation_enabled() { return enabled; }

void gps_navigation_start() {
    const ConnectedGpsSettings& settings = connected_gps_settings();
    enabled = settings.enabled;
    if (!enabled) return;
    primary_is_nmea0183 = nmea0183::enabled();
    arbiter.set_enabled(true);
    arbiter.set_policy(settings.local_only ? gps_source::Policy::LocalOnly :
                       gps_source::Policy::PrimaryWithLocalFallback);
    if (!local_gps_start(true))
        Serial.printf("[GPS] Initialization failed: %s\n", local_gps_status().error);
}

void gps_primary_position(double latitude, double longitude, bool epoch_valid, uint32_t epoch) {
    uint32_t now = millis();
    arbiter.position(Source::Primary, latitude, longitude, now, now, epoch_valid, epoch);
}

void gps_primary_invalid() {
    uint32_t now = millis();
    arbiter.invalid_fix(Source::Primary, now, now);
}

void gps_primary_field(N2kField field, double value) {
    update_field(Source::Primary, field, value, millis());
}

void gps_primary_datetime(const char* iso) {
    update_datetime(Source::Primary, iso, millis());
}

void gps_navigation_poll() {
    if (!enabled) return;
    LocalGpsEvent event;
    for (unsigned i = 0; i < 32 && local_gps_pop(event); ++i) {
        switch (event.type) {
            case LocalGpsEventType::Position:
                local_fix = true;
                local_fix_ms = event.timestamp;
                arbiter.position(Source::Local, event.latitude, event.longitude, event.timestamp, millis());
                break;
            case LocalGpsEventType::InvalidPosition:
                local_fix = false;
                local_fix_ms = event.timestamp;
                arbiter.invalid_fix(Source::Local, event.timestamp, millis());
                break;
            case LocalGpsEventType::Value: {
                const auto& mapping = nmea0183::mapping(event.field);
                if (mapping.n2k)
                    update_field(Source::Local, static_cast<N2kField>(mapping.n2k),
                                 event.value * mapping.n2k_scale, event.timestamp);
                break;
            }
            case LocalGpsEventType::Datetime:
                update_datetime(Source::Local, event.datetime, event.timestamp);
                break;
        }
    }
    selected = arbiter.snapshot(millis());
    publish(selected);
}

const char* gps_navigation_warning() {
    if (!enabled) return "";
    LocalGpsStatus status = local_gps_status();
    bool fresh = local_fix && millis() - local_fix_ms <= Arbiter::FreshMs;
    return gps_health::text(gps_health::warning(true, status.started, !status.started,
                            status.started_ms, status.communicating, status.last_sentence_ms,
                            fresh, millis()));
}

bool gps_navigation_waiting_fallback() { return enabled && selected.waiting_for_fallback; }

String gps_navigation_status() {
    if (!enabled) return "Disabled";
    LocalGpsStatus status = local_gps_status();
    const char* source = selected.source == Source::Local ? "Local" :
                         selected.source == Source::Primary ? "Primary" :
                         selected.waiting_for_fallback ? "No GPS (waiting for fallback)" : "No GPS";
    String result = String("Source: ") + source + "; fix age: ";
    result += selected.position.valid ? String(millis() - selected.position.timestamp) + " ms" : "none";
    if (!status.started) result += "; receiver stopped";
    else if (!status.communicating) result += "; no supported sentences yet";
    else if (millis() - status.last_sentence_ms >= 10000) result += "; communication lost";
    else result += "; communicating";
    result += "; sentences: " + String(status.accepted) + "; bad: " + String(status.bad) +
              "; queue overflow: " + String(status.queue_overflow) +
              "; UART overflow: " + String(status.uart_overflow);
    if (status.error[0]) result += String("; error: ") + status.error;
    return result;
}

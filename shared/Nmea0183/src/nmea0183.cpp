#include "nmea0183.h"

#include <math.h>
#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace nmea0183 {
static constexpr double RAD = 0.017453292519943295;
static constexpr double KNOT = 1852.0 / 3600.0;
static const Mapping mappings[] = {
    {"propulsion.main.revolutions", "Hz", "Engine RPM", 1, 1},
    {"propulsion.starboard.revolutions", "Hz", "Engine 2 RPM", 100, 1},
    {"propulsion.main.drive.trimState", "%", "Engine trim", 3, 1},
    {"navigation.headingMagnetic", "rad", "Magnetic heading", 30, 1 / RAD},
    {"navigation.headingTrue", "rad", "True heading", 30, 1 / RAD},
    {"navigation.magneticDeviation", "rad", "Magnetic deviation", 31, 1},
    {"navigation.magneticVariation", "rad", "Magnetic variation", 34, 1},
    {"navigation.rateOfTurn", "rad/s", "Rate of turn", 33, 1},
    {"navigation.position.latitude", "", "Latitude", 40, 1},
    {"navigation.position.longitude", "", "Longitude", 41, 1},
    {"navigation.courseOverGroundTrue", "rad", "Course over ground", 42, 1 / RAD},
    {"navigation.courseOverGroundMagnetic", "rad", "Magnetic COG", 0, 1},
    {"navigation.speedOverGround", "m/s", "Speed over ground", 43, 1},
    {"navigation.gnss.antennaAltitude", "m", "GNSS altitude", 81, 1},
    {"navigation.gnss.satellites", "", "GNSS satellites", 82, 1},
    {"navigation.gnss.horizontalDilution", "", "GNSS HDOP", 83, 1},
    {"navigation.courseGreatCircle.crossTrackError", "m", "Cross track error", 44, 1},
    {"navigation.courseGreatCircle.nextPoint.distance", "m", "Waypoint distance", 45, 1},
    {"navigation.courseGreatCircle.nextPoint.bearingTrue", "rad", "Waypoint bearing", 46, 1 / RAD},
    {"navigation.courseGreatCircle.nextPoint.velocityMadeGood", "m/s", "Waypoint VMG", 47, 1},
    {"navigation.speedThroughWater", "m/s", "Speed through water", 49, 1},
    {"navigation.speedOverGround", "m/s", "Ground speed", 120, 1},
    {"navigation.log", "m", "Distance log", 121, 1},
    {"navigation.trip.log", "m", "Trip distance", 122, 1},
    {"environment.depth.belowTransducer", "m", "Water depth", 50, 1},
    {"environment.depth.offset", "m", "Depth offset", 51, 1},
    {"environment.depth.belowKeel", "m", "Depth below keel", 52, 1},
    {"environment.depth.belowSurface", "m", "Depth below surface", 0, 1},
    {"environment.wind.speedApparent", "m/s", "Apparent wind speed", 60, 1},
    {"environment.wind.angleApparent", "rad", "Apparent wind angle", 61, 1 / RAD},
    {"environment.wind.speedTrue", "m/s", "True wind speed", 62, 1},
    {"environment.wind.angleTrueWater", "rad", "True wind angle", 63, 1 / RAD},
    {"environment.wind.directionTrue", "rad", "True wind direction", 141, 1 / RAD},
    {"environment.current.setTrue", "rad", "Current set", 142, 1 / RAD},
    {"environment.current.drift", "m/s", "Current drift", 143, 1},
    {"environment.water.temperature", "K", "Sea temperature", 71, 1},
    {"environment.outside.temperature", "K", "Outside temperature", 73, 1},
    {"environment.outside.humidity", "ratio", "Outside humidity", 74, 1},
    {"environment.outside.pressure", "Pa", "Atmospheric pressure", 75, 1},
    {"environment.outside.dewPointTemperature", "K", "Dewpoint", 87, 1},
    {"steering.rudderAngle", "rad", "Rudder angle", 135, 1},
    {"navigation.attitude.pitch", "rad", "Pitch", 130, 1},
    {"navigation.attitude.roll", "rad", "Roll", 131, 1},
    {"navigation.attitude.yaw", "rad", "Yaw", 132, 1},
    {"propulsion.main.oilPressure", "Pa", "Oil pressure", 10, 1},
    {"propulsion.main.oilTemperature", "K", "Oil temperature", 11, 1},
    {"propulsion.main.coolantTemperature", "K", "Coolant temperature", 12, 1},
    {"propulsion.main.exhaustTemperature", "K", "Exhaust temperature", 18, 1},
    {"propulsion.main.boostPressure", "Pa", "Boost pressure", 2, 1},
    {"propulsion.main.alternatorVoltage", "V", "Alternator voltage", 13, 1},
    {"electrical.batteries.0.voltage", "V", "Battery voltage", 90, 1},
    {"electrical.batteries.0.current", "A", "Battery current", 91, 1},
    {"electrical.batteries.0.temperature", "K", "Battery temperature", 92, 1},
    {"electrical.batteries.0.capacity.stateOfCharge", "ratio", "Battery charge", 95, 1},
    {"electrical.batteries.1.voltage", "V", "Battery 2 voltage", 93, 1},
    {"electrical.batteries.1.current", "A", "Battery 2 current", 94, 1},
    {"environment.inside.temperature", "K", "Inside temperature", 79, 1},
    {"environment.inside.mainCabin.temperature", "K", "Cabin temperature", 85, 1},
    {"environment.inside.refrigerator.temperature", "K", "Fridge temperature", 77, 1},
    {"environment.inside.freezer.temperature", "K", "Freezer temperature", 78, 1},
    {"environment.inside.heating.temperature", "K", "Heating temperature", 86, 1},
    {"tanks.fuel.0.currentLevel", "ratio", "Fuel level", 20, 1},
    {"tanks.freshWater.0.currentLevel", "ratio", "Freshwater level", 21, 1},
    {"tanks.wasteWater.0.currentLevel", "ratio", "Wastewater level", 22, 1},
    {"tanks.blackWater.0.currentLevel", "ratio", "Blackwater level", 24, 1},
    {"propulsion.starboard.oilPressure", "Pa", "Engine 2 oil pressure", 101, 1},
    {"propulsion.starboard.oilTemperature", "K", "Engine 2 oil temperature", 102, 1},
    {"propulsion.starboard.coolantTemperature", "K", "Engine 2 coolant temperature", 103, 1},
    {"propulsion.starboard.alternatorVoltage", "V", "Engine 2 alternator voltage", 104, 1},
    {"propulsion.starboard.exhaustTemperature", "K", "Engine 2 exhaust temperature", 107, 1},
    {"propulsion.main.transmission.oilPressure", "Pa", "Transmission oil pressure", 111, 1},
    {"propulsion.main.transmission.oilTemperature", "K", "Transmission oil temperature", 112, 1},
    {"propulsion.main.engineLoad", "%", "Engine load", 16, 1},
    {"propulsion.main.engineTorque", "%", "Engine torque", 17, 1}
};
static_assert(sizeof(mappings) / sizeof(*mappings) == static_cast<size_t>(Field::Count), "field map");

const Mapping& mapping(Field field) { return mappings[static_cast<size_t>(field)]; }

static bool number(const char* text, double& value) {
    if (!text || !*text) return false;
    // strtod accepts whitespace, nan, inf, and hex; none belong in a sentence.
    for (const char* p = text; *p; ++p)
        if ((*p < '0' || *p > '9') && *p != '.' && *p != '-' && *p != '+') return false;
    char* end = nullptr;
    value = strtod(text, &end);
    return end != text && !*end && isfinite(value);
}
static bool integer(const char* text, unsigned& value, unsigned max) {
    if (!text || !*text) return false;
    value = 0;
    for (const char* p = text; *p; ++p) {
        if (*p < '0' || *p > '9' || value > max / 10) return false;
        value = value * 10 + (*p - '0');
        if (value > max) return false;
    }
    return true;
}
bool parse_port(const char* text, uint16_t& port) {
    unsigned value;
    if (!integer(text, value, 65535) || value == 0) return false;
    port = static_cast<uint16_t>(value);
    return true;
}
bool parse_source(const char* text, bool n2k, uint8_t& mode) {
    if (!text) return false;
    if (strcmp(text, "tcp0183") == 0) mode = 1;
    else if (strcmp(text, "udp0183") == 0) mode = 2;
    else if ((n2k && (strcmp(text, "can") == 0 || strcmp(text, "wifi") == 0)) ||
             (!n2k && strcmp(text, "sk") == 0)) mode = 0;
    else return false;
    return true;
}
bool valid_host(const char* text) {
    if (!text || !*text || strlen(text) > 253) return false;
    unsigned label = 0;
    char previous = 0;
    for (const char* p = text; *p; ++p) {
        char c = *p;
        if (c == '.') {
            if (!label || previous == '-') return false;
            label = 0;
        } else {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-')) return false;
            if ((!label && c == '-') || ++label > 63) return false;
        }
        previous = c;
    }
    return previous != '-';
}
static bool eq(const char* a, const char* b) { return strcmp(a, b) == 0; }
static bool gps_sentence_id(const char* id) {
    const char* type = id + 2;
    bool talker = false;
    static const char* const talkers[] = {"GP", "GN", "GL", "GA", "GB", "BD", "GQ", "GI"};
    for (const char* gnss : talkers)
        if (strncmp(id, gnss, 2) == 0) talker = true;
    return talker && (eq(type, "RMC") || eq(type, "GGA") || eq(type, "GNS") ||
                     eq(type, "GLL") || eq(type, "GSA") || eq(type, "ZDA") || eq(type, "VTG"));
}
static double speed(double value, const char* unit) {
    if (value < 0) return NAN;
    if (eq(unit, "N")) return value * KNOT;
    if (eq(unit, "M")) return value;
    if (eq(unit, "K")) return value / 3.6;
    return NAN;
}
static bool coordinate(const char* text, const char* hemi, bool lat, double& result) {
    double value;
    if (!number(text, value) || value < 0) return false;
    double deg = floor(value / 100), minutes = value - deg * 100;
    if (minutes >= 60 || deg > (lat ? 90 : 180)) return false;
    result = deg + minutes / 60;
    if (result > (lat ? 90 : 180)) return false;
    if (eq(hemi, lat ? "S" : "W")) result = -result;
    else if (!eq(hemi, lat ? "N" : "E")) return false;
    return true;
}

void Decoder::reset() {
    sink_.ais_reset();
    length_ = 0;
    collecting_ = false;
    for (auto& a : assemblies_) a = Assembly();
}
void Decoder::feed(const uint8_t* bytes, size_t size, uint32_t now, uint64_t source) {
    now_ = now;
    source_ = source;
    for (auto& a : assemblies_)
        if (a.used && now - a.started > 5000) a.used = false;
    for (size_t i = 0; i < size; ++i) {
        char c = static_cast<char>(bytes[i]);
        if (c == '$' || c == '!') {
            if (collecting_ && length_) ++counters_.bad;
            length_ = 0;
            collecting_ = true;
        }
        if (c == '\r' || c == '\n') { finish(); continue; }
        if (!collecting_) continue;
        if (c < 32 || c > 126 || length_ + 1 >= sizeof(line_)) {
            ++counters_.bad;
            collecting_ = false;
            length_ = 0;
            continue;
        }
        line_[length_++] = c;
    }
}
void Decoder::end_datagram() { finish(); }
static int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
void Decoder::finish() {
    if (!collecting_ || !length_) return;
    collecting_ = false;
    line_[length_] = 0;
    char* star = strchr(line_, '*');
    if (!star || star - line_ < 6 || strlen(star) != 3 ||
        hex(star[1]) < 0 || hex(star[2]) < 0) { ++counters_.bad; return; }
    uint8_t checksum = 0;
    for (char* p = line_ + 1; p < star; ++p) checksum ^= *p;
    if (checksum != ((hex(star[1]) << 4) | hex(star[2]))) { ++counters_.bad; return; }
    *star = 0;
    char* fields[64];
    size_t count = 1;
    fields[0] = line_ + 1;
    for (char* p = line_ + 1; *p; ++p) {
        if (*p != ',') continue;
        *p = 0;
        if (count == 64) { ++counters_.bad; return; }
        fields[count++] = p + 1;
    }
    if (strlen(fields[0]) != 5) { ++counters_.unsupported; return; }
    const bool gps = line_[0] == '$' && gps_sentence_id(fields[0]);
    if (gps_only_ && !gps) { ++counters_.unsupported; return; }
    uint32_t bad_before = counters_.bad;
    if (sentence(fields, count)) {
        if (counters_.bad == bad_before) ++counters_.accepted;
    } else ++counters_.unsupported;
}
void Decoder::emit(Field field, double value) {
    if (!isfinite(value) || fabs(value) > FLT_MAX) return;
    sink_.value(field, value);
    ++counters_.updates;
}
void Decoder::nav_position(const char* lat, const char* ns, const char* lon, const char* ew) {
    double la, lo;
    if (!coordinate(lat, ns, true, la) || !coordinate(lon, ew, false, lo)) {
        sink_.invalid_position(now_);
        return;
    }
    sink_.position(la, lo);
    emit(Field::Latitude, la);
    emit(Field::Longitude, lo);
}
void Decoder::nav_epoch(const char* time) {
    double t;
    if (!number(time, t) || t < 0 || t >= 240000) {
        sink_.position_epoch(0, false);
        return;
    }
    int hour = static_cast<int>(t / 10000);
    int minute = static_cast<int>(t / 100) % 100;
    int second = static_cast<int>(t) % 100;
    bool valid = minute < 60 && second < 60;
    sink_.position_epoch(valid ? static_cast<uint32_t>(hour * 3600 + minute * 60 + second) : 0, valid);
}
void Decoder::utc(const char* time, int year, int month, int day) {
    double t;
    if (!number(time, t) || t < 0 || t >= 240000 || year < 1980 || year > 2199 ||
        month < 1 || month > 12 || day < 1) return;
    const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (day > days[month - 1] + (month == 2 && leap ? 1 : 0)) return;
    int hour = static_cast<int>(t / 10000);
    int minute = static_cast<int>(t / 100) % 100;
    int second = static_cast<int>(t) % 100;
    if (minute >= 60 || second >= 60) return;
    char iso[32];
    snprintf(iso, sizeof(iso), "%04d-%02d-%02dT%02d:%02d:%02dZ", year, month, day, hour, minute, second);
    sink_.datetime(iso);
    ++counters_.updates;
}

bool Decoder::sentence(char** f, size_t n) {
    const char* type = f[0] + 2;
    static const struct { const char* type; size_t minimum; } shapes[] = {
        {"RMC",10}, {"GGA",11}, {"GNS",10}, {"GLL",7}, {"GSA",18}, {"ZDA",5},
        {"VTG",9}, {"HDT",3}, {"HDM",3}, {"HDG",6}, {"ROT",3}, {"VHW",9},
        {"VLW",5}, {"DPT",3}, {"DBT",7}, {"DBK",7}, {"DBS",7}, {"MWV",6},
        {"VWR",9}, {"VWT",9}, {"MWD",9}, {"VDR",7}, {"XTE",6}, {"RMB",14},
        {"BWC",13}, {"BWR",13}, {"WCV",4}, {"MTW",3}, {"MTA",3}, {"MMB",5},
        {"MDA",21}, {"MHU",5}, {"RPM",6}, {"RSA",5}, {"XDR",5}
    };
    for (const auto& shape : shapes) {
        if (eq(type, shape.type) && (n < shape.minimum || (eq(type, "XDR") && (n - 1) % 4))) {
            ++counters_.bad; return true;
        }
    }
    const bool gps = line_[0] == '$' && gps_sentence_id(f[0]);
    if (gps) sink_.gps_sentence(now_);
    auto text = [&](size_t i) { return i < n ? f[i] : ""; };
    auto is = [&](size_t i, const char* s) { return eq(text(i), s); };
    auto val = [&](size_t i) { double v; return number(text(i), v) ? v : NAN; };
    auto positive = [&](size_t i) { double v = val(i); return v >= 0 ? v : NAN; };
    auto angle = [&](size_t i) { double v = val(i); return v >= 0 && v <= 360 ? v * RAD : NAN; };
    auto signed_angle = [&](size_t i, size_t side) {
        double v = val(i);
        return v >= 0 && v <= 180 && (is(side, "E") || is(side, "W")) ?
            v * RAD * (is(side, "W") ? -1 : 1) : NAN;
    };
    auto mode_valid = [&](size_t i) { return !is(i, "N") && !is(i, "V"); };
    if (eq(type, "VDM") || eq(type, "VDO")) return ais_sentence(f, n);
    if (eq(type, "RMC")) {
        if (gps && (!is(2, "A") || !mode_valid(12))) sink_.invalid_position(now_);
        if (n < 10 || !is(2, "A") || !mode_valid(12)) return true;
        nav_epoch(text(1));
        nav_position(text(3), text(4), text(5), text(6));
        emit(Field::Sog, positive(7) * KNOT); emit(Field::Cog, angle(8));
        emit(Field::Variation, signed_angle(10, 11));
        unsigned date;
        if (strlen(text(9)) == 6 && integer(text(9), date, 999999)) {
            int y = date % 100;
            utc(text(1), y < 80 ? 2000 + y : 1900 + y, (date / 100) % 100, date / 10000);
        }
        return true;
    }
    if (eq(type, "GGA") || eq(type, "GNS")) {
        if (n < 10) return true;
        bool gns = eq(type, "GNS");
        unsigned fix;
        if (gns) {
            // Every constellation marked N means no valid fix.
            if (!*text(6)) {
                if (gps) sink_.invalid_position(now_);
                return true;
            }
            if (strspn(text(6), "N") == strlen(text(6))) {
                if (gps) sink_.invalid_position(now_);
                return true;
            }
            if (strspn(text(6), "ADEFMNPRS") != strlen(text(6))) {
                if (gps) sink_.invalid_position(now_);
                return true;
            }
        } else {
            if (!integer(text(6), fix, 8)) {
                if (gps) sink_.invalid_position(now_);
                return true;
            }
            if (fix == 0) {
                if (gps) sink_.invalid_position(now_);
                return true;
            }
        }
        nav_epoch(text(1));
        nav_position(text(2), text(3), text(4), text(5));
        unsigned sats;
        if (integer(text(7), sats, 99)) emit(Field::Satellites, sats);
        emit(Field::Hdop, positive(8));
        if (gns || is(10, "M")) emit(Field::Altitude, val(9));
        return true;
    }
    if (eq(type, "GLL")) {
        if (gps && (!is(6, "A") || !mode_valid(7))) sink_.invalid_position(now_);
        if (is(6, "A") && mode_valid(7)) {
            nav_epoch(text(5));
            nav_position(text(1), text(2), text(3), text(4));
        }
        return true;
    }
    if (eq(type, "GSA")) {
        if (is(2, "2") || is(2, "3")) emit(Field::Hdop, positive(16));
        return true;
    }
    if (eq(type, "ZDA")) {
        unsigned d, m, y;
        if (integer(text(2), d, 31) && integer(text(3), m, 12) && integer(text(4), y, 2199))
            utc(text(1), y, m, d);
        return true;
    }
    if (eq(type, "VTG")) {
        if (!mode_valid(9)) return true;
        if (is(2, "T")) emit(Field::Cog, angle(1));
        if (is(4, "M")) emit(Field::CogMagnetic, angle(3));
        double s = is(6, "N") ? positive(5) * KNOT : NAN;
        if (!isfinite(s) && is(8, "K")) s = positive(7) / 3.6;
        emit(Field::Sog, s);
        return true;
    }
    if (eq(type, "HDT") || eq(type, "HDM")) {
        bool t = eq(type, "HDT");
        if (is(2, t ? "T" : "M")) emit(t ? Field::HeadingTrue : Field::HeadingMagnetic, angle(1));
        return true;
    }
    if (eq(type, "HDG")) {
        // HDG field 1 is magnetic sensor heading; applying deviation gives magnetic heading.
        double deviation = signed_angle(2, 3), variation = signed_angle(4, 5), heading = angle(1);
        emit(Field::Deviation, deviation); emit(Field::Variation, variation);
        if (isfinite(heading)) {
            double magnetic = fmod(heading + (isfinite(deviation) ? deviation : 0) + 2 * M_PI, 2 * M_PI);
            emit(Field::HeadingMagnetic, magnetic);
            if (isfinite(variation)) emit(Field::HeadingTrue, fmod(magnetic + variation + 2 * M_PI, 2 * M_PI));
        }
        return true;
    }
    if (eq(type, "ROT")) {
        if (is(2, "A")) emit(Field::RateOfTurn, val(1) * RAD / 60);
        return true;
    }
    if (eq(type, "VHW")) {
        if (is(2, "T")) emit(Field::HeadingTrue, angle(1));
        if (is(4, "M")) emit(Field::HeadingMagnetic, angle(3));
        double s = is(6, "N") ? positive(5) * KNOT : NAN;
        if (!isfinite(s) && is(8, "K")) s = positive(7) / 3.6;
        emit(Field::WaterSpeed, s);
        return true;
    }
    if (eq(type, "VLW")) {
        if (is(2, "N")) emit(Field::Log, positive(1) * 1852);
        if (is(4, "N")) emit(Field::Trip, positive(3) * 1852);
        return true;
    }
    if (eq(type, "DPT")) {
        double depth = positive(1), offset = val(2);
        emit(Field::Depth, depth); emit(Field::DepthOffset, offset);
        if (isfinite(depth) && isfinite(offset) && depth + offset >= 0)
            emit(offset < 0 ? Field::BelowKeel : Field::BelowSurface, depth + offset);
        return true;
    }
    if (eq(type, "DBT") || eq(type, "DBK") || eq(type, "DBS")) {
        double depth = NAN;
        if (is(4, "M")) depth = positive(3);
        if (!isfinite(depth) && is(2, "f")) depth = positive(1) * 0.3048;
        if (!isfinite(depth) && is(6, "F")) depth = positive(5) * 1.8288;
        emit(eq(type, "DBT") ? Field::Depth : eq(type, "DBK") ? Field::BelowKeel : Field::BelowSurface, depth);
        return true;
    }
    if (eq(type, "MWV")) {
        if (!is(5, "A") || (!is(2, "R") && !is(2, "T"))) return true;
        double a = angle(1);
        if (a > M_PI) a -= 2 * M_PI;
        emit(is(2, "R") ? Field::Awa : Field::Twa, a);
        emit(is(2, "R") ? Field::Aws : Field::Tws, speed(val(3), text(4)));
        return true;
    }
    if (eq(type, "VWR") || eq(type, "VWT")) {
        double a = val(1);
        if (!(a >= 0 && a <= 180) || (!is(2, "L") && !is(2, "R"))) return true;
        bool apparent = eq(type, "VWR");
        emit(apparent ? Field::Awa : Field::Twa, a * RAD * (is(2, "L") ? -1 : 1));
        double s = is(4, "N") ? speed(val(3), "N") : NAN;
        if (!isfinite(s) && is(6, "M")) s = speed(val(5), "M");
        if (!isfinite(s) && is(8, "K")) s = speed(val(7), "K");
        emit(apparent ? Field::Aws : Field::Tws, s);
        return true;
    }
    if (eq(type, "MWD")) {
        if (is(2, "T")) emit(Field::Twd, angle(1));
        double s = is(8, "M") ? positive(7) : NAN;
        if (!isfinite(s) && is(6, "N")) s = positive(5) * KNOT;
        emit(Field::Tws, s);
        return true;
    }
    if (eq(type, "VDR")) {
        if (is(2, "T")) emit(Field::CurrentSet, angle(1));
        if (is(6, "N")) emit(Field::CurrentDrift, positive(5) * KNOT);
        return true;
    }
    if (eq(type, "XTE")) {
        if (is(1, "A") && is(2, "A") && is(5, "N") && mode_valid(6) && (is(4, "L") || is(4, "R")))
            emit(Field::Xte, positive(3) * 1852 * (is(4, "L") ? -1 : 1));
        return true;
    }
    if (eq(type, "RMB")) {
        if (!is(1, "A") || !mode_valid(14)) return true;
        if (is(3, "L") || is(3, "R")) emit(Field::Xte, positive(2) * 1852 * (is(3, "L") ? -1 : 1));
        emit(Field::WaypointDistance, positive(10) * 1852);
        emit(Field::WaypointBearing, angle(11));
        emit(Field::WaypointVmg, val(12) * KNOT);
        return true;
    }
    if (eq(type, "BWC") || eq(type, "BWR")) {
        if (!mode_valid(13)) return true;
        if (is(7, "T")) emit(Field::WaypointBearing, angle(6));
        if (is(11, "N")) emit(Field::WaypointDistance, positive(10) * 1852);
        return true;
    }
    if (eq(type, "WCV")) {
        if (is(2, "N") && mode_valid(4)) emit(Field::WaypointVmg, val(1) * KNOT);
        return true;
    }
    if (eq(type, "MTW") || eq(type, "MTA")) {
        if (is(2, "C") && val(1) >= -273.15)
            emit(eq(type, "MTW") ? Field::SeaTemperature : Field::OutsideTemperature, val(1) + 273.15);
        return true;
    }
    if (eq(type, "MMB") || eq(type, "MDA")) {
        double pressure = is(4, "B") ? positive(3) * 100000 : NAN;
        if (!isfinite(pressure) && is(2, "I")) pressure = positive(1) * 3386.389;
        emit(Field::Pressure, pressure);
        if (eq(type, "MDA")) {
            if (is(6, "C") && val(5) >= -273.15) emit(Field::OutsideTemperature, val(5) + 273.15);
            if (is(8, "C") && val(7) >= -273.15) emit(Field::SeaTemperature, val(7) + 273.15);
            if (val(9) >= 0 && val(9) <= 100) emit(Field::Humidity, val(9) / 100);
            if (is(12, "C") && val(11) >= -273.15) emit(Field::Dewpoint, val(11) + 273.15);
            if (is(14, "T")) emit(Field::Twd, angle(13));
            double s = is(20, "M") ? positive(19) : NAN;
            if (!isfinite(s) && is(18, "N")) s = positive(17) * KNOT;
            emit(Field::Tws, s);
        }
        return true;
    }
    if (eq(type, "MHU")) {
        if (val(1) >= 0 && val(1) <= 100) emit(Field::Humidity, val(1) / 100);
        if (is(4, "C") && val(3) >= -273.15) emit(Field::Dewpoint, val(3) + 273.15);
        return true;
    }
    if (eq(type, "RPM")) {
        if (!is(1, "E") || !is(5, "A") || (!is(2, "1") && !is(2, "2"))) return true;
        emit(is(2, "1") ? Field::Rpm : Field::Rpm2, positive(3) / 60);
        if (is(2, "1")) emit(Field::Trim, val(4));
        return true;
    }
    if (eq(type, "RSA")) {
        if (is(2, "A") && fabs(val(1)) <= 180) emit(Field::Rudder, val(1) * RAD);
        return true;
    }
    if (eq(type, "XDR")) {
        bool matched = false;
        for (size_t i = 1; i + 3 < n; i += 4) {
            for (size_t j = 0; j < static_cast<size_t>(Field::Count); ++j) {
                const auto& m = mappings[j];
                if (!eq(f[i + 3], m.path)) continue;
                double v = val(i + 1);
                bool ok = false;
                if (eq(m.unit, "K") && is(i, "C") && is(i + 2, "C") && v >= -273.15) { v += 273.15; ok = true; }
                if (eq(m.unit, "Pa") && is(i, "P") && is(i + 2, "B") && v >= 0) { v *= 100000; ok = true; }
                if (eq(m.unit, "Pa") && is(i, "P") && is(i + 2, "P") && v >= 0) ok = true;
                if (eq(m.unit, "rad") && is(i, "A") && is(i + 2, "D") && fabs(v) <= 360) { v *= RAD; ok = true; }
                if (eq(m.unit, "V") && is(i, "U") && is(i + 2, "V")) ok = true;
                if (eq(m.unit, "A") && is(i, "I") && is(i + 2, "A")) ok = true;
                if (eq(m.unit, "ratio") && is(i, j == static_cast<size_t>(Field::Humidity) ? "H" : "G") &&
                    is(i + 2, "P") && v >= 0 && v <= 100) { v /= 100; ok = true; }
                if (eq(m.unit, "%") && is(i, "G") && is(i + 2, "P") && v >= 0 && v <= 100) ok = true;
                if (ok) { emit(static_cast<Field>(j), v); matched = true; }
                break;
            }
        }
        return matched;
    }
    return false;
}

bool Decoder::ais_sentence(char** f, size_t n) {
    if (n != 7) { ++counters_.bad; return true; }
    unsigned total, part, fill;
    if (!integer(f[1], total, 9) || !total || !integer(f[2], part, total) || !part ||
        !integer(f[6], fill, 5) || (part < total && fill != 0) || strlen(f[4]) > 1 ||
        strlen(f[3]) > 1 || (*f[3] && (*f[3] < '0' || *f[3] > '9')) || !*f[5]) {
        ++counters_.bad; return true;
    }
    size_t length = strlen(f[5]);
    if (total == 1) return ais_payload(f[5], length, fill, eq(f[0] + 2, "VDO"));
    Assembly* slot = nullptr;
    for (auto& a : assemblies_) {
        if (a.used && a.source == source_ && eq(a.talker, f[0]) &&
            a.sequence == *f[3] && a.channel == *f[4]) { slot = &a; break; }
    }
    if (part == 1) {
        // A reused active key is ambiguous (especially blank sequence IDs).
        if (slot) { slot->used = false; ++counters_.bad; return true; }
        if (!slot) for (auto& a : assemblies_) if (!a.used) { slot = &a; break; }
        if (!slot) { ++counters_.bad; return true; }
        *slot = Assembly();
        slot->used = true; slot->source = source_; slot->started = now_;
        strcpy(slot->talker, f[0]); slot->sequence = *f[3]; slot->channel = *f[4];
        slot->total = total; slot->next = 1;
    }
    if (!slot || slot->total != total || slot->next != part ||
        slot->length + length >= sizeof(slot->payload)) {
        if (slot) slot->used = false;
        ++counters_.bad; return true;
    }
    memcpy(slot->payload + slot->length, f[5], length);
    slot->length += length;
    ++slot->next;
    if (part == total) {
        slot->used = false;
        return ais_payload(slot->payload, slot->length, fill, eq(f[0] + 2, "VDO"));
    }
    return true;
}
bool Decoder::ais_payload(const char* payload, size_t size, unsigned fill, bool own) {
    if (!size || size > 767 || size * 6 <= fill) { ++counters_.bad; return true; }
    for (size_t i = 0; i < size; ++i) {
        unsigned char c = payload[i];
        if (!((c >= '0' && c <= 'W') || (c >= '`' && c <= 'w'))) { ++counters_.bad; return true; }
    }
    size_t bits = size * 6 - fill;
    if (fill) {
        unsigned last = static_cast<unsigned char>(payload[size - 1]) - 48;
        if (last > 40) last -= 8;
        if (last & ((1U << fill) - 1)) { ++counters_.bad; return true; }
    }
    auto get = [&](size_t start, size_t count) -> uint32_t {
        uint32_t value = 0;
        for (size_t i = start; i < start + count; ++i) {
            unsigned c = static_cast<unsigned char>(payload[i / 6]) - 48;
            if (c > 40) c -= 8;
            value = (value << 1) | ((c >> (5 - i % 6)) & 1);
        }
        return value;
    };
    auto signed_get = [&](size_t start, size_t count) -> int32_t {
        uint32_t v = get(start, count);
        return (v & (1U << (count - 1))) ? static_cast<int32_t>(v) - static_cast<int32_t>(1U << count) : static_cast<int32_t>(v);
    };
    if (bits < 38) { ++counters_.bad; return true; }
    unsigned type = get(0, 6);
    size_t minimum = 0, lon = 0, lat = 0, sog = 0, cog = 0, name = 0;
    switch (type) {
        case 1: case 2: case 3: minimum = 168; lon = 61; lat = 89; sog = 50; cog = 116; break;
        case 18: minimum = 168; lon = 57; lat = 85; sog = 46; cog = 112; break;
        case 19: minimum = 312; lon = 57; lat = 85; sog = 46; cog = 112; name = 143; break;
        case 5: minimum = 424; name = 112; break;
        case 24:
            if (bits < 40) { ++counters_.bad; return true; }
            if (get(38, 2) != 0) return true; // Part B has no name or position.
            minimum = 160; name = 40; break;
        default: return false;
    }
    if (bits < minimum) { ++counters_.bad; return true; }
    AisReport report;
    report.mmsi = get(8, 30); report.own = own;
    if (!report.mmsi || report.mmsi > 999999999) { ++counters_.bad; return true; }
    if (lon) {
        report.longitude = signed_get(lon, 28) / 600000.0;
        report.latitude = signed_get(lat, 27) / 600000.0;
        report.position = fabs(report.latitude) <= 90 && fabs(report.longitude) <= 180;
        unsigned s = get(sog, 10), c = get(cog, 12);
        report.sog = s == 1023 ? NAN : s / 10.0;
        report.cog = c >= 3600 ? NAN : c / 10.0;
        report.second = (uint8_t)get(type <= 3 ? 137 : 133, 6);
    }
    if (name) {
        static const char alphabet[] = "@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_ !\"#$%&'()*+,-./0123456789:;<=>?";
        for (unsigned i = 0; i < 20; ++i) {
            report.name[i] = alphabet[get(name + i * 6, 6)];
            if (report.name[i] == '@') report.name[i] = ' ';
        }
        for (int i = 19; i >= 0 && report.name[i] == ' '; --i) report.name[i] = 0;
    }
    if (report.position || report.name[0]) {
        sink_.ais(report);
        ++counters_.updates;
    }
    return true;
}
} // namespace nmea0183

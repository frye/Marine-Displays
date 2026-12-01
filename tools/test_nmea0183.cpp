#include "nmea0183.h"
#include "nmea0183_retry.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <string>
#include <vector>

using namespace nmea0183;
static constexpr double RAD = 0.017453292519943295;
static constexpr double KNOT = 1852.0 / 3600;

struct Capture : Sink {
    std::map<Field, double> values;
    std::vector<AisReport> targets;
    std::string time;
    unsigned ais_resets = 0;
    double lat = NAN, lon = NAN;
    void value(Field f, double v) override { values[f] = v; }
    void position(double la, double lo) override { lat = la; lon = lo; }
    void datetime(const char* iso) override { time = iso; }
    void ais(const AisReport& r) override { targets.push_back(r); }
    void ais_reset() override { ++ais_resets; }
    void expect(Field f, double v) {
        if (!values.count(f)) {
            fprintf(stderr, "%s: missing value\n", mapping(f).path);
            exit(EXIT_FAILURE);
        }
        if (fabs(values[f] - v) > 0.00001) {
            fprintf(stderr, "%s: got %.9f expected %.9f\n", mapping(f).path, values[f], v);
            assert(false);
        }
    }
};
static std::string sentence(const std::string& body, char start = '$') {
    unsigned checksum = 0;
    for (unsigned char c : body) checksum ^= c;
    char tail[8];
    snprintf(tail, sizeof(tail), "*%02X\r\n", checksum);
    return start + body + tail;
}
static void raw(Decoder& d, const std::string& bytes, uint32_t now = 100, uint64_t source = 0) {
    d.feed(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), now, source);
}
static void send(Decoder& d, const std::string& body) { raw(d, sentence(body)); }

static void gps_callbacks_and_filter() {
    // Capture above deliberately implements neither optional callback.
    struct GpsCapture : Capture {
        std::vector<uint32_t> sentences, invalid;
        std::vector<uint32_t> positions, value_times, datetime_times;
        std::vector<uint32_t> epochs;
        uint32_t current = 0;
        void gps_sentence(uint32_t timestamp) override {
            current = timestamp;
            sentences.push_back(timestamp);
        }
        void invalid_position(uint32_t timestamp) override { invalid.push_back(timestamp); }
        void position_epoch(uint32_t epoch, bool valid) override {
            if (valid) epochs.push_back(epoch);
        }
        void position(double la, double lo) override {
            positions.push_back(current);
            Capture::position(la, lo);
        }
        void value(Field f, double v) override {
            value_times.push_back(current);
            Capture::value(f, v);
        }
        void datetime(const char* iso) override {
            datetime_times.push_back(current);
            Capture::datetime(iso);
        }
    };
    const std::string rmc = sentence("GNRMC,123519,A,4807.038,N,01131.000,E,22.4,84.4,230394,,,A");
    for (size_t split = 0; split < rmc.size() - 1; ++split) {
        GpsCapture c; Decoder d(c, true);
        raw(d, rmc.substr(0, split), 17);
        assert(c.sentences.empty());
        raw(d, rmc.substr(split), 42);
        assert(c.sentences == std::vector<uint32_t>{42});
        assert(c.positions == std::vector<uint32_t>{42});
        assert(c.epochs == std::vector<uint32_t>{12 * 3600 + 35 * 60 + 19});
        assert(c.datetime_times == std::vector<uint32_t>{42});
        for (uint32_t timestamp : c.value_times) assert(timestamp == 42);
        assert(c.invalid.empty() && d.counters().accepted == 1);
        c.expect(Field::Sog, 22.4 * KNOT);
        c.expect(Field::Cog, 84.4 * RAD);
        raw(d, "ignored noise", 999);
        // Later feed/draining cannot re-age any previously delivered timestamp.
        assert(c.sentences.front() == 42 && c.positions.front() == 42);
    }
    const char* no_fix[] = {
        "GPRMC,123519,V,,,,,,,230394,,,N",
        "GPGGA,123519,,,,,0,00,99.9,,M,,M,,",
        "GNGNS,123519,,,,,NN,00,99.9,,,,",
        "GPGLL,,,,,123519,V,N",
        "GPRMC,123519,A,4807.038,N,01131.000,E,22.4,84.4,230394,,,N",
        "GPGLL,4807.038,N,01131.000,E,123519,A,N"
    };
    GpsCapture c; Decoder d(c, true);
    uint32_t timestamp = 100;
    for (const char* body : no_fix) {
        raw(d, sentence(body), timestamp);
        assert(c.sentences.back() == timestamp && c.invalid.back() == timestamp);
        ++timestamp;
    }
    assert(c.sentences.size() == 6 && c.invalid.size() == 6);
    assert(d.counters().accepted == 6 && d.counters().bad == 0);
    assert(c.values.empty() && c.positions.empty() && c.time.empty());
    raw(d, "noise\r\n$GPRMC,123519,V,,,,,,,230394*00\r\n", 200);
    send(d, "GPRMC,123519,V"); // Checksummed but structurally truncated.
    send(d, "GPZZZ,1,2");
    send(d, "IIVTG,120,T,115,M,10,N,18.52,K,A");
    send(d, "GPHDT,120,T");
    send(d, "GPXDR,G,4,,navigation.gnss.horizontalDilution");
    raw(d, sentence("GPRMC,123519,V,,,,,,,230394,,,N", '!'));
    raw(d, sentence("AIVDM,1,1,,A,15Muq?P0000G?t@E>4p@0?wT0<0u,0", '!'));
    assert(c.sentences.size() == 6 && c.invalid.size() == 6);
    assert(c.targets.empty() && c.values.empty());
    assert(d.counters().accepted == 6 && d.counters().bad == 2);
    // All supported GPS families are communication even without emitted values.
    send(d, "GPGSA,A,1,,,,,,,,,,,,,99.9,99.9,99.9");
    send(d, "GPVTG,,T,,M,,N,,K,N");
    send(d, "GPZDA,123519,23,03,1994,00,00");
    assert(c.sentences.size() == 9 && c.invalid.size() == 6);
    assert(c.time == "1994-03-23T12:35:19Z");
    // Default decoder still decodes non-GPS and supports old sinks unchanged.
    GpsCapture mixed; Decoder legacy(mixed);
    send(legacy, "IIHDT,120,T");
    send(legacy, no_fix[0]);
    mixed.expect(Field::HeadingTrue, 120 * RAD);
    assert(mixed.sentences.size() == 1 && mixed.invalid.size() == 1);
    raw(legacy, sentence("GPRMC,123519,A,9960.000,N,01131.000,E,1,1,230394,,,A"), 250);
    assert(mixed.invalid.size() == 2 && mixed.invalid.back() == 250);
    raw(legacy, sentence("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,10,M,0,M,,"), 1500);
    assert(mixed.epochs.size() == 2 && mixed.epochs[0] == mixed.epochs[1]);
}

static void framing_and_validity() {
    const std::string rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n";
    for (size_t split = 0; split <= rmc.size(); ++split) {
        Capture c; Decoder d(c);
        raw(d, rmc.substr(0, split)); raw(d, rmc.substr(split));
        c.expect(Field::Sog, 22.4 * KNOT);
        c.expect(Field::Cog, 84.4 * RAD);
        c.expect(Field::Variation, -3.1 * RAD);
        assert(fabs(c.lat - 48.1173) < 0.00001 && fabs(c.lon - 11.5166666667) < 0.00001);
        assert(c.time == "1994-03-23T12:35:19Z");
        assert(d.counters().accepted == 1 && d.counters().bad == 0);
    }
    Capture c; Decoder d(c);
    raw(d, "$GPHDT,42,T*00\r\n$GPHDT,1,T\r\n");
    assert(c.values.empty() && d.counters().bad == 2);
    raw(d, "$" + std::string(800, 'x'));
    raw(d, sentence("HEHDT,123,T") + sentence("IIMTW,20,C"));
    c.expect(Field::HeadingTrue, 123 * RAD); c.expect(Field::SeaTemperature, 293.15);
    unsigned updates = d.counters().updates;
    send(d, "GNRMC,123519,V,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W");
    send(d, "GPGGA,123519,4807.038,N,01131.000,E,0,08,0.9,545.4,M,46.9,M,,");
    send(d, "IIMWV,30,R,10,N,V"); send(d, "IIHDT,nan,T"); send(d, "IIHDT,361,T");
    send(d, "IIMTW,-274,C"); send(d, "GPGLL,9060,N,18001,E,123519,A");
    send(d, "GPZDA,123560,31,02,2024,00,00");
    assert(d.counters().updates == updates);
    send(d, "GPZZZ,1,2,3");
    assert(d.counters().unsupported == 1);
    d.reset();
    raw(d, "$IIHDT,100"); d.reset(); raw(d, ",T*00\n");
    assert(d.counters().updates == updates);
    raw(d, "$IIHDT,100"); d.end_datagram();
    raw(d, ",T*00\n"); d.end_datagram();
    assert(d.counters().updates == updates);
    std::string packet = sentence("IIHDT,77,T");
    packet.resize(packet.size() - 2);
    raw(d, packet, 100, 123); d.end_datagram();
    c.expect(Field::HeadingTrue, 77 * RAD);
}
static void measurements() {
    Capture c; Decoder d(c);
    send(d, "GNGGA,123519,3450.000,S,05830.000,W,1,08,0.9,12.3,M,0,M,,");
    assert(fabs(c.lat + 34.8333333333) < 0.00001 && c.lon == -58.5);
    c.expect(Field::Altitude, 12.3); c.expect(Field::Satellites, 8); c.expect(Field::Hdop, 0.9);
    send(d, "GNGNS,123519,3450.000,S,05830.000,W,AN,09,1.2,15.2,0,,");
    c.expect(Field::Altitude, 15.2);
    send(d, "GPGSA,A,3,04,05,,,,,,,,,,,1.8,1.0,1.5");
    c.expect(Field::Hdop, 1.0);
    send(d, "GPZDA,000001,29,02,2024,00,00"); assert(c.time == "2024-02-29T00:00:01Z");
    send(d, "GPZDA,000001,29,02,2023,00,00"); assert(c.time == "2024-02-29T00:00:01Z");
    send(d, "IIVTG,120,T,115,M,10,N,18.52,K,A");
    c.expect(Field::Cog, 120 * RAD); c.expect(Field::CogMagnetic, 115 * RAD); c.expect(Field::Sog, 10 * KNOT);
    send(d, "IIHDG,100,2,E,5,W");
    c.expect(Field::HeadingMagnetic, 102 * RAD); c.expect(Field::HeadingTrue, 97 * RAD);
    send(d, "IIROT,-60,A"); c.expect(Field::RateOfTurn, -RAD);
    send(d, "IIVHW,90,T,85,M,4,N,7.408,K");
    c.expect(Field::WaterSpeed, 4 * KNOT); c.expect(Field::HeadingTrue, 90 * RAD);
    send(d, "IIVLW,12.5,N,2.1,N"); c.expect(Field::Log, 12.5 * 1852); c.expect(Field::Trip, 2.1 * 1852);
    send(d, "IIDPT,12.5,-1.5,50");
    c.expect(Field::Depth, 12.5); c.expect(Field::DepthOffset, -1.5); c.expect(Field::BelowKeel, 11);
    send(d, "IIDPT,12.5,0.5,50"); c.expect(Field::BelowSurface, 13);
    c.expect(Field::BelowKeel, 11); // Positive offset must not become "below keel".
    send(d, "IIDBT,32.8084,f,10,M,5.4681,F"); c.expect(Field::Depth, 10);
    send(d, "IIDBK,20,f,,M,,F"); c.expect(Field::BelowKeel, 6.096);
    send(d, "IIDBS,,f,13.2,M,,F"); c.expect(Field::BelowSurface, 13.2);
    send(d, "IIMWV,315,R,10,N,A"); c.expect(Field::Awa, -45 * RAD); c.expect(Field::Aws, 10 * KNOT);
    send(d, "IIMWV,45,T,36,K,A"); c.expect(Field::Twa, 45 * RAD); c.expect(Field::Tws, 10);
    send(d, "IIVWR,30,L,12,N,6.17,M,22.2,K"); c.expect(Field::Awa, -30 * RAD);
    send(d, "IIVWT,60,R,14,N,7.2,M,26,K"); c.expect(Field::Twa, 60 * RAD);
    send(d, "IIMWD,250,T,245,M,10,N,5.1,M"); c.expect(Field::Twd, 250 * RAD); c.expect(Field::Tws, 5.1);
    send(d, "IIVDR,180,T,175,M,1.2,N"); c.expect(Field::CurrentSet, M_PI); c.expect(Field::CurrentDrift, 1.2 * KNOT);
    send(d, "IIXTE,A,A,0.5,L,N,A"); c.expect(Field::Xte, -926);
    send(d, "GPRMB,A,0.1,R,ORIGIN,DEST,4917.16,N,12310.64,W,2.5,135,6,A,A");
    c.expect(Field::Xte, 185.2); c.expect(Field::WaypointDistance, 4630);
    c.expect(Field::WaypointBearing, 135 * RAD); c.expect(Field::WaypointVmg, 6 * KNOT);
    send(d, "GPBWC,123519,4917.16,N,12310.64,W,140,T,135,M,3,N,DEST,A");
    c.expect(Field::WaypointDistance, 5556); c.expect(Field::WaypointBearing, 140 * RAD);
    send(d, "GPWCV,-2,N,DEST,A"); c.expect(Field::WaypointVmg, -2 * KNOT);
    send(d, "IIMTA,25,C"); c.expect(Field::OutsideTemperature, 298.15);
    send(d, "IIMMB,29.9,I,1.013,B"); c.expect(Field::Pressure, 101300);
    send(d, "IIMDA,29.9,I,1.01,B,20,C,18,C,65,50,12,C,270,T,265,M,12,N,6,M");
    c.expect(Field::Pressure, 101000); c.expect(Field::SeaTemperature, 291.15);
    c.expect(Field::OutsideTemperature, 293.15); c.expect(Field::Humidity, 0.65);
    c.expect(Field::Dewpoint, 285.15); c.expect(Field::Twd, 270 * RAD); c.expect(Field::Tws, 6);
    send(d, "IIMHU,70,50,11,C"); c.expect(Field::Humidity, 0.7); c.expect(Field::Dewpoint, 284.15);
    send(d, "IIRPM,E,1,1800,25,A"); c.expect(Field::Rpm, 30); c.expect(Field::Trim, 25);
    send(d, "IIRPM,E,2,2400,,A"); c.expect(Field::Rpm2, 40);
    send(d, "IIRSA,-15,A,,V"); c.expect(Field::Rudder, -15 * RAD);
    send(d, "IIXDR,A,-12,D,navigation.attitude.roll,C,80,C,propulsion.main.coolantTemperature");
    c.expect(Field::Roll, -12 * RAD); c.expect(Field::CoolantTemperature, 353.15);
    send(d, "IIXDR,U,12.7,V,electrical.batteries.0.voltage,P,3,B,propulsion.main.oilPressure");
    c.expect(Field::BatteryVoltage, 12.7); c.expect(Field::OilPressure, 300000);
    send(d, "IIXDR,G,75,P,tanks.fuel.0.currentLevel");
    c.expect(Field::FuelLevel, 0.75);
    send(d, "IIXDR,P,2.5,B,propulsion.starboard.oilPressure,C,90,C,propulsion.starboard.coolantTemperature");
    c.expect(Field::Engine2OilPressure, 250000); c.expect(Field::Engine2CoolantTemperature, 363.15);
    send(d, "IIXDR,G,50,P,propulsion.main.engineLoad");
    c.expect(Field::EngineLoad, 50);
    auto updates = d.counters().updates;
    send(d, "IIXDR,C,99,C,TEMP1,U,99,V,BATTERY1");
    send(d, "IIXDR,C,12,V,propulsion.main.oilPressure");
    send(d, "IIXDR,H,99,P,tanks.fuel.0.currentLevel");
    assert(d.counters().updates == updates && d.counters().unsupported == 3);
    // Both adapters' conversion contracts: radians in SK, degrees in N2K.
    const auto& heading = mapping(Field::HeadingTrue);
    assert(heading.n2k == 30 && std::string(heading.unit) == "rad");
    assert(fabs(90 * RAD * heading.n2k_scale - 90) < 0.00001);
    assert(mapping(Field::Rpm).n2k == 1 && mapping(Field::Rpm2).n2k == 100);
}
static void alternate_units() {
    struct Case { const char* body; Field field; double expected; };
    const Case cases[] = {
        {"GPVTG,,T,,M,,N,18.52,K,A", Field::Sog, 18.52 / 3.6},
        {"IIVHW,,T,,M,-1,N,7.2,K", Field::WaterSpeed, 2},
        {"IIMWD,250,T,245,M,10,N,,M", Field::Tws, 10 * KNOT},
        {"IIMMB,29.9,I,,B", Field::Pressure, 29.9 * 3386.389},
        {"IIMDA,29.9,I,,B,20,C,18,C,65,50,12,C,270,T,265,M,12,N,,M", Field::Pressure, 29.9 * 3386.389},
        {"IIMDA,29.9,I,,B,20,C,18,C,65,50,12,C,270,T,265,M,12,N,,M", Field::Tws, 12 * KNOT},
        {"GPVTG,,T,,M,0,N,18.52,K,A", Field::Sog, 0},
        {"IIMWD,250,T,245,M,10,N,0,M", Field::Tws, 0},
        {"IIMMB,29.9,I,1.013,B", Field::Pressure, 101300}
    };
    for (const auto& test : cases) {
        Capture c; Decoder d(c);
        send(d, test.body);
        c.expect(test.field, test.expected);
    }
    Capture c; Decoder d(c);
    send(d, "GPVTG,,T,,M,,N,18.52,M,A");
    send(d, "IIMMB,29.9,X,,B");
    assert(c.values.empty());
}
static void reconnect_timer() {
    RetryTimer retry;
    assert(!retry.waiting(0x80000000U));
    retry.schedule(0xfffffff0U, 5000);
    assert(retry.waiting(0xfffffff1U));
    assert(retry.waiting(0x00001377U));
    assert(!retry.waiting(0x00001378U));
    assert(!retry.waiting(0x80001378U));
    retry.schedule(100, 1000);
    assert(retry.waiting(1099));
    retry.reset();
    assert(!retry.waiting(1099));
}
static std::string ais_payload(unsigned type, bool unavailable = false) {
    size_t size = type == 5 ? 424 : type == 19 ? 312 : type == 24 ? 160 : 168;
    std::vector<unsigned> bits((size + 5) / 6 * 6);
    auto put = [&](size_t start, size_t count, uint32_t value) {
        for (size_t i = 0; i < count; ++i) bits[start + i] = (value >> (count - i - 1)) & 1;
    };
    put(0, 6, type); put(8, 30, 123456789);
    if (type <= 3 || type == 18 || type == 19) {
        bool a = type <= 3;
        put(a ? 50 : 46, 10, unavailable ? 1023 : 72);
        put(a ? 61 : 57, 28, static_cast<uint32_t>(unavailable ? 181 * 600000 : -10 * 600000));
        put(a ? 89 : 85, 27, unavailable ? 91 * 600000 : 50 * 600000);
        put(a ? 116 : 112, 12, unavailable ? 3600 : 1234);
        put(a ? 137 : 133, 6, 42);
    }
    if (type == 5 || type == 19 || type == 24) {
        size_t start = type == 5 ? 112 : type == 19 ? 143 : 40;
        put(start, 6, 20); put(start + 6, 6, 5); put(start + 12, 6, 19); put(start + 18, 6, 20); // TEST
    }
    std::string payload;
    for (size_t i = 0; i < bits.size(); i += 6) {
        unsigned value = 0;
        for (size_t j = 0; j < 6; ++j) value = value * 2 + bits[i + j];
        payload += static_cast<char>(value + (value < 40 ? 48 : 56));
    }
    return payload;
}
static void ais() {
    Capture c; Decoder d(c);
    d.reset();
    assert(c.ais_resets == 1);
    for (unsigned type : {1U, 2U, 3U, 18U, 19U, 24U}) {
        std::string p = ais_payload(type);
        raw(d, sentence("AIVDM,1,1,,A," + p + (type == 24 ? ",2" : ",0"), '!'));
        const auto& r = c.targets.back();
        assert(r.mmsi == 123456789 && !r.own);
        if (type != 24) {
            assert(r.position && r.latitude == 50 && r.longitude == -10);
            assert(fabs(r.cog - 123.4) < 0.001 && r.sog == 7.2);
            assert(r.second == 42);
        }
        if (type == 19 || type == 24) assert(std::string(r.name) == "TEST");
    }
    assert(c.targets.size() == 6);
    raw(d, sentence("AIVDO,1,1,,B," + ais_payload(18) + ",0", '!'));
    assert(c.targets.back().own);
    size_t count = c.targets.size();
    raw(d, sentence("AIVDM,1,1,,A," + ais_payload(1, true) + ",0", '!'));
    assert(c.targets.size() == count);
    const std::string p = ais_payload(5), first = sentence("AIVDM,2,1,1,A," + p.substr(0, 40) + ",0", '!'),
                      second = sentence("AIVDM,2,2,1,A," + p.substr(40) + ",2", '!');
    raw(d, first, 100, 1); raw(d, second, 200, 2); // Different UDP source cannot complete.
    assert(c.targets.size() == count);
    raw(d, second, 201, 1);
    assert(c.targets.size() == count + 1 && std::string(c.targets.back().name) == "TEST");
    d.reset(); count = c.targets.size();
    raw(d, first, 300); raw(d, second, 5400); // Expired assembly.
    assert(c.targets.size() == count);
    raw(d, first, 6000); d.reset(); raw(d, second, 6001); // Reconnect.
    assert(c.targets.size() == count);
    raw(d, first, 7000); raw(d, first, 7001); raw(d, second, 7002); // Ambiguous reused sequence.
    assert(c.targets.size() == count);
    raw(d, sentence("AIVDM,1,1,,A,!!!!,0", '!'));
    raw(d, sentence("AIVDM,1,1,,A,1,0", '!'));
    assert(c.targets.size() == count && d.counters().bad > 0);
}
static void noise_recovery() {
    Capture c; Decoder d(c);
    uint32_t random = 17;
    uint8_t bytes[97];
    for (unsigned batch = 0; batch < 10000; ++batch) {
        for (auto& b : bytes) {
            random = random * 1664525U + 1013904223U;
            b = static_cast<uint8_t>(random >> 24);
        }
        d.feed(bytes, sizeof(bytes), batch);
        if (batch % 7 == 0) d.end_datagram();
    }
    send(d, "IIHDT,123,T");
    c.expect(Field::HeadingTrue, 123 * RAD);
}
int main() {
    framing_and_validity(); gps_callbacks_and_filter(); measurements(); alternate_units(); reconnect_timer(); ais(); noise_recovery();
    uint16_t port = 0;
    for (const char* text : {"", "0", "-1", "65536", "123abc", "1.5", " 80", "999999999999999"})
        assert(!parse_port(text, port));
    assert(parse_port("65535", port) && port == 65535);
    uint8_t mode = 99;
    assert(parse_source("tcp0183", true, mode) && mode == 1);
    assert(parse_source("udp0183", false, mode) && mode == 2);
    assert(parse_source("can", true, mode) && mode == 0);
    assert(parse_source("wifi", true, mode) && mode == 0);
    assert(parse_source("sk", false, mode) && mode == 0);
    assert(!parse_source("sk", true, mode) && !parse_source("can", false, mode));
    assert(!parse_source("wifi", false, mode) && !parse_source("invalid", true, mode));
    assert(valid_host("remote.rdsensing.com") && valid_host("192.168.4.1") && valid_host("gateway.local."));
    for (const char* text : {"", ".host", "a..b", "-host", "host-", "tcp://host", "host:10110", "a/b", "a b"})
        assert(!valid_host(text));
    puts("NMEA0183 framing, sentence mappings, validity, AIS assembly and port tests passed");
}

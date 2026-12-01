#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nmea0183 {

// Values use SI units (angles in radians, position in degrees).
enum class Field {
    Rpm, Rpm2, Trim, HeadingMagnetic, HeadingTrue, Deviation, Variation,
    RateOfTurn, Latitude, Longitude, Cog, CogMagnetic, Sog, Altitude,
    Satellites, Hdop, Xte, WaypointDistance, WaypointBearing, WaypointVmg,
    WaterSpeed, GroundSpeed, Log, Trip, Depth, DepthOffset, BelowKeel,
    BelowSurface, Aws, Awa, Tws, Twa, Twd, CurrentSet, CurrentDrift,
    SeaTemperature, OutsideTemperature, Humidity, Pressure, Dewpoint,
    Rudder, Pitch, Roll, Yaw, OilPressure, OilTemperature,
    CoolantTemperature, ExhaustTemperature, BoostPressure, AlternatorVoltage,
    BatteryVoltage, BatteryCurrent, BatteryTemperature,
    BatterySoc, Battery2Voltage, Battery2Current, InsideTemperature,
    CabinTemperature, FridgeTemperature, FreezerTemperature, HeatingTemperature,
    FuelLevel, FreshwaterLevel, WastewaterLevel, BlackwaterLevel,
    Engine2OilPressure, Engine2OilTemperature, Engine2CoolantTemperature,
    Engine2AlternatorVoltage, Engine2ExhaustTemperature, TransmissionOilPressure,
    TransmissionOilTemperature, EngineLoad, EngineTorque,
    Count
};

struct Mapping {
    const char* path;
    const char* unit;
    const char* label;
    uint16_t n2k;       // Existing display field ID; zero = no equivalent.
    double n2k_scale;
};
const Mapping& mapping(Field field);
bool parse_port(const char* text, uint16_t& port);
bool parse_source(const char* text, bool n2k, uint8_t& mode);
bool valid_host(const char* text);

struct AisReport {
    uint32_t mmsi = 0;
    bool own = false;
    bool position = false;
    double latitude = 0, longitude = 0;
    double cog = 0, sog = 0; // degrees true, knots; NAN if unavailable
    uint8_t second = 60; // UTC second, 60-63 indicate unavailable/special status
    char name[21] = {};
};

class Sink {
public:
    virtual ~Sink() = default;
    virtual void value(Field, double) = 0;
    virtual void position(double latitude, double longitude) = 0;
    virtual void datetime(const char* iso8601) = 0;
    virtual void ais(const AisReport&) = 0;
    virtual void ais_reset() {}
    // Checksummed, structurally supported GNSS sentence, including no-fix.
    // Called before its updates; timestamp is the completing feed() timestamp.
    virtual void gps_sentence(uint32_t timestamp) { (void)timestamp; }
    virtual void invalid_position(uint32_t timestamp) { (void)timestamp; }
    // Seconds since midnight identify a position sentence's GNSS epoch.
    virtual void position_epoch(uint32_t seconds, bool valid) { (void)seconds; (void)valid; }
};

struct Counters {
    uint32_t accepted = 0;
    uint32_t bad = 0;
    uint32_t unsupported = 0;
    uint32_t updates = 0;
};

class Decoder {
public:
    // gps_only admits GP/GN/GL/GA/GB/BD/GQ/GI RMC/GGA/GNS/GLL/GSA/ZDA/VTG
    // only; filtered sentences cannot emit updates or assemble AIS payloads.
    explicit Decoder(Sink& sink, bool gps_only = false) : sink_(sink), gps_only_(gps_only) {}
    void reset();
    void feed(const uint8_t* bytes, size_t size, uint32_t now, uint64_t source = 0);
    // UDP sentence framing never carries across packet boundaries.
    void end_datagram();
    const Counters& counters() const { return counters_; }

private:
    struct Assembly {
        bool used = false;
        uint64_t source = 0;
        uint32_t started = 0;
        char talker[6] = {};
        char sequence = 0, channel = 0;
        unsigned total = 0, next = 0;
        size_t length = 0;
        char payload[768] = {};
    } assemblies_[4];
    Sink& sink_;
    bool gps_only_;
    Counters counters_;
    char line_[512] = {};
    size_t length_ = 0;
    uint32_t now_ = 0;
    uint64_t source_ = 0;
    bool collecting_ = false;
    void finish();
    bool sentence(char** fields, size_t count);
    bool ais_sentence(char** fields, size_t count);
    bool ais_payload(const char* payload, size_t size, unsigned fill, bool own);
    void emit(Field field, double value);
    void nav_position(const char* lat, const char* ns, const char* lon, const char* ew);
    void nav_epoch(const char* time);
    void utc(const char* time, int year, int month, int day);
};

} // namespace nmea0183

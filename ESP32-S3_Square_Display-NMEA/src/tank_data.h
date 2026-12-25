#pragma once
// tank_data.h — tank levels from PGN 127505, kept per fluid type and instance.
//
// The usual data fields hold one tank per fluid type (two with the "2"
// fields), so two black water tanks with any instance numbers would end up in
// the same field. The Tanks screen reads this table instead, with a source
// such as "tank:5:1" (fluid type 5 = black water, instance 1).
//
// Each tank also keeps a 24 hour history (one sample every 5 minutes, in RAM
// only) for the tank detail view.

#include <Arduino.h>
#include <stdint.h>
#include "tank_palette.h"

#define TANK_STALE_MS      30000UL                // mark the last reading stale after this
#define TANK_HIST_LEN      288                    // 24 h of samples
#define TANK_HIST_STEP_MS  (5UL * 60UL * 1000UL)  // one sample every 5 minutes
#define TANK_HIST_NONE     255                    // no data in that sample
#define TANK_MAX_SEEN      12                     // different tanks remembered

// Fluid types, as in PGN 127505
#define TANK_FUEL        0
#define TANK_WATER       1
#define TANK_GRAY        2
#define TANK_LIVEWELL    3
#define TANK_OIL         4
#define TANK_BLACK       5
#define TANK_GASOLINE    6
#define TANK_TYPE_COUNT  7

typedef struct {
    uint8_t  type, inst;
    float    level;        // 0-1, NAN if none
    float    capacity_m3;  // NAN if the tank doesn't send it
    uint32_t age_ms;       // age of live data, UINT32_MAX if no live timestamp
    uint32_t reset_id;     // changes when the device-wide readings/history are reset
} TankReading;

// Restore the last saved readings as stale before starting NMEA input.
void tank_data_load();

// From the NMEA 2000 task. level 0-1 and capacity in m3, NAN if not sent.
void tank_data_note(uint8_t type, uint8_t inst, float level, float capacity_m3);

// "tank:<type>:<instance>" <-> type and instance
bool   tank_parse_path(const char* path, uint8_t* type, uint8_t* inst);
String tank_make_path(uint8_t type, uint8_t inst);

// Latest reading for a source. False if the path isn't a tank source.
bool tank_data_get(const char* path, TankReading* out);

// History for a source, oldest first, in % (TANK_HIST_NONE = no data).
// Returns the number of samples written (0 if the tank hasn't been seen).
int tank_data_history(const char* path, uint8_t* out, int max);

// Checkpoints changed readings and takes history samples; call from loop().
void tank_data_service();

// Clear saved and in-memory readings/history without removing tank settings.
bool tank_data_reset();

// Tanks heard on the bus or restored from storage. Returns how many were written.
int tank_data_seen(uint8_t* types, uint8_t* insts, int max);

const char* tank_type_name(uint8_t type);    // "Black water"
const char* tank_type_short(uint8_t type);   // "BLACK", for a column label
bool        tank_type_warns_high(uint8_t type);

// Tank names for a Tanks screen, kept in NVS. "" = use the default name.
const char* tank_name_get(int screen, int slot);
void        tank_names_set(int screen, const String names[6]);
// Full / empty level per tank in % (0 = default for the fluid), kept in NVS.
uint8_t     tank_alarm_get(int screen, int slot);
void        tank_alarms_set(int screen, const uint8_t levels[6]);
TankPalette tank_palette_get(int screen);
bool        tank_palette_set(int screen, const TankPalette& palette);
// Name to show: the user's name, or e.g. "BLACK 2"
String      tank_display_name(int screen, int slot, const char* path);

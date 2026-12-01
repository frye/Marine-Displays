#pragma once

#include "nmea2000_config.h"

bool gps_navigation_enabled();
void gps_navigation_start();
void gps_navigation_poll();
const char* gps_navigation_warning();
bool gps_navigation_waiting_fallback();
String gps_navigation_status();

void gps_primary_position(double latitude, double longitude,
                          bool epoch_valid = false, uint32_t epoch = 0);
void gps_primary_invalid();
void gps_primary_field(N2kField field, double value);
void gps_primary_datetime(const char* iso);

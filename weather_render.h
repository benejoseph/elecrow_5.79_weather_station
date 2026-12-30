#ifndef WEATHER_RENDER_H
#define WEATHER_RENDER_H

#include <stddef.h>
#include <stdint.h>
#include "weather_types.h"

#define DISPLAY_W 792
#define DISPLAY_H 272

struct LocalTimeParts {
    int year;
    int month;   // 1..12
    int day;     // 1..31
    int hour;    // 0..23
    int minute;  // 0..59
};

typedef LocalTimeParts (*LocalTimeCallback)(int64_t epochUtc);

// Single shared time formatter used across display and serial output.
// - hourOnly == false: "HH:MM" (24h) or "H:MM AM/PM" (12h)
// - hourOnly == true:  "HHh"   (24h) or "Ha"/"Hp"    (12h)
void formatClockTime(char *outBuf, size_t outSize, int hour24, int minute,
                     TimeFormat fmt, bool hourOnly = false);

// Renders the complete weather dashboard (current conditions + 16h temperature
// and precipitation/probability plots) into the active Paint image buffer.
void renderWeatherDashboard(const WeatherData &data, LocalTimeCallback toLocal,
                            UnitSystem units = UNIT_METRIC,
                            TimeFormat timeFormat = TIME_FORMAT_24H);

// Renders the alternate main view: current conditions on the left, and a
// 3-column forecast summary (e.g. Today, Tonight, Tomorrow) with big icons.
void renderWeatherSummary(const WeatherData &data, LocalTimeCallback toLocal,
                          UnitSystem units = UNIT_METRIC,
                          TimeFormat timeFormat = TIME_FORMAT_24H);

// Renders the top-level menu as a horizontal row of square tiles.
void renderMainMenu(const MenuViewState &state, const WeatherData &data);

// Renders the Units submenu (Metric vs Imperial).
void renderUnitsMenu(const MenuViewState &state);

// Renders the Location selector submenu (up to MAX_LOCATIONS horizontal squares).
void renderLocationScreen(const MenuViewState &state, const WeatherData &data);

// Renders the Setup submenu (WiFi & Location Serial setup instructions).
void renderSetupScreen(const MenuViewState &state);

// Renders a clean status/loading screen (e.g., fetching a newly selected city).
void renderStatusScreen(const char *title, const char *detail);

// Renders a clean error message screen (e.g., WiFi failure, API failure).
void renderErrorScreen(const char *title, const char *detail, const char *hint);

#endif // WEATHER_RENDER_H

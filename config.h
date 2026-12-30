#ifndef WEATHER_CONFIG_H
#define WEATHER_CONFIG_H

#include "weather_types.h"

// =============================================================================
// User Configuration - edit these values before flashing
// =============================================================================

// WiFi credentials are stored in non-volatile storage (NVS) and configured
// via the Web Setup form or USB Serial (115200 baud) in Menu -> Setup
// (or automatically when WiFi is unconfigured / fails to connect).

// Open WiFi access point SSID created when Setup runs without a network connection
#define SETUP_AP_SSID       "WeatherStation-Setup"

// Up to MAX_LOCATIONS (5) US locations selectable from the Location menu
// Format: { "City, ST", latitude, longitude, "POSIX_TZ" }
static const ConfiguredLocation CONFIGURED_LOCATIONS[] = {
    { "New York, NY",    40.7128,  -74.0060, "EST5EDT,M3.2.0,M11.1.0" },
    { "Los Angeles, CA", 34.0522, -118.2437, "PST8PDT,M3.2.0,M11.1.0" },
    { "Chicago, IL",     41.8781,  -87.6298, "CST6CDT,M3.2.0,M11.1.0" },
    { "San Francisco, CA", 37.7749, -122.4194, "PST8PDT,M3.2.0,M11.1.0" },
    { "Phoenix, AZ",     33.4484, -112.0740, "MST7" }
};

static const int CONFIGURED_LOCATION_RAW_COUNT =
    static_cast<int>(sizeof(CONFIGURED_LOCATIONS) / sizeof(CONFIGURED_LOCATIONS[0]));
static const int CONFIGURED_LOCATION_COUNT =
    (CONFIGURED_LOCATION_RAW_COUNT > MAX_LOCATIONS) ? MAX_LOCATIONS : CONFIGURED_LOCATION_RAW_COUNT;

// api.weather.gov requires a descriptive User-Agent with contact info
// Format: "(AppName, contact@example.com)"
#define WEATHER_USER_AGENT  "(ESP32-EInk-Weather, you@example.com)"

// Fallback POSIX timezone string if none is provided by the active location
#define TIMEZONE_POSIX      "PST8PDT,M3.2.0,M11.1.0"

// How often to wake, fetch weather, refresh display, and sleep (minutes)
#define REFRESH_INTERVAL_MIN 30

// WiFi and network timeouts
#define WIFI_TIMEOUT_MS      20000
#define HTTP_TIMEOUT_MS      15000
#define NTP_TIMEOUT_MS       10000

// E-ink display power enable pin on the 5.79" ESP32-S3 board
#define EPD_POWER_PIN        7

// Onboard buttons & rocker switch (Elecrow CrowPanel 5.79" ESP32-S3, active-LOW)
#define BTN_MENU_PIN         2   // Top button (Menu / Select)
#define BTN_EXIT_PIN         1   // Bottom button (Exit / Back)
#define BTN_ROCKER_LEFT      6   // Middle rocker up/left
#define BTN_ROCKER_RIGHT     4   // Middle rocker down/right
#define BTN_ROCKER_PRESS     5   // Middle rocker press (also acts as Select)

// Auto-return to Home weather screen and deep-sleep after inactivity in menus
#define MENU_TIMEOUT_MS      120000
// Longer inactivity timeout while in Setup mode (Web + Serial setup, 5 minutes)
#define SETUP_TIMEOUT_MS     300000

#endif // WEATHER_CONFIG_H

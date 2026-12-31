#ifndef WEATHER_TYPES_H
#define WEATHER_TYPES_H

#include <stdint.h>

#define FORECAST_HOURS 16
#define TEMP_OUTLOOK_HOURS 24
#define MAX_PRECIP_BLOCKS 16
#define MAX_SUMMARY_PERIODS 3
#define MAX_STATIONS 5
#define MAX_SERIES_ITEMS 96
#define MAX_LOCATIONS 5

enum HomeView {
    HOME_VIEW_PLOTS = 0,
    HOME_VIEW_SUMMARY = 1
};

enum WeatherIconKind {
    ICON_UNKNOWN = 0,
    ICON_SUNNY,
    ICON_CLEAR_NIGHT,
    ICON_PARTLY_CLOUDY_DAY,
    ICON_PARTLY_CLOUDY_NIGHT,
    ICON_CLOUDY,
    ICON_RAIN,
    ICON_SHOWERS,
    ICON_THUNDER,
    ICON_SNOW,
    ICON_FOG,
    ICON_WIND
};

struct ForecastPeriod {
    bool valid;
    bool isDaytime;
    int64_t startUtc;
    int64_t endUtc;
    char name[24];
    char shortForecast[64];
    WeatherIconKind iconKind;
    bool hasTemp;
    float tempC;
    bool hasPop;
    float popPct;
    bool hasPrecip;
    float precipMm;
    bool hasWind;
    float windMinKmh;
    float windMaxKmh;
    char windDir[8];
};

struct PrecipBlock {
    int64_t startUtc;  // Start of NWS interval (UTC epoch seconds)
    int64_t endUtc;    // End of NWS interval (UTC epoch seconds)
    float totalMm;     // Total precipitation over the full interval (mm)
};

struct ConfiguredLocation {
    const char *label;   // e.g., "Seattle, WA"
    double lat;
    double lon;
    const char *tzPosix; // e.g., "PST8PDT,M3.2.0,M11.1.0"
};

struct EditableLocation {
    char label[32];
    double lat;
    double lon;
    char tzPosix[40];
};

enum UnitSystem {
    UNIT_METRIC = 0,   // Celsius, mm, km/h
    UNIT_IMPERIAL = 1  // Fahrenheit, in, mph
};

enum TimeFormat {
    TIME_FORMAT_24H = 0, // 24-hour clock (e.g., 15:30, 00h..23h)
    TIME_FORMAT_12H = 1  // 12-hour clock (e.g., 3:30 PM, 12a..11p)
};

enum ScreenId {
    SCREEN_HOME = 0,
    SCREEN_MENU,
    SCREEN_UNITS,
    SCREEN_LOCATION,
    SCREEN_SETUP
};

enum MainMenuItem {
    MENU_ITEM_TIME = 0,
    MENU_ITEM_UNITS,
    MENU_ITEM_LOCATION,
    MENU_ITEM_SETUP,
    MENU_ITEM_COUNT
};

enum ButtonEvent {
    BTN_NONE = 0,
    BTN_MENU,
    BTN_EXIT,
    BTN_LEFT,
    BTN_RIGHT,
    BTN_PRESS
};

struct WeatherLocation {
    char forecastGridUrl[128];
    char forecastUrl[128];
    char stationsUrl[128];
    char stationId[16];
    char candidateStations[MAX_STATIONS][16];
    int candidateStationCount;
    char city[40];
    char state[16];
    char timeZone[48];
    bool valid;
};

struct CurrentConditions {
    bool valid;
    bool hasTemp;
    float tempC;
    bool hasHumidity;
    float humidityPct;
    bool hasWindSpeed;
    float windKmh;
    bool hasWindDir;
    float windDeg;
    bool hasPrecipLastHour;
    float precipLastHourMm;
    char description[64];
    int64_t timestampUtc;
};

struct TimeSeriesEntry {
    int64_t startUtc;
    int64_t durationSec;
    float value;
    bool isNull;
};

struct HourlyPoint {
    int64_t hourUtc;       // Start of the forecast hour (UTC epoch seconds)
    bool hasTemp;
    float tempC;
    float precipMm;        // Total precipitation expected during this hour (mm)
    bool hasPop;
    float popPct;          // Probability of precipitation (%)
};

struct WeatherData {
    WeatherLocation location;
    CurrentConditions current;
    HourlyPoint hourly[FORECAST_HOURS];
    int64_t updatedUtc;
    bool gridValid;
    bool has24hTempRange;
    float temp24hLowC;
    float temp24hHighC;
    bool hasPrecipData;
    bool precipIsMultiHour;
    PrecipBlock precipBlocks[MAX_PRECIP_BLOCKS];
    int precipBlockCount;
    float totalPrecipMm;
    float maxPopPct;
    bool hasPopData;
    ForecastPeriod summaryPeriods[MAX_SUMMARY_PERIODS];
    int summaryPeriodCount;
};

struct MenuViewState {
    int selectedMain;       // 0..MENU_ITEM_COUNT-1
    int selectedUnit;       // UnitSystem being highlighted in Units submenu
    UnitSystem activeUnits; // Currently saved UnitSystem
    TimeFormat activeTimeFormat; // Currently saved TimeFormat (24h or 12h)
    int selectedLocation;   // 0..locationCount-1 highlighted in Location submenu
    int activeLocation;     // Currently saved location index (0-based)
    const EditableLocation *locations;
    int locationCount;      // 1..MAX_LOCATIONS
    double lat;
    double lon;
    const char *ssid;
    const char *lastIp;
    const char *timeZone;
    int refreshIntervalMin;
    bool setupApMode;        // true when Setup is hosting an open SoftAP
    const char *setupApSsid; // SoftAP SSID when setupApMode is true
    const char *setupWebUrl; // e.g. "http://192.168.4.1" or "http://192.168.1.50"
};

#endif // WEATHER_TYPES_H

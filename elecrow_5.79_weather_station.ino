#include <Arduino.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <driver/rtc_io.h>
#include <math.h>
#include <time.h>

#include "EPD.h"
#include "config.h"
#include "weather_json.h"
#include "weather_render.h"
#include "weather_types.h"
#include "web_setup.h"

// Give loopTask a roomy 16 KB stack for WiFiClientSecure (mbedTLS) + HTTPClient + ArduinoJson
SET_LOOP_TASK_STACK_SIZE(16 * 1024);

// Framebuffer for the 5.79" 792x272 (800x272 padded) B/W e-ink display
static uint8_t ImageBW[27200];

// =============================================================================
// RTC cache (survives ESP32 deep sleep)
// =============================================================================

#define RTC_CACHE_MAGIC 0x5745415BUL

RTC_DATA_ATTR static uint32_t rtcCacheMagic = 0;
RTC_DATA_ATTR static double rtcCachedLat = 0.0;
RTC_DATA_ATTR static double rtcCachedLon = 0.0;
RTC_DATA_ATTR static WeatherLocation rtcLocation;

RTC_DATA_ATTR static uint32_t rtcDataMagic = 0;
RTC_DATA_ATTR static WeatherData rtcWeatherData;
RTC_DATA_ATTR static int64_t rtcNextRefreshUtc = 0;
RTC_DATA_ATTR static char rtcLastIp[24] = "";

// Active user preferences (persisted in NVS via Preferences)
static UnitSystem gActiveUnits = UNIT_METRIC;
static TimeFormat gTimeFormat = TIME_FORMAT_24H;
static int gLocationIndex = 0;
static HomeView gHomeView = HOME_VIEW_SUMMARY;

// Hard-coded refresh interval bounds (minutes)
static const int MIN_REFRESH_INTERVAL_MIN = 1;
static const int MAX_REFRESH_INTERVAL_MIN = 1440;
static int gRefreshIntervalMin = (REFRESH_INTERVAL_MIN < MIN_REFRESH_INTERVAL_MIN)
    ? MIN_REFRESH_INTERVAL_MIN : REFRESH_INTERVAL_MIN;
static bool gRefreshFromNvs = false;

// Active WiFi credentials (loaded from NVS)
static char gWifiSsid[65] = "";
static char gWifiPass[65] = "";
static bool gWifiFromNvs = false;
static bool gWifiChangedInSession = false;

// Editable location slots (seeded from CONFIGURED_LOCATIONS in config.h, overridden by NVS)
static EditableLocation gLocations[MAX_LOCATIONS];
static bool gLocationFromNvs[MAX_LOCATIONS];
static int gLocationCount = 0;

static const EditableLocation &getActiveLocation() {
    if (gLocationIndex < 0 || gLocationIndex >= gLocationCount) {
        gLocationIndex = 0;
    }
    return gLocations[gLocationIndex];
}

static const char *getActiveTzPosix() {
    const EditableLocation &loc = getActiveLocation();
    return (loc.tzPosix[0] != '\0') ? loc.tzPosix : TIMEZONE_POSIX;
}

static void loadLocations() {
    gLocationCount = CONFIGURED_LOCATION_COUNT;
    if (gLocationCount < 1) gLocationCount = 1;
    if (gLocationCount > MAX_LOCATIONS) gLocationCount = MAX_LOCATIONS;

    Preferences prefs;
    bool prefsOpen = prefs.begin("weather", true);

    for (int i = 0; i < gLocationCount; i++) {
        gLocationFromNvs[i] = false;
        if (i < CONFIGURED_LOCATION_COUNT) {
            strncpy(gLocations[i].label, CONFIGURED_LOCATIONS[i].label, sizeof(gLocations[i].label) - 1);
            gLocations[i].label[sizeof(gLocations[i].label) - 1] = '\0';
            gLocations[i].lat = CONFIGURED_LOCATIONS[i].lat;
            gLocations[i].lon = CONFIGURED_LOCATIONS[i].lon;
            strncpy(gLocations[i].tzPosix, CONFIGURED_LOCATIONS[i].tzPosix, sizeof(gLocations[i].tzPosix) - 1);
            gLocations[i].tzPosix[sizeof(gLocations[i].tzPosix) - 1] = '\0';
        } else {
            snprintf(gLocations[i].label, sizeof(gLocations[i].label), "Location %d", i + 1);
            gLocations[i].lat = 0.0;
            gLocations[i].lon = 0.0;
            strncpy(gLocations[i].tzPosix, TIMEZONE_POSIX, sizeof(gLocations[i].tzPosix) - 1);
            gLocations[i].tzPosix[sizeof(gLocations[i].tzPosix) - 1] = '\0';
        }

        if (prefsOpen) {
            char keySet[16], keyLbl[16], keyLat[16], keyLon[16], keyTz[16];
            snprintf(keySet, sizeof(keySet), "loc%d_set", i);
            if (prefs.getBool(keySet, false)) {
                snprintf(keyLbl, sizeof(keyLbl), "loc%d_lbl", i);
                snprintf(keyLat, sizeof(keyLat), "loc%d_lat", i);
                snprintf(keyLon, sizeof(keyLon), "loc%d_lon", i);
                snprintf(keyTz,  sizeof(keyTz),  "loc%d_tz",  i);
                String lbl = prefs.getString(keyLbl, gLocations[i].label);
                String tz  = prefs.getString(keyTz,  gLocations[i].tzPosix);
                double lat = prefs.getDouble(keyLat, gLocations[i].lat);
                double lon = prefs.getDouble(keyLon, gLocations[i].lon);
                if (lbl.length() > 0 && lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0) {
                    strncpy(gLocations[i].label, lbl.c_str(), sizeof(gLocations[i].label) - 1);
                    gLocations[i].label[sizeof(gLocations[i].label) - 1] = '\0';
                    gLocations[i].lat = lat;
                    gLocations[i].lon = lon;
                    strncpy(gLocations[i].tzPosix, tz.c_str(), sizeof(gLocations[i].tzPosix) - 1);
                    gLocations[i].tzPosix[sizeof(gLocations[i].tzPosix) - 1] = '\0';
                    gLocationFromNvs[i] = true;
                }
            }
        }
    }

    if (prefsOpen) prefs.end();
}

static void saveLocationSlot(int idx, const char *label, double lat, double lon, const char *tzPosix) {
    if (idx < 0 || idx >= gLocationCount) return;
    strncpy(gLocations[idx].label, label, sizeof(gLocations[idx].label) - 1);
    gLocations[idx].label[sizeof(gLocations[idx].label) - 1] = '\0';
    gLocations[idx].lat = lat;
    gLocations[idx].lon = lon;
    strncpy(gLocations[idx].tzPosix, tzPosix, sizeof(gLocations[idx].tzPosix) - 1);
    gLocations[idx].tzPosix[sizeof(gLocations[idx].tzPosix) - 1] = '\0';
    gLocationFromNvs[idx] = true;

    Preferences prefs;
    if (prefs.begin("weather", false)) {
        char keySet[16], keyLbl[16], keyLat[16], keyLon[16], keyTz[16];
        snprintf(keySet, sizeof(keySet), "loc%d_set", idx);
        snprintf(keyLbl, sizeof(keyLbl), "loc%d_lbl", idx);
        snprintf(keyLat, sizeof(keyLat), "loc%d_lat", idx);
        snprintf(keyLon, sizeof(keyLon), "loc%d_lon", idx);
        snprintf(keyTz,  sizeof(keyTz),  "loc%d_tz",  idx);
        prefs.putBool(keySet, true);
        prefs.putString(keyLbl, gLocations[idx].label);
        prefs.putDouble(keyLat, gLocations[idx].lat);
        prefs.putDouble(keyLon, gLocations[idx].lon);
        prefs.putString(keyTz,  gLocations[idx].tzPosix);
        prefs.end();
    }
}

static void clearLocationOverrides() {
    Preferences prefs;
    if (prefs.begin("weather", false)) {
        for (int i = 0; i < MAX_LOCATIONS; i++) {
            char keySet[16], keyLbl[16], keyLat[16], keyLon[16], keyTz[16];
            snprintf(keySet, sizeof(keySet), "loc%d_set", i);
            snprintf(keyLbl, sizeof(keyLbl), "loc%d_lbl", i);
            snprintf(keyLat, sizeof(keyLat), "loc%d_lat", i);
            snprintf(keyLon, sizeof(keyLon), "loc%d_lon", i);
            snprintf(keyTz,  sizeof(keyTz),  "loc%d_tz",  i);
            prefs.remove(keySet);
            prefs.remove(keyLbl);
            prefs.remove(keyLat);
            prefs.remove(keyLon);
            prefs.remove(keyTz);
        }
        prefs.end();
    }
    loadLocations();
}

static bool isLocationCacheValid() {
    const EditableLocation &loc = getActiveLocation();
    if (rtcCacheMagic != RTC_CACHE_MAGIC || !rtcLocation.valid) return false;
    if (fabs(rtcCachedLat - loc.lat) > 0.0005) return false;
    if (fabs(rtcCachedLon - loc.lon) > 0.0005) return false;
    return (rtcLocation.forecastGridUrl[0] != '\0' &&
            rtcLocation.forecastUrl[0] != '\0' &&
            rtcLocation.stationsUrl[0] != '\0');
}

static void saveLocationCache(const WeatherLocation &loc) {
    const EditableLocation &cfg = getActiveLocation();
    rtcLocation = loc;
    rtcCachedLat = cfg.lat;
    rtcCachedLon = cfg.lon;
    rtcCacheMagic = RTC_CACHE_MAGIC;
}

static bool hasCachedWeatherData() {
    const EditableLocation &cfg = getActiveLocation();
    if (rtcDataMagic != RTC_CACHE_MAGIC) return false;
    if (fabs(rtcCachedLat - cfg.lat) > 0.0005 || fabs(rtcCachedLon - cfg.lon) > 0.0005) {
        return false;
    }
    return (rtcWeatherData.gridValid || rtcWeatherData.current.valid);
}

static UnitSystem loadUnitPreference() {
    Preferences prefs;
    if (prefs.begin("weather", true)) {
        bool imp = prefs.getBool("imperial", false);
        prefs.end();
        return imp ? UNIT_IMPERIAL : UNIT_METRIC;
    }
    return UNIT_METRIC;
}

static void saveUnitPreference(UnitSystem units) {
    Preferences prefs;
    if (prefs.begin("weather", false)) {
        prefs.putBool("imperial", (units == UNIT_IMPERIAL));
        prefs.end();
    }
}

static TimeFormat loadTimeFormatPreference() {
    Preferences prefs;
    if (prefs.begin("weather", true)) {
        bool is12h = prefs.getBool("time_12h", false);
        prefs.end();
        return is12h ? TIME_FORMAT_12H : TIME_FORMAT_24H;
    }
    return TIME_FORMAT_24H;
}

static void saveTimeFormatPreference(TimeFormat fmt) {
    Preferences prefs;
    if (prefs.begin("weather", false)) {
        prefs.putBool("time_12h", (fmt == TIME_FORMAT_12H));
        prefs.end();
    }
}

static int clampRefreshInterval(int minutes) {
    if (minutes < MIN_REFRESH_INTERVAL_MIN) return MIN_REFRESH_INTERVAL_MIN;
    if (minutes > MAX_REFRESH_INTERVAL_MIN) return MAX_REFRESH_INTERVAL_MIN;
    return minutes;
}

static void loadRefreshInterval() {
    gRefreshIntervalMin = clampRefreshInterval(REFRESH_INTERVAL_MIN);
    gRefreshFromNvs = false;

    Preferences prefs;
    if (prefs.begin("weather", true)) {
        if (prefs.getBool("ref_custom", false)) {
            int stored = prefs.getInt("ref_min", gRefreshIntervalMin);
            gRefreshIntervalMin = clampRefreshInterval(stored);
            gRefreshFromNvs = true;
        }
        prefs.end();
    }
}

static void updateCachedRefreshSchedule() {
    if (rtcDataMagic == RTC_CACHE_MAGIC && rtcWeatherData.updatedUtc > 0) {
        rtcNextRefreshUtc = rtcWeatherData.updatedUtc +
                            static_cast<int64_t>(gRefreshIntervalMin) * 60LL;
    }
}

static void saveRefreshInterval(int minutes) {
    int clamped = clampRefreshInterval(minutes);
    gRefreshIntervalMin = clamped;
    gRefreshFromNvs = true;

    Preferences prefs;
    if (prefs.begin("weather", false)) {
        prefs.putBool("ref_custom", true);
        prefs.putInt("ref_min", clamped);
        prefs.end();
    }
    updateCachedRefreshSchedule();
}

static void clearRefreshInterval() {
    Preferences prefs;
    if (prefs.begin("weather", false)) {
        prefs.remove("ref_custom");
        prefs.remove("ref_min");
        prefs.end();
    }
    loadRefreshInterval();
    updateCachedRefreshSchedule();
}

static int loadLocationIndex(int count) {
    if (count <= 0) return 0;
    int idx = 0;
    Preferences prefs;
    if (prefs.begin("weather", true)) {
        idx = prefs.getInt("loc_idx", 0);
        prefs.end();
    }
    if (idx < 0 || idx >= count) {
        Serial.printf("Stored location index %d out of bounds [0, %d); defaulting to 0\n",
                      idx, count);
        idx = 0;
    }
    return idx;
}

static void saveLocationIndex(int idx) {
    if (idx < 0 || idx >= CONFIGURED_LOCATION_COUNT) idx = 0;
    Preferences prefs;
    if (prefs.begin("weather", false)) {
        prefs.putInt("loc_idx", idx);
        prefs.end();
    }
}

static HomeView loadHomeView() {
    Preferences prefs;
    int v = HOME_VIEW_SUMMARY;
    if (prefs.begin("weather", true)) {
        v = prefs.getInt("home_view_v2", HOME_VIEW_SUMMARY);
        prefs.end();
    }
    return (v == HOME_VIEW_PLOTS) ? HOME_VIEW_PLOTS : HOME_VIEW_SUMMARY;
}

static void saveHomeView(HomeView view) {
    Preferences prefs;
    if (prefs.begin("weather", false)) {
        prefs.putInt("home_view_v2", static_cast<int>(view));
        prefs.end();
    }
}

static void loadWifiCredentials() {
    gWifiFromNvs = false;
    gWifiSsid[0] = '\0';
    gWifiPass[0] = '\0';

    Preferences prefs;
    if (prefs.begin("weather", true)) {
        bool hasCustom = prefs.getBool("wifi_custom", false);
        if (hasCustom) {
            String ssid = prefs.getString("wifi_ssid", "");
            String pass = prefs.getString("wifi_pass", "");
            if (ssid.length() > 0) {
                strncpy(gWifiSsid, ssid.c_str(), sizeof(gWifiSsid) - 1);
                gWifiSsid[sizeof(gWifiSsid) - 1] = '\0';
                strncpy(gWifiPass, pass.c_str(), sizeof(gWifiPass) - 1);
                gWifiPass[sizeof(gWifiPass) - 1] = '\0';
                gWifiFromNvs = true;
            }
        }
        prefs.end();
    }
}

static void saveWifiCredentials(const char *ssid, const char *pass) {
    if (!ssid || ssid[0] == '\0') return;
    strncpy(gWifiSsid, ssid, sizeof(gWifiSsid) - 1);
    gWifiSsid[sizeof(gWifiSsid) - 1] = '\0';
    strncpy(gWifiPass, pass ? pass : "", sizeof(gWifiPass) - 1);
    gWifiPass[sizeof(gWifiPass) - 1] = '\0';
    gWifiFromNvs = true;

    Preferences prefs;
    if (prefs.begin("weather", false)) {
        prefs.putBool("wifi_custom", true);
        prefs.putString("wifi_ssid", gWifiSsid);
        prefs.putString("wifi_pass", gWifiPass);
        prefs.end();
    }
}

static void clearWifiCredentials() {
    Preferences prefs;
    if (prefs.begin("weather", false)) {
        prefs.remove("wifi_custom");
        prefs.remove("wifi_ssid");
        prefs.remove("wifi_pass");
        prefs.end();
    }
    loadWifiCredentials();
}

// =============================================================================
// Buffered ByteStream adapter for ESP32 WiFiClient / HTTPClient streams
// =============================================================================

class ArduinoStreamAdapter : public ByteStream {
public:
    ArduinoStreamAdapter(Stream *stream, WiFiClient *client, uint32_t idleTimeoutMs = 4000)
        : stream_(stream), client_(client), idleTimeoutMs_(idleTimeoutMs),
          bufPos_(0), bufLen_(0) {}

    int readByte() override {
        if (bufPos_ < bufLen_) {
            return buf_[bufPos_++];
        }
        if (!stream_) return -1;

        uint32_t start = millis();
        for (;;) {
            int avail = stream_->available();
            if (avail > 0) {
                size_t toRead = static_cast<size_t>(avail);
                if (toRead > sizeof(buf_)) toRead = sizeof(buf_);
                size_t n = stream_->readBytes(reinterpret_cast<char *>(buf_), toRead);
                if (n > 0) {
                    bufLen_ = n;
                    bufPos_ = 1;
                    return buf_[0];
                }
            }
            if (client_ && !client_->connected()) {
                return -1;
            }
            if (millis() - start >= idleTimeoutMs_) {
                return -1;
            }
            delay(5);
        }
    }

private:
    Stream *stream_;
    WiFiClient *client_;
    uint32_t idleTimeoutMs_;
    uint8_t buf_[256];
    size_t bufPos_;
    size_t bufLen_;
};

// =============================================================================
// Time helpers
// =============================================================================

static void applyTimezone() {
    setenv("TZ", getActiveTzPosix(), 1);
    tzset();
}

static LocalTimeParts utcToLocalParts(int64_t epochUtc) {
    time_t t = static_cast<time_t>(epochUtc);
    struct tm tmLocal;
    localtime_r(&t, &tmLocal);
    LocalTimeParts out;
    out.year   = tmLocal.tm_year + 1900;
    out.month  = tmLocal.tm_mon + 1;
    out.day    = tmLocal.tm_mday;
    out.hour   = tmLocal.tm_hour;
    out.minute = tmLocal.tm_min;
    return out;
}

static bool syncNtpTime(int64_t *outEpochUtc) {
    configTzTime(getActiveTzPosix(), "pool.ntp.org", "time.nist.gov");
    uint32_t start = millis();
    while (millis() - start < NTP_TIMEOUT_MS) {
        time_t now = time(nullptr);
        if (now > 1700000000L) {
            if (outEpochUtc) *outEpochUtc = static_cast<int64_t>(now);
            return true;
        }
        delay(200);
    }
    return false;
}

// =============================================================================
// WiFi & HTTPS helpers
// =============================================================================

static bool connectWiFi() {
    if (gWifiSsid[0] == '\0') {
        Serial.println("ERROR: WiFi credentials not configured. Type 'help' over Serial to configure.");
        return false;
    }

    Serial.printf("Connecting to WiFi: %s\n", gWifiSsid);
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.begin(gWifiSsid, gWifiPass);

    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start < WIFI_TIMEOUT_MS)) {
        delay(250);
        Serial.print(".");
    }
    Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
        String ipStr = WiFi.localIP().toString();
        strncpy(rtcLastIp, ipStr.c_str(), sizeof(rtcLastIp) - 1);
        rtcLastIp[sizeof(rtcLastIp) - 1] = '\0';
        Serial.printf("WiFi connected, IP: %s, RSSI: %d dBm\n", rtcLastIp, WiFi.RSSI());
        return true;
    }

    // Stop background STA reconnect attempts so subsequent WiFi scans work cleanly
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false);
    Serial.println("ERROR: WiFi connection timed out");
    return false;
}

static const char *wifiAuthModeName(wifi_auth_mode_t mode) {
    switch (mode) {
        case WIFI_AUTH_OPEN:            return "OPEN";
        case WIFI_AUTH_WEP:             return "WEP";
        case WIFI_AUTH_WPA_PSK:         return "WPA";
        case WIFI_AUTH_WPA2_PSK:        return "WPA2";
        case WIFI_AUTH_WPA_WPA2_PSK:    return "WPA/WPA2";
        case WIFI_AUTH_ENTERPRISE:      return "WPA2-ENT";
        case WIFI_AUTH_WPA3_PSK:        return "WPA3";
        case WIFI_AUTH_WPA2_WPA3_PSK:   return "WPA2/WPA3";
        case WIFI_AUTH_WAPI_PSK:        return "WAPI";
        case WIFI_AUTH_OWE:             return "OWE";
        default:                        return "SECURED";
    }
}

static void printSerialWifiHelp() {
    Serial.println();
    Serial.println("================ Serial Setup ================");
    Serial.println("WiFi Commands:");
    Serial.println("  scan            Scan nearby WiFi networks (RSSI, ch, security)");
    Serial.println("  ssid <name>     Set and save WiFi SSID to NVS (spaces allowed)");
    Serial.println("  pass <password> Set and save WiFi password to NVS");
    Serial.println("  clearpass       Set empty password (for open networks)");
    Serial.println("  connect         Test connecting with saved WiFi credentials");
    Serial.println("  clear           Clear saved NVS WiFi credentials");
    Serial.println();
    Serial.println("Location Commands (slots are 1-based: 1..5):");
    Serial.println("  locs            List all location slots and mark active (*)");
    Serial.println("  use <1-5>       Select which location slot is active (saves to NVS)");
    Serial.println("  loc <1-5> <City, ST> <lat> <lon> [tz]");
    Serial.println("                  Edit a location slot and save to NVS");
    Serial.println("                  Quotes around <City, ST> are optional.");
    Serial.println("                  [tz] aliases: PT, MT, AZ, CT, ET, AK, HI, UTC");
    Serial.println("                  (or any raw POSIX TZ string like PST8PDT,M3.2.0,M11.1.0)");
    Serial.println("                  Examples:");
    Serial.println("                    loc 1 Los Angeles, CA 34.0522 -118.2437 PT");
    Serial.println("                    loc 4 \"Chicago, IL\" 41.8781 -87.6298 CT");
    Serial.println("  clearlocs       Reset all location slots to config.h defaults");
    Serial.println();
    Serial.println("General:");
    Serial.println("  time [12|24]    Show or set clock format (12-hour AM/PM or 24-hour)");
    Serial.println("  refresh [min]   Show or set refresh interval in minutes (min: 1, or 'refresh default')");
    Serial.println("  show            Show active WiFi, location, time format, and refresh summary");
    Serial.println("  exit            Exit Setup mode");
    Serial.println("  help            Show this help");
    Serial.println("==============================================");
}

static void printSerialLocations() {
    Serial.printf("Locations (%d slots, active marked with *):\n", gLocationCount);
    for (int i = 0; i < gLocationCount; i++) {
        Serial.printf(" %c %d: %-18s  %8.4f, %9.4f  %-22s [%s]\n",
                      (i == gLocationIndex) ? '*' : ' ',
                      i + 1,
                      gLocations[i].label,
                      gLocations[i].lat,
                      gLocations[i].lon,
                      gLocations[i].tzPosix,
                      gLocationFromNvs[i] ? "NVS" : "default");
    }
}

static void printSerialWifiStatus() {
    Serial.printf("SSID: %s\n", gWifiSsid[0] ? gWifiSsid : "(not set)");
    if (gWifiPass[0] == '\0') {
        Serial.println("Password: (empty / open network)");
    } else {
        Serial.printf("Password: (set, %u chars)\n", static_cast<unsigned>(strlen(gWifiPass)));
    }
    Serial.printf("Last IP: %s\n", rtcLastIp[0] ? rtcLastIp : "(none)");
    const EditableLocation &loc = getActiveLocation();
    Serial.printf("Active Location: [%d] %s (%.4f, %.4f, %s)\n",
                  gLocationIndex + 1, loc.label, loc.lat, loc.lon, loc.tzPosix);
    Serial.printf("Refresh Interval: %d min [%s]\n",
                  gRefreshIntervalMin, gRefreshFromNvs ? "NVS" : "default");
    Serial.printf("Time Format: %s\n",
                  (gTimeFormat == TIME_FORMAT_12H) ? "12-hour (AM/PM)" : "24-hour");
}

static const char *resolveTzAlias(const char *tzArg) {
    if (!tzArg || tzArg[0] == '\0') return nullptr;
    if (strcasecmp(tzArg, "PT") == 0 || strcasecmp(tzArg, "PST") == 0 ||
        strcasecmp(tzArg, "PDT") == 0 || strcasecmp(tzArg, "PACIFIC") == 0) {
        return "PST8PDT,M3.2.0,M11.1.0";
    }
    if (strcasecmp(tzArg, "MT") == 0 || strcasecmp(tzArg, "MST") == 0 ||
        strcasecmp(tzArg, "MDT") == 0 || strcasecmp(tzArg, "MOUNTAIN") == 0) {
        return "MST7MDT,M3.2.0,M11.1.0";
    }
    if (strcasecmp(tzArg, "AZ") == 0 || strcasecmp(tzArg, "ARIZONA") == 0) {
        return "MST7";
    }
    if (strcasecmp(tzArg, "CT") == 0 || strcasecmp(tzArg, "CST") == 0 ||
        strcasecmp(tzArg, "CDT") == 0 || strcasecmp(tzArg, "CENTRAL") == 0) {
        return "CST6CDT,M3.2.0,M11.1.0";
    }
    if (strcasecmp(tzArg, "ET") == 0 || strcasecmp(tzArg, "EST") == 0 ||
        strcasecmp(tzArg, "EDT") == 0 || strcasecmp(tzArg, "EASTERN") == 0) {
        return "EST5EDT,M3.2.0,M11.1.0";
    }
    if (strcasecmp(tzArg, "AK") == 0 || strcasecmp(tzArg, "ALASKA") == 0) {
        return "AKST9AKDT,M3.2.0,M11.1.0";
    }
    if (strcasecmp(tzArg, "HI") == 0 || strcasecmp(tzArg, "HAWAII") == 0) {
        return "HST10";
    }
    if (strcasecmp(tzArg, "UTC") == 0) {
        return "UTC0";
    }
    return tzArg;
}

static bool parseDoubleStrict(const char *s, double *outVal) {
    if (!s || !s[0] || !outVal) return false;
    char tmp[32];
    strncpy(tmp, s, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    // Allow a trailing comma (e.g. "33.4484," copied from Google Maps)
    size_t len = strlen(tmp);
    while (len > 0 && tmp[len - 1] == ',') tmp[--len] = '\0';
    if (len == 0) return false;

    char *end = nullptr;
    double v = strtod(tmp, &end);
    if (!end || end == tmp || *end != '\0') return false;
    *outVal = v;
    return true;
}

static bool parseLocCommand(const char *arg, int *outSlot1Based, char *outLabel, size_t labelSize,
                            double *outLat, double *outLon, char *outTz, size_t tzSize) {
    if (!arg || !arg[0]) return false;
    while (*arg == ' ' || *arg == '\t') arg++;

    // 1. Parse 1-based slot number
    char *endSlot = nullptr;
    long slot = strtol(arg, &endSlot, 10);
    if (!endSlot || endSlot == arg || (*endSlot != ' ' && *endSlot != '\t')) return false;
    if (slot < 1 || slot > gLocationCount) return false;
    *outSlot1Based = static_cast<int>(slot);

    const char *rest = endSlot;
    while (*rest == ' ' || *rest == '\t') rest++;
    if (*rest == '\0') return false;

    char buf[128];
    strncpy(buf, rest, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    // Trim trailing whitespace
    size_t blen = strlen(buf);
    while (blen > 0 && (buf[blen - 1] == ' ' || buf[blen - 1] == '\t')) buf[--blen] = '\0';
    if (blen == 0) return false;

    // 2. If label is quoted: "<City, ST>" <lat>[,] <lon> [tz]
    if (buf[0] == '"') {
        char *closeQ = strchr(buf + 1, '"');
        if (!closeQ) return false;
        *closeQ = '\0';
        strncpy(outLabel, buf + 1, labelSize - 1);
        outLabel[labelSize - 1] = '\0';

        // Support spaces and/or commas between lat, lon, and optional tz
        char *tok = strtok(closeQ + 1, " \t,");
        if (!tok || !parseDoubleStrict(tok, outLat)) return false;
        tok = strtok(nullptr, " \t,");
        if (!tok || !parseDoubleStrict(tok, outLon)) return false;
        tok = strtok(nullptr, " \t");
        if (tok && tok[0] != '\0') {
            const char *resolved = resolveTzAlias(tok);
            strncpy(outTz, resolved, tzSize - 1);
            outTz[tzSize - 1] = '\0';
        } else {
            outTz[0] = '\0';
        }
    } else {
        // Unquoted label: <City, ST> <lat> <lon> [tz] — parse trailing numeric tokens from the right
        char *tokens[16];
        int ntok = 0;
        char copy[128];
        strncpy(copy, buf, sizeof(copy) - 1);
        copy[sizeof(copy) - 1] = '\0';
        char *tk = strtok(copy, " \t");
        while (tk && ntok < 16) {
            tokens[ntok++] = tk;
            tk = strtok(nullptr, " \t");
        }
        if (ntok < 3) return false;

        double tmpA = 0.0, tmpB = 0.0;
        int latIdx = -1, lonIdx = -1, tzIdx = -1;

        // Check if last two tokens are <lat> <lon>
        if (parseDoubleStrict(tokens[ntok - 2], &tmpA) &&
            parseDoubleStrict(tokens[ntok - 1], &tmpB)) {
            latIdx = ntok - 2;
            lonIdx = ntok - 1;
            *outLat = tmpA;
            *outLon = tmpB;
        } else if (ntok >= 4 &&
                   parseDoubleStrict(tokens[ntok - 3], &tmpA) &&
                   parseDoubleStrict(tokens[ntok - 2], &tmpB)) {
            // Last token is optional [tz]
            latIdx = ntok - 3;
            lonIdx = ntok - 2;
            tzIdx = ntok - 1;
            *outLat = tmpA;
            *outLon = tmpB;
        } else {
            return false;
        }
        if (latIdx <= 0) return false;

        outLabel[0] = '\0';
        for (int i = 0; i < latIdx; i++) {
            if (i > 0) strncat(outLabel, " ", labelSize - strlen(outLabel) - 1);
            strncat(outLabel, tokens[i], labelSize - strlen(outLabel) - 1);
        }
        if (tzIdx >= 0) {
            const char *resolved = resolveTzAlias(tokens[tzIdx]);
            strncpy(outTz, resolved, tzSize - 1);
            outTz[tzSize - 1] = '\0';
        } else {
            outTz[0] = '\0';
        }
    }

    if (outLabel[0] == '\0') return false;
    if (*outLat < -90.0 || *outLat > 90.0 || *outLon < -180.0 || *outLon > 180.0) return false;
    return true;
}

static void runSerialWifiScan() {
    Serial.println("Scanning WiFi networks...");
    int n = scanWifiNetworksSafe();
    if (n < 0) {
        Serial.printf("Scan failed (error %d)\n", n);
        return;
    }
    if (n == 0) {
        Serial.println("No WiFi networks found.");
        return;
    }
    Serial.printf("Found %d network(s):\n", n);
    Serial.println("  #  RSSI   CH  SECURITY    SSID");
    for (int i = 0; i < n; i++) {
        Serial.printf(" %2d  %4d  %2d  %-10s  %s\n",
                      i + 1,
                      WiFi.RSSI(i),
                      WiFi.channel(i),
                      wifiAuthModeName(WiFi.encryptionType(i)),
                      WiFi.SSID(i).c_str());
    }
    WiFi.scanDelete();
}

static char gSerialCmdBuf[128];
static size_t gSerialCmdLen = 0;

// Non-blocking serial line reader. Returns true when a full command line is ready.
static bool pollSerialLine(char *outBuf, size_t outSize) {
    while (Serial.available() > 0) {
        int ch = Serial.read();
        if (ch < 0) break;
        if (ch == '\r' || ch == '\n') {
            if (gSerialCmdLen == 0) continue; // skip blank line / CRLF second byte
            gSerialCmdBuf[gSerialCmdLen] = '\0';
            strncpy(outBuf, gSerialCmdBuf, outSize - 1);
            outBuf[outSize - 1] = '\0';
            gSerialCmdLen = 0;
            return true;
        }
        if (ch == '\b' || ch == 0x7F) {
            if (gSerialCmdLen > 0) gSerialCmdLen--;
            continue;
        }
        if (ch >= 32 && ch <= 126 && gSerialCmdLen < sizeof(gSerialCmdBuf) - 1) {
            gSerialCmdBuf[gSerialCmdLen++] = static_cast<char>(ch);
        }
    }
    return false;
}

// Handles one serial command. Returns true if a valid command was successfully executed.
static bool handleSerialWifiCommand(const char *rawLine, MenuViewState *menuState,
                                    bool *outExit, bool *outRedraw, bool *outConnected) {
    if (!rawLine) return false;
    while (*rawLine == ' ' || *rawLine == '\t') rawLine++;
    if (*rawLine == '\0') return false;

    // Split command word and optional argument (preserving exact spaces/case in argument)
    char cmd[24];
    size_t ci = 0;
    const char *p = rawLine;
    while (*p != '\0' && *p != ' ' && *p != '\t' && ci < sizeof(cmd) - 1) {
        cmd[ci++] = static_cast<char>(tolower(static_cast<unsigned char>(*p)));
        p++;
    }
    cmd[ci] = '\0';
    while (*p == ' ' || *p == '\t') p++;
    const char *arg = p;

    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
        printSerialWifiHelp();
        return true;
    } else if (strcmp(cmd, "scan") == 0) {
        runSerialWifiScan();
        return true;
    } else if (strcmp(cmd, "show") == 0 || strcmp(cmd, "status") == 0) {
        printSerialWifiStatus();
        return true;
    } else if (strcmp(cmd, "ssid") == 0) {
        if (arg[0] == '\0') {
            Serial.printf("Current SSID: %s\n", gWifiSsid);
        } else {
            saveWifiCredentials(arg, gWifiPass);
            gWifiChangedInSession = true;
            if (menuState) menuState->ssid = gWifiSsid;
            if (outRedraw) *outRedraw = true;
            Serial.printf("Saved SSID to NVS: %s\n", gWifiSsid);
        }
        return true;
    } else if (strcmp(cmd, "pass") == 0) {
        if (arg[0] == '\0') {
            Serial.println("Usage: pass <password>  (or 'clearpass' for an open network)");
            return false;
        }
        saveWifiCredentials(gWifiSsid, arg);
        gWifiChangedInSession = true;
        Serial.printf("Saved password to NVS (%u chars)\n",
                      static_cast<unsigned>(strlen(gWifiPass)));
        return true;
    } else if (strcmp(cmd, "clearpass") == 0) {
        saveWifiCredentials(gWifiSsid, "");
        gWifiChangedInSession = true;
        Serial.println("Password cleared (open network saved to NVS).");
        return true;
    } else if (strcmp(cmd, "clear") == 0) {
        clearWifiCredentials();
        gWifiChangedInSession = true;
        if (menuState) menuState->ssid = gWifiSsid;
        if (outRedraw) *outRedraw = true;
        Serial.println("Cleared saved NVS WiFi credentials.");
        return true;
    } else if (strcmp(cmd, "connect") == 0) {
        bool ok = connectWiFi();
        if (ok) {
            if (menuState) {
                menuState->ssid = gWifiSsid;
                menuState->lastIp = rtcLastIp;
            }
            if (outRedraw) *outRedraw = true;
            if (outConnected) *outConnected = true;
        }
        return true;
    } else if (strcmp(cmd, "locs") == 0 || strcmp(cmd, "locations") == 0) {
        printSerialLocations();
        return true;
    } else if (strcmp(cmd, "use") == 0) {
        char *endPtr = nullptr;
        long slot = strtol(arg, &endPtr, 10);
        if (arg[0] == '\0' || !endPtr || *endPtr != '\0' || slot < 1 || slot > gLocationCount) {
            Serial.printf("Usage: use <1-%d>\n", gLocationCount);
            return false;
        }
        int newIdx = static_cast<int>(slot - 1);
        if (newIdx != gLocationIndex) {
            gLocationIndex = newIdx;
            saveLocationIndex(newIdx);
            rtcCacheMagic = 0;
            rtcDataMagic = 0;
        }
        if (menuState) {
            menuState->activeLocation = gLocationIndex;
            menuState->selectedLocation = gLocationIndex;
            menuState->lat = gLocations[gLocationIndex].lat;
            menuState->lon = gLocations[gLocationIndex].lon;
            menuState->timeZone = getActiveTzPosix();
        }
        if (outRedraw) *outRedraw = true;
        Serial.printf("Active location set to [%d] %s\n",
                      gLocationIndex + 1, gLocations[gLocationIndex].label);
        return true;
    } else if (strcmp(cmd, "loc") == 0) {
        int slot1 = 0;
        char lbl[32] = {0};
        char tz[40] = {0};
        double lat = 0.0, lon = 0.0;
        if (!parseLocCommand(arg, &slot1, lbl, sizeof(lbl), &lat, &lon, tz, sizeof(tz))) {
            Serial.println("Format: loc <1-5> <City, ST> <lat> <lon> [tz]");
            Serial.println("Ex:     loc 2 Los Angeles, CA 34.0522 -118.2437 PT");
            Serial.println("Ex:     loc 4 \"Chicago, IL\" 41.8781 -87.6298 CT");
            return false;
        }
        int idx = slot1 - 1;
        const char *tzToSave = (tz[0] != '\0') ? tz
            : (gLocations[idx].tzPosix[0] ? gLocations[idx].tzPosix : TIMEZONE_POSIX);
        saveLocationSlot(idx, lbl, lat, lon, tzToSave);
        if (idx == gLocationIndex) {
            rtcCacheMagic = 0;
            rtcDataMagic = 0;
            if (menuState) {
                menuState->lat = lat;
                menuState->lon = lon;
                menuState->timeZone = getActiveTzPosix();
            }
        }
        if (outRedraw) *outRedraw = true;
        Serial.printf("Saved slot [%d]: %s (%.4f, %.4f, %s)\n",
                      slot1, gLocations[idx].label, lat, lon, gLocations[idx].tzPosix);
        return true;
    } else if (strcmp(cmd, "clearlocs") == 0) {
        clearLocationOverrides();
        rtcCacheMagic = 0;
        rtcDataMagic = 0;
        if (menuState) {
            menuState->lat = getActiveLocation().lat;
            menuState->lon = getActiveLocation().lon;
            menuState->timeZone = getActiveTzPosix();
        }
        if (outRedraw) *outRedraw = true;
        Serial.println("Cleared NVS location overrides. Reverted to config.h defaults.");
        printSerialLocations();
        return true;
    } else if (strcmp(cmd, "time") == 0 || strcmp(cmd, "timefmt") == 0 || strcmp(cmd, "clock") == 0) {
        if (arg[0] == '\0') {
            Serial.printf("Time Format: %s (usage: time <12|24>)\n",
                          (gTimeFormat == TIME_FORMAT_12H) ? "12-hour (AM/PM)" : "24-hour");
            return true;
        }
        if (strcasecmp(arg, "12") == 0 || strcasecmp(arg, "12h") == 0 || strcasecmp(arg, "12hr") == 0) {
            gTimeFormat = TIME_FORMAT_12H;
            saveTimeFormatPreference(gTimeFormat);
            if (menuState) menuState->activeTimeFormat = gTimeFormat;
            Serial.println("Time format saved to NVS: 12-hour (AM/PM).");
            return true;
        }
        if (strcasecmp(arg, "24") == 0 || strcasecmp(arg, "24h") == 0 || strcasecmp(arg, "24hr") == 0) {
            gTimeFormat = TIME_FORMAT_24H;
            saveTimeFormatPreference(gTimeFormat);
            if (menuState) menuState->activeTimeFormat = gTimeFormat;
            Serial.println("Time format saved to NVS: 24-hour.");
            return true;
        }
        Serial.println("Usage: time <12|24>  (e.g., 'time 12' or 'time 24')");
        return false;
    } else if (strcmp(cmd, "refresh") == 0 || strcmp(cmd, "interval") == 0) {
        if (arg[0] == '\0') {
            Serial.printf("Refresh Interval: %d min [%s] (config.h default: %d min, min: %d, max: %d)\n",
                          gRefreshIntervalMin,
                          gRefreshFromNvs ? "NVS" : "default",
                          clampRefreshInterval(REFRESH_INTERVAL_MIN),
                          MIN_REFRESH_INTERVAL_MIN,
                          MAX_REFRESH_INTERVAL_MIN);
            return true;
        }
        if (strcasecmp(arg, "default") == 0 || strcasecmp(arg, "reset") == 0) {
            clearRefreshInterval();
            if (menuState) menuState->refreshIntervalMin = gRefreshIntervalMin;
            Serial.printf("Refresh interval reset to config.h default (%d min).\n", gRefreshIntervalMin);
            return true;
        }
        char *endPtr = nullptr;
        long mins = strtol(arg, &endPtr, 10);
        if (!endPtr || endPtr == arg || *endPtr != '\0' ||
            mins < MIN_REFRESH_INTERVAL_MIN || mins > MAX_REFRESH_INTERVAL_MIN) {
            Serial.printf("Usage: refresh <%d-%d>  (in minutes, minimum %d min, or 'refresh default')\n",
                          MIN_REFRESH_INTERVAL_MIN, MAX_REFRESH_INTERVAL_MIN, MIN_REFRESH_INTERVAL_MIN);
            return false;
        }
        saveRefreshInterval(static_cast<int>(mins));
        if (menuState) menuState->refreshIntervalMin = gRefreshIntervalMin;
        Serial.printf("Refresh interval saved to NVS: %d minute%s.\n",
                      gRefreshIntervalMin, (gRefreshIntervalMin == 1) ? "" : "s");
        return true;
    } else if (strcmp(cmd, "exit") == 0 || strcmp(cmd, "quit") == 0) {
        if (outExit) *outExit = true;
        Serial.println("Exiting Setup.");
        return true;
    } else {
        Serial.printf("Unknown command '%s'. Type 'help' for commands.\n", cmd);
        return false;
    }
}

static void disconnectWiFi() {
    stopWebSetup();
    WiFi.softAPdisconnect(true);
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
}

static bool fetchWeatherJson(const char *url, JsonStreamParserFn parserFn, void *ctx,
                             char *errBuf, size_t errBufSize) {
    const int maxAttempts = 2;
    for (int attempt = 1; attempt <= maxAttempts; attempt++) {
        Serial.printf("HTTPS GET [%d/%d]: %s\n", attempt, maxAttempts, url);

        WiFiClientSecure client;
        client.setInsecure();
        client.setTimeout(HTTP_TIMEOUT_MS / 1000);

        HTTPClient http;
        http.useHTTP10(true);
        http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
        http.setConnectTimeout(HTTP_TIMEOUT_MS);
        http.setTimeout(HTTP_TIMEOUT_MS);

        if (!http.begin(client, url)) {
            if (errBuf) snprintf(errBuf, errBufSize, "HTTP begin failed");
            delay(500);
            continue;
        }

        http.addHeader("User-Agent", WEATHER_USER_AGENT);
        http.addHeader("Accept", "application/geo+json");
        http.addHeader("Connection", "close");

        int code = http.GET();
        if (code == HTTP_CODE_OK) {
            ArduinoStreamAdapter stream(http.getStreamPtr(), &client);
            bool ok = parserFn(stream, ctx);
            http.end();
            client.stop();
            if (ok) {
                return true;
            }
            if (errBuf) snprintf(errBuf, errBufSize, "JSON parse failed");
        } else {
            Serial.printf("HTTP error code: %d\n", code);
            if (errBuf) snprintf(errBuf, errBufSize, "HTTP error %d", code);
            http.end();
            client.stop();
        }

        if (attempt < maxAttempts) {
            delay(1000);
        }
    }
    return false;
}

struct StationsListTarget {
    char (*ids)[16];
    int maxCount;
    int count;
};

struct GridParseTarget {
    WeatherData *data;
    int64_t startHourUtc;
};

static bool parsePointsAdapter(ByteStream &s, void *ctx) {
    return parsePointsJson(s, *static_cast<WeatherLocation *>(ctx));
}

static bool parseStationsListAdapter(ByteStream &s, void *ctx) {
    StationsListTarget *t = static_cast<StationsListTarget *>(ctx);
    t->count = parseStationsJson(s, t->ids, t->maxCount);
    return (t->count > 0);
}

static bool parseObsAdapter(ByteStream &s, void *ctx) {
    return parseLatestObservationJson(s, *static_cast<CurrentConditions *>(ctx));
}

static bool parseObsCollectionAdapter(ByteStream &s, void *ctx) {
    return parseObservationsCollectionJson(s, *static_cast<CurrentConditions *>(ctx));
}

static bool parseGridAdapter(ByteStream &s, void *ctx) {
    GridParseTarget *t = static_cast<GridParseTarget *>(ctx);
    return parseGridpointsJson(s, t->startHourUtc, *t->data);
}

static bool parseForecastPeriodsAdapter(ByteStream &s, void *ctx) {
    return parseForecastPeriodsJson(s, *static_cast<WeatherData *>(ctx));
}

static bool fetchWeatherData(WeatherData &outData, char *errBuf, size_t errBufSize) {
    memset(&outData, 0, sizeof(outData));

    // 1. Resolve gridpoint URLs & nearest observation station (cached in RTC RAM)
    if (isLocationCacheValid()) {
        outData.location = rtcLocation;
        Serial.printf("Using cached location: %s, %s (station %s)\n",
                      outData.location.city, outData.location.state, outData.location.stationId);
    } else {
        const EditableLocation &cfg = getActiveLocation();
        char pointsUrl[128];
        snprintf(pointsUrl, sizeof(pointsUrl), "https://api.weather.gov/points/%.4f,%.4f",
                 cfg.lat, cfg.lon);

        if (!fetchWeatherJson(pointsUrl, parsePointsAdapter, &outData.location,
                              errBuf, errBufSize)) {
            return false;
        }

        char stnErr[64] = {0};
        StationsListTarget stnTarget = { outData.location.candidateStations, MAX_STATIONS, 0 };
        if (fetchWeatherJson(outData.location.stationsUrl, parseStationsListAdapter, &stnTarget,
                             stnErr, sizeof(stnErr))) {
            outData.location.candidateStationCount = stnTarget.count;
            strncpy(outData.location.stationId, outData.location.candidateStations[0],
                    sizeof(outData.location.stationId) - 1);
            outData.location.stationId[sizeof(outData.location.stationId) - 1] = '\0';
        } else {
            Serial.printf("Warning: station lookup failed (%s)\n", stnErr);
        }

        saveLocationCache(outData.location);
        Serial.printf("Resolved location: %s, %s (%d candidate stations, nearest: %s)\n",
                      outData.location.city, outData.location.state,
                      outData.location.candidateStationCount, outData.location.stationId);
    }

    // 2. Synchronize wall clock first (falls back to observation timestamp if NTP fails)
    int64_t nowUtc = 0;
    bool haveNtpTime = syncNtpTime(&nowUtc);

    // 3. Try up to the first 5 nearest stations until one reports a non-null temperature.
    //    Use /observations?limit=5 (with /observations/latest?require_qc=false fallback)
    //    to avoid require_qc=true delays, and take all current fields from that single
    //    observation/station without mixing across stations.
    int numCandidates = outData.location.candidateStationCount;
    if (numCandidates <= 0 && outData.location.stationId[0] != '\0') {
        strncpy(outData.location.candidateStations[0], outData.location.stationId, 15);
        outData.location.candidateStations[0][15] = '\0';
        numCandidates = 1;
    }

    bool foundTempStation = false;
    bool haveFallbackObs = false;
    CurrentConditions fallbackObs;
    char fallbackStationId[16] = {0};

    for (int i = 0; i < numCandidates && i < MAX_STATIONS; i++) {
        const char *candId = outData.location.candidateStations[i];
        if (!candId || candId[0] == '\0') continue;

        char obsUrl[128];
        snprintf(obsUrl, sizeof(obsUrl),
                 "https://api.weather.gov/stations/%s/observations?limit=5",
                 candId);
        char obsErr[64] = {0};
        CurrentConditions candObs;
        bool obsOk = fetchWeatherJson(obsUrl, parseObsCollectionAdapter, &candObs, obsErr, sizeof(obsErr));
        if (!obsOk) {
            snprintf(obsUrl, sizeof(obsUrl),
                     "https://api.weather.gov/stations/%s/observations/latest?require_qc=false",
                     candId);
            obsOk = fetchWeatherJson(obsUrl, parseObsAdapter, &candObs, obsErr, sizeof(obsErr));
        }
        if (!obsOk) {
            Serial.printf("Warning: station %s observation failed (%s)\n", candId, obsErr);
            continue;
        }

        char obsTimeStr[32] = "unknown";
        if (candObs.timestampUtc > 0) {
            LocalTimeParts olt = utcToLocalParts(candObs.timestampUtc);
            char obsClk[16];
            formatClockTime(obsClk, sizeof(obsClk), olt.hour, olt.minute, gTimeFormat);
            if (haveNtpTime) {
                int ageMin = static_cast<int>((nowUtc - candObs.timestampUtc) / 60LL);
                snprintf(obsTimeStr, sizeof(obsTimeStr), "%s (%dm old)", obsClk, ageMin);
            } else {
                snprintf(obsTimeStr, sizeof(obsTimeStr), "%s", obsClk);
            }
        }

        Serial.printf("Obs [%d/%d] %s @ %s: temp=%s (%.1f C), rh=%s (%.0f%%), wind=%s (%.1f km/h, dir=%s %.0f deg), desc=\"%s\"\n",
                      i + 1, numCandidates, candId, obsTimeStr,
                      candObs.hasTemp ? "ok" : "null", candObs.tempC,
                      candObs.hasHumidity ? "ok" : "null", candObs.humidityPct,
                      candObs.hasWindSpeed ? "ok" : "null", candObs.windKmh,
                      candObs.hasWindDir ? "ok" : "null", candObs.windDeg,
                      candObs.description);

        if (candObs.hasTemp) {
            outData.current = candObs;
            strncpy(outData.location.stationId, candId, sizeof(outData.location.stationId) - 1);
            outData.location.stationId[sizeof(outData.location.stationId) - 1] = '\0';
            foundTempStation = true;
            break;
        }
        if (!haveFallbackObs && candObs.valid) {
            fallbackObs = candObs;
            strncpy(fallbackStationId, candId, sizeof(fallbackStationId) - 1);
            fallbackStationId[sizeof(fallbackStationId) - 1] = '\0';
            haveFallbackObs = true;
        }
    }

    if (!foundTempStation && haveFallbackObs) {
        outData.current = fallbackObs;
        strncpy(outData.location.stationId, fallbackStationId, sizeof(outData.location.stationId) - 1);
        outData.location.stationId[sizeof(outData.location.stationId) - 1] = '\0';
    }

    if (!haveNtpTime) {
        if (outData.current.timestampUtc > 1700000000LL) {
            nowUtc = outData.current.timestampUtc;
            Serial.println("Warning: NTP failed, using observation timestamp");
        } else {
            if (errBuf) snprintf(errBuf, errBufSize, "NTP time sync failed");
            return false;
        }
    }
    outData.updatedUtc = nowUtc;

    // Forecast covers the next 16 upcoming full hours
    int64_t startHourUtc = ((nowUtc / 3600LL) + 1LL) * 3600LL;

    // 4. Fetch 3-period text/icon summary forecast FIRST so /gridpoints can accumulate
    //    rain totals over each period's exact [startTime, endTime) window (non-fatal)
    if (outData.location.forecastUrl[0] != '\0') {
        char fcstErr[64] = {0};
        if (!fetchWeatherJson(outData.location.forecastUrl, parseForecastPeriodsAdapter,
                              &outData, fcstErr, sizeof(fcstErr))) {
            Serial.printf("Warning: summary forecast fetch failed (%s)\n", fcstErr);
        }
    }

    // 5. Fetch raw gridpoint forecast (temperature in C, quantitativePrecipitation in mm)
    GridParseTarget gridTarget = { &outData, startHourUtc };
    if (!fetchWeatherJson(outData.location.forecastGridUrl, parseGridAdapter, &gridTarget,
                          errBuf, errBufSize)) {
        rtcCacheMagic = 0;
        return false;
    }

    Serial.printf("Forecast ready: %d hours, 24h temp %.1f..%.1f C, 16h total %.2f mm, max PoP %.0f%%, %d QPF blocks\n",
                  FORECAST_HOURS, outData.temp24hLowC, outData.temp24hHighC,
                  outData.totalPrecipMm, outData.maxPopPct,
                  outData.precipBlockCount);
    Serial.printf("Current wind (after fallback): %s (%.1f km/h, dir=%s %.0f deg)\n",
                  outData.current.hasWindSpeed ? "ok" : "null", outData.current.windKmh,
                  outData.current.hasWindDir ? "ok" : "null", outData.current.windDeg);

    if (outData.summaryPeriodCount > 0) {
        Serial.printf("Summary periods ready: %d\n", outData.summaryPeriodCount);
        for (int i = 0; i < outData.summaryPeriodCount; i++) {
            const ForecastPeriod &fp = outData.summaryPeriods[i];
            Serial.printf("  [%d] %s: %s (%.1f C, PoP %.0f%%, rain=%s %.2f mm)\n",
                          i, fp.name, fp.shortForecast, fp.tempC, fp.popPct,
                          fp.hasPrecip ? "ok" : "null", fp.precipMm);
        }
    }
    for (int i = 0; i < outData.precipBlockCount; i++) {
        LocalTimeParts st = utcToLocalParts(outData.precipBlocks[i].startUtc);
        LocalTimeParts en = utcToLocalParts(outData.precipBlocks[i].endUtc);
        char stLbl[12], enLbl[12];
        formatClockTime(stLbl, sizeof(stLbl), st.hour, st.minute, gTimeFormat, true);
        formatClockTime(enLbl, sizeof(enLbl), en.hour, en.minute, gTimeFormat, true);
        int durH = static_cast<int>(lround((outData.precipBlocks[i].endUtc - outData.precipBlocks[i].startUtc) / 3600.0));
        Serial.printf("  QPF %s-%s (%dh): %.2f mm\n",
                      stLbl, enLbl, durH, outData.precipBlocks[i].totalMm);
    }
    Serial.print("  PoP%:");
    for (int i = 0; i < FORECAST_HOURS; i++) {
        Serial.printf(" %.0f", outData.hourly[i].hasPop ? outData.hourly[i].popPct : -1.0f);
    }
    Serial.println();
    return true;
}

// =============================================================================
// Display refresh & power management
// =============================================================================

static void flushDisplayBuffer() {
    pinMode(EPD_POWER_PIN, OUTPUT);
    digitalWrite(EPD_POWER_PIN, HIGH);
    delay(50);

    EPD_GPIOInit();
    EPD_FastMode1Init();
    EPD_Display_Clear();
    EPD_Update();
    EPD_Display(ImageBW);
    EPD_FastUpdate();
    EPD_DeepSleep();

    // Cut panel power while idle / sleeping
    digitalWrite(EPD_POWER_PIN, LOW);
}

static void initButtons() {
    static const int pins[] = {
        BTN_MENU_PIN, BTN_EXIT_PIN, BTN_ROCKER_LEFT, BTN_ROCKER_RIGHT, BTN_ROCKER_PRESS
    };
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        rtc_gpio_deinit(static_cast<gpio_num_t>(pins[i]));
        pinMode(pins[i], INPUT_PULLUP);
    }
}

static void waitForButtonRelease(int pin, uint32_t maxWaitMs = 600) {
    uint32_t start = millis();
    while (digitalRead(pin) == LOW && (millis() - start < maxWaitMs)) {
        delay(10);
    }
    delay(30);
}

static ButtonEvent pollButtonEvent() {
    struct BtnMap { int pin; ButtonEvent ev; const char *name; };
    static const BtnMap buttons[] = {
        { BTN_MENU_PIN,     BTN_MENU,  "MENU" },
        { BTN_EXIT_PIN,     BTN_EXIT,  "EXIT" },
        { BTN_ROCKER_LEFT,  BTN_LEFT,  "ROCKER_LEFT" },
        { BTN_ROCKER_RIGHT, BTN_RIGHT, "ROCKER_RIGHT" },
        { BTN_ROCKER_PRESS, BTN_PRESS, "ROCKER_PRESS" }
    };

    for (size_t i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++) {
        if (digitalRead(buttons[i].pin) == LOW) {
            delay(25); // debounce
            if (digitalRead(buttons[i].pin) == LOW) {
                Serial.printf("BTN: %s (GPIO %d)\n", buttons[i].name, buttons[i].pin);
                waitForButtonRelease(buttons[i].pin);
                return buttons[i].ev;
            }
        }
    }
    return BTN_NONE;
}

static void enterDeepSleep(uint64_t sleepSeconds) {
    disconnectWiFi();

    // Wake on Menu button (GPIO 2) OR any rocker action (GPIO 4, 5, 6), all active-LOW
    static const int wakePins[] = {
        BTN_MENU_PIN, BTN_ROCKER_LEFT, BTN_ROCKER_RIGHT, BTN_ROCKER_PRESS
    };
    uint64_t wakeMask = 0;
    for (size_t i = 0; i < sizeof(wakePins) / sizeof(wakePins[0]); i++) {
        waitForButtonRelease(wakePins[i], 500);
        gpio_num_t pin = static_cast<gpio_num_t>(wakePins[i]);
        rtc_gpio_init(pin);
        rtc_gpio_set_direction(pin, RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pullup_en(pin);
        rtc_gpio_pulldown_dis(pin);
        wakeMask |= (1ULL << wakePins[i]);
    }
    esp_sleep_enable_ext1_wakeup(wakeMask, ESP_EXT1_WAKEUP_ANY_LOW);

    if (sleepSeconds < 5) sleepSeconds = 5;
    uint64_t sleepUs = sleepSeconds * 1000000ULL;
    Serial.printf("Entering deep sleep for %llu s (Menu=menu, Rocker=toggle view)...\n",
                  static_cast<unsigned long long>(sleepSeconds));
    Serial.flush();
    esp_sleep_enable_timer_wakeup(sleepUs);
    esp_deep_sleep_start();
}

static uint64_t remainingSleepSeconds() {
    time_t now = time(nullptr);
    if (rtcNextRefreshUtc > 0 && now > 1700000000L) {
        int64_t rem = rtcNextRefreshUtc - static_cast<int64_t>(now);
        if (rem >= 10) return static_cast<uint64_t>(rem);
        return 10;
    }
    return static_cast<uint64_t>(gRefreshIntervalMin) * 60ULL;
}

// =============================================================================
// Interactive menu loop (Menu = enter/select, Rocker = move, Exit = back)
// =============================================================================

static void populateMenuState(MenuViewState &state) {
    const EditableLocation &cfg = getActiveLocation();
    state.selectedMain = MENU_ITEM_TIME;
    state.selectedUnit = static_cast<int>(gActiveUnits);
    state.activeUnits = gActiveUnits;
    state.activeTimeFormat = gTimeFormat;
    state.selectedLocation = gLocationIndex;
    state.activeLocation = gLocationIndex;
    state.locations = gLocations;
    state.locationCount = gLocationCount;
    state.lat = cfg.lat;
    state.lon = cfg.lon;
    state.ssid = gWifiSsid;
    state.lastIp = rtcLastIp;
    state.timeZone = getActiveTzPosix();
    state.refreshIntervalMin = gRefreshIntervalMin;
    state.setupApMode = false;
    state.setupApSsid = "";
    state.setupWebUrl = "";
}

static WebSetupInfo gWebSetupInfo = {};
static MenuViewState *gActiveSetupMenuState = nullptr;
static uint32_t *gActiveSetupTimerMs = nullptr;

static void webSetupOnUnitsChanged() {
    if (gActiveSetupMenuState) {
        gActiveSetupMenuState->activeUnits = gActiveUnits;
        gActiveSetupMenuState->selectedUnit = static_cast<int>(gActiveUnits);
    }
}

static void webSetupOnTimeFormatChanged() {
    if (gActiveSetupMenuState) {
        gActiveSetupMenuState->activeTimeFormat = gTimeFormat;
    }
}

static void webSetupOnRefreshChanged() {
    if (gActiveSetupMenuState) {
        gActiveSetupMenuState->refreshIntervalMin = gRefreshIntervalMin;
    }
}

static void webSetupOnLocationChanged() {
    rtcCacheMagic = 0;
    rtcDataMagic = 0;
    if (gActiveSetupMenuState) {
        const EditableLocation &cfg = getActiveLocation();
        gActiveSetupMenuState->activeLocation = gLocationIndex;
        gActiveSetupMenuState->selectedLocation = gLocationIndex;
        gActiveSetupMenuState->lat = cfg.lat;
        gActiveSetupMenuState->lon = cfg.lon;
        gActiveSetupMenuState->timeZone = getActiveTzPosix();
    }
}

static void webSetupOnWifiChanged() {
    gWifiChangedInSession = true;
}

static void webSetupOnActivity() {
    if (gActiveSetupTimerMs) {
        *gActiveSetupTimerMs = millis();
    }
}

static void beginSetupServer(MenuViewState *menuState, bool tryConnectSta, uint32_t *timerMs) {
    if (tryConnectSta && WiFi.status() != WL_CONNECTED && gWifiSsid[0] != '\0') {
        char msg[64];
        snprintf(msg, sizeof(msg), "Connecting to %s...", gWifiSsid);
        renderStatusScreen("Starting Setup", msg);
        flushDisplayBuffer();
        connectWiFi();
    }

    gActiveSetupMenuState = menuState;
    gActiveSetupTimerMs = timerMs;

    WebSetupCallbacks cb = {};
    cb.locations = gLocations;
    cb.locationCount = gLocationCount;
    cb.activeLocationIndex = &gLocationIndex;
    cb.activeUnits = &gActiveUnits;
    cb.activeTimeFormat = &gTimeFormat;
    cb.refreshIntervalMin = &gRefreshIntervalMin;
    cb.refreshFromNvs = &gRefreshFromNvs;
    cb.wifiSsid = gWifiSsid;
    cb.wifiSsidSize = sizeof(gWifiSsid);
    cb.wifiPass = gWifiPass;
    cb.wifiPassSize = sizeof(gWifiPass);
    cb.saveUnits = saveUnitPreference;
    cb.saveTimeFormat = saveTimeFormatPreference;
    cb.saveRefreshInterval = saveRefreshInterval;
    cb.clearRefreshInterval = clearRefreshInterval;
    cb.saveLocationSlot = saveLocationSlot;
    cb.saveLocationIndex = saveLocationIndex;
    cb.clearLocations = clearLocationOverrides;
    cb.saveWifi = saveWifiCredentials;
    cb.clearWifi = clearWifiCredentials;
    cb.resolveTz = resolveTzAlias;
    cb.authModeName = wifiAuthModeName;
    cb.onUnitsChanged = webSetupOnUnitsChanged;
    cb.onTimeFormatChanged = webSetupOnTimeFormatChanged;
    cb.onRefreshChanged = webSetupOnRefreshChanged;
    cb.onLocationChanged = webSetupOnLocationChanged;
    cb.onWifiChanged = webSetupOnWifiChanged;
    cb.onActivity = webSetupOnActivity;

    startWebSetup(cb, gWebSetupInfo);
    if (menuState) {
        menuState->setupApMode = gWebSetupInfo.apMode;
        menuState->setupApSsid = gWebSetupInfo.apSsid;
        menuState->setupWebUrl = gWebSetupInfo.url;
        menuState->lastIp = rtcLastIp;
    }
}

static void endSetupServer(MenuViewState *menuState) {
    stopWebSetup();
    memset(&gWebSetupInfo, 0, sizeof(gWebSetupInfo));
    gActiveSetupMenuState = nullptr;
    gActiveSetupTimerMs = nullptr;
    if (menuState) {
        menuState->setupApMode = false;
        menuState->setupApSsid = "";
        menuState->setupWebUrl = "";
    }
}

// Processes deferred Web Setup actions (connect WiFi, switch to AP, exit).
// Returns true if Setup mode should exit now.
static bool handleWebSetupAction(WebSetupAction act, MenuViewState *menuState,
                                 uint32_t *timerMs, bool *outWifiReady) {
    if (act == WEB_ACTION_NONE) return false;
    if (act == WEB_ACTION_EXIT) return true;

    if (act == WEB_ACTION_CONNECT_WIFI) {
        endSetupServer(menuState);
        char msg[64];
        snprintf(msg, sizeof(msg), "Connecting to %s...", gWifiSsid);
        renderStatusScreen("Connecting to WiFi", msg);
        flushDisplayBuffer();

        bool ok = connectWiFi();
        if (outWifiReady) *outWifiReady = ok;

        beginSetupServer(menuState, false, timerMs);
        char banner[128];
        if (ok) {
            snprintf(banner, sizeof(banner), "Connected to '%s' (%s).", gWifiSsid, rtcLastIp);
            setWebSetupBanner(banner, false);
        } else {
            snprintf(banner, sizeof(banner),
                     "Could not connect to '%s'. Check SSID/password and try again.", gWifiSsid);
            setWebSetupBanner(banner, true);
        }
        if (menuState) {
            renderSetupScreen(*menuState);
            flushDisplayBuffer();
        }
        if (timerMs) *timerMs = millis();
        return false;
    }

    if (act == WEB_ACTION_SWITCH_AP) {
        endSetupServer(menuState);
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        delay(100);
        rtcLastIp[0] = '\0';
        if (outWifiReady) *outWifiReady = false;

        beginSetupServer(menuState, false, timerMs);
        setWebSetupBanner("Cleared saved Wi-Fi credentials. Running in Setup AP mode.", false);
        if (menuState) {
            renderSetupScreen(*menuState);
            flushDisplayBuffer();
        }
        if (timerMs) *timerMs = millis();
        return false;
    }

    return false;
}

static void renderHomeView() {
    if (gHomeView == HOME_VIEW_SUMMARY) {
        renderWeatherSummary(rtcWeatherData, utcToLocalParts, gActiveUnits, gTimeFormat);
    } else {
        renderWeatherDashboard(rtcWeatherData, utcToLocalParts, gActiveUnits, gTimeFormat);
    }
}

static void renderScreen(ScreenId screen, const MenuViewState &state) {
    switch (screen) {
        case SCREEN_MENU:
            renderMainMenu(state, rtcWeatherData);
            break;
        case SCREEN_UNITS:
            renderUnitsMenu(state);
            break;
        case SCREEN_LOCATION:
            renderLocationScreen(state, rtcWeatherData);
            break;
        case SCREEN_SETUP:
            renderSetupScreen(state);
            break;
        case SCREEN_HOME:
        default:
            renderHomeView();
            break;
    }
    flushDisplayBuffer();
}

static void runMenuLoop() {
    initButtons();
    waitForButtonRelease(BTN_MENU_PIN, 600);

    MenuViewState state;
    populateMenuState(state);

    ScreenId currentScreen = SCREEN_MENU;
    renderScreen(currentScreen, state);

    uint32_t lastActivityMs = millis();

    while (millis() - lastActivityMs <
           ((currentScreen == SCREEN_SETUP) ? SETUP_TIMEOUT_MS : MENU_TIMEOUT_MS)) {
        // Allow both Web Setup and USB Serial Setup commands inside the Setup screen
        if (currentScreen == SCREEN_SETUP) {
            WebSetupAction webAct = pollWebSetup();
            if (handleWebSetupAction(webAct, &state, &lastActivityMs, nullptr)) {
                endSetupServer(&state);
                break; // Exit Menu loop directly so Home refreshes immediately
            }

            char lineBuf[128];
            if (pollSerialLine(lineBuf, sizeof(lineBuf))) {
                bool exitSetup = false;
                bool redrawSetup = false;
                bool connectedNow = false;
                bool validCmd = handleSerialWifiCommand(lineBuf, &state, &exitSetup, &redrawSetup, &connectedNow);
                if (validCmd) {
                    lastActivityMs = millis();
                }
                if (connectedNow) {
                    // Restart Web Setup on the newly connected STA IP
                    endSetupServer(&state);
                    beginSetupServer(&state, false, &lastActivityMs);
                    redrawSetup = true;
                }
                if (exitSetup) {
                    endSetupServer(&state);
                    currentScreen = SCREEN_MENU;
                    renderScreen(currentScreen, state);
                    lastActivityMs = millis();
                    continue;
                }
                if (redrawSetup) {
                    renderScreen(currentScreen, state);
                    lastActivityMs = millis();
                }
                continue;
            }
        }

        ButtonEvent ev = pollButtonEvent();
        if (ev == BTN_NONE) {
            delay(20);
            continue;
        }
        lastActivityMs = millis();

        bool needsRedraw = false;

        if (currentScreen == SCREEN_MENU) {
            if (ev == BTN_LEFT) {
                state.selectedMain = (state.selectedMain + MENU_ITEM_COUNT - 1) % MENU_ITEM_COUNT;
                needsRedraw = true;
            } else if (ev == BTN_RIGHT) {
                state.selectedMain = (state.selectedMain + 1) % MENU_ITEM_COUNT;
                needsRedraw = true;
            } else if (ev == BTN_MENU || ev == BTN_PRESS) {
                if (state.selectedMain == MENU_ITEM_TIME) {
                    gTimeFormat = (gTimeFormat == TIME_FORMAT_12H) ? TIME_FORMAT_24H : TIME_FORMAT_12H;
                    state.activeTimeFormat = gTimeFormat;
                    saveTimeFormatPreference(gTimeFormat);
                    Serial.printf("Time format toggled -> %s\n",
                                  (gTimeFormat == TIME_FORMAT_12H) ? "12-hour (AM/PM)" : "24-hour");
                } else if (state.selectedMain == MENU_ITEM_UNITS) {
                    state.selectedUnit = static_cast<int>(state.activeUnits);
                    currentScreen = SCREEN_UNITS;
                } else if (state.selectedMain == MENU_ITEM_LOCATION) {
                    state.selectedLocation = state.activeLocation;
                    currentScreen = SCREEN_LOCATION;
                } else if (state.selectedMain == MENU_ITEM_SETUP) {
                    currentScreen = SCREEN_SETUP;
                    beginSetupServer(&state, true, &lastActivityMs);
                    printSerialWifiHelp();
                    printSerialWifiStatus();
                }
                needsRedraw = true;
            } else if (ev == BTN_EXIT) {
                // Return to Home weather screen
                break;
            }
        } else if (currentScreen == SCREEN_UNITS) {
            if (ev == BTN_LEFT || ev == BTN_RIGHT) {
                state.selectedUnit = (state.selectedUnit == UNIT_METRIC) ? UNIT_IMPERIAL : UNIT_METRIC;
                needsRedraw = true;
            } else if (ev == BTN_MENU || ev == BTN_PRESS) {
                UnitSystem chosen = static_cast<UnitSystem>(state.selectedUnit);
                if (chosen != gActiveUnits) {
                    gActiveUnits = chosen;
                    state.activeUnits = chosen;
                    saveUnitPreference(chosen);
                    Serial.printf("Units saved: %s\n",
                                  (chosen == UNIT_IMPERIAL) ? "Imperial" : "Metric");
                }
                currentScreen = SCREEN_MENU;
                needsRedraw = true;
            } else if (ev == BTN_EXIT) {
                currentScreen = SCREEN_MENU;
                needsRedraw = true;
            }
        } else if (currentScreen == SCREEN_LOCATION) {
            if (ev == BTN_LEFT && state.locationCount > 0) {
                state.selectedLocation =
                    (state.selectedLocation + state.locationCount - 1) % state.locationCount;
                needsRedraw = true;
            } else if (ev == BTN_RIGHT && state.locationCount > 0) {
                state.selectedLocation =
                    (state.selectedLocation + 1) % state.locationCount;
                needsRedraw = true;
            } else if (ev == BTN_MENU || ev == BTN_PRESS) {
                int chosen = state.selectedLocation;
                if (chosen < 0 || chosen >= gLocationCount) chosen = 0;
                if (chosen != gLocationIndex) {
                    gLocationIndex = chosen;
                    state.activeLocation = chosen;
                    state.lat = gLocations[chosen].lat;
                    state.lon = gLocations[chosen].lon;
                    state.timeZone = getActiveTzPosix();
                    saveLocationIndex(chosen);
                    // Invalidate cached location/forecast so Home fetches the new city
                    rtcCacheMagic = 0;
                    rtcDataMagic = 0;
                    Serial.printf("Location saved: [%d] %s\n",
                                  chosen + 1, gLocations[chosen].label);
                }
                currentScreen = SCREEN_MENU;
                needsRedraw = true;
            } else if (ev == BTN_EXIT) {
                currentScreen = SCREEN_MENU;
                needsRedraw = true;
            }
        } else {
            // Setup submenu: Exit goes back to Menu and stops Web Setup
            if (ev == BTN_EXIT || ev == BTN_MENU || ev == BTN_PRESS) {
                endSetupServer(&state);
                currentScreen = SCREEN_MENU;
                needsRedraw = true;
            }
        }

        if (needsRedraw) {
            renderScreen(currentScreen, state);
            lastActivityMs = millis(); // reset timeout after slow e-ink draw completes
        }
    }

    endSetupServer(&state);
}

// =============================================================================
// Arduino entry points
// =============================================================================

void setup() {
    Serial.begin(115200);
    delay(150);
    Serial.println();
    Serial.println("=== ESP32-S3 E-Ink Weather Display ===");

    gActiveUnits = loadUnitPreference();
    gTimeFormat = loadTimeFormatPreference();
    loadRefreshInterval();
    loadLocations();
    gLocationIndex = loadLocationIndex(gLocationCount);
    gHomeView = loadHomeView();
    loadWifiCredentials();
    gWifiChangedInSession = false;
    const EditableLocation &activeLoc = getActiveLocation();

    Paint_NewImage(ImageBW, EPD_W, EPD_H, Rotation, WHITE);
    Paint_Clear(WHITE);

    esp_sleep_wakeup_cause_t wakeCause = esp_sleep_get_wakeup_cause();
    Serial.printf("Wake cause: %d | Units: %s | Time: %s | View: %s | Refresh: %dm | Location: [%d] %s | WiFi: %s\n",
                  static_cast<int>(wakeCause),
                  (gActiveUnits == UNIT_IMPERIAL) ? "Imperial" : "Metric",
                  (gTimeFormat == TIME_FORMAT_12H) ? "12h" : "24h",
                  (gHomeView == HOME_VIEW_SUMMARY) ? "Summary" : "Plots",
                  gRefreshIntervalMin,
                  gLocationIndex + 1, activeLoc.label,
                  gWifiSsid[0] ? gWifiSsid : "(not set)");

    // Woken by Menu button or Rocker switch
    if (wakeCause == ESP_SLEEP_WAKEUP_EXT1) {
        uint64_t wakeStatus = esp_sleep_get_ext1_wakeup_status();
        bool menuPressed = (wakeStatus & (1ULL << BTN_MENU_PIN)) != 0;
        bool rockerPressed = (wakeStatus & ((1ULL << BTN_ROCKER_LEFT) |
                                            (1ULL << BTN_ROCKER_RIGHT) |
                                            (1ULL << BTN_ROCKER_PRESS))) != 0;
        Serial.printf("EXT1 wake status: 0x%llx (menu=%d, rocker=%d)\n",
                      static_cast<unsigned long long>(wakeStatus),
                      menuPressed ? 1 : 0, rockerPressed ? 1 : 0);

        applyTimezone();

        if (menuPressed) {
            runMenuLoop();
        } else if (rockerPressed) {
            // Toggle between Plots view and 3-column Summary view (no WiFi fetch)
            gHomeView = (gHomeView == HOME_VIEW_PLOTS) ? HOME_VIEW_SUMMARY : HOME_VIEW_PLOTS;
            saveHomeView(gHomeView);
            Serial.printf("Toggled home view -> %s\n",
                          (gHomeView == HOME_VIEW_SUMMARY) ? "Summary" : "Plots");
        }

        if (!gWifiChangedInSession && hasCachedWeatherData()) {
            renderHomeView();
            flushDisplayBuffer();
            enterDeepSleep(remainingSleepSeconds());
            return;
        }
        // Location/WiFi changed (or no cached forecast yet): show quick loading screen and fetch
        char loadMsg[64];
        snprintf(loadMsg, sizeof(loadMsg), "Fetching weather for %s...", getActiveLocation().label);
        renderStatusScreen(gWifiChangedInSession ? "Updating WiFi" : "Updating Location", loadMsg);
        flushDisplayBuffer();
    }

    bool wifiReady = connectWiFi();
    if (!wifiReady) {
        initButtons();
        MenuViewState bootSetupState;
        populateMenuState(bootSetupState);

        uint32_t waitStart = millis();
        beginSetupServer(&bootSetupState, false, &waitStart);
        renderSetupScreen(bootSetupState);
        flushDisplayBuffer();

        // Wait for Web Setup or Serial Setup commands before going to sleep
        printSerialWifiHelp();
        printSerialWifiStatus();
        waitStart = millis();
        while (millis() - waitStart < SETUP_TIMEOUT_MS) {
            WebSetupAction webAct = pollWebSetup();
            if (handleWebSetupAction(webAct, &bootSetupState, &waitStart, &wifiReady)) {
                break;
            }

            char lineBuf[128];
            if (pollSerialLine(lineBuf, sizeof(lineBuf))) {
                bool exitSetup = false;
                bool connectedNow = false;
                bool redrawSetup = false;
                bool validCmd = handleSerialWifiCommand(lineBuf, &bootSetupState, &exitSetup, &redrawSetup, &connectedNow);
                if (validCmd) {
                    waitStart = millis();
                }
                if (connectedNow) {
                    wifiReady = true;
                    break;
                }
                if (exitSetup) {
                    break;
                }
                if (redrawSetup) {
                    renderSetupScreen(bootSetupState);
                    flushDisplayBuffer();
                    waitStart = millis();
                }
            }

            if (pollButtonEvent() == BTN_EXIT) {
                break;
            }
            delay(20);
        }

        endSetupServer(&bootSetupState);
        if (!wifiReady && gWifiChangedInSession && gWifiSsid[0] != '\0') {
            char msg[64];
            snprintf(msg, sizeof(msg), "Connecting to %s...", gWifiSsid);
            renderStatusScreen("Connecting to WiFi", msg);
            flushDisplayBuffer();
            wifiReady = connectWiFi();
        }
    }

    if (!wifiReady) {
        enterDeepSleep(static_cast<uint64_t>(gRefreshIntervalMin) * 60ULL);
        return;
    }

    char errBuf[96] = {0};
    if (fetchWeatherData(rtcWeatherData, errBuf, sizeof(errBuf))) {
        rtcDataMagic = RTC_CACHE_MAGIC;
        rtcNextRefreshUtc = rtcWeatherData.updatedUtc +
                            static_cast<int64_t>(gRefreshIntervalMin) * 60LL;
        renderHomeView();
    } else {
        Serial.printf("ERROR: %s\n", errBuf);
        renderErrorScreen("Weather Fetch Failed",
                          errBuf,
                          "Check CONFIGURED_LOCATIONS and WEATHER_USER_AGENT in config.h. Retrying next wake.");
    }

    flushDisplayBuffer();
    enterDeepSleep(static_cast<uint64_t>(gRefreshIntervalMin) * 60ULL);
}

void loop() {
    // Execution never reaches loop() because setup() ends in deep sleep.
}

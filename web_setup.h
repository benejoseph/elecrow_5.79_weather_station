#ifndef WEB_SETUP_H
#define WEB_SETUP_H

#include <Arduino.h>
#include <WiFi.h>
#include <stddef.h>
#include "weather_types.h"

struct WebSetupCallbacks {
    EditableLocation *locations;
    int locationCount;
    int *activeLocationIndex;
    UnitSystem *activeUnits;
    TimeFormat *activeTimeFormat;
    int *refreshIntervalMin;
    bool *refreshFromNvs;
    char *wifiSsid;
    size_t wifiSsidSize;
    char *wifiPass;
    size_t wifiPassSize;

    void (*saveUnits)(UnitSystem units);
    void (*saveTimeFormat)(TimeFormat fmt);
    void (*saveRefreshInterval)(int minutes);
    void (*clearRefreshInterval)();
    void (*saveLocationSlot)(int idx, const char *label, double lat, double lon, const char *tzPosix);
    void (*saveLocationIndex)(int idx);
    void (*clearLocations)();
    void (*saveWifi)(const char *ssid, const char *pass);
    void (*clearWifi)();
    const char *(*resolveTz)(const char *tzArg);
    const char *(*authModeName)(wifi_auth_mode_t mode);
    void (*onUnitsChanged)();
    void (*onTimeFormatChanged)();
    void (*onRefreshChanged)();
    void (*onLocationChanged)();
    void (*onWifiChanged)();
    void (*onActivity)();
};

struct WebSetupInfo {
    bool active;
    bool apMode;
    char apSsid[40];
    char url[48];
};

enum WebSetupAction {
    WEB_ACTION_NONE = 0,
    WEB_ACTION_EXIT,
    WEB_ACTION_CONNECT_WIFI,
    WEB_ACTION_SWITCH_AP
};

// Starts the HTTP setup server on port 80.
// If WiFi is already connected (WL_CONNECTED), serves on the current STA IP.
// Otherwise starts an open SoftAP (SETUP_AP_SSID) with captive-portal DNS at 192.168.4.1.
bool startWebSetup(const WebSetupCallbacks &cb, WebSetupInfo &outInfo);

// Polls DNS (if in AP mode) and HTTP clients.
// Returns a deferred action once the HTTP response has had time to flush.
WebSetupAction pollWebSetup();

// Sets a one-shot status banner shown on the next GET / page load.
void setWebSetupBanner(const char *msg, bool isError);

// Stops HTTP server, DNS server, and SoftAP (if started).
void stopWebSetup();

bool isWebSetupActive();

// Safely runs a synchronous WiFi scan in STA or AP+STA mode (stopping any
// pending background STA reconnect first so esp_wifi_scan_start does not fail with -2).
int scanWifiNetworksSafe();

#endif // WEB_SETUP_H

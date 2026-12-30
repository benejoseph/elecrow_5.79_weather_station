#include "web_setup.h"

#include <DNSServer.h>
#include <WebServer.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"

static WebServer *gServer = nullptr;
static DNSServer *gDns = nullptr;
static WebSetupCallbacks gCb = {};
static WebSetupInfo gInfo = {};

static char gBannerMsg[160] = "";
static bool gBannerIsError = false;
static WebSetupAction gPendingAction = WEB_ACTION_NONE;
static uint32_t gPendingActionMs = 0;

static void notifyActivity() {
    if (gCb.onActivity) gCb.onActivity();
}

void setWebSetupBanner(const char *msg, bool isError) {
    if (!msg) {
        gBannerMsg[0] = '\0';
        gBannerIsError = false;
        return;
    }
    strncpy(gBannerMsg, msg, sizeof(gBannerMsg) - 1);
    gBannerMsg[sizeof(gBannerMsg) - 1] = '\0';
    gBannerIsError = isError;
}

static void setBanner(const char *msg, bool isError) {
    setWebSetupBanner(msg, isError);
}

static void scheduleAction(WebSetupAction action) {
    gPendingAction = action;
    gPendingActionMs = millis();
}

static String htmlEscape(const char *src) {
    String out;
    if (!src) return out;
    out.reserve(strlen(src) + 8);
    for (const char *p = src; *p; ++p) {
        switch (*p) {
            case '&':  out += F("&amp;");  break;
            case '<':  out += F("&lt;");   break;
            case '>':  out += F("&gt;");   break;
            case '"':  out += F("&quot;"); break;
            case '\'': out += F("&#39;");  break;
            default:   out += *p;          break;
        }
    }
    return out;
}

static void sendTransitionPage(const char *title, const String &bodyHtml) {
    String page;
    page.reserve(512 + bodyHtml.length());
    page += F("<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
              "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
              "<title>");
    page += htmlEscape(title);
    page += F("</title><style>"
              "body{font-family:system-ui,sans-serif;max-width:540px;margin:40px auto;padding:16px;text-align:center;color:#1b1f23}"
              ".card{border:1px solid #d1d5da;border-radius:8px;padding:24px;background:#fff}"
              ".muted{color:#586069;font-size:.9rem}"
              "code{background:#f4f5f7;padding:2px 6px;border-radius:4px}"
              "</style></head><body><div class=\"card\"><h2>");
    page += htmlEscape(title);
    page += F("</h2>");
    page += bodyHtml;
    page += F("</div></body></html>");
    gServer->send(200, F("text/html; charset=utf-8"), page);
}

static bool parseStrictCoord(const String &s, double minVal, double maxVal, double *outVal) {
    String trimmed = s;
    trimmed.trim();
    while (trimmed.endsWith(",")) {
        trimmed.remove(trimmed.length() - 1);
    }
    if (trimmed.length() == 0) return false;
    char *endPtr = nullptr;
    double val = strtod(trimmed.c_str(), &endPtr);
    if (!endPtr || endPtr == trimmed.c_str() || *endPtr != '\0') return false;
    if (isnan(val) || isinf(val) || val < minVal || val > maxVal) return false;
    *outVal = val;
    return true;
}

static void sendRedirectHome() {
    gServer->sendHeader(F("Location"), F("/"), true);
    gServer->send(303, F("text/plain"), F("Redirecting..."));
}

static const char PAGE_HEAD[] PROGMEM = R"RAW(<!DOCTYPE html>
<html lang="en"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Elecrow Weather Station</title>
<style>
*{box-sizing:border-box}
body{font-family:system-ui,-apple-system,sans-serif;background:#f4f5f7;color:#1b1f23;margin:0;padding:16px}
.wrap{max-width:760px;margin:0 auto}
h1{font-size:1.35rem;margin:0 0 4px}
.sub{color:#586069;font-size:.9rem;margin:0 0 16px}
.card{background:#fff;border:1px solid #d1d5da;border-radius:8px;padding:16px;margin-bottom:16px}
h2{font-size:1.05rem;margin:0 0 12px;border-bottom:1px solid #eaecef;padding-bottom:6px}
.msg{padding:10px 12px;border-radius:6px;margin-bottom:14px;font-size:.92rem}
.ok{background:#e6ffed;border:1px solid #34d058;color:#176f2c}
.err{background:#ffeef0;border:1px solid #d73a49;color:#86181d}
label{display:block;font-size:.85rem;font-weight:600;margin-bottom:4px}
input[type=text],input[type=password],input[type=number]{width:100%;padding:8px 10px;border:1px solid #c6cbd1;border-radius:5px;font-size:.95rem}
.row{display:flex;gap:10px;flex-wrap:wrap;align-items:center;margin-bottom:10px}
.inline-lbl{display:inline-flex;align-items:center;gap:6px;font-weight:500;margin:0 14px 0 0;cursor:pointer}
.btn{display:inline-block;padding:8px 14px;border-radius:5px;border:1px solid #1b1f23;background:#1b1f23;color:#fff;font-size:.9rem;font-weight:600;cursor:pointer;text-decoration:none}
.btn2{background:#fff;color:#1b1f23;border-color:#959da5}
.btn-danger{background:#fff;color:#cb2431;border-color:#cb2431}
.btn-go{background:#22863a;border-color:#22863a;color:#fff}
.loc-grid{display:grid;grid-template-columns:36px 1.4fr .85fr .85fr 1.2fr;gap:8px;align-items:center;margin-bottom:8px}
.loc-hdr{font-size:.78rem;font-weight:700;color:#586069}
.hint{font-size:.8rem;color:#586069;margin:6px 0 12px}
.scan-list{border:1px solid #e1e4e8;border-radius:6px;margin:10px 0 12px;max-height:220px;overflow-y:auto}
.scan-item{display:flex;justify-content:space-between;padding:8px 10px;border-bottom:1px solid #eaecef;cursor:pointer;font-size:.88rem}
.scan-item:last-child{border-bottom:none}
.scan-item:hover{background:#f1f8ff}
.meta{color:#586069;font-size:.8rem}
@media(max-width:640px){
  .loc-hdr{display:none}
  .loc-grid{grid-template-columns:1fr 1fr;padding:10px;border:1px solid #eaecef;border-radius:6px}
  .loc-grid .slot-act{grid-column:1 / -1}
  .loc-grid .slot-lbl{grid-column:1 / -1}
  .loc-grid .slot-tz{grid-column:1 / -1}
}
</style>
<script>
function pickSsid(s){var el=document.getElementById('wifi_ssid');if(el){el.value=s;el.focus();}}
</script>
</head><body><div class="wrap">
)RAW";

static void handleRoot() {
    notifyActivity();
    bool doScan = gServer->hasArg(F("scan")) && gServer->arg(F("scan")) == F("1");

    gServer->setContentLength(CONTENT_LENGTH_UNKNOWN);
    gServer->send(200, F("text/html; charset=utf-8"), F(""));
    gServer->sendContent_P(PAGE_HEAD);

    String chunk;
    chunk.reserve(1024);

    // Header
    chunk += F("<h1>Elecrow Weather Station</h1>");
    chunk += F("<p class=\"sub\">Mode: <strong>");
    if (gInfo.apMode) {
        chunk += F("Setup AP (");
        chunk += htmlEscape(gInfo.apSsid);
        chunk += F(")</strong> &middot; ");
    } else {
        chunk += F("Wi-Fi Connected (");
        chunk += htmlEscape(gCb.wifiSsid);
        chunk += F(")</strong> &middot; ");
    }
    chunk += htmlEscape(gInfo.url);
    chunk += F("</p>");

    // Optional banner message (one-shot)
    if (gBannerMsg[0] != '\0') {
        chunk += gBannerIsError ? F("<div class=\"msg err\">") : F("<div class=\"msg ok\">");
        chunk += htmlEscape(gBannerMsg);
        chunk += F("</div>");
        gBannerMsg[0] = '\0';
        gBannerIsError = false;
    }

    // Done / Exit bar
    chunk += F("<div class=\"card\"><div class=\"row\" style=\"justify-content:space-between;margin:0\">"
               "<span>Finished configuring? Exit Setup to refresh the weather display.</span>"
               "<form method=\"POST\" action=\"/exit\" style=\"margin:0\">"
               "<button class=\"btn btn-go\" type=\"submit\">Done &amp; Refresh Display</button>"
               "</form></div></div>");

    // Units card
    bool isImp = (gCb.activeUnits && (*gCb.activeUnits == UNIT_IMPERIAL));
    chunk += F("<div class=\"card\"><h2>Units</h2>"
               "<form method=\"POST\" action=\"/save-units\"><div class=\"row\">"
               "<label class=\"inline-lbl\"><input type=\"radio\" name=\"units\" value=\"metric\"");
    if (!isImp) chunk += F(" checked");
    chunk += F("> Metric (&deg;C, mm, km/h)</label>"
               "<label class=\"inline-lbl\"><input type=\"radio\" name=\"units\" value=\"imperial\"");
    if (isImp) chunk += F(" checked");
    chunk += F("> Imperial (&deg;F, in, mph)</label>"
               "</div><button class=\"btn\" type=\"submit\">Save Units</button></form></div>");

    // Time Format card
    bool is12h = (gCb.activeTimeFormat && (*gCb.activeTimeFormat == TIME_FORMAT_12H));
    chunk += F("<div class=\"card\"><h2>Time Format</h2>"
               "<form method=\"POST\" action=\"/save-time-format\"><div class=\"row\">"
               "<label class=\"inline-lbl\"><input type=\"radio\" name=\"time_format\" value=\"24\"");
    if (!is12h) chunk += F(" checked");
    chunk += F("> 24-hour (15:30)</label>"
               "<label class=\"inline-lbl\"><input type=\"radio\" name=\"time_format\" value=\"12\"");
    if (is12h) chunk += F(" checked");
    chunk += F("> 12-hour (3:30 PM)</label>"
               "</div><button class=\"btn\" type=\"submit\">Save Time Format</button></form></div>");

    // Refresh Interval card
    int curRefreshMin = gCb.refreshIntervalMin ? *gCb.refreshIntervalMin : REFRESH_INTERVAL_MIN;
    if (curRefreshMin < 1) curRefreshMin = 1;
    int defaultRefreshMin = (REFRESH_INTERVAL_MIN < 1) ? 1 : REFRESH_INTERVAL_MIN;
    bool isCustomRefresh = (gCb.refreshFromNvs && *gCb.refreshFromNvs);
    chunk += F("<div class=\"card\"><h2>Refresh Interval</h2>"
               "<form method=\"POST\" action=\"/save-refresh\">"
               "<div class=\"row\">"
               "<label for=\"refresh_min\" style=\"margin:0\">Interval (minutes):</label>"
               "<input id=\"refresh_min\" type=\"number\" name=\"refresh_min\" min=\"1\" max=\"1440\" step=\"1\" required style=\"max-width:120px\" value=\"");
    chunk += String(curRefreshMin);
    chunk += F("\"><button class=\"btn\" type=\"submit\">Save Interval</button>"
               "<button class=\"btn btn2\" type=\"submit\" formaction=\"/reset-refresh\" formmethod=\"POST\">Reset to Default</button>"
               "</div><p class=\"hint\">Minimum: 1 minute (max 1440 min). Default from <code>config.h</code>: ");
    chunk += String(defaultRefreshMin);
    chunk += F(" min. Currently using <strong>");
    chunk += isCustomRefresh ? F("custom NVS override") : F("config.h default");
    chunk += F("</strong>.</p></form></div>");

    gServer->sendContent(chunk);
    chunk = "";

    // Locations card
    chunk += F("<div class=\"card\"><h2>Locations (U.S. / api.weather.gov)</h2>"
               "<form method=\"POST\" action=\"/save-locations\">"
               "<div class=\"loc-grid loc-hdr\">"
               "<div>Use</div><div>City, ST</div><div>Latitude</div><div>Longitude</div><div>Timezone</div>"
               "</div>");
    gServer->sendContent(chunk);

    int activeIdx = gCb.activeLocationIndex ? *gCb.activeLocationIndex : 0;
    for (int i = 0; i < gCb.locationCount; i++) {
        chunk = "";
        char numBuf[24];
        chunk += F("<div class=\"loc-grid\">");
        chunk += F("<div class=\"slot-act\"><label class=\"inline-lbl\">"
                   "<input type=\"radio\" name=\"active\" value=\"");
        chunk += String(i + 1);
        chunk += F("\"");
        if (i == activeIdx) chunk += F(" checked");
        chunk += F("> #");
        chunk += String(i + 1);
        chunk += F("</label></div>");

        chunk += F("<div class=\"slot-lbl\"><input type=\"text\" name=\"lbl_");
        chunk += String(i);
        chunk += F("\" maxlength=\"31\" placeholder=\"City, ST\" value=\"");
        chunk += htmlEscape(gCb.locations[i].label);
        chunk += F("\"></div>");

        snprintf(numBuf, sizeof(numBuf), "%.4f", gCb.locations[i].lat);
        chunk += F("<div><input type=\"text\" name=\"lat_");
        chunk += String(i);
        chunk += F("\" placeholder=\"Lat\" value=\"");
        chunk += numBuf;
        chunk += F("\"></div>");

        snprintf(numBuf, sizeof(numBuf), "%.4f", gCb.locations[i].lon);
        chunk += F("<div><input type=\"text\" name=\"lon_");
        chunk += String(i);
        chunk += F("\" placeholder=\"Lon\" value=\"");
        chunk += numBuf;
        chunk += F("\"></div>");

        chunk += F("<div class=\"slot-tz\"><input type=\"text\" name=\"tz_");
        chunk += String(i);
        chunk += F("\" maxlength=\"39\" placeholder=\"PT/MT/AZ/CT/ET or POSIX\" value=\"");
        chunk += htmlEscape(gCb.locations[i].tzPosix);
        chunk += F("\"></div>");

        chunk += F("</div>");
        gServer->sendContent(chunk);
    }

    chunk = "";
    chunk += F("<p class=\"hint\"><strong>Timezone:</strong> Enter a shortcut (<code>PT</code>, <code>MT</code>, <code>AZ</code>, "
               "<code>CT</code>, <code>ET</code>, <code>AK</code>, <code>HI</code>, <code>UTC</code>) or a POSIX TZ string "
               "in the form <code>STDoffset[DST,start,end]</code> (offset is hours west of UTC; <code>M3.2.0</code> = 2nd Sun in Mar, <code>M11.1.0</code> = 1st Sun in Nov).<br>"
               "Examples: Pacific <code>PST8PDT,M3.2.0,M11.1.0</code> &middot; "
               "Central <code>CST6CDT,M3.2.0,M11.1.0</code> &middot; "
               "Eastern <code>EST5EDT,M3.2.0,M11.1.0</code> &middot; "
               "Arizona (no DST) <code>MST7</code> &middot; "
               "Hawaii (no DST) <code>HST10</code>.<br>"
               "Need a different timezone? Just Google &ldquo;POSIX timezone string&rdquo; for your location.</p>"
               "<div class=\"row\">"
               "<button class=\"btn\" type=\"submit\">Save Locations</button>"
               "<button class=\"btn btn2\" type=\"submit\" formaction=\"/reset-locations\" formmethod=\"POST\">Reset to Defaults</button>"
               "</div></form></div>");
    gServer->sendContent(chunk);

    // Wi-Fi card
    chunk = "";
    chunk += F("<div class=\"card\"><h2>Wi-Fi Settings</h2>");
    chunk += F("<div class=\"row\"><a class=\"btn btn2\" href=\"/?scan=1\">Scan Nearby Wi-Fi</a>"
               "<span class=\"meta\">Current SSID: <strong>");
    chunk += (gCb.wifiSsid && gCb.wifiSsid[0]) ? htmlEscape(gCb.wifiSsid) : String(F("(not set)"));
    chunk += F("</strong></span></div>");
    gServer->sendContent(chunk);

    if (doScan) {
        int n = scanWifiNetworksSafe();
        chunk = "";
        if (n < 0) {
            chunk += F("<p class=\"hint\">Wi-Fi scan failed (error ");
            chunk += String(n);
            chunk += F("). Try again in a moment.</p>");
        } else if (n == 0) {
            chunk += F("<p class=\"hint\">No Wi-Fi networks found.</p>");
        } else {
            chunk += F("<div class=\"scan-list\">");
            int shown = (n > 20) ? 20 : n;
            for (int i = 0; i < shown; i++) {
                String ssid = WiFi.SSID(i);
                if (ssid.length() == 0) continue;
                const char *sec = gCb.authModeName ? gCb.authModeName(WiFi.encryptionType(i)) : "SECURED";
                chunk += F("<div class=\"scan-item\" data-ssid=\"");
                chunk += htmlEscape(ssid.c_str());
                chunk += F("\" onclick=\"pickSsid(this.dataset.ssid)\"><span><strong>");
                chunk += htmlEscape(ssid.c_str());
                chunk += F("</strong></span><span class=\"meta\">");
                chunk += String(WiFi.RSSI(i));
                chunk += F(" dBm &middot; ");
                chunk += htmlEscape(sec);
                chunk += F("</span></div>");
            }
            chunk += F("</div>");
        }
        WiFi.scanDelete();
        gServer->sendContent(chunk);
    }

    bool hasSavedPass = (gCb.wifiPass && gCb.wifiPass[0] != '\0');
    chunk = "";
    chunk += F("<form method=\"POST\" action=\"/save-wifi\">"
               "<div style=\"margin-bottom:10px\"><label for=\"wifi_ssid\">Wi-Fi Network Name (SSID)</label>"
               "<input id=\"wifi_ssid\" type=\"text\" name=\"ssid\" maxlength=\"64\" value=\"");
    chunk += htmlEscape(gCb.wifiSsid);
    chunk += F("\" placeholder=\"Enter Wi-Fi SSID\"></div>"
               "<div style=\"margin-bottom:10px\"><label for=\"wifi_pass\">Wi-Fi Password</label>"
               "<input id=\"wifi_pass\" type=\"password\" name=\"pass\" maxlength=\"64\" autocomplete=\"new-password\" placeholder=\"");
    chunk += hasSavedPass ? F("Saved (leave blank to keep existing password)") : F("Enter Wi-Fi password");
    chunk += F("\"></div>"
               "<div class=\"row\"><label class=\"inline-lbl\">"
               "<input type=\"checkbox\" name=\"clearpass\" value=\"1\"> Open network (no password)</label></div>"
               "<div class=\"row\">"
               "<button class=\"btn\" type=\"submit\">Save Wi-Fi</button>"
               "<button class=\"btn btn-danger\" type=\"submit\" formaction=\"/clear-wifi\" formmethod=\"POST\">Clear Saved Wi-Fi</button>"
               "</div></form>"
               "<p class=\"hint\">Passwords are stored in NVS and never displayed back. "
               "Saving an SSID immediately attempts to connect; leaving SSID blank (or clicking Clear) switches to the open Setup AP.</p>"
               "</div>");

    chunk += F("</div></body></html>");
    gServer->sendContent(chunk);
    gServer->sendContent(F("")); // End chunked transfer
}

static void handleSaveUnits() {
    notifyActivity();
    String u = gServer->arg(F("units"));
    UnitSystem chosen = (u == F("imperial")) ? UNIT_IMPERIAL : UNIT_METRIC;
    if (gCb.activeUnits) *gCb.activeUnits = chosen;
    if (gCb.saveUnits) gCb.saveUnits(chosen);
    if (gCb.onUnitsChanged) gCb.onUnitsChanged();
    Serial.printf("Web Setup: Units saved -> %s\n", (chosen == UNIT_IMPERIAL) ? "Imperial" : "Metric");
    setBanner((chosen == UNIT_IMPERIAL) ? "Saved Units: Imperial (F, in, mph)."
                                        : "Saved Units: Metric (C, mm, km/h).",
              false);
    sendRedirectHome();
}

static void handleSaveTimeFormat() {
    notifyActivity();
    String tf = gServer->arg(F("time_format"));
    TimeFormat chosen = (tf == F("12")) ? TIME_FORMAT_12H : TIME_FORMAT_24H;
    if (gCb.activeTimeFormat) *gCb.activeTimeFormat = chosen;
    if (gCb.saveTimeFormat) gCb.saveTimeFormat(chosen);
    if (gCb.onTimeFormatChanged) gCb.onTimeFormatChanged();
    Serial.printf("Web Setup: Time format saved -> %s\n",
                  (chosen == TIME_FORMAT_12H) ? "12-hour" : "24-hour");
    setBanner((chosen == TIME_FORMAT_12H) ? "Saved Time Format: 12-hour (AM/PM)."
                                          : "Saved Time Format: 24-hour.",
              false);
    sendRedirectHome();
}

static void handleSaveRefresh() {
    notifyActivity();
    String raw = gServer->arg(F("refresh_min"));
    raw.trim();
    if (raw.length() == 0) {
        setBanner("Refresh interval cannot be empty (minimum 1 minute).", true);
        sendRedirectHome();
        return;
    }
    char *endPtr = nullptr;
    long mins = strtol(raw.c_str(), &endPtr, 10);
    if (!endPtr || endPtr == raw.c_str() || *endPtr != '\0' || mins < 1 || mins > 1440) {
        setBanner("Refresh interval must be a whole number from 1 to 1440 minutes (minimum 1 min).", true);
        sendRedirectHome();
        return;
    }
    int clamped = static_cast<int>(mins);
    if (gCb.saveRefreshInterval) gCb.saveRefreshInterval(clamped);
    if (gCb.onRefreshChanged) gCb.onRefreshChanged();
    Serial.printf("Web Setup: Refresh interval saved -> %d min\n", clamped);
    char msg[96];
    snprintf(msg, sizeof(msg), "Saved refresh interval: %d minute%s.", clamped, (clamped == 1) ? "" : "s");
    setBanner(msg, false);
    sendRedirectHome();
}

static void handleResetRefresh() {
    notifyActivity();
    if (gCb.clearRefreshInterval) gCb.clearRefreshInterval();
    if (gCb.onRefreshChanged) gCb.onRefreshChanged();
    int curMin = gCb.refreshIntervalMin ? *gCb.refreshIntervalMin : REFRESH_INTERVAL_MIN;
    if (curMin < 1) curMin = 1;
    Serial.printf("Web Setup: Reset refresh interval to config.h default (%d min).\n", curMin);
    char msg[96];
    snprintf(msg, sizeof(msg), "Reset refresh interval to config.h default (%d min).", curMin);
    setBanner(msg, false);
    sendRedirectHome();
}

static void handleSaveLocations() {
    notifyActivity();
    int active1 = gServer->arg(F("active")).toInt();
    if (active1 < 1 || active1 > gCb.locationCount) {
        setBanner("Invalid active location selection.", true);
        sendRedirectHome();
        return;
    }

    // Validate all slots first before persisting any partial changes
    EditableLocation parsed[MAX_LOCATIONS];
    for (int i = 0; i < gCb.locationCount; i++) {
        String lbl = gServer->arg(String(F("lbl_")) + String(i));
        String latS = gServer->arg(String(F("lat_")) + String(i));
        String lonS = gServer->arg(String(F("lon_")) + String(i));
        String tzS = gServer->arg(String(F("tz_")) + String(i));
        lbl.trim();
        tzS.trim();

        if (lbl.length() == 0) {
            char err[96];
            snprintf(err, sizeof(err), "Slot #%d label cannot be empty.", i + 1);
            setBanner(err, true);
            sendRedirectHome();
            return;
        }
        double lat = 0.0, lon = 0.0;
        if (!parseStrictCoord(latS, -90.0, 90.0, &lat) ||
            !parseStrictCoord(lonS, -180.0, 180.0, &lon)) {
            char err[96];
            snprintf(err, sizeof(err), "Slot #%d has invalid latitude/longitude.", i + 1);
            setBanner(err, true);
            sendRedirectHome();
            return;
        }

        const char *resolvedTz = nullptr;
        if (tzS.length() > 0) {
            resolvedTz = gCb.resolveTz ? gCb.resolveTz(tzS.c_str()) : tzS.c_str();
        } else if (gCb.locations[i].tzPosix[0] != '\0') {
            resolvedTz = gCb.locations[i].tzPosix;
        } else {
            resolvedTz = TIMEZONE_POSIX;
        }

        strncpy(parsed[i].label, lbl.c_str(), sizeof(parsed[i].label) - 1);
        parsed[i].label[sizeof(parsed[i].label) - 1] = '\0';
        parsed[i].lat = lat;
        parsed[i].lon = lon;
        strncpy(parsed[i].tzPosix, resolvedTz, sizeof(parsed[i].tzPosix) - 1);
        parsed[i].tzPosix[sizeof(parsed[i].tzPosix) - 1] = '\0';
    }

    int oldActive = gCb.activeLocationIndex ? *gCb.activeLocationIndex : 0;
    int newActive = active1 - 1;
    bool activeDataChanged = (oldActive != newActive);

    for (int i = 0; i < gCb.locationCount; i++) {
        bool slotChanged =
            (strcmp(parsed[i].label, gCb.locations[i].label) != 0) ||
            (fabs(parsed[i].lat - gCb.locations[i].lat) > 1e-6) ||
            (fabs(parsed[i].lon - gCb.locations[i].lon) > 1e-6) ||
            (strcmp(parsed[i].tzPosix, gCb.locations[i].tzPosix) != 0);
        if (slotChanged) {
            if (gCb.saveLocationSlot) {
                gCb.saveLocationSlot(i, parsed[i].label, parsed[i].lat, parsed[i].lon, parsed[i].tzPosix);
            }
            if (i == newActive) activeDataChanged = true;
        }
    }

    if (oldActive != newActive) {
        if (gCb.activeLocationIndex) *gCb.activeLocationIndex = newActive;
        if (gCb.saveLocationIndex) gCb.saveLocationIndex(newActive);
    }
    if (activeDataChanged && gCb.onLocationChanged) {
        gCb.onLocationChanged();
    }

    Serial.printf("Web Setup: Locations saved (active=[%d] %s)\n",
                  newActive + 1, gCb.locations[newActive].label);
    char msg[128];
    snprintf(msg, sizeof(msg), "Saved locations. Active: [%d] %s.",
             newActive + 1, gCb.locations[newActive].label);
    setBanner(msg, false);
    sendRedirectHome();
}

static void handleResetLocations() {
    notifyActivity();
    if (gCb.clearLocations) gCb.clearLocations();
    if (gCb.onLocationChanged) gCb.onLocationChanged();
    Serial.println("Web Setup: Reset locations to config.h defaults.");
    setBanner("Reset all location slots to config.h defaults.", false);
    sendRedirectHome();
}

static void triggerClearWifiAndAp() {
    if (gCb.clearWifi) gCb.clearWifi();
    if (gCb.onWifiChanged) gCb.onWifiChanged();
    Serial.println("Web Setup: Cleared saved NVS WiFi credentials.");

    if (gInfo.apMode) {
        setBanner("Cleared saved Wi-Fi credentials. Running in Setup AP mode.", false);
        sendRedirectHome();
        return;
    }

    String body;
    body += F("<p>Saved Wi-Fi credentials were cleared.</p>"
              "<p>The device is switching to open Setup AP mode. Join Wi-Fi network <code>");
    body += htmlEscape(SETUP_AP_SSID);
    body += F("</code> and open <code>http://192.168.4.1</code>.</p>"
              "<p class=\"muted\">Check the e-ink display once it finishes updating.</p>");
    sendTransitionPage("Switching to Setup AP", body);
    scheduleAction(WEB_ACTION_SWITCH_AP);
}

static void handleSaveWifi() {
    notifyActivity();
    String ssid = gServer->arg(F("ssid"));
    String pass = gServer->arg(F("pass"));
    bool clearPass = (gServer->arg(F("clearpass")) == F("1"));
    ssid.trim();

    if (ssid.length() == 0) {
        triggerClearWifiAndAp();
        return;
    }

    const char *passToSave = "";
    if (clearPass) {
        passToSave = "";
    } else if (pass.length() > 0) {
        passToSave = pass.c_str();
    } else if (gCb.wifiSsid && strcmp(ssid.c_str(), gCb.wifiSsid) == 0 &&
               gCb.wifiPass && gCb.wifiPass[0] != '\0') {
        // Keep existing password when SSID is unchanged and password field left blank
        passToSave = gCb.wifiPass;
    } else {
        passToSave = "";
    }

    if (gCb.saveWifi) gCb.saveWifi(ssid.c_str(), passToSave);
    if (gCb.onWifiChanged) gCb.onWifiChanged();

    Serial.printf("Web Setup: WiFi saved (SSID='%s', password length=%u) — connecting now\n",
                  ssid.c_str(), static_cast<unsigned>(strlen(passToSave)));

    String body;
    body += F("<p>Connecting to <strong>");
    body += htmlEscape(ssid.c_str());
    body += F("</strong> now...</p>"
              "<p>Check the e-ink display for the new Web Setup URL once connected.</p>"
              "<p class=\"muted\">If connection fails, the device will return to open AP <code>");
    body += htmlEscape(SETUP_AP_SSID);
    body += F("</code> at <code>http://192.168.4.1</code>.</p>");
    sendTransitionPage("Connecting to Wi-Fi", body);
    scheduleAction(WEB_ACTION_CONNECT_WIFI);
}

static void handleClearWifi() {
    notifyActivity();
    triggerClearWifiAndAp();
}

static void handleExit() {
    notifyActivity();
    sendTransitionPage("Setup Complete",
                       F("<p>The weather station is exiting Setup mode and refreshing the display now.</p>"
                         "<p class=\"muted\">You can close this page.</p>"));
    scheduleAction(WEB_ACTION_EXIT);
    Serial.println("Web Setup: Exit requested from browser.");
}

static void handleNotFound() {
    if (gServer->uri() == F("/favicon.ico")) {
        gServer->send(404, F("text/plain"), F(""));
        return;
    }
    notifyActivity();
    String target = gInfo.apMode ? (String(gInfo.url) + F("/")) : String(F("/"));
    gServer->sendHeader(F("Location"), target, true);
    gServer->send(302, F("text/plain"), F("Redirecting to Setup..."));
}

bool startWebSetup(const WebSetupCallbacks &cb, WebSetupInfo &outInfo) {
    stopWebSetup();
    gCb = cb;
    memset(&gInfo, 0, sizeof(gInfo));
    gBannerMsg[0] = '\0';
    gBannerIsError = false;
    gPendingAction = WEB_ACTION_NONE;
    gPendingActionMs = 0;

    if (WiFi.status() == WL_CONNECTED) {
        gInfo.apMode = false;
        gInfo.apSsid[0] = '\0';
        String ipStr = WiFi.localIP().toString();
        snprintf(gInfo.url, sizeof(gInfo.url), "http://%s", ipStr.c_str());
        Serial.printf("Web Setup started (STA mode): %s\n", gInfo.url);
    } else {
        gInfo.apMode = true;
        strncpy(gInfo.apSsid, SETUP_AP_SSID, sizeof(gInfo.apSsid) - 1);
        gInfo.apSsid[sizeof(gInfo.apSsid) - 1] = '\0';

        // WIFI_AP_STA allows serving the open SoftAP while still supporting WiFi.scanNetworks().
        // Stop any pending STA reconnect so esp_wifi_scan_start() does not fail with WIFI_SCAN_FAILED (-2).
        WiFi.setAutoReconnect(false);
        WiFi.mode(WIFI_AP_STA);
        WiFi.disconnect(false, false);
        delay(100);
        WiFi.setSleep(false);
        if (!WiFi.softAP(gInfo.apSsid)) {
            Serial.println("ERROR: Failed to start Setup SoftAP");
            outInfo = gInfo;
            return false;
        }
        delay(100);
        IPAddress apIp = WiFi.softAPIP();
        snprintf(gInfo.url, sizeof(gInfo.url), "http://%s", apIp.toString().c_str());

        gDns = new DNSServer();
        gDns->setErrorReplyCode(DNSReplyCode::NoError);
        gDns->start(53, "*", apIp);

        Serial.printf("Web Setup started (Open AP): SSID='%s' URL=%s\n",
                      gInfo.apSsid, gInfo.url);
    }

    gServer = new WebServer(80);
    gServer->on(F("/"), HTTP_GET, handleRoot);
    gServer->on(F("/save-units"), HTTP_POST, handleSaveUnits);
    gServer->on(F("/save-time-format"), HTTP_POST, handleSaveTimeFormat);
    gServer->on(F("/save-refresh"), HTTP_POST, handleSaveRefresh);
    gServer->on(F("/reset-refresh"), HTTP_POST, handleResetRefresh);
    gServer->on(F("/save-locations"), HTTP_POST, handleSaveLocations);
    gServer->on(F("/reset-locations"), HTTP_POST, handleResetLocations);
    gServer->on(F("/save-wifi"), HTTP_POST, handleSaveWifi);
    gServer->on(F("/clear-wifi"), HTTP_POST, handleClearWifi);
    gServer->on(F("/exit"), HTTP_POST, handleExit);
    gServer->onNotFound(handleNotFound);
    gServer->begin();

    gInfo.active = true;
    outInfo = gInfo;
    return true;
}

WebSetupAction pollWebSetup() {
    if (!gInfo.active) return WEB_ACTION_NONE;

    if (gDns) {
        gDns->processNextRequest();
    }
    if (gServer) {
        gServer->handleClient();
    }
    // Give TCP a brief window (~350 ms) to finish flushing the transition/exit HTML response
    if (gPendingAction != WEB_ACTION_NONE && (millis() - gPendingActionMs >= 350)) {
        WebSetupAction act = gPendingAction;
        gPendingAction = WEB_ACTION_NONE;
        return act;
    }
    return WEB_ACTION_NONE;
}

void stopWebSetup() {
    if (gServer) {
        gServer->stop();
        delete gServer;
        gServer = nullptr;
    }
    if (gDns) {
        gDns->stop();
        delete gDns;
        gDns = nullptr;
    }
    if (gInfo.apMode) {
        WiFi.softAPdisconnect(true);
    }
    gInfo.active = false;
    gInfo.apMode = false;
    gPendingAction = WEB_ACTION_NONE;
}

bool isWebSetupActive() {
    return gInfo.active;
}

int scanWifiNetworksSafe() {
    // Ensure STA is enabled without tearing down an active SoftAP
    wifi_mode_t mode = WiFi.getMode();
    if (mode == WIFI_OFF) {
        WiFi.mode(WIFI_STA);
        delay(100);
    } else if (mode == WIFI_AP) {
        WiFi.mode(WIFI_AP_STA);
        delay(100);
    }

    // If STA is not already connected, stop any background connecting/reconnecting state
    // (otherwise ESP-IDF's esp_wifi_scan_start returns ESP_ERR_WIFI_STATE -> -2).
    if (WiFi.status() != WL_CONNECTED) {
        WiFi.setAutoReconnect(false);
        WiFi.disconnect(false, false);
        delay(150);
    }

    WiFi.scanDelete();
    int n = WiFi.scanNetworks(false, false, false, 200);
    if (n < 0) {
        Serial.printf("WiFi scan attempt 1 returned %d (status=%d, mode=%d); retrying...\n",
                      n, static_cast<int>(WiFi.status()), static_cast<int>(WiFi.getMode()));
        WiFi.scanDelete();
        if (WiFi.status() != WL_CONNECTED) {
            WiFi.setAutoReconnect(false);
            WiFi.disconnect(false, false);
        }
        delay(250);
        n = WiFi.scanNetworks(false, false, false, 200);
    }
    return n;
}

#include "weather_json.h"

#include <ArduinoJson.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// =============================================================================
// Date / time utilities (timezone-independent UTC math)
// =============================================================================

static int64_t daysFromCivil(int y, unsigned m, unsigned d) {
    y -= (m <= 2);
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

static bool parseFixedDigits(const char *p, int count, int *outVal) {
    int v = 0;
    for (int i = 0; i < count; i++) {
        if (!isdigit(static_cast<unsigned char>(p[i]))) return false;
        v = v * 10 + (p[i] - '0');
    }
    *outVal = v;
    return true;
}

bool parseIso8601Utc(const char *str, int64_t *outEpochUtc) {
    if (!str || !outEpochUtc) return false;
    int year, month, day, hour, minute, second;
    if (strlen(str) < 19) return false;
    if (!parseFixedDigits(str + 0, 4, &year)) return false;
    if (str[4] != '-') return false;
    if (!parseFixedDigits(str + 5, 2, &month)) return false;
    if (str[7] != '-') return false;
    if (!parseFixedDigits(str + 8, 2, &day)) return false;
    if (str[10] != 'T' && str[10] != 't' && str[10] != ' ') return false;
    if (!parseFixedDigits(str + 11, 2, &hour)) return false;
    if (str[13] != ':') return false;
    if (!parseFixedDigits(str + 14, 2, &minute)) return false;
    if (str[16] != ':') return false;
    if (!parseFixedDigits(str + 17, 2, &second)) return false;

    if (month < 1 || month > 12 || day < 1 || day > 31) return false;
    if (hour > 23 || minute > 59 || second > 60) return false;

    const char *p = str + 19;
    if (*p == '.') {
        p++;
        while (isdigit(static_cast<unsigned char>(*p))) p++;
    }

    int64_t offsetSec = 0;
    if (*p == 'Z' || *p == 'z' || *p == '\0' || *p == '/') {
        offsetSec = 0;
    } else if (*p == '+' || *p == '-') {
        int sign = (*p == '+') ? 1 : -1;
        p++;
        int oh = 0, om = 0;
        if (!parseFixedDigits(p, 2, &oh)) return false;
        p += 2;
        if (*p == ':') p++;
        if (isdigit(static_cast<unsigned char>(*p))) {
            if (!parseFixedDigits(p, 2, &om)) return false;
        }
        offsetSec = sign * (static_cast<int64_t>(oh) * 3600 + om * 60);
    } else {
        return false;
    }

    int64_t days = daysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    int64_t localSec = days * 86400LL + hour * 3600LL + minute * 60LL + second;
    *outEpochUtc = localSec - offsetSec;
    return true;
}

bool parseIso8601Duration(const char *str, int64_t *outSeconds) {
    if (!str || !outSeconds || str[0] != 'P') return false;
    const char *p = str + 1;
    bool inTime = false;
    int64_t total = 0;
    bool any = false;

    while (*p != '\0') {
        if (*p == 'T') {
            inTime = true;
            p++;
            continue;
        }
        if (!isdigit(static_cast<unsigned char>(*p))) return false;
        int64_t val = 0;
        while (isdigit(static_cast<unsigned char>(*p))) {
            val = val * 10 + (*p - '0');
            p++;
        }
        if (!inTime) {
            if (*p == 'D') total += val * 86400LL;
            else if (*p == 'W') total += val * 7LL * 86400LL;
            else return false;
        } else {
            if (*p == 'H') total += val * 3600LL;
            else if (*p == 'M') total += val * 60LL;
            else if (*p == 'S') total += val;
            else return false;
        }
        any = true;
        p++;
    }

    if (!any || total <= 0) return false;
    *outSeconds = total;
    return true;
}

bool parseValidTimeInterval(const char *str, int64_t *outStartUtc, int64_t *outDurationSec) {
    if (!str || !outStartUtc || !outDurationSec) return false;
    const char *slash = strchr(str, '/');
    if (!slash) return false;

    char startBuf[40];
    size_t startLen = static_cast<size_t>(slash - str);
    if (startLen == 0 || startLen >= sizeof(startBuf)) return false;
    memcpy(startBuf, str, startLen);
    startBuf[startLen] = '\0';

    if (!parseIso8601Utc(startBuf, outStartUtc)) return false;
    if (!parseIso8601Duration(slash + 1, outDurationSec)) return false;
    return true;
}

// =============================================================================
// Unit conversions
// =============================================================================

static bool strContains(const char *haystack, const char *needle) {
    return haystack && needle && strstr(haystack, needle) != nullptr;
}

float convertTempToCelsius(float value, const char *uom) {
    if (!uom || uom[0] == '\0' || strContains(uom, "degC")) {
        return value;
    }
    if (strContains(uom, "degF")) {
        return (value - 32.0f) * (5.0f / 9.0f);
    }
    if (strContains(uom, ":K") || strcmp(uom, "K") == 0) {
        return value - 273.15f;
    }
    return value;
}

float convertPrecipToMm(float value, const char *uom) {
    if (!uom || uom[0] == '\0' || strContains(uom, ":mm") || strcmp(uom, "mm") == 0) {
        return value;
    }
    if (strContains(uom, ":cm") || strcmp(uom, "cm") == 0) {
        return value * 10.0f;
    }
    if (strContains(uom, ":m") && !strContains(uom, ":mm") && !strContains(uom, ":mi")) {
        return value * 1000.0f;
    }
    if (strContains(uom, "in")) {
        return value * 25.4f;
    }
    return value;
}

float convertWindToKmh(float value, const char *uom) {
    if (!uom || uom[0] == '\0' || strContains(uom, "km_h")) {
        return value;
    }
    if (strContains(uom, "m_s")) {
        return value * 3.6f;
    }
    if (strContains(uom, "mi_h") || strContains(uom, "mph")) {
        return value * 1.60934f;
    }
    if (strContains(uom, "kt") || strContains(uom, "kn")) {
        return value * 1.852f;
    }
    return value;
}

// =============================================================================
// ArduinoJson helpers
// =============================================================================

static void safeCopy(char *dst, size_t dstSize, const char *src) {
    if (!dst || dstSize == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    strncpy(dst, src, dstSize - 1);
    dst[dstSize - 1] = '\0';
}

// Adapter matching ArduinoJson's custom Reader concept
class JsonByteReader {
public:
    explicit JsonByteReader(ByteStream &stream) : stream_(stream) {}
    int read() { return stream_.readByte(); }
    size_t readBytes(char *buffer, size_t length) {
        size_t count = 0;
        while (count < length) {
            int c = stream_.readByte();
            if (c < 0) break;
            buffer[count++] = static_cast<char>(c);
        }
        return count;
    }
private:
    ByteStream &stream_;
};

// =============================================================================
// Endpoint parsers using ArduinoJson v7 with DeserializationOption::Filter
// =============================================================================

// 1. /points/{lat},{lon}
bool parsePointsJson(ByteStream &stream, WeatherLocation &outLoc) {
    memset(&outLoc, 0, sizeof(outLoc));

    JsonDocument filter;
    filter["properties"]["forecastGridData"] = true;
    filter["properties"]["forecast"] = true;
    filter["properties"]["observationStations"] = true;
    filter["properties"]["timeZone"] = true;
    filter["properties"]["relativeLocation"]["properties"]["city"] = true;
    filter["properties"]["relativeLocation"]["properties"]["state"] = true;

    JsonDocument doc;
    JsonByteReader reader(stream);
    DeserializationError err = deserializeJson(doc, reader, DeserializationOption::Filter(filter));
    if (err) return false;

    JsonObjectConst props = doc["properties"];
    safeCopy(outLoc.forecastGridUrl, sizeof(outLoc.forecastGridUrl), props["forecastGridData"] | "");
    safeCopy(outLoc.forecastUrl, sizeof(outLoc.forecastUrl), props["forecast"] | "");
    safeCopy(outLoc.stationsUrl, sizeof(outLoc.stationsUrl), props["observationStations"] | "");
    safeCopy(outLoc.timeZone, sizeof(outLoc.timeZone), props["timeZone"] | "");

    JsonObjectConst relProps = props["relativeLocation"]["properties"];
    safeCopy(outLoc.city, sizeof(outLoc.city), relProps["city"] | "");
    safeCopy(outLoc.state, sizeof(outLoc.state), relProps["state"] | "");

    outLoc.valid = (outLoc.forecastGridUrl[0] != '\0' && outLoc.stationsUrl[0] != '\0');
    return outLoc.valid;
}

// 2. /gridpoints/{wfo}/{x},{y}/stations
int parseStationsJson(ByteStream &stream, char outIds[][16], int maxCount) {
    if (!outIds || maxCount <= 0) return 0;
    for (int i = 0; i < maxCount; i++) outIds[i][0] = '\0';

    JsonDocument filter;
    filter["features"][0]["properties"]["stationIdentifier"] = true;
    filter["observationStations"][0] = true;

    JsonDocument doc;
    JsonByteReader reader(stream);
    DeserializationError err = deserializeJson(doc, reader, DeserializationOption::Filter(filter));
    if (err) return 0;

    int count = 0;
    JsonArrayConst features = doc["features"].as<JsonArrayConst>();
    for (JsonObjectConst feat : features) {
        if (count >= maxCount) break;
        const char *id = feat["properties"]["stationIdentifier"] | "";
        if (id[0] != '\0') {
            safeCopy(outIds[count++], 16, id);
        }
    }

    if (count == 0) {
        JsonArrayConst urls = doc["observationStations"].as<JsonArrayConst>();
        for (const char *url : urls) {
            if (count >= maxCount) break;
            if (!url || url[0] == '\0') continue;
            const char *slash = strrchr(url, '/');
            if (slash && slash[1] != '\0') {
                safeCopy(outIds[count++], 16, slash + 1);
            }
        }
    }
    return count;
}

bool parseFirstStationJson(ByteStream &stream, char *outStationId, size_t outSize) {
    if (!outStationId || outSize == 0) return false;
    outStationId[0] = '\0';
    char ids[1][16];
    if (parseStationsJson(stream, ids, 1) > 0) {
        safeCopy(outStationId, outSize, ids[0]);
        return true;
    }
    return false;
}

// Parse wind speed & direction from a METAR rawMessage string
// Handles: 32014KT, 32014G22KT, VRB05KT, 00000KT, 18007MPS
static bool parseMetarWind(const char *raw, float *outWindKmh,
                           bool *outHasDir, float *outWindDeg) {
    if (!raw || !outWindKmh) return false;
    const char *p = raw;
    while (*p != '\0') {
        while (*p == ' ') p++;
        if (*p == '\0') break;
        const char *tokStart = p;
        while (*p != '\0' && *p != ' ') p++;
        size_t len = static_cast<size_t>(p - tokStart);

        // Shortest valid token is "00000KT" (7 chars)
        if (len < 7 || len > 14) continue;

        bool isKt = (len > 2 && tokStart[len - 2] == 'K' && tokStart[len - 1] == 'T');
        bool isMps = (len > 3 && tokStart[len - 3] == 'M' && tokStart[len - 2] == 'P' &&
                      tokStart[len - 1] == 'S');
        if (!isKt && !isMps) continue;

        size_t unitLen = isKt ? 2 : 3;
        const char *bodyEnd = tokStart + len - unitLen;
        const char *c = tokStart;

        bool hasDir = false;
        float dirDeg = 0.0f;
        if (c[0] == 'V' && c[1] == 'R' && c[2] == 'B') {
            hasDir = false;
            c += 3;
        } else if (isdigit(static_cast<unsigned char>(c[0])) &&
                   isdigit(static_cast<unsigned char>(c[1])) &&
                   isdigit(static_cast<unsigned char>(c[2]))) {
            int deg = (c[0] - '0') * 100 + (c[1] - '0') * 10 + (c[2] - '0');
            if (deg > 360) continue;
            hasDir = (deg > 0);
            dirDeg = static_cast<float>(deg);
            c += 3;
        } else {
            continue;
        }

        // Sustained speed (2 or 3 digits)
        int spdDigits = 0;
        int spdVal = 0;
        while (c < bodyEnd && isdigit(static_cast<unsigned char>(*c))) {
            spdVal = spdVal * 10 + (*c - '0');
            spdDigits++;
            c++;
        }
        if (spdDigits < 2 || spdDigits > 3) continue;

        // Optional gust suffix: 'G' followed by 2 or 3 digits
        if (c < bodyEnd) {
            if (*c != 'G') continue;
            c++;
            int gustDigits = 0;
            while (c < bodyEnd && isdigit(static_cast<unsigned char>(*c))) {
                gustDigits++;
                c++;
            }
            if (gustDigits < 2 || gustDigits > 3) continue;
        }
        if (c != bodyEnd) continue;

        if (spdVal == 0) hasDir = false; // 00000KT is calm
        *outWindKmh = isKt ? (spdVal * 1.852f) : (spdVal * 3.6f);
        if (outHasDir) *outHasDir = hasDir;
        if (outWindDeg) *outWindDeg = dirDeg;
        return true;
    }
    return false;
}

// Parse air temperature (deg C) from a METAR rawMessage string.
// Prefers high-precision RMK group (e.g. T00720050 -> +7.2 C, T10230050 -> -2.3 C),
// falling back to standard body group (e.g. 07/05, M02/M05, 07/, 07/MM).
static bool parseMetarTemp(const char *raw, float *outTempC) {
    if (!raw || !outTempC) return false;

    bool inRmk = false;
    bool haveBodyTemp = false;
    float bodyTempC = 0.0f;

    const char *p = raw;
    while (*p != '\0') {
        while (*p == ' ') p++;
        if (*p == '\0') break;
        const char *tokStart = p;
        while (*p != '\0' && *p != ' ') p++;
        size_t len = static_cast<size_t>(p - tokStart);

        if (len == 3 && tokStart[0] == 'R' && tokStart[1] == 'M' && tokStart[2] == 'K') {
            inRmk = true;
            continue;
        }

        if (inRmk) {
            // High-precision temperature/dewpoint group: Tsnnn[snnn] (9 chars: 'T' + 8 digits)
            if (len == 9 && tokStart[0] == 'T' &&
                (tokStart[1] == '0' || tokStart[1] == '1')) {
                bool allDigits = true;
                for (size_t i = 1; i < 9; i++) {
                    if (!isdigit(static_cast<unsigned char>(tokStart[i]))) {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits) {
                    int tenths = (tokStart[2] - '0') * 100 +
                                 (tokStart[3] - '0') * 10 +
                                 (tokStart[4] - '0');
                    float tC = static_cast<float>(tenths) / 10.0f;
                    if (tokStart[1] == '1') tC = -tC;
                    *outTempC = tC;
                    return true;
                }
            }
            continue;
        }

        // Standard body group before RMK: [M]dd/[[M]dd|MM]
        if (!haveBodyTemp && len >= 3 && len <= 7) {
            const char *slash = nullptr;
            for (const char *c = tokStart; c < p; c++) {
                if (*c == '/') {
                    slash = c;
                    break;
                }
            }
            if (!slash || slash == tokStart) continue;

            const char *tPtr = tokStart;
            bool tNeg = false;
            if (*tPtr == 'M') {
                tNeg = true;
                tPtr++;
            }
            if (slash - tPtr != 2 ||
                !isdigit(static_cast<unsigned char>(tPtr[0])) ||
                !isdigit(static_cast<unsigned char>(tPtr[1]))) {
                continue;
            }

            // Validate dewpoint side so we don't match fractions like 1/2SM
            const char *dPtr = slash + 1;
            size_t dLen = static_cast<size_t>(p - dPtr);
            bool validDew = false;
            if (dLen == 0) {
                validDew = true;
            } else if (dLen == 2 && dPtr[0] == 'M' && dPtr[1] == 'M') {
                validDew = true;
            } else {
                if (dLen >= 1 && dPtr[0] == 'M') {
                    dPtr++;
                    dLen--;
                }
                if (dLen == 2 &&
                    isdigit(static_cast<unsigned char>(dPtr[0])) &&
                    isdigit(static_cast<unsigned char>(dPtr[1]))) {
                    validDew = true;
                }
            }
            if (!validDew) continue;

            int val = (tPtr[0] - '0') * 10 + (tPtr[1] - '0');
            bodyTempC = tNeg ? -static_cast<float>(val) : static_cast<float>(val);
            haveBodyTemp = true;
        }
    }

    if (haveBodyTemp) {
        *outTempC = bodyTempC;
        return true;
    }
    return false;
}

static void populateObservationFilter(JsonObject propsFilter) {
    propsFilter["timestamp"] = true;
    propsFilter["textDescription"] = true;
    propsFilter["rawMessage"] = true;
    propsFilter["temperature"] = true;
    propsFilter["relativeHumidity"] = true;
    propsFilter["windSpeed"] = true;
    propsFilter["windDirection"] = true;
    propsFilter["precipitationLastHour"] = true;
}

static bool parseObservationProps(JsonObjectConst props, CurrentConditions &outCur) {
    memset(&outCur, 0, sizeof(outCur));
    if (props.isNull()) return false;

    safeCopy(outCur.description, sizeof(outCur.description), props["textDescription"] | "");

    const char *ts = props["timestamp"] | "";
    if (ts[0] != '\0') {
        parseIso8601Utc(ts, &outCur.timestampUtc);
    }

    if (!props["temperature"]["value"].isNull()) {
        float raw = props["temperature"]["value"].as<float>();
        const char *uom = props["temperature"]["unitCode"] | "";
        outCur.tempC = convertTempToCelsius(raw, uom);
        outCur.hasTemp = true;
    }

    const char *rawMetar = props["rawMessage"] | "";
    if (!outCur.hasTemp && rawMetar[0] != '\0') {
        float metarTempC = 0.0f;
        if (parseMetarTemp(rawMetar, &metarTempC)) {
            outCur.tempC = metarTempC;
            outCur.hasTemp = true;
        }
    }

    if (!props["relativeHumidity"]["value"].isNull()) {
        outCur.humidityPct = props["relativeHumidity"]["value"].as<float>();
        outCur.hasHumidity = true;
    }

    if (!props["windSpeed"]["value"].isNull()) {
        float raw = props["windSpeed"]["value"].as<float>();
        const char *uom = props["windSpeed"]["unitCode"] | "";
        outCur.windKmh = convertWindToKmh(raw, uom);
        outCur.hasWindSpeed = true;
    }

    if (!props["windDirection"]["value"].isNull()) {
        outCur.windDeg = props["windDirection"]["value"].as<float>();
        outCur.hasWindDir = true;
    }

    // Fallback: parse wind from METAR rawMessage if structured wind fields are null
    if ((!outCur.hasWindSpeed || !outCur.hasWindDir) && rawMetar[0] != '\0') {
        float metarKmh = 0.0f;
        bool metarHasDir = false;
        float metarDeg = 0.0f;
        if (parseMetarWind(rawMetar, &metarKmh, &metarHasDir, &metarDeg)) {
            if (!outCur.hasWindSpeed) {
                outCur.windKmh = metarKmh;
                outCur.hasWindSpeed = true;
            }
            if (!outCur.hasWindDir && metarHasDir) {
                outCur.windDeg = metarDeg;
                outCur.hasWindDir = true;
            }
        }
    }

    if (!props["precipitationLastHour"]["value"].isNull()) {
        float raw = props["precipitationLastHour"]["value"].as<float>();
        const char *uom = props["precipitationLastHour"]["unitCode"] | "";
        outCur.precipLastHourMm = convertPrecipToMm(raw, uom);
        outCur.hasPrecipLastHour = true;
    }

    outCur.valid = (outCur.hasTemp || outCur.description[0] != '\0');
    return outCur.valid;
}

// 3. /stations/{id}/observations/latest
bool parseLatestObservationJson(ByteStream &stream, CurrentConditions &outCur) {
    memset(&outCur, 0, sizeof(outCur));

    JsonDocument filter;
    populateObservationFilter(filter["properties"].to<JsonObject>());

    JsonDocument doc;
    JsonByteReader reader(stream);
    DeserializationError err = deserializeJson(doc, reader, DeserializationOption::Filter(filter));
    if (err) return false;

    return parseObservationProps(doc["properties"], outCur);
}

// 3b. /stations/{id}/observations?limit=5
// Picks the newest single observation from the same station that has a temperature,
// without mixing fields across different observations or stations.
bool parseObservationsCollectionJson(ByteStream &stream, CurrentConditions &outCur) {
    memset(&outCur, 0, sizeof(outCur));

    JsonDocument filter;
    populateObservationFilter(filter["features"][0]["properties"].to<JsonObject>());
    populateObservationFilter(filter["properties"].to<JsonObject>());

    JsonDocument doc;
    JsonByteReader reader(stream);
    DeserializationError err = deserializeJson(doc, reader, DeserializationOption::Filter(filter));
    if (err) return false;

    JsonArrayConst features = doc["features"].as<JsonArrayConst>();
    if (!features.isNull() && features.size() > 0) {
        bool haveBestTemp = false;
        CurrentConditions bestTemp;
        memset(&bestTemp, 0, sizeof(bestTemp));

        bool haveBestFallback = false;
        CurrentConditions bestFallback;
        memset(&bestFallback, 0, sizeof(bestFallback));

        for (JsonObjectConst feat : features) {
            CurrentConditions obs;
            if (!parseObservationProps(feat["properties"], obs)) continue;

            if (obs.hasTemp) {
                if (!haveBestTemp || obs.timestampUtc > bestTemp.timestampUtc) {
                    bestTemp = obs;
                    haveBestTemp = true;
                }
            } else if (!haveBestFallback || obs.timestampUtc > bestFallback.timestampUtc) {
                bestFallback = obs;
                haveBestFallback = true;
            }
        }

        if (haveBestTemp) {
            outCur = bestTemp;
            return true;
        }
        if (haveBestFallback) {
            outCur = bestFallback;
            return true;
        }
        return false;
    }

    // Also support single Feature payloads if returned
    return parseObservationProps(doc["properties"], outCur);
}

// 4. /gridpoints/{wfo}/{x},{y}
bool parseGridpointsJson(ByteStream &stream, int64_t startHourUtc, WeatherData &outData) {
    for (int i = 0; i < FORECAST_HOURS; i++) {
        outData.hourly[i].hourUtc = startHourUtc + static_cast<int64_t>(i) * 3600LL;
        outData.hourly[i].hasTemp = false;
        outData.hourly[i].tempC = 0.0f;
        outData.hourly[i].precipMm = 0.0f;
        outData.hourly[i].hasPop = false;
        outData.hourly[i].popPct = 0.0f;
    }
    outData.gridValid = false;
    outData.has24hTempRange = false;
    outData.temp24hLowC = 0.0f;
    outData.temp24hHighC = 0.0f;
    outData.hasPrecipData = false;
    outData.precipIsMultiHour = false;
    outData.precipBlockCount = 0;
    outData.totalPrecipMm = 0.0f;
    outData.hasPopData = false;
    outData.maxPopPct = 0.0f;

    JsonDocument filter;
    filter["properties"]["temperature"]["uom"] = true;
    filter["properties"]["temperature"]["values"][0]["validTime"] = true;
    filter["properties"]["temperature"]["values"][0]["value"] = true;
    filter["properties"]["quantitativePrecipitation"]["uom"] = true;
    filter["properties"]["quantitativePrecipitation"]["values"][0]["validTime"] = true;
    filter["properties"]["quantitativePrecipitation"]["values"][0]["value"] = true;
    filter["properties"]["probabilityOfPrecipitation"]["uom"] = true;
    filter["properties"]["probabilityOfPrecipitation"]["values"][0]["validTime"] = true;
    filter["properties"]["probabilityOfPrecipitation"]["values"][0]["value"] = true;
    filter["properties"]["windSpeed"]["uom"] = true;
    filter["properties"]["windSpeed"]["values"][0]["validTime"] = true;
    filter["properties"]["windSpeed"]["values"][0]["value"] = true;
    filter["properties"]["windDirection"]["uom"] = true;
    filter["properties"]["windDirection"]["values"][0]["validTime"] = true;
    filter["properties"]["windDirection"]["values"][0]["value"] = true;

    JsonDocument doc;
    JsonByteReader reader(stream);
    DeserializationError err = deserializeJson(doc, reader, DeserializationOption::Filter(filter));
    if (err) return false;

    const int64_t endHourUtc = startHourUtc + static_cast<int64_t>(FORECAST_HOURS) * 3600LL;
    const int64_t endTemp24hUtc = startHourUtc + static_cast<int64_t>(TEMP_OUTLOOK_HOURS) * 3600LL;
    JsonObjectConst props = doc["properties"];

    // Temperature (plot next 16h; also compute 24h low/high across next 24h)
    int tempCount = 0;
    bool any24hTemp = false;
    float low24hC = 0.0f;
    float high24hC = 0.0f;
    JsonObjectConst tempObj = props["temperature"];
    const char *tempUom = tempObj["uom"] | "";
    for (JsonObjectConst item : tempObj["values"].as<JsonArrayConst>()) {
        if (item["value"].isNull()) continue;
        const char *vt = item["validTime"] | "";
        int64_t bStart = 0, bDur = 0;
        if (!parseValidTimeInterval(vt, &bStart, &bDur) || bDur <= 0) continue;
        int64_t bEnd = bStart + bDur;
        if (bEnd <= startHourUtc || bStart >= endTemp24hUtc) continue;

        float valC = convertTempToCelsius(item["value"].as<float>(), tempUom);
        for (int i = 0; i < TEMP_OUTLOOK_HOURS; i++) {
            int64_t hStart = startHourUtc + static_cast<int64_t>(i) * 3600LL;
            if (hStart >= bStart && hStart < bEnd) {
                if (i < FORECAST_HOURS) {
                    if (!outData.hourly[i].hasTemp) tempCount++;
                    outData.hourly[i].tempC = valC;
                    outData.hourly[i].hasTemp = true;
                }
                if (!any24hTemp || valC < low24hC) low24hC = valC;
                if (!any24hTemp || valC > high24hC) high24hC = valC;
                any24hTemp = true;
            }
        }
    }
    outData.has24hTempRange = any24hTemp;
    outData.temp24hLowC = low24hC;
    outData.temp24hHighC = high24hC;

    // Quantitative precipitation: store native blocks for Plots view AND
    // accumulate totals into each summary period [startUtc, endUtc)
    bool sawPrecip = false;
    JsonObjectConst precipObj = props["quantitativePrecipitation"];
    const char *precipUom = precipObj["uom"] | "";
    for (int p = 0; p < outData.summaryPeriodCount; p++) {
        outData.summaryPeriods[p].precipMm = 0.0f;
        outData.summaryPeriods[p].hasPrecip = false;
    }
    for (JsonObjectConst item : precipObj["values"].as<JsonArrayConst>()) {
        if (item["value"].isNull()) continue;
        const char *vt = item["validTime"] | "";
        int64_t bStart = 0, bDur = 0;
        if (!parseValidTimeInterval(vt, &bStart, &bDur) || bDur <= 0) continue;
        int64_t bEnd = bStart + bDur;

        float valMm = convertPrecipToMm(item["value"].as<float>(), precipUom);
        if (valMm < 0.0f) valMm = 0.0f;

        // Accumulate into matching /forecast day/night summary periods
        for (int p = 0; p < outData.summaryPeriodCount; p++) {
            ForecastPeriod &fp = outData.summaryPeriods[p];
            if (fp.endUtc <= fp.startUtc) continue;
            int64_t ovStart = (bStart > fp.startUtc) ? bStart : fp.startUtc;
            int64_t ovEnd = (bEnd < fp.endUtc) ? bEnd : fp.endUtc;
            if (ovEnd > ovStart) {
                float frac = static_cast<float>(ovEnd - ovStart) / static_cast<float>(bDur);
                fp.precipMm += valMm * frac;
                fp.hasPrecip = true;
            }
        }

        if (bEnd <= startHourUtc || bStart >= endHourUtc) continue;

        sawPrecip = true;
        if (bDur > 3600LL) {
            outData.precipIsMultiHour = true;
        }
        if (outData.precipBlockCount < MAX_PRECIP_BLOCKS) {
            PrecipBlock &blk = outData.precipBlocks[outData.precipBlockCount++];
            blk.startUtc = bStart;
            blk.endUtc   = bEnd;
            blk.totalMm  = valMm;
        }
        for (int i = 0; i < FORECAST_HOURS; i++) {
            int64_t hStart = outData.hourly[i].hourUtc;
            int64_t hEnd = hStart + 3600LL;
            int64_t ovStart = (bStart > hStart) ? bStart : hStart;
            int64_t ovEnd = (bEnd < hEnd) ? bEnd : hEnd;
            if (ovEnd > ovStart) {
                float fraction = static_cast<float>(ovEnd - ovStart) / static_cast<float>(bDur);
                outData.hourly[i].precipMm += valMm * fraction;
            }
        }
    }

    // Probability of precipitation (%)
    bool anyPop = false;
    float maxPop = 0.0f;
    JsonObjectConst popObj = props["probabilityOfPrecipitation"];
    for (JsonObjectConst item : popObj["values"].as<JsonArrayConst>()) {
        if (item["value"].isNull()) continue;
        const char *vt = item["validTime"] | "";
        int64_t bStart = 0, bDur = 0;
        if (!parseValidTimeInterval(vt, &bStart, &bDur) || bDur <= 0) continue;
        int64_t bEnd = bStart + bDur;
        if (bEnd <= startHourUtc || bStart >= endHourUtc) continue;

        float pop = item["value"].as<float>();
        if (pop < 0.0f) pop = 0.0f;
        if (pop > 100.0f) pop = 100.0f;
        for (int i = 0; i < FORECAST_HOURS; i++) {
            int64_t hStart = outData.hourly[i].hourUtc;
            int64_t hEnd = hStart + 3600LL;
            if (bEnd > hStart && bStart < hEnd) {
                if (!outData.hourly[i].hasPop || pop > outData.hourly[i].popPct) {
                    outData.hourly[i].popPct = pop;
                    outData.hourly[i].hasPop = true;
                }
            }
        }
    }

    float totalPrecip = 0.0f;
    for (int i = 0; i < FORECAST_HOURS; i++) {
        totalPrecip += outData.hourly[i].precipMm;
        if (outData.hourly[i].hasPop) {
            anyPop = true;
            if (outData.hourly[i].popPct > maxPop) maxPop = outData.hourly[i].popPct;
        }
    }

    outData.hasPrecipData = sawPrecip;
    outData.totalPrecipMm = totalPrecip;
    outData.hasPopData = anyPop;
    outData.maxPopPct = maxPop;
    outData.gridValid = (tempCount > 0);

    // Fallback: if station observation had no wind speed/direction, use current hour from gridpoint
    const int64_t curHourUtc = startHourUtc - 3600LL;
    if (!outData.current.hasWindSpeed) {
        JsonObjectConst wsObj = props["windSpeed"];
        const char *wsUom = wsObj["uom"] | "";
        bool haveFallback = false;
        float fallbackKmh = 0.0f;
        for (JsonObjectConst item : wsObj["values"].as<JsonArrayConst>()) {
            if (item["value"].isNull()) continue;
            const char *vt = item["validTime"] | "";
            int64_t bStart = 0, bDur = 0;
            if (!parseValidTimeInterval(vt, &bStart, &bDur) || bDur <= 0) continue;
            int64_t bEnd = bStart + bDur;
            if (curHourUtc >= bStart && curHourUtc < bEnd) {
                fallbackKmh = convertWindToKmh(item["value"].as<float>(), wsUom);
                haveFallback = true;
                break;
            }
            if (!haveFallback && startHourUtc >= bStart && startHourUtc < bEnd) {
                fallbackKmh = convertWindToKmh(item["value"].as<float>(), wsUom);
                haveFallback = true;
            }
        }
        if (haveFallback) {
            outData.current.windKmh = fallbackKmh;
            outData.current.hasWindSpeed = true;
        }
    }

    if (!outData.current.hasWindDir) {
        JsonObjectConst wdObj = props["windDirection"];
        bool haveFallback = false;
        float fallbackDeg = 0.0f;
        for (JsonObjectConst item : wdObj["values"].as<JsonArrayConst>()) {
            if (item["value"].isNull()) continue;
            const char *vt = item["validTime"] | "";
            int64_t bStart = 0, bDur = 0;
            if (!parseValidTimeInterval(vt, &bStart, &bDur) || bDur <= 0) continue;
            int64_t bEnd = bStart + bDur;
            if (curHourUtc >= bStart && curHourUtc < bEnd) {
                fallbackDeg = item["value"].as<float>();
                haveFallback = true;
                break;
            }
            if (!haveFallback && startHourUtc >= bStart && startHourUtc < bEnd) {
                fallbackDeg = item["value"].as<float>();
                haveFallback = true;
            }
        }
        if (haveFallback) {
            outData.current.windDeg = fallbackDeg;
            outData.current.hasWindDir = true;
        }
    }

    return outData.gridValid;
}

// =============================================================================
// 5. /gridpoints/{wfo}/{x},{y}/forecast (3 summary periods: e.g. Today, Tonight, Tomorrow)
// =============================================================================

static bool strContainsCI(const char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) return false;
    size_t nlen = strlen(needle);
    for (const char *h = haystack; *h; h++) {
        size_t i = 0;
        while (i < nlen && h[i] != '\0' &&
               tolower(static_cast<unsigned char>(h[i])) ==
                   tolower(static_cast<unsigned char>(needle[i]))) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

static WeatherIconKind classifyWeatherIcon(const char *iconUrl, const char *shortFcst,
                                           bool isDaytime) {
    const char *src = iconUrl ? iconUrl : "";
    const char *txt = shortFcst ? shortFcst : "";

    if (strContainsCI(src, "tsra") || strContainsCI(txt, "thunder") || strContainsCI(txt, "t-storm")) {
        return ICON_THUNDER;
    }
    if (strContainsCI(src, "snow") || strContainsCI(src, "blizzard") ||
        strContainsCI(src, "sleet") || strContainsCI(src, "fzra") ||
        strContainsCI(txt, "snow") || strContainsCI(txt, "sleet") || strContainsCI(txt, "flurr")) {
        return ICON_SNOW;
    }
    if (strContainsCI(src, "rain_showers") || strContainsCI(src, "showers") ||
        strContainsCI(txt, "shower")) {
        return ICON_SHOWERS;
    }
    if (strContainsCI(src, "/rain") || strContainsCI(txt, "rain") || strContainsCI(txt, "drizzle")) {
        return ICON_RAIN;
    }
    if (strContainsCI(src, "fog") || strContainsCI(src, "haze") || strContainsCI(src, "smoke") ||
        strContainsCI(txt, "fog") || strContainsCI(txt, "mist") || strContainsCI(txt, "haze")) {
        return ICON_FOG;
    }
    if (strContainsCI(src, "wind") && !strContainsCI(src, "sct") && !strContainsCI(src, "bkn")) {
        return ICON_WIND;
    }
    if (strContainsCI(src, "ovc") || strContainsCI(txt, "overcast") ||
        strContainsCI(txt, "mostly cloudy") || strContainsCI(txt, "cloudy")) {
        return ICON_CLOUDY;
    }
    if (strContainsCI(src, "bkn") || strContainsCI(src, "sct") || strContainsCI(src, "few") ||
        strContainsCI(txt, "partly") || strContainsCI(txt, "mostly sunny") ||
        strContainsCI(txt, "mostly clear")) {
        return isDaytime ? ICON_PARTLY_CLOUDY_DAY : ICON_PARTLY_CLOUDY_NIGHT;
    }
    if (strContainsCI(src, "skc") || strContainsCI(txt, "sunny") || strContainsCI(txt, "clear")) {
        return isDaytime ? ICON_SUNNY : ICON_CLEAR_NIGHT;
    }
    return isDaytime ? ICON_PARTLY_CLOUDY_DAY : ICON_PARTLY_CLOUDY_NIGHT;
}

static bool parseWindSpeedRangeKmh(const char *str, float *outMinKmh, float *outMaxKmh) {
    if (!str || !str[0]) return false;
    float nums[2] = {0.0f, 0.0f};
    int count = 0;
    const char *p = str;
    while (*p != '\0' && count < 2) {
        if (isdigit(static_cast<unsigned char>(*p))) {
            char *end = nullptr;
            nums[count++] = strtof(p, &end);
            p = (end && end > p) ? end : (p + 1);
        } else {
            p++;
        }
    }
    if (count == 0) return false;
    if (count == 1) nums[1] = nums[0];

    float factor = 1.60934f; // NWS /forecast uses mph by default
    if (strContainsCI(str, "km")) factor = 1.0f;
    else if (strContainsCI(str, "kt") || strContainsCI(str, "kn")) factor = 1.852f;
    else if (strContainsCI(str, "m/s")) factor = 3.6f;

    if (outMinKmh) *outMinKmh = nums[0] * factor;
    if (outMaxKmh) *outMaxKmh = nums[1] * factor;
    return true;
}

bool parseForecastPeriodsJson(ByteStream &stream, WeatherData &outData) {
    memset(outData.summaryPeriods, 0, sizeof(outData.summaryPeriods));
    outData.summaryPeriodCount = 0;

    JsonDocument filter;
    filter["properties"]["periods"][0]["name"] = true;
    filter["properties"]["periods"][0]["startTime"] = true;
    filter["properties"]["periods"][0]["endTime"] = true;
    filter["properties"]["periods"][0]["isDaytime"] = true;
    filter["properties"]["periods"][0]["temperature"] = true;
    filter["properties"]["periods"][0]["temperatureUnit"] = true;
    filter["properties"]["periods"][0]["probabilityOfPrecipitation"]["value"] = true;
    filter["properties"]["periods"][0]["windSpeed"] = true;
    filter["properties"]["periods"][0]["windDirection"] = true;
    filter["properties"]["periods"][0]["icon"] = true;
    filter["properties"]["periods"][0]["shortForecast"] = true;

    JsonDocument doc;
    JsonByteReader reader(stream);
    DeserializationError err = deserializeJson(doc, reader, DeserializationOption::Filter(filter));
    if (err) return false;

    JsonArrayConst periods = doc["properties"]["periods"].as<JsonArrayConst>();
    int idx = 0;
    for (JsonObjectConst p : periods) {
        if (idx >= MAX_SUMMARY_PERIODS) break;
        ForecastPeriod &fp = outData.summaryPeriods[idx];
        fp.isDaytime = p["isDaytime"] | true;
        safeCopy(fp.name, sizeof(fp.name), p["name"] | "");
        safeCopy(fp.shortForecast, sizeof(fp.shortForecast), p["shortForecast"] | "");
        const char *st = p["startTime"] | "";
        const char *en = p["endTime"] | "";
        if (st[0] != '\0') parseIso8601Utc(st, &fp.startUtc);
        if (en[0] != '\0') parseIso8601Utc(en, &fp.endUtc);
        const char *iconUrl = p["icon"] | "";
        fp.iconKind = classifyWeatherIcon(iconUrl, fp.shortForecast, fp.isDaytime);

        if (!p["temperature"].isNull()) {
            float rawTemp = p["temperature"].as<float>();
            const char *tUnit = p["temperatureUnit"] | "F";
            char uomBuf[16];
            snprintf(uomBuf, sizeof(uomBuf), "wmoUnit:deg%s", tUnit);
            fp.tempC = convertTempToCelsius(rawTemp, uomBuf);
            fp.hasTemp = true;
        }

        if (!p["probabilityOfPrecipitation"]["value"].isNull()) {
            fp.popPct = p["probabilityOfPrecipitation"]["value"].as<float>();
            if (fp.popPct < 0.0f) fp.popPct = 0.0f;
            if (fp.popPct > 100.0f) fp.popPct = 100.0f;
            fp.hasPop = true;
        }

        const char *wsStr = p["windSpeed"] | "";
        if (parseWindSpeedRangeKmh(wsStr, &fp.windMinKmh, &fp.windMaxKmh)) {
            fp.hasWind = true;
        }
        safeCopy(fp.windDir, sizeof(fp.windDir), p["windDirection"] | "");

        fp.valid = (fp.name[0] != '\0' || fp.shortForecast[0] != '\0');
        if (fp.valid) idx++;
    }

    outData.summaryPeriodCount = idx;
    return (idx > 0);
}

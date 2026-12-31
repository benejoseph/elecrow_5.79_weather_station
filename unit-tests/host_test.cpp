#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "EPDfont.h"
#include "weather_json.h"
#include "weather_render.h"
#include "weather_types.h"

// Mock EPD surface (matches real 792x272 layout & EPD_ShowChar font decoding)
static uint8_t fb[DISPLAY_H][DISPLAY_W]; // 1 = white, 0 = black

extern "C" {
}

void Paint_Clear(uint8_t Color) {
    memset(fb, Color ? 1 : 0, sizeof(fb));
}

void Paint_SetPixel(uint16_t Xpoint, uint16_t Ypoint, uint16_t Color) {
    assert(Xpoint < DISPLAY_W);
    assert(Ypoint < DISPLAY_H);
    fb[Ypoint][Xpoint] = (Color == 0x00) ? 0 : 1;
}

// Exact copy of vendor EPD_ShowChar logic
void EPD_ShowChar(uint16_t x, uint16_t y, uint16_t chr, uint16_t size1, uint16_t color) {
    uint16_t i, m, temp, size2, chr1;
    uint16_t x0 = x, y0 = y;
    if (size1 == 8) size2 = 6;
    else size2 = (size1 / 8 + ((size1 % 8) ? 1 : 0)) * (size1 / 2);
    chr1 = chr - ' ';
    for (i = 0; i < size2; i++) {
        if (size1 == 12) temp = ascii_1206[chr1][i];
        else if (size1 == 16) temp = ascii_1608[chr1][i];
        else if (size1 == 24) temp = ascii_2412[chr1][i];
        else if (size1 == 48) temp = ascii_4824[chr1][i];
        else return;
        for (m = 0; m < 8; m++) {
            if (temp & 0x01) Paint_SetPixel(x, y, color);
            else Paint_SetPixel(x, y, !color);
            temp >>= 1;
            y++;
        }
        x++;
        if ((size1 != 8) && ((x - x0) == size1 / 2)) {
            x = x0;
            y0 = y0 + 8;
        }
        y = y0;
    }
}

static void savePbm(const char *path) {
    FILE *f = fopen(path, "wb");
    assert(f != nullptr);
    fprintf(f, "P5\n%d %d\n255\n", DISPLAY_W, DISPLAY_H);
    for (int y = 0; y < DISPLAY_H; y++) {
        for (int x = 0; x < DISPLAY_W; x++) {
            unsigned char v = fb[y][x] ? 255 : 0;
            fputc(v, f);
        }
    }
    fclose(f);
}

static LocalTimeParts mockPst(int64_t epochUtc) {
    // Fixed UTC-8 for deterministic test preview
    time_t t = static_cast<time_t>(epochUtc - 8 * 3600);
    struct tm g;
    gmtime_r(&t, &g);
    LocalTimeParts lt;
    lt.year = g.tm_year + 1900;
    lt.month = g.tm_mon + 1;
    lt.day = g.tm_mday;
    lt.hour = g.tm_hour;
    lt.minute = g.tm_min;
    return lt;
}

static bool approx(float a, float b, float eps = 0.01f) {
    return fabsf(a - b) < eps;
}

int main() {
    // 1. Test ISO-8601 parsing
    int64_t t1 = 0, t2 = 0, dur = 0;
    assert(parseIso8601Utc("2026-12-26T07:00:00+00:00", &t1));
    assert(parseIso8601Utc("2026-12-25T23:00:00-08:00", &t2));
    assert(t1 == t2);
    assert(parseIso8601Utc("2026-12-26T07:00:00Z", &t2));
    assert(t1 == t2);
    assert(parseIso8601Duration("PT1H", &dur) && dur == 3600);
    assert(parseIso8601Duration("PT6H", &dur) && dur == 21600);
    assert(parseIso8601Duration("P1DT2H30M", &dur) && dur == 86400 + 7200 + 1800);
    assert(parseValidTimeInterval("2026-12-26T07:00:00+00:00/PT3H", &t2, &dur));
    assert(t2 == t1 && dur == 10800);

    // 2. Test /points JSON
    const char *pointsJson = R"JSON({
      "@context": ["https://geojson.org/geojson-ld/geojson-context.jsonld"],
      "type": "Feature",
      "properties": {
        "gridId": "LOX",
        "gridX": 154,
        "gridY": 44,
        "forecastGridData": "https://api.weather.gov/gridpoints/LOX/154,44",
        "forecast": "https://api.weather.gov/gridpoints/LOX/154,44/forecast",
        "observationStations": "https://api.weather.gov/gridpoints/LOX/154,44/stations",
        "timeZone": "America/Los_Angeles",
        "relativeLocation": {
          "type": "Feature",
          "properties": {
            "city": "Los Angeles",
            "state": "CA"
          }
        }
      }
    })JSON";
    WeatherLocation loc;
    BufferByteStream sPts(pointsJson, strlen(pointsJson));
    assert(parsePointsJson(sPts, loc));
    assert(strcmp(loc.city, "Los Angeles") == 0);
    assert(strcmp(loc.state, "CA") == 0);
    assert(strcmp(loc.forecastGridUrl, "https://api.weather.gov/gridpoints/LOX/154,44") == 0);
    assert(strcmp(loc.forecastUrl, "https://api.weather.gov/gridpoints/LOX/154,44/forecast") == 0);
    assert(strcmp(loc.stationsUrl, "https://api.weather.gov/gridpoints/LOX/154,44/stations") == 0);

    // 3. Test /stations JSON
    const char *stationsJson = R"JSON({
      "type": "FeatureCollection",
      "features": [
        {
          "id": "https://api.weather.gov/stations/KLAX",
          "type": "Feature",
          "properties": {
            "stationIdentifier": "KLAX",
            "name": "Los Angeles International Airport"
          }
        },
        {
          "id": "https://api.weather.gov/stations/KBUR",
          "type": "Feature",
          "properties": { "stationIdentifier": "KBUR" }
        }
      ]
    })JSON";
    BufferByteStream sStn(stationsJson, strlen(stationsJson));
    assert(parseFirstStationJson(sStn, loc.stationId, sizeof(loc.stationId)));
    assert(strcmp(loc.stationId, "KLAX") == 0);
    BufferByteStream sStnAll(stationsJson, strlen(stationsJson));
    char allIds[MAX_STATIONS][16];
    int nStns = parseStationsJson(sStnAll, allIds, MAX_STATIONS);
    assert(nStns == 2 && strcmp(allIds[0], "KLAX") == 0 && strcmp(allIds[1], "KBUR") == 0);

    // 4. Test /observations/latest JSON
    const char *obsJson = R"JSON({
      "properties": {
        "timestamp": "2026-12-26T06:53:00+00:00",
        "textDescription": "Light Rain and Mist",
        "temperature": { "unitCode": "wmoUnit:degC", "value": 7.4 },
        "relativeHumidity": { "unitCode": "wmoUnit:percent", "value": 86.2 },
        "windDirection": { "unitCode": "wmoUnit:degree_(angle)", "value": 210 },
        "windSpeed": { "unitCode": "wmoUnit:km_h-1", "value": 14.4 },
        "precipitationLastHour": { "unitCode": "wmoUnit:m", "value": 0.0004 }
      }
    })JSON";
    CurrentConditions cur;
    BufferByteStream sObs(obsJson, strlen(obsJson));
    assert(parseLatestObservationJson(sObs, cur));
    assert(cur.hasTemp && approx(cur.tempC, 7.4f));
    assert(cur.hasHumidity && approx(cur.humidityPct, 86.2f));
    assert(cur.hasWindSpeed && approx(cur.windKmh, 14.4f));
    assert(cur.hasWindDir && approx(cur.windDeg, 210.0f));
    assert(cur.hasPrecipLastHour && approx(cur.precipLastHourMm, 0.4f));
    assert(strcmp(cur.description, "Light Rain and Mist") == 0);

    // 4b. Test METAR rawMessage wind fallback when windSpeed/windDirection are null
    const char *obsMetarNullWind = R"JSON({
      "properties": {
        "timestamp": "2026-12-26T06:53:00+00:00",
        "textDescription": "Overcast",
        "rawMessage": "KLAX 260653Z 32014G22KT 10SM OVC040 07/05 A3012",
        "temperature": { "unitCode": "wmoUnit:degC", "value": 7.0 },
        "windDirection": { "unitCode": "wmoUnit:degree_(angle)", "value": null },
        "windSpeed": { "unitCode": "wmoUnit:km_h-1", "value": null }
      }
    })JSON";
    CurrentConditions curMetar;
    BufferByteStream sObsMetar(obsMetarNullWind, strlen(obsMetarNullWind));
    assert(parseLatestObservationJson(sObsMetar, curMetar));
    assert(curMetar.hasWindSpeed && approx(curMetar.windKmh, 14.0f * 1.852f, 0.05f));
    assert(curMetar.hasWindDir && approx(curMetar.windDeg, 320.0f));

    // 4c. Test VRB and calm METAR tokens
    const char *obsMetarVrb = R"JSON({
      "properties": {
        "rawMessage": "KLAX 260653Z VRB05KT 10SM CLR 07/05 A3012",
        "temperature": { "unitCode": "wmoUnit:degC", "value": 7.0 },
        "windSpeed": { "unitCode": "wmoUnit:km_h-1", "value": null }
      }
    })JSON";
    BufferByteStream sObsVrb(obsMetarVrb, strlen(obsMetarVrb));
    assert(parseLatestObservationJson(sObsVrb, curMetar));
    assert(curMetar.hasWindSpeed && approx(curMetar.windKmh, 5.0f * 1.852f, 0.05f));
    assert(!curMetar.hasWindDir);

    const char *obsMetarCalm = R"JSON({
      "properties": {
        "rawMessage": "KLAX 260653Z 00000KT 10SM CLR 07/05 A3012",
        "temperature": { "unitCode": "wmoUnit:degC", "value": 7.0 },
        "windSpeed": { "unitCode": "wmoUnit:km_h-1", "value": null }
      }
    })JSON";
    BufferByteStream sObsCalm(obsMetarCalm, strlen(obsMetarCalm));
    assert(parseLatestObservationJson(sObsCalm, curMetar));
    assert(curMetar.hasWindSpeed && approx(curMetar.windKmh, 0.0f));
    assert(!curMetar.hasWindDir);

    // 4d. Test METAR temperature fallback (RMK T-group + body TT/DD) when temperature is null
    const char *obsMetarTempRmk = R"JSON({
      "properties": {
        "timestamp": "2026-12-30T19:53:00+00:00",
        "textDescription": "Cloudy",
        "rawMessage": "KLAX 301953Z 15008KT 10SM OVC025 07/04 A3010 RMK AO2 SLP195 T00720044",
        "temperature": { "unitCode": "wmoUnit:degC", "value": null }
      }
    })JSON";
    CurrentConditions curMetarTemp;
    BufferByteStream sObsTempRmk(obsMetarTempRmk, strlen(obsMetarTempRmk));
    assert(parseLatestObservationJson(sObsTempRmk, curMetarTemp));
    assert(curMetarTemp.hasTemp && approx(curMetarTemp.tempC, 7.2f, 0.05f));

    const char *obsMetarTempNeg = R"JSON({
      "properties": {
        "timestamp": "2026-12-30T19:53:00+00:00",
        "rawMessage": "KLAX 301953Z 00000KT 10SM CLR M02/M05 A3010",
        "temperature": { "unitCode": "wmoUnit:degC", "value": null }
      }
    })JSON";
    BufferByteStream sObsTempNeg(obsMetarTempNeg, strlen(obsMetarTempNeg));
    assert(parseLatestObservationJson(sObsTempNeg, curMetarTemp));
    assert(curMetarTemp.hasTemp && approx(curMetarTemp.tempC, -2.0f, 0.05f));

    // 4e. Test /observations?limit=5 FeatureCollection: picks newest complete obs
    //     without mixing fields across different observations
    const char *obsCollectionJson = R"JSON({
      "type": "FeatureCollection",
      "features": [
        {
          "properties": {
            "timestamp": "2026-12-30T19:55:00+00:00",
            "textDescription": "Mostly Cloudy",
            "temperature": { "unitCode": "wmoUnit:degC", "value": null },
            "windSpeed": { "unitCode": "wmoUnit:km_h-1", "value": 99.0 }
          }
        },
        {
          "properties": {
            "timestamp": "2026-12-30T19:53:00+00:00",
            "textDescription": "Partly Cloudy",
            "temperature": { "unitCode": "wmoUnit:degC", "value": 7.2 },
            "relativeHumidity": { "unitCode": "wmoUnit:percent", "value": 78.0 },
            "windSpeed": { "unitCode": "wmoUnit:km_h-1", "value": 11.1 },
            "windDirection": { "unitCode": "wmoUnit:degree_(angle)", "value": 160 }
          }
        },
        {
          "properties": {
            "timestamp": "2026-12-30T18:53:00+00:00",
            "textDescription": "Fog",
            "temperature": { "unitCode": "wmoUnit:degC", "value": 3.9 },
            "windSpeed": { "unitCode": "wmoUnit:km_h-1", "value": 5.0 }
          }
        }
      ]
    })JSON";
    CurrentConditions curCol;
    BufferByteStream sObsCol(obsCollectionJson, strlen(obsCollectionJson));
    assert(parseObservationsCollectionJson(sObsCol, curCol));
    assert(curCol.hasTemp && approx(curCol.tempC, 7.2f, 0.05f));
    assert(curCol.hasWindSpeed && approx(curCol.windKmh, 11.1f, 0.05f));
    assert(strcmp(curCol.description, "Partly Cloudy") == 0);
    int64_t expectedColTs = 0;
    assert(parseIso8601Utc("2026-12-30T19:53:00+00:00", &expectedColTs));
    assert(curCol.timestampUtc == expectedColTs);

    // 5. Test /gridpoints JSON (with PT1H, PT2H, PT6H, nulls, unrelated keys)
    const char *gridJson = R"JSON({
      "type": "Feature",
      "geometry": { "type": "Polygon", "coordinates": [[[ -118.2, 34.0 ], [ -118.1, 34.0 ]]] },
      "properties": {
        "elevation": { "unitCode": "wmoUnit:m", "value": 56 },
        "temperature": {
          "uom": "wmoUnit:degC",
          "values": [
            { "validTime": "2026-12-26T05:00:00+00:00/PT2H", "value": 9.0 },
            { "validTime": "2026-12-26T07:00:00+00:00/PT1H", "value": 7.2 },
            { "validTime": "2026-12-26T08:00:00+00:00/PT1H", "value": 6.5 },
            { "validTime": "2026-12-26T09:00:00+00:00/PT2H", "value": 5.8 },
            { "validTime": "2026-12-26T11:00:00+00:00/PT1H", "value": 4.9 },
            { "validTime": "2026-12-26T12:00:00+00:00/PT1H", "value": 4.2 },
            { "validTime": "2026-12-26T13:00:00+00:00/PT1H", "value": 5.1 },
            { "validTime": "2026-12-26T14:00:00+00:00/PT1H", "value": 6.8 },
            { "validTime": "2026-12-26T15:00:00+00:00/PT1H", "value": 8.4 },
            { "validTime": "2026-12-26T16:00:00+00:00/PT1H", "value": 9.9 },
            { "validTime": "2026-12-26T17:00:00+00:00/PT1H", "value": 11.2 },
            { "validTime": "2026-12-26T18:00:00+00:00/PT5H", "value": 11.6 },
            { "validTime": "2026-12-26T23:00:00+00:00/PT4H", "value": 15.4 },
            { "validTime": "2026-12-27T03:00:00+00:00/PT4H", "value": 2.1 }
          ]
        },
        "probabilityOfPrecipitation": {
          "uom": "wmoUnit:percent",
          "values": [
            { "validTime": "2026-12-26T07:00:00+00:00/PT3H", "value": 80 },
            { "validTime": "2026-12-26T10:00:00+00:00/PT3H", "value": 40 },
            { "validTime": "2026-12-26T13:00:00+00:00/PT3H", "value": 10 },
            { "validTime": "2026-12-26T16:00:00+00:00/PT2H", "value": 25 },
            { "validTime": "2026-12-26T18:00:00+00:00/PT2H", "value": 55 },
            { "validTime": "2026-12-26T20:00:00+00:00/PT4H", "value": 90 }
          ]
        },
        "quantitativePrecipitation": {
          "uom": "wmoUnit:mm",
          "values": [
            { "validTime": "2026-12-26T07:00:00+00:00/PT1H", "value": 1.4 },
            { "validTime": "2026-12-26T08:00:00+00:00/PT1H", "value": 2.3 },
            { "validTime": "2026-12-26T09:00:00+00:00/PT1H", "value": 0.9 },
            { "validTime": "2026-12-26T10:00:00+00:00/PT1H", "value": null },
            { "validTime": "2026-12-26T11:00:00+00:00/PT2H", "value": 1.2 },
            { "validTime": "2026-12-26T13:00:00+00:00/PT6H", "value": 0.0 },
            { "validTime": "2026-12-26T19:00:00+00:00/PT6H", "value": 15.0 }
          ]
        },
        "skyCover": { "uom": "wmoUnit:percent", "values": [] }
      }
    })JSON";

    WeatherData data;
    memset(&data, 0, sizeof(data));
    data.location = loc;
    data.current = cur;
    int64_t startHourUtc = 0;
    assert(parseIso8601Utc("2026-12-26T07:00:00Z", &startHourUtc));
    data.updatedUtc = startHourUtc - 900; // 22:45 PST

    BufferByteStream sGrid(gridJson, strlen(gridJson));
    assert(parseGridpointsJson(sGrid, startHourUtc, data));
    assert(data.hasPrecipData);
    assert(data.precipIsMultiHour);
    assert(approx(data.hourly[0].tempC, 7.2f));
    assert(approx(data.hourly[2].tempC, 5.8f));
    assert(approx(data.hourly[3].tempC, 5.8f));
    assert(approx(data.hourly[15].tempC, 11.6f));
    assert(approx(data.hourly[0].precipMm, 1.4f));
    assert(approx(data.hourly[1].precipMm, 2.3f));
    assert(approx(data.hourly[2].precipMm, 0.9f));
    assert(approx(data.hourly[3].precipMm, 0.0f));
    assert(approx(data.hourly[4].precipMm, 0.6f)); // 1.2 / 2h
    assert(approx(data.hourly[5].precipMm, 0.6f)); // 1.2 / 2h
    // Hours 12..15 overlap 2026-12-26T19:00:00Z/PT6H = 15.0 mm (2.5 mm/h each)
    assert(approx(data.hourly[12].precipMm, 2.5f));
    assert(approx(data.hourly[15].precipMm, 2.5f));
    assert(approx(data.totalPrecipMm, 5.8f + 4.0f * 2.5f));
    assert(data.has24hTempRange);
    assert(approx(data.temp24hLowC, 2.1f));
    assert(approx(data.temp24hHighC, 15.4f));
    assert(data.hasPopData && approx(data.maxPopPct, 90.0f));

    // 5b. Test gridpoint wind fallback when current observation has no wind
    const char *gridWindJson = R"JSON({
      "properties": {
        "temperature": {
          "uom": "wmoUnit:degC",
          "values": [ { "validTime": "2026-12-26T06:00:00+00:00/PT4H", "value": 8.0 } ]
        },
        "windSpeed": {
          "uom": "wmoUnit:km_h-1",
          "values": [ { "validTime": "2026-12-26T06:00:00+00:00/PT3H", "value": 18.5 } ]
        },
        "windDirection": {
          "uom": "wmoUnit:degree_(angle)",
          "values": [ { "validTime": "2026-12-26T06:00:00+00:00/PT3H", "value": 270 } ]
        }
      }
    })JSON";
    WeatherData windFallback;
    memset(&windFallback, 0, sizeof(windFallback));
    BufferByteStream sGridWind(gridWindJson, strlen(gridWindJson));
    assert(parseGridpointsJson(sGridWind, startHourUtc, windFallback));
    assert(windFallback.current.hasWindSpeed && approx(windFallback.current.windKmh, 18.5f));
    assert(windFallback.current.hasWindDir && approx(windFallback.current.windDeg, 270.0f));

    // 6. Test /forecast 3-period summary JSON parsing + exact start/end rain accumulation
    const char *forecastJson = R"JSON({
      "properties": {
        "periods": [
          {
            "number": 1,
            "name": "Today",
            "startTime": "2026-12-26T07:00:00+00:00",
            "endTime": "2026-12-26T13:00:00+00:00",
            "isDaytime": true,
            "temperature": 59,
            "temperatureUnit": "F",
            "probabilityOfPrecipitation": { "unitCode": "wmoUnit:percent", "value": 90 },
            "windSpeed": "9 mph",
            "windDirection": "SSE",
            "icon": "https://api.weather.gov/icons/land/day/rain,90?size=medium",
            "shortForecast": "Rain"
          },
          {
            "number": 2,
            "name": "Tonight",
            "startTime": "2026-12-26T13:00:00+00:00",
            "endTime": "2026-12-27T01:00:00+00:00",
            "isDaytime": false,
            "temperature": 51,
            "temperatureUnit": "F",
            "probabilityOfPrecipitation": { "unitCode": "wmoUnit:percent", "value": 70 },
            "windSpeed": "7 to 12 mph",
            "windDirection": "SW",
            "icon": "https://api.weather.gov/icons/land/night/tsra_hi,70?size=medium",
            "shortForecast": "Showers And Thunderstorms"
          },
          {
            "number": 3,
            "name": "Tuesday",
            "startTime": "2026-12-27T01:00:00+00:00",
            "endTime": "2026-12-27T13:00:00+00:00",
            "isDaytime": true,
            "temperature": 56,
            "temperatureUnit": "F",
            "probabilityOfPrecipitation": { "unitCode": "wmoUnit:percent", "value": 20 },
            "windSpeed": "5 mph",
            "windDirection": "W",
            "icon": "https://api.weather.gov/icons/land/day/sct,20?size=medium",
            "shortForecast": "Partly Sunny"
          },
          {
            "number": 4,
            "name": "Tuesday Night",
            "isDaytime": false,
            "temperature": 44,
            "temperatureUnit": "F",
            "probabilityOfPrecipitation": { "unitCode": "wmoUnit:percent", "value": 0 },
            "windSpeed": "3 mph",
            "windDirection": "N",
            "icon": "https://api.weather.gov/icons/land/night/skc?size=medium",
            "shortForecast": "Clear"
          }
        ]
      }
    })JSON";
    BufferByteStream sFcst(forecastJson, strlen(forecastJson));
    assert(parseForecastPeriodsJson(sFcst, data));
    // Re-run gridpoints parse AFTER forecast periods (matches real sketch order)
    BufferByteStream sGrid2(gridJson, strlen(gridJson));
    assert(parseGridpointsJson(sGrid2, startHourUtc, data));
    assert(data.summaryPeriodCount == 3);
    assert(data.summaryPeriods[0].hasPrecip && approx(data.summaryPeriods[0].precipMm, 5.8f));
    assert(data.summaryPeriods[1].hasPrecip && approx(data.summaryPeriods[1].precipMm, 15.0f));
    assert(!data.summaryPeriods[2].hasPrecip);
    assert(strcmp(data.summaryPeriods[0].name, "Today") == 0);
    assert(data.summaryPeriods[0].isDaytime == true);
    assert(data.summaryPeriods[0].iconKind == ICON_RAIN);
    assert(approx(data.summaryPeriods[0].tempC, 15.0f, 0.1f));
    assert(data.summaryPeriods[0].hasPop && approx(data.summaryPeriods[0].popPct, 90.0f));
    assert(data.summaryPeriods[1].iconKind == ICON_THUNDER);
    assert(data.summaryPeriods[2].iconKind == ICON_PARTLY_CLOUDY_DAY);
    assert(approx(data.summaryPeriods[1].windMinKmh, 7.0f * 1.60934f, 0.1f));
    assert(approx(data.summaryPeriods[1].windMaxKmh, 12.0f * 1.60934f, 0.1f));

    // 7. Test single formatClockTime helper (24h & 12h, full & hour-only)
    char tBuf[24];
    formatClockTime(tBuf, sizeof(tBuf), 0, 5, TIME_FORMAT_24H);
    assert(strcmp(tBuf, "00:05") == 0);
    formatClockTime(tBuf, sizeof(tBuf), 0, 5, TIME_FORMAT_12H);
    assert(strcmp(tBuf, "12:05 AM") == 0);
    formatClockTime(tBuf, sizeof(tBuf), 12, 0, TIME_FORMAT_12H);
    assert(strcmp(tBuf, "12:00 PM") == 0);
    formatClockTime(tBuf, sizeof(tBuf), 15, 38, TIME_FORMAT_12H);
    assert(strcmp(tBuf, "3:38 PM") == 0);
    formatClockTime(tBuf, sizeof(tBuf), 23, 59, TIME_FORMAT_24H);
    assert(strcmp(tBuf, "23:59") == 0);
    formatClockTime(tBuf, sizeof(tBuf), 23, 59, TIME_FORMAT_12H);
    assert(strcmp(tBuf, "11:59 PM") == 0);
    formatClockTime(tBuf, sizeof(tBuf), 0, 0, TIME_FORMAT_24H, true);
    assert(strcmp(tBuf, "00h") == 0);
    formatClockTime(tBuf, sizeof(tBuf), 0, 0, TIME_FORMAT_12H, true);
    assert(strcmp(tBuf, "12a") == 0);
    formatClockTime(tBuf, sizeof(tBuf), 12, 0, TIME_FORMAT_12H, true);
    assert(strcmp(tBuf, "12p") == 0);
    formatClockTime(tBuf, sizeof(tBuf), 15, 0, TIME_FORMAT_12H, true);
    assert(strcmp(tBuf, "3p") == 0);

    printf("ALL PARSER UNIT TESTS PASSED!\n");

    // Render summary view (rain / thunder / partly sunny) in both Imperial & Metric
    renderWeatherSummary(data, mockPst, UNIT_IMPERIAL);
    savePbm("preview_summary_imperial.pgm");
    renderWeatherSummary(data, mockPst, UNIT_IMPERIAL, TIME_FORMAT_12H);
    savePbm("preview_summary_imperial_12h.pgm");
    renderWeatherSummary(data, mockPst, UNIT_METRIC);
    savePbm("preview_summary_metric.pgm");

    // Render alternate icon showcase (Sunny / Clear Night / Snow)
    WeatherData altIcons = data;
    strcpy(altIcons.summaryPeriods[0].name, "Sunny Day");
    strcpy(altIcons.summaryPeriods[0].shortForecast, "Sunny");
    altIcons.summaryPeriods[0].iconKind = ICON_SUNNY;
    strcpy(altIcons.summaryPeriods[1].name, "Tonight");
    strcpy(altIcons.summaryPeriods[1].shortForecast, "Clear");
    altIcons.summaryPeriods[1].isDaytime = false;
    altIcons.summaryPeriods[1].iconKind = ICON_CLEAR_NIGHT;
    strcpy(altIcons.summaryPeriods[2].name, "Wednesday");
    strcpy(altIcons.summaryPeriods[2].shortForecast, "Light Snow");
    altIcons.summaryPeriods[2].iconKind = ICON_SNOW;
    renderWeatherSummary(altIcons, mockPst, UNIT_IMPERIAL);
    savePbm("preview_summary_alt1.pgm");

    // Render alternate icon showcase 2 (Cloudy / Fog / Wind)
    strcpy(altIcons.summaryPeriods[0].name, "Today");
    strcpy(altIcons.summaryPeriods[0].shortForecast, "Mostly Cloudy");
    altIcons.summaryPeriods[0].iconKind = ICON_CLOUDY;
    strcpy(altIcons.summaryPeriods[1].name, "Tonight");
    strcpy(altIcons.summaryPeriods[1].shortForecast, "Patchy Fog");
    altIcons.summaryPeriods[1].iconKind = ICON_FOG;
    strcpy(altIcons.summaryPeriods[2].name, "Thursday");
    strcpy(altIcons.summaryPeriods[2].shortForecast, "Slight Chance Rain Showers then Mostly Sunny");
    altIcons.summaryPeriods[2].iconKind = ICON_PARTLY_CLOUDY_DAY;
    strcpy(altIcons.current.description, "Light Rain with Patchy Fog and Breezy Winds");
    renderWeatherSummary(altIcons, mockPst, UNIT_METRIC);
    savePbm("preview_summary_alt2.pgm");

    // Render preview 1: rainy forecast
    renderWeatherDashboard(data, mockPst);
    savePbm("preview_rainy.pgm");

    // Render preview 2: dry freezing day with negative temperatures
    WeatherData dry = data;
    strcpy(dry.current.description, "Clear");
    dry.current.tempC = -3.2f;
    dry.current.humidityPct = 42.0f;
    dry.current.windKmh = 8.0f;
    dry.current.hasPrecipLastHour = false;
    dry.totalPrecipMm = 0.0f;
    dry.precipBlockCount = 0;
    dry.maxPopPct = 0.0f;
    dry.has24hTempRange = false;
    float dryTemps[16] = {-3, -4, -5, -5, -4, -2, 0, 2, 3, 4, 3, 1, 0, -1, -2, -3};
    for (int i = 0; i < FORECAST_HOURS; i++) {
        dry.hourly[i].tempC = dryTemps[i];
        dry.hourly[i].precipMm = 0.0f;
        dry.hourly[i].popPct = 0.0f;
    }
    renderWeatherDashboard(dry, mockPst);
    savePbm("preview_dry.pgm");

    // Render preview 3: error screen
    renderErrorScreen("Setup Required",
                      "WiFi credentials are still set to placeholders.",
                      "Edit WIFI_SSID, WIFI_PASSWORD, WEATHER_LAT, and WEATHER_LON in config.h and re-upload.");
    savePbm("preview_error.pgm");

    // Render preview 4: Imperial weather dashboard (24h & 12h)
    renderWeatherDashboard(data, mockPst, UNIT_IMPERIAL);
    savePbm("preview_imperial.pgm");
    renderWeatherDashboard(data, mockPst, UNIT_IMPERIAL, TIME_FORMAT_12H);
    savePbm("preview_imperial_12h.pgm");

    // Render preview 5..9: Menu & submenus (using 5 major US cities)
    static const EditableLocation testLocs[5] = {
        { "New York, NY",      40.7128,  -74.0060, "EST5EDT,M3.2.0,M11.1.0" },
        { "Los Angeles, CA",   34.0522, -118.2437, "PST8PDT,M3.2.0,M11.1.0" },
        { "Chicago, IL",       41.8781,  -87.6298, "CST6CDT,M3.2.0,M11.1.0" },
        { "San Francisco, CA", 37.7749, -122.4194, "PST8PDT,M3.2.0,M11.1.0" },
        { "Phoenix, AZ",       33.4484, -112.0740, "MST7" }
    };

    MenuViewState ms;
    ms.selectedMain = MENU_ITEM_TIME;
    ms.selectedUnit = UNIT_IMPERIAL;
    ms.activeUnits = UNIT_METRIC;
    ms.activeTimeFormat = TIME_FORMAT_12H;
    ms.selectedLocation = 2; // Chicago selected
    ms.activeLocation = 1;   // Los Angeles active
    ms.locations = testLocs;
    ms.locationCount = 5;
    ms.lat = 34.0522;
    ms.lon = -118.2437;
    ms.ssid = "MyNetwork";
    ms.lastIp = "192.168.1.100";
    ms.timeZone = "America/Los_Angeles";
    ms.refreshIntervalMin = 30;
    ms.setupApMode = false;
    ms.setupApSsid = "";
    ms.setupWebUrl = "http://192.168.1.100";

    renderMainMenu(ms, data);
    savePbm("preview_menu_setup.pgm");

    renderUnitsMenu(ms);
    savePbm("preview_units.pgm");

    renderLocationScreen(ms, data);
    savePbm("preview_location.pgm");

    renderSetupScreen(ms);
    savePbm("preview_setup.pgm");

    ms.setupApMode = true;
    ms.setupApSsid = "WeatherStation-Setup";
    ms.setupWebUrl = "http://192.168.4.1";
    renderSetupScreen(ms);
    savePbm("preview_setup_ap.pgm");

    renderStatusScreen("Updating Location", "Fetching weather for Chicago, IL...");
    savePbm("preview_loading.pgm");

    return 0;
}

#include "weather_render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "EPD.h"

// =============================================================================
// Layout constants (792 x 272 panoramic e-ink display)
// =============================================================================

static const int HEADER_H       = 28;
static const int LEFT_PANEL_W   = 204;
static const int DIVIDER_X      = LEFT_PANEL_W;

static const int PLOT_LEFT      = 258;
static const int PLOT_RIGHT     = 770; // width = 512 = 16 * 32
static const int COL_STEP       = (PLOT_RIGHT - PLOT_LEFT) / FORECAST_HOURS; // 32

static const int TEMP_TITLE_Y   = 30;
static const int TEMP_TOP       = 49;
static const int TEMP_BOTTOM    = 123; // height = 74

static const int PRECIP_TITLE_Y = 131;
static const int PRECIP_TOP     = 153;
static const int PRECIP_BOTTOM  = 241; // height = 88

static const int X_LABEL_Y      = 247;

// =============================================================================
// Safe drawing primitives (bounds-checked wrapper around Paint_SetPixel)
// =============================================================================

static inline void px(int x, int y, uint16_t color) {
    if (x >= 0 && x < DISPLAY_W && y >= 0 && y < DISPLAY_H) {
        Paint_SetPixel(static_cast<uint16_t>(x), static_cast<uint16_t>(y), color);
    }
}

static void fillRect(int x0, int y0, int x1, int y1, uint16_t color) {
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= DISPLAY_W) x1 = DISPLAY_W - 1;
    if (y1 >= DISPLAY_H) y1 = DISPLAY_H - 1;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            Paint_SetPixel(static_cast<uint16_t>(x), static_cast<uint16_t>(y), color);
        }
    }
}

static void drawRectOutline(int x0, int y0, int x1, int y1, uint16_t color) {
    fillRect(x0, y0, x1, y0, color);
    fillRect(x0, y1, x1, y1, color);
    fillRect(x0, y0, x0, y1, color);
    fillRect(x1, y0, x1, y1, color);
}

static void drawLineSafe(int x0, int y0, int x1, int y1, uint16_t color) {
    int dx = abs(x1 - x0);
    int sx = (x0 < x1) ? 1 : -1;
    int dy = -abs(y1 - y0);
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        px(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void drawThickLine(int x0, int y0, int x1, int y1, int thickness, uint16_t color) {
    int r = thickness / 2;
    for (int oy = -r; oy <= r; oy++) {
        for (int ox = -r; ox <= r; ox++) {
            if (ox * ox + oy * oy <= r * r + r) {
                drawLineSafe(x0 + ox, y0 + oy, x1 + ox, y1 + oy, color);
            }
        }
    }
}

static void drawDottedHLine(int x0, int x1, int y, int dash, int gap, uint16_t color) {
    int period = dash + gap;
    if (period <= 0) period = 2;
    for (int x = x0; x <= x1; x++) {
        if (((x - x0) % period) < dash) {
            px(x, y, color);
        }
    }
}

static void drawFilledCircle(int cx, int cy, int r, uint16_t color) {
    for (int y = -r; y <= r; y++) {
        for (int x = -r; x <= r; x++) {
            if (x * x + y * y <= r * r) {
                px(cx + x, cy + y, color);
            }
        }
    }
}

static void drawRing(int cx, int cy, int outerR, int innerR, uint16_t color) {
    int o2 = outerR * outerR;
    int i2 = innerR * innerR;
    for (int y = -outerR; y <= outerR; y++) {
        for (int x = -outerR; x <= outerR; x++) {
            int d2 = x * x + y * y;
            if (d2 <= o2 && d2 >= i2) {
                px(cx + x, cy + y, color);
            }
        }
    }
}

// =============================================================================
// Safe text rendering helpers (transparent background, ASCII sanitized)
// =============================================================================

static char sanitizeAscii(char c) {
    unsigned char uc = static_cast<unsigned char>(c);
    return (uc >= 32 && uc <= 126) ? c : ' ';
}

static void drawCharTransparent(int x, int y, char c, uint16_t size, uint16_t color) {
    char sc = sanitizeAscii(c);
    if (x < 0 || y < 0) return;
    if (x + static_cast<int>(size / 2) >= DISPLAY_W || y + static_cast<int>(size) >= DISPLAY_H) {
        return;
    }
    // Use EPD_ShowChar directly only when background matches inverse, or draw cleanly
    // by checking pixels? To avoid stomping gridlines with white rectangles, read font
    // via a temporary approach: EPD_ShowChar writes both fg and !fg, so draw on clear areas.
    EPD_ShowChar(static_cast<uint16_t>(x), static_cast<uint16_t>(y),
                 static_cast<uint16_t>(sc), size, color);
}

static void drawText(int x, int y, const char *str, uint16_t size, uint16_t color) {
    if (!str) return;
    int step = static_cast<int>(size / 2);
    while (*str != '\0') {
        drawCharTransparent(x, y, *str, size, color);
        x += step;
        str++;
    }
}

static int textWidth(const char *str, uint16_t size) {
    if (!str) return 0;
    return static_cast<int>(strlen(str)) * static_cast<int>(size / 2);
}

static void drawTextRight(int rightX, int y, const char *str, uint16_t size, uint16_t color) {
    int w = textWidth(str, size);
    drawText(rightX - w, y, str, size, color);
}

static void drawTextCentered(int centerX, int y, const char *str, uint16_t size, uint16_t color) {
    int w = textWidth(str, size);
    drawText(centerX - w / 2, y, str, size, color);
}

// Draw a temperature string with a crisp vector degree circle (avoids non-ASCII byte)
static int drawTempValueWithUnit(int x, int y, int tempRounded, uint16_t size,
                                 const char *unitChar, uint16_t color) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", tempRounded);
    drawText(x, y, buf, size, color);
    int curX = x + textWidth(buf, size);

    if (size >= 48) {
        drawRing(curX + 7, y + 7, 4, 2, color);
        curX += 15;
    } else if (size >= 16) {
        drawRing(curX + 3, y + 4, 2, 1, color);
        curX += 7;
    } else {
        drawRing(curX + 3, y + 3, 2, 1, color);
        curX += 6;
    }

    if (unitChar && unitChar[0] != '\0') {
        drawText(curX, y, unitChar, size, color);
        curX += textWidth(unitChar, size);
    }
    return curX;
}

static bool textFitsWrapped(const char *text, uint16_t size, int maxWidthPx, int maxLines) {
    if (!text || text[0] == '\0') return true;
    int charW = static_cast<int>(size / 2);
    int maxChars = maxWidthPx / charW;
    if (maxChars < 4) return false;

    const char *p = text;
    int line = 0;
    while (*p != '\0') {
        while (*p == ' ') p++;
        if (*p == '\0') break;
        if (line >= maxLines) return false;

        int len = static_cast<int>(strlen(p));
        int take = len;
        if (len > maxChars) {
            take = maxChars;
            int lastSpace = -1;
            for (int i = 0; i <= maxChars; i++) {
                if (p[i] == ' ') lastSpace = i;
            }
            if (lastSpace > 0) take = lastSpace;
        }
        p += take;
        line++;
    }
    return true;
}

// Word-wrap up to maxLines lines
static void drawWrappedText(int x, int y, const char *text, uint16_t size,
                            int maxWidthPx, int maxLines, int lineGap, uint16_t color) {
    if (!text || text[0] == '\0') return;
    int charW = static_cast<int>(size / 2);
    int maxChars = maxWidthPx / charW;
    if (maxChars < 4) return;

    const char *p = text;
    int line = 0;
    while (*p != '\0' && line < maxLines) {
        while (*p == ' ') p++;
        if (*p == '\0') break;

        int len = static_cast<int>(strlen(p));
        int take = len;
        if (len > maxChars) {
            take = maxChars;
            int lastSpace = -1;
            for (int i = 0; i <= maxChars; i++) {
                if (p[i] == ' ') lastSpace = i;
            }
            if (lastSpace > 0) take = lastSpace;
        }

        char lineBuf[64];
        if (take >= static_cast<int>(sizeof(lineBuf))) take = sizeof(lineBuf) - 1;
        memcpy(lineBuf, p, static_cast<size_t>(take));
        lineBuf[take] = '\0';

        // Truncate with ellipsis if this is the last allowed line and more text remains
        if (line == maxLines - 1 && len > take && take >= 3) {
            lineBuf[take - 3] = '.';
            lineBuf[take - 2] = '.';
            lineBuf[take - 1] = '.';
        }

        drawText(x, y + line * (static_cast<int>(size) + lineGap), lineBuf, size, color);
        p += take;
        line++;
    }
}

static const char *windCompass(float deg) {
    static const char *dirs[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    while (deg < 0.0f) deg += 360.0f;
    while (deg >= 360.0f) deg -= 360.0f;
    int idx = static_cast<int>(floorf((deg + 22.5f) / 45.0f)) % 8;
    return dirs[idx];
}

static const char *monthName(int m) {
    static const char *months[] = {
        "???", "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    if (m < 1 || m > 12) return months[0];
    return months[m];
}

void formatClockTime(char *outBuf, size_t outSize, int hour24, int minute,
                     TimeFormat fmt, bool hourOnly) {
    if (!outBuf || outSize == 0) return;
    int h = ((hour24 % 24) + 24) % 24;
    int m = (minute < 0) ? 0 : ((minute > 59) ? 59 : minute);

    if (fmt == TIME_FORMAT_12H) {
        bool isPm = (h >= 12);
        int h12 = h % 12;
        if (h12 == 0) h12 = 12;
        if (hourOnly) {
            snprintf(outBuf, outSize, "%d%c", h12, isPm ? 'p' : 'a');
        } else {
            snprintf(outBuf, outSize, "%d:%02d %s", h12, m, isPm ? "PM" : "AM");
        }
    } else {
        if (hourOnly) {
            snprintf(outBuf, outSize, "%02dh", h);
        } else {
            snprintf(outBuf, outSize, "%02d:%02d", h, m);
        }
    }
}

static int colCenterX(int idx) {
    return PLOT_LEFT + idx * COL_STEP + COL_STEP / 2;
}

static float toDisplayTemp(float tempC, UnitSystem units) {
    return (units == UNIT_IMPERIAL) ? (tempC * (9.0f / 5.0f) + 32.0f) : tempC;
}

static float toDisplayPrecip(float mm, UnitSystem units) {
    return (units == UNIT_IMPERIAL) ? (mm / 25.4f) : mm;
}

static float toDisplayWind(float kmh, UnitSystem units) {
    return (units == UNIT_IMPERIAL) ? (kmh / 1.60934f) : kmh;
}

static void formatPrecipValue(char *buf, size_t bufSize, float val, UnitSystem units) {
    if (units == UNIT_IMPERIAL) {
        if (val < 0.005f) {
            snprintf(buf, bufSize, "0");
        } else if (val < 1.0f) {
            snprintf(buf, bufSize, "%.2f", val);
        } else if (val < 10.0f) {
            snprintf(buf, bufSize, "%.1f", val);
        } else {
            snprintf(buf, bufSize, "%d", static_cast<int>(lroundf(val)));
        }
    } else {
        if (val < 0.05f) {
            snprintf(buf, bufSize, "0");
        } else if (val < 10.0f) {
            snprintf(buf, bufSize, "%.1f", val);
        } else {
            snprintf(buf, bufSize, "%d", static_cast<int>(lroundf(val)));
        }
    }
}

// Choose a clean Y-axis ceiling for precipitation in the active unit system
static float nicePrecipCeiling(float maxVal, UnitSystem units) {
    if (units == UNIT_IMPERIAL) {
        if (maxVal <= 0.005f) return 0.10f;
        static const float impSteps[] = {0.10f, 0.20f, 0.40f, 0.50f, 1.0f, 1.5f, 2.0f};
        float target = maxVal * 1.25f;
        for (size_t i = 0; i < sizeof(impSteps) / sizeof(impSteps[0]); i++) {
            if (target <= impSteps[i]) return impSteps[i];
        }
        return ceilf(target);
    }
    if (maxVal <= 0.1f) return 2.0f;
    static const float steps[] = {1.0f, 2.0f, 4.0f, 5.0f, 10.0f, 15.0f, 20.0f, 30.0f, 50.0f};
    float target = maxVal * 1.25f;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        if (target <= steps[i]) return steps[i];
    }
    return ceilf(target / 10.0f) * 10.0f;
}

static void drawText(int x, int y, const char *str, uint16_t size, uint16_t color);

// =============================================================================
// Section renderers
// =============================================================================

static void drawHeader(const WeatherData &data, LocalTimeCallback toLocal,
                       TimeFormat timeFormat) {
    fillRect(0, 0, DISPLAY_W - 1, HEADER_H - 1, BLACK);

    char locBuf[64];
    if (data.location.city[0] != '\0' && data.location.state[0] != '\0') {
        snprintf(locBuf, sizeof(locBuf), "%s, %s", data.location.city, data.location.state);
    } else if (data.location.city[0] != '\0') {
        snprintf(locBuf, sizeof(locBuf), "%s", data.location.city);
    } else if (data.location.stationId[0] != '\0') {
        snprintf(locBuf, sizeof(locBuf), "Station %s", data.location.stationId);
    } else {
        snprintf(locBuf, sizeof(locBuf), "Weather Forecast");
    }
    drawText(12, 6, locBuf, 16, WHITE);

    if (data.updatedUtc > 0 && toLocal) {
        LocalTimeParts lt = toLocal(data.updatedUtc);
        char clkBuf[16];
        formatClockTime(clkBuf, sizeof(clkBuf), lt.hour, lt.minute, timeFormat);
        char timeBuf[48];
        snprintf(timeBuf, sizeof(timeBuf), "Updated %s %d  %s",
                 monthName(lt.month), lt.day, clkBuf);
        drawTextRight(DISPLAY_W - 12, 6, timeBuf, 16, WHITE);
    }
}

static void drawCurrentPanel(const WeatherData &data, LocalTimeCallback toLocal,
                             UnitSystem units, TimeFormat timeFormat) {
    // Vertical separator between left panel and plots
    fillRect(DIVIDER_X, HEADER_H, DIVIDER_X + 1, DISPLAY_H - 1, BLACK);

    drawText(14, 34, "CURRENT", 16, BLACK);
    if (data.current.timestampUtc > 0 && toLocal) {
        LocalTimeParts olt = toLocal(data.current.timestampUtc);
        char clkBuf[16];
        formatClockTime(clkBuf, sizeof(clkBuf), olt.hour, olt.minute, timeFormat);
        char obsBuf[24];
        snprintf(obsBuf, sizeof(obsBuf), "Obs %s", clkBuf);
        drawTextRight(LEFT_PANEL_W - 14, 34, obsBuf, 16, BLACK);
    }
    fillRect(14, 52, LEFT_PANEL_W - 14, 52, BLACK);

    // Big temperature readout
    bool haveTemp = data.current.hasTemp;
    float displayTempC = data.current.tempC;
    bool fromForecast = false;
    if (!haveTemp && data.gridValid && data.hourly[0].hasTemp) {
        haveTemp = true;
        displayTempC = data.hourly[0].tempC;
        fromForecast = true;
    }

    if (haveTemp) {
        int rounded = static_cast<int>(lroundf(toDisplayTemp(displayTempC, units)));
        drawTempValueWithUnit(14, 60, rounded, 48, (units == UNIT_IMPERIAL) ? "F" : "C", BLACK);
    } else {
        drawText(14, 60, "--", 48, BLACK);
    }

    // Condition description: size 16 if it fits in 2 lines, else step down to size 12
    const char *desc = data.current.description;
    if (!desc || desc[0] == '\0') {
        desc = fromForecast ? "Forecast only" : "No conditions";
    }
    if (textFitsWrapped(desc, 16, LEFT_PANEL_W - 26, 2)) {
        drawWrappedText(14, 118, desc, 16, LEFT_PANEL_W - 26, 2, 2, BLACK);
    } else {
        drawWrappedText(14, 118, desc, 12, LEFT_PANEL_W - 26, 3, 2, BLACK);
    }

    // Subtle divider before metrics
    drawDottedHLine(14, LEFT_PANEL_W - 14, 160, 2, 2, BLACK);

    int rowY = 170;
    const int rowStep = 23;
    const int valRight = LEFT_PANEL_W - 14;
    char valBuf[32];

    // Humidity
    drawText(14, rowY, "Humidity", 16, BLACK);
    if (data.current.hasHumidity) {
        snprintf(valBuf, sizeof(valBuf), "%d%%", static_cast<int>(lroundf(data.current.humidityPct)));
    } else {
        snprintf(valBuf, sizeof(valBuf), "--");
    }
    drawTextRight(valRight, rowY, valBuf, 16, BLACK);
    rowY += rowStep;

    // Wind
    drawText(14, rowY, "Wind", 16, BLACK);
    if (data.current.hasWindSpeed) {
        int ws = static_cast<int>(lroundf(toDisplayWind(data.current.windKmh, units)));
        const char *wUnit = (units == UNIT_IMPERIAL) ? "mph" : "km/h";
        if (data.current.hasWindDir) {
            snprintf(valBuf, sizeof(valBuf), "%d %s %s", ws, wUnit, windCompass(data.current.windDeg));
        } else {
            snprintf(valBuf, sizeof(valBuf), "%d %s", ws, wUnit);
        }
    } else {
        snprintf(valBuf, sizeof(valBuf), "--");
    }
    drawTextRight(valRight, rowY, valBuf, 16, BLACK);
    rowY += rowStep;

    // Recent precipitation (last hour from station)
    drawText(14, rowY, "Precip 1h", 16, BLACK);
    if (data.current.hasPrecipLastHour) {
        char numBuf[16];
        float pVal = toDisplayPrecip(data.current.precipLastHourMm, units);
        formatPrecipValue(numBuf, sizeof(numBuf), pVal, units);
        snprintf(valBuf, sizeof(valBuf), "%s %s", numBuf, (units == UNIT_IMPERIAL) ? "in" : "mm");
    } else {
        snprintf(valBuf, sizeof(valBuf), "--");
    }
    drawTextRight(valRight, rowY, valBuf, 16, BLACK);
    rowY += rowStep;

    // Station ID
    drawText(14, rowY, "Station", 16, BLACK);
    if (data.location.stationId[0] != '\0') {
        drawTextRight(valRight, rowY, data.location.stationId, 16, BLACK);
    } else {
        drawTextRight(valRight, rowY, "--", 16, BLACK);
    }
}

static void drawTemperaturePlot(const WeatherData &data, UnitSystem units) {
    // Compute min/max over available forecast hours in display units
    bool anyTemp = false;
    float tMinRaw = 1000.0f;
    float tMaxRaw = -1000.0f;
    for (int i = 0; i < FORECAST_HOURS; i++) {
        if (data.hourly[i].hasTemp) {
            float t = toDisplayTemp(data.hourly[i].tempC, units);
            if (!anyTemp || t < tMinRaw) tMinRaw = t;
            if (!anyTemp || t > tMaxRaw) tMaxRaw = t;
            anyTemp = true;
        }
    }

    // Plot title
    const char *unitCh = (units == UNIT_IMPERIAL) ? "F" : "C";
    drawText(PLOT_LEFT, TEMP_TITLE_Y, "Temperature (", 16, BLACK);
    int tx = PLOT_LEFT + textWidth("Temperature (", 16);
    drawRing(tx + 3, TEMP_TITLE_Y + 4, 2, 1, BLACK);
    drawText(tx + 7, TEMP_TITLE_Y, unitCh, 16, BLACK);
    drawText(tx + 15, TEMP_TITLE_Y, ")", 16, BLACK);

    if (anyTemp || data.has24hTempRange) {
        float dispLow  = data.has24hTempRange ? toDisplayTemp(data.temp24hLowC, units)  : tMinRaw;
        float dispHigh = data.has24hTempRange ? toDisplayTemp(data.temp24hHighC, units) : tMaxRaw;
        int lo = static_cast<int>(lroundf(dispLow));
        int hi = static_cast<int>(lroundf(dispHigh));
        char buf[32];
        int rx = PLOT_RIGHT;
        snprintf(buf, sizeof(buf), "%d", hi);
        int hiW = textWidth(buf, 16) + 7;
        drawTempValueWithUnit(rx - hiW, TEMP_TITLE_Y, hi, 16, nullptr, BLACK);
        rx -= hiW + textWidth("Daily High: ", 16);
        drawText(rx, TEMP_TITLE_Y, "Daily High: ", 16, BLACK);
        rx -= 16;

        snprintf(buf, sizeof(buf), "%d", lo);
        int loW = textWidth(buf, 16) + 7;
        drawTempValueWithUnit(rx - loW, TEMP_TITLE_Y, lo, 16, nullptr, BLACK);
        rx -= loW + textWidth("Daily Low: ", 16);
        drawText(rx, TEMP_TITLE_Y, "Daily Low: ", 16, BLACK);
    }

    // Axis frame
    drawRectOutline(PLOT_LEFT, TEMP_TOP, PLOT_RIGHT, TEMP_BOTTOM, BLACK);

    if (!anyTemp) {
        drawTextCentered((PLOT_LEFT + PLOT_RIGHT) / 2, (TEMP_TOP + TEMP_BOTTOM) / 2 - 8,
                         "No temperature forecast", 16, BLACK);
        return;
    }

    // Choose even integer bounds with comfortable vertical padding for labels
    int yMin = static_cast<int>(floorf(tMinRaw)) - 1;
    int yMax = static_cast<int>(ceilf(tMaxRaw)) + 1;
    if (yMax - yMin < 4) {
        int mid = (yMin + yMax) / 2;
        yMin = mid - 2;
        yMax = mid + 2;
    }
    if ((yMax - yMin) % 2 != 0) yMax++;
    int yMid = (yMin + yMax) / 2;

    int innerTop = TEMP_TOP + 13;
    int innerBottom = TEMP_BOTTOM - 9;
    int innerH = innerBottom - innerTop;
    auto mapY = [&](float val) -> int {
        float frac = (val - static_cast<float>(yMin)) / static_cast<float>(yMax - yMin);
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        return innerBottom - static_cast<int>(lroundf(frac * innerH));
    };

    // Horizontal dotted gridlines + Y-axis labels
    int yTopPx = mapY(static_cast<float>(yMax));
    int yMidPx = mapY(static_cast<float>(yMid));
    int yBotPx = mapY(static_cast<float>(yMin));

    drawDottedHLine(PLOT_LEFT + 1, PLOT_RIGHT - 1, yTopPx, 2, 4, BLACK);
    drawDottedHLine(PLOT_LEFT + 1, PLOT_RIGHT - 1, yMidPx, 2, 4, BLACK);
    drawDottedHLine(PLOT_LEFT + 1, PLOT_RIGHT - 1, yBotPx, 2, 4, BLACK);

    char lbl[16];
    snprintf(lbl, sizeof(lbl), "%d", yMax);
    drawTextRight(PLOT_LEFT - 12, yTopPx - 8, lbl, 16, BLACK);
    drawRing(PLOT_LEFT - 9, yTopPx - 4, 2, 1, BLACK);

    snprintf(lbl, sizeof(lbl), "%d", yMid);
    drawTextRight(PLOT_LEFT - 12, yMidPx - 8, lbl, 16, BLACK);
    drawRing(PLOT_LEFT - 9, yMidPx - 4, 2, 1, BLACK);

    snprintf(lbl, sizeof(lbl), "%d", yMin);
    drawTextRight(PLOT_LEFT - 12, yBotPx - 8, lbl, 16, BLACK);
    drawRing(PLOT_LEFT - 9, yBotPx - 4, 2, 1, BLACK);

    // Subtle vertical hour tick marks along bottom edge
    for (int i = 0; i < FORECAST_HOURS; i++) {
        int cx = colCenterX(i);
        fillRect(cx, TEMP_BOTTOM - 3, cx, TEMP_BOTTOM, BLACK);
    }

    // Plot connecting line segments
    int prevX = -1, prevY = -1;
    for (int i = 0; i < FORECAST_HOURS; i++) {
        if (!data.hourly[i].hasTemp) {
            prevX = -1;
            continue;
        }
        int cx = colCenterX(i);
        int cy = mapY(toDisplayTemp(data.hourly[i].tempC, units));
        if (prevX >= 0) {
            drawThickLine(prevX, prevY, cx, cy, 2, BLACK);
        }
        prevX = cx;
        prevY = cy;
    }

    // Draw data point markers and crisp value labels
    for (int i = 0; i < FORECAST_HOURS; i++) {
        if (!data.hourly[i].hasTemp) continue;
        float tVal = toDisplayTemp(data.hourly[i].tempC, units);
        int cx = colCenterX(i);
        int cy = mapY(tVal);
        drawFilledCircle(cx, cy, 4, WHITE);
        drawFilledCircle(cx, cy, 3, BLACK);

        int rounded = static_cast<int>(lroundf(tVal));
        snprintf(lbl, sizeof(lbl), "%d", rounded);
        int labelW = textWidth(lbl, 16) + 7;
        int labelY = cy - 20;
        if (labelY < TEMP_TOP + 1) {
            labelY = cy + 4;
        }
        int labelX = cx - labelW / 2;
        if (labelX < PLOT_LEFT + 2) labelX = PLOT_LEFT + 2;
        if (labelX + labelW > PLOT_RIGHT - 2) labelX = PLOT_RIGHT - 2 - labelW;

        fillRect(labelX - 1, labelY + 2, labelX + labelW, labelY + 14, WHITE);
        drawTempValueWithUnit(labelX, labelY, rounded, 16, nullptr, BLACK);
    }
}

static void drawPrecipitationPlot(const WeatherData &data, LocalTimeCallback toLocal,
                                  UnitSystem units, TimeFormat timeFormat) {
    const int64_t plotStartUtc = data.hourly[0].hourUtc;
    const int64_t plotEndUtc   = plotStartUtc + static_cast<int64_t>(FORECAST_HOURS) * 3600LL;
    const double plotSpanSec   = static_cast<double>(plotEndUtc - plotStartUtc);

    auto mapX = [&](int64_t tUtc) -> int {
        if (plotSpanSec <= 0.0) return PLOT_LEFT;
        double frac = static_cast<double>(tUtc - plotStartUtc) / plotSpanSec;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        return PLOT_LEFT + static_cast<int>(lround(frac * (PLOT_RIGHT - PLOT_LEFT)));
    };

    const bool useNativeBlocks = (data.precipBlockCount > 0);
    float maxVal = 0.0f;
    if (useNativeBlocks) {
        for (int i = 0; i < data.precipBlockCount; i++) {
            float v = toDisplayPrecip(data.precipBlocks[i].totalMm, units);
            if (v > maxVal) maxVal = v;
        }
    } else {
        for (int i = 0; i < FORECAST_HOURS; i++) {
            float v = toDisplayPrecip(data.hourly[i].precipMm, units);
            if (v > maxVal) maxVal = v;
        }
    }

    float ceilVal = nicePrecipCeiling(maxVal, units);
    float totalVal = toDisplayPrecip(data.totalPrecipMm, units);
    const char *pUnit = (units == UNIT_IMPERIAL) ? "in" : "mm";
    const float barThresh = (units == UNIT_IMPERIAL) ? 0.005f : 0.05f;

    // Title row with compact inline legend swatches
    int lxCur = PLOT_LEFT;
    drawRectOutline(lxCur, PRECIP_TITLE_Y + 3, lxCur + 10, PRECIP_TITLE_Y + 13, BLACK);
    drawRectOutline(lxCur + 1, PRECIP_TITLE_Y + 4, lxCur + 9, PRECIP_TITLE_Y + 12, BLACK);
    lxCur += 14;
    const char *pTitle = (units == UNIT_IMPERIAL) ? "Precip (in)" : "Precip (mm)";
    drawText(lxCur, PRECIP_TITLE_Y, pTitle, 16, BLACK);
    lxCur += textWidth(pTitle, 16) + 14;

    if (data.hasPopData) {
        fillRect(lxCur, PRECIP_TITLE_Y + 7, lxCur + 12, PRECIP_TITLE_Y + 8, BLACK);
        drawFilledCircle(lxCur + 6, PRECIP_TITLE_Y + 7, 2, BLACK);
        lxCur += 16;
        drawText(lxCur, PRECIP_TITLE_Y, "PoP (%)", 16, BLACK);
    }

    char totalStr[16];
    formatPrecipValue(totalStr, sizeof(totalStr), totalVal, units);
    char rightSummary[64];
    if (data.hasPopData) {
        snprintf(rightSummary, sizeof(rightSummary), "16h: %s %s  Max: %d%%",
                 totalStr, pUnit, static_cast<int>(lroundf(data.maxPopPct)));
    } else {
        snprintf(rightSummary, sizeof(rightSummary), "16h: %s %s", totalStr, pUnit);
    }
    drawTextRight(PLOT_RIGHT, PRECIP_TITLE_Y, rightSummary, 16, BLACK);

    // Axis frame
    drawRectOutline(PLOT_LEFT, PRECIP_TOP, PLOT_RIGHT, PRECIP_BOTTOM, BLACK);

    int innerTop = PRECIP_TOP;
    int innerBottom = PRECIP_BOTTOM;
    int innerH = innerBottom - innerTop;
    auto mapY = [&](float val) -> int {
        float frac = val / ceilVal;
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        return innerBottom - static_cast<int>(lroundf(frac * innerH));
    };
    auto mapPopY = [&](float pct) -> int {
        float frac = pct / 100.0f;
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        return innerBottom - static_cast<int>(lroundf(frac * innerH));
    };

    // Dotted gridlines at 25%, 50%, 75% (and 100% reference line)
    int y100Px = mapPopY(100.0f);
    int y75Px  = mapPopY(75.0f);
    int y50Px  = mapPopY(50.0f);
    int y25Px  = mapPopY(25.0f);
    drawDottedHLine(PLOT_LEFT + 1, PLOT_RIGHT - 1, y75Px, 2, 4, BLACK);
    drawDottedHLine(PLOT_LEFT + 1, PLOT_RIGHT - 1, y50Px, 2, 4, BLACK);
    drawDottedHLine(PLOT_LEFT + 1, PLOT_RIGHT - 1, y25Px, 2, 4, BLACK);

    // Left Y-axis labels (probability %: 0%, 25%, 50%, 75%, 100%)
    drawTextRight(PLOT_LEFT - 6, y100Px - 8, "100%", 16, BLACK);
    drawTextRight(PLOT_LEFT - 6, y75Px  - 8, "75%",  16, BLACK);
    drawTextRight(PLOT_LEFT - 6, y50Px  - 8, "50%",  16, BLACK);
    drawTextRight(PLOT_LEFT - 6, y25Px  - 8, "25%",  16, BLACK);
    drawTextRight(PLOT_LEFT - 6, innerBottom - 12, "0%", 16, BLACK);

    // Subtle tick marks on left axis at 25%, 50%, 75%, 100%
    fillRect(PLOT_LEFT - 2, y100Px, PLOT_LEFT, y100Px, BLACK);
    fillRect(PLOT_LEFT - 2, y75Px,  PLOT_LEFT, y75Px,  BLACK);
    fillRect(PLOT_LEFT - 2, y50Px,  PLOT_LEFT, y50Px,  BLACK);
    fillRect(PLOT_LEFT - 2, y25Px,  PLOT_LEFT, y25Px,  BLACK);

    // X-axis tick marks for all 16 hours
    for (int i = 0; i < FORECAST_HOURS; i++) {
        int cx = colCenterX(i);
        fillRect(cx, PRECIP_BOTTOM + 1, cx, PRECIP_BOTTOM + 4, BLACK);
    }

    // 1. Hollow bordered accumulation blocks (white interior so PoP line stays legible)
    auto drawHollowBlock = [&](int x0, int x1, int barTop) {
        if (x1 <= x0 + 1) {
            fillRect(x0, barTop, x1, innerBottom, BLACK);
            return;
        }
        // 2px crisp black border (top, left, right); bottom rests on axis
        fillRect(x0, barTop, x1, (barTop + 1 < innerBottom) ? barTop + 1 : innerBottom, BLACK);
        fillRect(x0, barTop, x0 + 1, innerBottom, BLACK);
        fillRect(x1 - 1, barTop, x1, innerBottom, BLACK);
    };

    bool anyBar = false;
    struct BlockLabel { int x; int y; int w; uint16_t size; char text[32]; };
    BlockLabel labels[MAX_PRECIP_BLOCKS];
    int labelCount = 0;

    if (useNativeBlocks) {
        for (int i = 0; i < data.precipBlockCount; i++) {
            const PrecipBlock &blk = data.precipBlocks[i];
            float v = toDisplayPrecip(blk.totalMm, units);
            if (blk.endUtc <= plotStartUtc || blk.startUtc >= plotEndUtc) continue;

            int x0 = mapX(blk.startUtc) + 2;
            int x1 = mapX(blk.endUtc) - 2;
            if (x0 < PLOT_LEFT + 1) x0 = PLOT_LEFT + 1;
            if (x1 > PLOT_RIGHT - 1) x1 = PLOT_RIGHT - 1;
            if (x1 <= x0) continue;

            if (v >= barThresh) {
                anyBar = true;
                int barTop = mapY(v);
                if (barTop > innerBottom - 3) barTop = innerBottom - 3;
                drawHollowBlock(x0, x1, barTop);

                if (labelCount < MAX_PRECIP_BLOCKS) {
                    BlockLabel &bl = labels[labelCount++];
                    char numStr[16];
                    formatPrecipValue(numStr, sizeof(numStr), v, units);
                    bl.size = 16;
                    snprintf(bl.text, sizeof(bl.text), "%s %s", numStr, pUnit);
                    bl.w = textWidth(bl.text, 16);
                    // Fall back to number only (and size 12 if still wider than block)
                    if (bl.w > (x1 - x0)) {
                        snprintf(bl.text, sizeof(bl.text), "%s", numStr);
                        bl.w = textWidth(bl.text, 16);
                    }
                    if (bl.w > (x1 - x0)) {
                        bl.size = 12;
                        bl.w = textWidth(bl.text, 12);
                    }
                    bl.x = (x0 + x1 - bl.w) / 2;
                    if (bl.x < PLOT_LEFT + 2) bl.x = PLOT_LEFT + 2;
                    if (bl.x + bl.w > PLOT_RIGHT - 2) bl.x = PLOT_RIGHT - 2 - bl.w;
                    int lh = (bl.size == 16) ? 18 : 15;
                    bl.y = barTop - lh;
                    if (bl.y < PRECIP_TOP + 2) {
                        bl.y = barTop + 3;
                    }
                }
            } else if (blk.totalMm > 0.001f) {
                fillRect(x0, innerBottom - 1, x1, innerBottom, BLACK);
            }
        }
    } else {
        const int barHalfW = 9;
        for (int i = 0; i < FORECAST_HOURS; i++) {
            float v = toDisplayPrecip(data.hourly[i].precipMm, units);
            int cx = colCenterX(i);
            if (v >= barThresh) {
                anyBar = true;
                int barTop = mapY(v);
                if (barTop > innerBottom - 3) barTop = innerBottom - 3;
                drawHollowBlock(cx - barHalfW, cx + barHalfW, barTop);

                if (labelCount < MAX_PRECIP_BLOCKS) {
                    BlockLabel &bl = labels[labelCount++];
                    formatPrecipValue(bl.text, sizeof(bl.text), v, units);
                    bl.size = 16;
                    bl.w = textWidth(bl.text, 16);
                    if (bl.w > (barHalfW * 2)) {
                        bl.size = 12;
                        bl.w = textWidth(bl.text, 12);
                    }
                    bl.x = cx - bl.w / 2;
                    bl.y = barTop - ((bl.size == 16) ? 18 : 15);
                    if (bl.y < PRECIP_TOP + 2) {
                        bl.y = barTop + 3;
                    }
                }
            } else if (data.hourly[i].precipMm > 0.001f) {
                fillRect(cx - barHalfW, innerBottom - 1, cx + barHalfW, innerBottom, BLACK);
            }
        }
    }

    // 2. Solid line overlay for hourly precipitation probability (%)
    bool anyPop = false;
    int prevPx = -1, prevPy = -1;
    for (int i = 0; i < FORECAST_HOURS; i++) {
        if (!data.hourly[i].hasPop) {
            prevPx = -1;
            continue;
        }
        anyPop = true;
        int cx = colCenterX(i);
        int cy = mapPopY(data.hourly[i].popPct);
        if (prevPx >= 0) {
            drawThickLine(prevPx, prevPy, cx, cy, 2, BLACK);
        }
        prevPx = cx;
        prevPy = cy;
    }
    for (int i = 0; i < FORECAST_HOURS; i++) {
        if (!data.hourly[i].hasPop) continue;
        int cx = colCenterX(i);
        int cy = mapPopY(data.hourly[i].popPct);
        drawFilledCircle(cx, cy, 3, WHITE);
        drawFilledCircle(cx, cy, 2, BLACK);
    }

    // 3. Draw block amount labels on top with crisp white halo so PoP line never obscures text
    for (int i = 0; i < labelCount; i++) {
        const BlockLabel &bl = labels[i];
        int haloTop = (bl.size == 16) ? (bl.y + 2) : bl.y;
        int haloBot = (bl.size == 16) ? (bl.y + 14) : (bl.y + 11);
        fillRect(bl.x - 1, haloTop, bl.x + bl.w, haloBot, WHITE);
        drawText(bl.x, bl.y, bl.text, bl.size, BLACK);
    }

    if (!anyBar && !anyPop && data.hasPrecipData) {
        const char *msg = "No precipitation expected";
        int halfW = textWidth(msg, 16) / 2 + 8;
        int midX = (PLOT_LEFT + PLOT_RIGHT) / 2;
        int msgY = (PRECIP_TOP + PRECIP_BOTTOM) / 2 - 8;
        fillRect(midX - halfW, msgY - 1, midX + halfW, msgY + 16, WHITE);
        drawTextCentered(midX, msgY, msg, 16, BLACK);
    } else if (!anyBar && data.hasPrecipData && data.maxPopPct < 0.5f) {
        const char *msg = "No precipitation expected";
        int halfW = textWidth(msg, 16) / 2 + 8;
        int midX = (PLOT_LEFT + PLOT_RIGHT) / 2;
        int msgY = (PRECIP_TOP + PRECIP_BOTTOM) / 2 - 8;
        fillRect(midX - halfW, msgY - 1, midX + halfW, msgY + 16, WHITE);
        drawTextCentered(midX, msgY, msg, 16, BLACK);
    } else if (!data.hasPrecipData && !anyPop) {
        const char *msg = "No precipitation data";
        int halfW = textWidth(msg, 16) / 2 + 8;
        int midX = (PLOT_LEFT + PLOT_RIGHT) / 2;
        int msgY = (PRECIP_TOP + PRECIP_BOTTOM) / 2 - 8;
        fillRect(midX - halfW, msgY - 1, midX + halfW, msgY + 16, WHITE);
        drawTextCentered(midX, msgY, msg, 16, BLACK);
    }

    // Shared X-axis hour labels
    for (int i = 0; i < FORECAST_HOURS; i++) {
        int cx = colCenterX(i);
        char hLbl[16];
        if (toLocal && data.hourly[i].hourUtc > 0) {
            LocalTimeParts lt = toLocal(data.hourly[i].hourUtc);
            formatClockTime(hLbl, sizeof(hLbl), lt.hour, lt.minute, timeFormat, true);
            drawTextCentered(cx, X_LABEL_Y, hLbl, 16, BLACK);
            if (lt.hour == 0) {
                fillRect(cx - 12, X_LABEL_Y + 16, cx + 12, X_LABEL_Y + 17, BLACK);
            }
        } else {
            snprintf(hLbl, sizeof(hLbl), "+%dh", i + 1);
            drawTextCentered(cx, X_LABEL_Y, hLbl, 16, BLACK);
        }
    }
}

static void drawPageDotsRight(bool summaryActive) {
    const int dotX = 782;
    const int midY = (HEADER_H + DISPLAY_H) / 2; // 150
    const int topY = midY - 8;                   // 142
    const int botY = midY + 8;                   // 158
    if (summaryActive) {
        drawFilledCircle(dotX, topY, 3, BLACK);
        drawRing(dotX, botY, 3, 2, BLACK);
    } else {
        drawRing(dotX, topY, 3, 2, BLACK);
        drawFilledCircle(dotX, botY, 3, BLACK);
    }
}

void renderWeatherDashboard(const WeatherData &data, LocalTimeCallback toLocal,
                            UnitSystem units, TimeFormat timeFormat) {
    Paint_Clear(WHITE);
    drawHeader(data, toLocal, timeFormat);
    drawCurrentPanel(data, toLocal, units, timeFormat);
    drawTemperaturePlot(data, units);
    drawPrecipitationPlot(data, toLocal, units, timeFormat);
    drawPageDotsRight(false);
}

// =============================================================================
// Crisp 1-bit vector weather icons (~76 x 60 px) for the 3-column Summary view
// =============================================================================

static void drawSunIcon(int cx, int cy, int r) {
    drawFilledCircle(cx, cy, r, BLACK);
    for (int i = 0; i < 8; i++) {
        float ang = static_cast<float>(i) * (3.1415926f / 4.0f);
        float c = cosf(ang);
        float s = sinf(ang);
        int x0 = cx + static_cast<int>(lroundf(c * (r + 5)));
        int y0 = cy + static_cast<int>(lroundf(s * (r + 5)));
        int x1 = cx + static_cast<int>(lroundf(c * (r + 12)));
        int y1 = cy + static_cast<int>(lroundf(s * (r + 12)));
        drawThickLine(x0, y0, x1, y1, 3, BLACK);
    }
}

static void drawStar(int cx, int cy, int arm) {
    drawThickLine(cx - arm, cy, cx + arm, cy, 1, BLACK);
    drawThickLine(cx, cy - arm, cx, cy + arm, 1, BLACK);
}

static void drawMoonIcon(int cx, int cy, int r, bool withStars) {
    drawFilledCircle(cx, cy, r, BLACK);
    drawFilledCircle(cx + r / 2, cy - r / 3, r - 2, WHITE);
    if (withStars) {
        drawStar(cx + r + 4, cy - r / 2, 4);
        drawStar(cx + r - 1, cy + r / 2 - 2, 3);
    }
}

static void drawCloudShape(int cx, int cy, int scalePct) {
    auto sc = [&](int v) { return (v * scalePct) / 100; };
    int baseY = cy + sc(10);
    // Solid black silhouette first
    drawFilledCircle(cx - sc(18), baseY - sc(10), sc(12), BLACK);
    drawFilledCircle(cx - sc(2),  baseY - sc(17), sc(16), BLACK);
    drawFilledCircle(cx + sc(17), baseY - sc(9),  sc(11), BLACK);
    fillRect(cx - sc(18), baseY - sc(10), cx + sc(17), baseY + sc(2), BLACK);
    // Hollow white interior for crisp 3px outline on e-ink
    int t = 3;
    drawFilledCircle(cx - sc(18), baseY - sc(10), sc(12) - t, WHITE);
    drawFilledCircle(cx - sc(2),  baseY - sc(17), sc(16) - t, WHITE);
    drawFilledCircle(cx + sc(17), baseY - sc(9),  sc(11) - t, WHITE);
    fillRect(cx - sc(18), baseY - sc(10), cx + sc(17), baseY + sc(2) - t, WHITE);
}

static void drawWeatherIcon(int cx, int cy, WeatherIconKind kind) {
    switch (kind) {
        case ICON_SUNNY:
            drawSunIcon(cx, cy, 13);
            break;

        case ICON_CLEAR_NIGHT:
            drawMoonIcon(cx - 4, cy, 17, true);
            break;

        case ICON_PARTLY_CLOUDY_DAY:
            drawSunIcon(cx + 15, cy - 11, 10);
            drawCloudShape(cx - 5, cy + 8, 95);
            break;

        case ICON_PARTLY_CLOUDY_NIGHT:
            drawMoonIcon(cx + 13, cy - 10, 12, false);
            drawCloudShape(cx - 5, cy + 8, 95);
            break;

        case ICON_CLOUDY:
            drawCloudShape(cx + 10, cy - 6, 72);
            drawCloudShape(cx - 4, cy + 6, 98);
            break;

        case ICON_RAIN:
            drawCloudShape(cx, cy - 8, 96);
            drawThickLine(cx - 14, cy + 9,  cx - 21, cy + 25, 3, BLACK);
            drawThickLine(cx,      cy + 9,  cx - 7,  cy + 25, 3, BLACK);
            drawThickLine(cx + 14, cy + 9,  cx + 7,  cy + 25, 3, BLACK);
            break;

        case ICON_SHOWERS:
            drawCloudShape(cx, cy - 8, 96);
            drawThickLine(cx - 14, cy + 9,  cx - 17, cy + 17, 3, BLACK);
            drawThickLine(cx,      cy + 14, cx - 3,  cy + 22, 3, BLACK);
            drawThickLine(cx + 14, cy + 9,  cx + 11, cy + 17, 3, BLACK);
            break;

        case ICON_THUNDER:
            drawCloudShape(cx, cy - 10, 95);
            // Crisp jagged lightning bolt
            drawThickLine(cx + 1, cy + 4,  cx - 8,  cy + 17, 3, BLACK);
            drawThickLine(cx - 8, cy + 17, cx + 4,  cy + 17, 3, BLACK);
            drawThickLine(cx + 4, cy + 17, cx - 6,  cy + 30, 3, BLACK);
            // Flanking rain drops
            drawThickLine(cx - 17, cy + 8, cx - 21, cy + 18, 2, BLACK);
            drawThickLine(cx + 16, cy + 8, cx + 12, cy + 18, 2, BLACK);
            break;

        case ICON_SNOW: {
            drawCloudShape(cx, cy - 8, 96);
            const int sx[3] = { cx - 15, cx, cx + 15 };
            const int sy[3] = { cy + 14, cy + 21, cy + 14 };
            for (int i = 0; i < 3; i++) {
                drawLineSafe(sx[i] - 5, sy[i], sx[i] + 5, sy[i], BLACK);
                drawLineSafe(sx[i], sy[i] - 5, sx[i], sy[i] + 5, BLACK);
                drawLineSafe(sx[i] - 4, sy[i] - 4, sx[i] + 4, sy[i] + 4, BLACK);
                drawLineSafe(sx[i] - 4, sy[i] + 4, sx[i] + 4, sy[i] - 4, BLACK);
            }
            break;
        }

        case ICON_FOG:
            fillRect(cx - 24, cy - 15, cx + 18, cy - 11, BLACK);
            fillRect(cx - 16, cy - 4,  cx + 26, cy,      BLACK);
            fillRect(cx - 26, cy + 7,  cx + 20, cy + 11, BLACK);
            fillRect(cx - 14, cy + 18, cx + 24, cy + 22, BLACK);
            break;

        case ICON_WIND:
            fillRect(cx - 24, cy - 10, cx + 16, cy - 7, BLACK);
            drawRing(cx + 16, cy - 13, 6, 3, BLACK);
            fillRect(cx + 9,  cy - 13, cx + 15, cy - 10, WHITE);
            fillRect(cx - 28, cy + 2,  cx + 24, cy + 5, BLACK);
            fillRect(cx - 20, cy + 14, cx + 12, cy + 17, BLACK);
            drawRing(cx + 12, cy + 20, 6, 3, BLACK);
            fillRect(cx + 5,  cy + 17, cx + 11, cy + 20, WHITE);
            break;

        case ICON_UNKNOWN:
        default:
            drawCloudShape(cx, cy, 92);
            break;
    }
}

static void drawWrappedTextCentered(int centerX, int y, const char *text, uint16_t size,
                                    int maxWidthPx, int maxLines, int lineGap, uint16_t color) {
    if (!text || text[0] == '\0') return;
    int charW = static_cast<int>(size / 2);
    int maxChars = maxWidthPx / charW;
    if (maxChars < 4) return;

    const char *p = text;
    int line = 0;
    while (*p != '\0' && line < maxLines) {
        while (*p == ' ') p++;
        if (*p == '\0') break;

        int len = static_cast<int>(strlen(p));
        int take = len;
        if (len > maxChars) {
            take = maxChars;
            int lastSpace = -1;
            for (int i = 0; i <= maxChars; i++) {
                if (p[i] == ' ') lastSpace = i;
            }
            if (lastSpace > 0) take = lastSpace;
        }

        char lineBuf[64];
        if (take >= static_cast<int>(sizeof(lineBuf))) take = sizeof(lineBuf) - 1;
        memcpy(lineBuf, p, static_cast<size_t>(take));
        lineBuf[take] = '\0';

        if (line == maxLines - 1 && len > take && take >= 3) {
            lineBuf[take - 3] = '.';
            lineBuf[take - 2] = '.';
            lineBuf[take - 1] = '.';
        }

        drawTextCentered(centerX, y + line * (static_cast<int>(size) + lineGap), lineBuf, size, color);
        p += take;
        line++;
    }
}

static void formatPeriodWind(const ForecastPeriod &fp, UnitSystem units,
                             char *outBuf, size_t outSize) {
    if (!fp.hasWind) {
        snprintf(outBuf, outSize, "--");
        return;
    }
    int minSpd = static_cast<int>(lroundf(toDisplayWind(fp.windMinKmh, units)));
    int maxSpd = static_cast<int>(lroundf(toDisplayWind(fp.windMaxKmh, units)));
    const char *wUnit = (units == UNIT_IMPERIAL) ? "mph" : "km/h";
    if (minSpd == maxSpd) {
        if (fp.windDir[0] != '\0') {
            snprintf(outBuf, outSize, "%d %s %s", maxSpd, wUnit, fp.windDir);
        } else {
            snprintf(outBuf, outSize, "%d %s", maxSpd, wUnit);
        }
    } else {
        snprintf(outBuf, outSize, "%d-%d %s", minSpd, maxSpd, wUnit);
    }
}

void renderWeatherSummary(const WeatherData &data, LocalTimeCallback toLocal,
                          UnitSystem units, TimeFormat timeFormat) {
    Paint_Clear(WHITE);
    drawHeader(data, toLocal, timeFormat);
    drawCurrentPanel(data, toLocal, units, timeFormat);

    const int areaLeft = DIVIDER_X + 2;          // 206
    const int rightStripW = 18;                  // reserve strip for vertical page dots
    const int areaW = DISPLAY_W - areaLeft - rightStripW; // 568

    if (data.summaryPeriodCount <= 0) {
        drawTextCentered(areaLeft + areaW / 2, DISPLAY_H / 2 - 8,
                         "Summary forecast unavailable", 16, BLACK);
        drawPageDotsRight(true);
        return;
    }

    const int cols = MAX_SUMMARY_PERIODS;
    const int colW = areaW / cols; // 189 px each

    for (int i = 0; i < cols; i++) {
        int colX = areaLeft + i * colW;
        int colRight = (i == cols - 1) ? (DISPLAY_W - rightStripW - 1) : (colX + colW - 1);
        int cx = (colX + colRight) / 2;

        // Vertical column divider between periods
        if (i > 0) {
            fillRect(colX - 1, HEADER_H + 6, colX - 1, DISPLAY_H - 10, BLACK);
        }

        if (i >= data.summaryPeriodCount || !data.summaryPeriods[i].valid) continue;
        const ForecastPeriod &fp = data.summaryPeriods[i];

        // 1. Period title (e.g., Today, Tonight, Tuesday)
        char nameBuf[24];
        strncpy(nameBuf, fp.name, sizeof(nameBuf) - 1);
        nameBuf[sizeof(nameBuf) - 1] = '\0';
        if (textWidth(nameBuf, 16) > colW - 16) {
            nameBuf[18] = '\0';
        }
        drawTextCentered(cx, 36, nameBuf, 16, BLACK);
        fillRect(colX + 14, 55, colRight - 14, 55, BLACK);

        // 2. Big vector weather icon
        drawWeatherIcon(cx, 92, fp.iconKind);

        // 3. Period High/Low temperature (size 24 crisp bitmap font)
        if (fp.hasTemp) {
            int rounded = static_cast<int>(lroundf(toDisplayTemp(fp.tempC, units)));
            const char *tag = fp.isDaytime ? "High " : "Low ";
            const char *uChar = (units == UNIT_IMPERIAL) ? "F" : "C";
            char numBuf[16];
            snprintf(numBuf, sizeof(numBuf), "%d", rounded);
            int totalW = textWidth(tag, 16) + textWidth(numBuf, 24) + 7 + textWidth(uChar, 24);
            int tx = cx - totalW / 2;
            drawText(tx, 141, tag, 16, BLACK);
            tx += textWidth(tag, 16);
            drawTempValueWithUnit(tx, 134, rounded, 24, uChar, BLACK);
        }

        // 4. Short forecast text: size 16 if it fits in 2 lines, else step down to size 12
        if (textFitsWrapped(fp.shortForecast, 16, colW - 14, 2)) {
            drawWrappedTextCentered(cx, 166, fp.shortForecast, 16, colW - 14, 2, 2, BLACK);
        } else {
            drawWrappedTextCentered(cx, 166, fp.shortForecast, 12, colW - 14, 3, 2, BLACK);
        }

        // 5. Bottom divider + Rain accumulation & Wind metrics
        drawDottedHLine(colX + 14, colRight - 14, 209, 2, 2, BLACK);

        char valBuf[32];
        drawText(colX + 14, 219, "Rain", 16, BLACK);
        if (fp.hasPrecip) {
            char numStr[16];
            float pVal = toDisplayPrecip(fp.precipMm, units);
            formatPrecipValue(numStr, sizeof(numStr), pVal, units);
            snprintf(valBuf, sizeof(valBuf), "%s %s", numStr, (units == UNIT_IMPERIAL) ? "in" : "mm");
        } else {
            snprintf(valBuf, sizeof(valBuf), "--");
        }
        drawTextRight(colRight - 14, 219, valBuf, 16, BLACK);

        formatPeriodWind(fp, units, valBuf, sizeof(valBuf));
        if (textWidth(valBuf, 16) + textWidth("Wind", 16) + 8 <= (colW - 28)) {
            drawText(colX + 14, 242, "Wind", 16, BLACK);
            drawTextRight(colRight - 14, 242, valBuf, 16, BLACK);
        } else {
            drawTextCentered(cx, 242, valBuf, 16, BLACK);
        }
    }

    drawPageDotsRight(true);
}

// =============================================================================
// Menu & submenu rendering helpers
// =============================================================================

static void drawMenuHeader(const char *title, const char *hint) {
    fillRect(0, 0, DISPLAY_W - 1, HEADER_H - 1, BLACK);
    drawText(12, 6, title, 16, WHITE);
    if (hint && hint[0] != '\0') {
        drawTextRight(DISPLAY_W - 12, 8, hint, 12, WHITE);
    }
}

static void drawSelectionTriangle(int cx, int topY, uint16_t color) {
    for (int row = 0; row < 8; row++) {
        int half = row;
        fillRect(cx - half, topY + row, cx + half, topY + row, color);
    }
}

static void drawTimeIcon(int cx, int cy, uint16_t fg, uint16_t bg) {
    // Crisp clock face with 12/3/6/9 ticks and hands
    drawFilledCircle(cx, cy, 24, fg);
    drawFilledCircle(cx, cy, 20, bg);
    // Cardinal hour ticks
    fillRect(cx - 1, cy - 18, cx + 1, cy - 14, fg);
    fillRect(cx - 1, cy + 14, cx + 1, cy + 18, fg);
    fillRect(cx - 18, cy - 1, cx - 14, cy + 1, fg);
    fillRect(cx + 14, cy - 1, cx + 18, cy + 1, fg);
    // Clock hands (pointing ~10:10 / 12:15 style -> crisp 12 and 3 hands)
    drawThickLine(cx, cy, cx, cy - 12, 3, fg);
    drawThickLine(cx, cy, cx + 10, cy + 4, 3, fg);
    drawFilledCircle(cx, cy, 3, fg);
}

static void drawUnitsIcon(int cx, int cy, uint16_t fg, uint16_t bg) {
    // Thermometer bulb + stem
    fillRect(cx - 22, cy - 22, cx - 12, cy + 8, fg);
    fillRect(cx - 19, cy - 19, cx - 15, cy + 5, bg);
    fillRect(cx - 18, cy - 6, cx - 16, cy + 8, fg);
    drawFilledCircle(cx - 17, cy + 12, 9, fg);
    drawFilledCircle(cx - 17, cy + 12, 5, bg);
    drawFilledCircle(cx - 17, cy + 12, 3, fg);
    // Degree C / F marks on right
    drawRing(cx + 4, cy - 14, 3, 1, fg);
    drawText(cx + 10, cy - 18, "C", 24, fg);
    drawText(cx + 4, cy + 6, "/", 16, fg);
    drawRing(cx + 15, cy + 8, 2, 1, fg);
    drawText(cx + 20, cy + 4, "F", 24, fg);
}

static void drawLocationIcon(int cx, int cy, uint16_t fg, uint16_t bg) {
    // Map pin silhouette
    drawFilledCircle(cx, cy - 8, 16, fg);
    for (int row = 0; row < 20; row++) {
        int half = 15 - (row * 15) / 20;
        if (half < 0) half = 0;
        fillRect(cx - half, cy - 2 + row, cx + half, cy - 2 + row, fg);
    }
    drawFilledCircle(cx, cy - 8, 7, bg);
}

static void drawSetupIcon(int cx, int cy, uint16_t fg, uint16_t bg) {
    // Crisp 8-tooth gear icon
    for (int i = 0; i < 8; i++) {
        float ang = static_cast<float>(i) * (3.1415926f / 4.0f);
        int tx = cx + static_cast<int>(lroundf(cosf(ang) * 20.0f));
        int ty = cy + static_cast<int>(lroundf(sinf(ang) * 20.0f));
        drawFilledCircle(tx, ty, 6, fg);
    }
    drawFilledCircle(cx, cy, 18, fg);
    drawFilledCircle(cx, cy, 8, bg);
}

static void drawMenuTile(int x, int y, int size, bool selected, const char *label,
                         const char *subtitle, int iconKind) {
    uint16_t bg = selected ? BLACK : WHITE;
    uint16_t fg = selected ? WHITE : BLACK;

    // Outer focus ring when selected
    if (selected) {
        drawRectOutline(x - 5, y - 5, x + size + 5, y + size + 5, BLACK);
        drawRectOutline(x - 4, y - 4, x + size + 4, y + size + 4, BLACK);
    }

    fillRect(x, y, x + size, y + size, bg);
    drawRectOutline(x, y, x + size, y + size, BLACK);
    drawRectOutline(x + 1, y + 1, x + size - 1, y + size - 1, BLACK);

    int cx = x + size / 2;
    int iconY = y + size / 2 - 12;
    if (iconKind == 0) drawUnitsIcon(cx, iconY, fg, bg);
    else if (iconKind == 1) drawLocationIcon(cx, iconY, fg, bg);
    else if (iconKind == 2) drawSetupIcon(cx, iconY, fg, bg);
    else if (iconKind == 3) drawTextCentered(cx, iconY - 12, "C/mm", 24, fg);
    else if (iconKind == 4) drawTextCentered(cx, iconY - 12, "F/in", 24, fg);
    else if (iconKind == 5) drawTimeIcon(cx, iconY, fg, bg);

    drawTextCentered(cx, y + size - 32, label, 24, fg);

    if (subtitle && subtitle[0] != '\0') {
        drawTextCentered(cx, y + size + 12, subtitle, 12, BLACK);
    }
    if (selected) {
        drawSelectionTriangle(cx, y + size + 28, BLACK);
    }
}

void renderMainMenu(const MenuViewState &state, const WeatherData &data) {
    Paint_Clear(WHITE);
    drawMenuHeader("Menu", "Rocker: Move   Menu: Select   Exit: Back");

    const int tileSize = 148;
    const int gap = 34;
    const int totalW = MENU_ITEM_COUNT * tileSize + (MENU_ITEM_COUNT - 1) * gap;
    const int startX = (DISPLAY_W - totalW) / 2;
    const int startY = 66;

    // Subtitles reflecting live config
    const char *timeSub = (state.activeTimeFormat == TIME_FORMAT_12H)
        ? "12-Hour (3:30 PM)"
        : "24-Hour (15:30)";
    const char *unitSub = (state.activeUnits == UNIT_IMPERIAL) ? "Imperial (F, in)" : "Metric (C, mm)";
    char locSub[64];
    if (state.locations && state.locationCount > 0 &&
        state.activeLocation >= 0 && state.activeLocation < state.locationCount &&
        state.locations[state.activeLocation].label[0] != '\0') {
        snprintf(locSub, sizeof(locSub), "%s", state.locations[state.activeLocation].label);
    } else if (data.location.city[0] != '\0' && data.location.state[0] != '\0') {
        snprintf(locSub, sizeof(locSub), "%s, %s", data.location.city, data.location.state);
    } else {
        snprintf(locSub, sizeof(locSub), "%.2f, %.2f", state.lat, state.lon);
    }
    const char *labels[MENU_ITEM_COUNT] = {"Time", "Units", "Location", "Setup"};
    const char *subs[MENU_ITEM_COUNT]   = {timeSub, unitSub, locSub, ""};
    const int iconKinds[MENU_ITEM_COUNT] = {5, 0, 1, 2};

    for (int i = 0; i < MENU_ITEM_COUNT; i++) {
        int tx = startX + i * (tileSize + gap);
        drawMenuTile(tx, startY, tileSize, (i == state.selectedMain), labels[i], subs[i], iconKinds[i]);
    }
}

void renderUnitsMenu(const MenuViewState &state) {
    Paint_Clear(WHITE);
    drawMenuHeader("Menu > Units", "Rocker: Change   Menu: Apply   Exit: Back");

    const int tileSize = 148;
    const int gap = 90;
    const int totalW = 2 * tileSize + gap;
    const int startX = (DISPLAY_W - totalW) / 2;
    const int startY = 66;

    const char *subMetric = (state.activeUnits == UNIT_METRIC)
        ? "C | mm | km/h [Active]"
        : "C | mm | km/h";
    const char *subImp = (state.activeUnits == UNIT_IMPERIAL)
        ? "F | in | mph [Active]"
        : "F | in | mph";

    drawMenuTile(startX, startY, tileSize,
                 (state.selectedUnit == UNIT_METRIC), "Metric", subMetric, 3);
    drawMenuTile(startX + tileSize + gap, startY, tileSize,
                 (state.selectedUnit == UNIT_IMPERIAL), "Imperial", subImp, 4);
}

static void drawInfoRow(int y, const char *key, const char *val) {
    drawText(56, y, key, 16, BLACK);
    drawTextRight(DISPLAY_W - 56, y, val, 16, BLACK);
    drawDottedHLine(56, DISPLAY_W - 56, y + 22, 2, 4, BLACK);
}

static void splitCityState(const char *label, char *cityOut, size_t citySize,
                           char *stateOut, size_t stateSize) {
    if (!label) {
        cityOut[0] = '\0';
        stateOut[0] = '\0';
        return;
    }
    const char *comma = strchr(label, ',');
    if (comma) {
        size_t clen = static_cast<size_t>(comma - label);
        if (clen >= citySize) clen = citySize - 1;
        memcpy(cityOut, label, clen);
        cityOut[clen] = '\0';

        const char *st = comma + 1;
        while (*st == ' ') st++;
        strncpy(stateOut, st, stateSize - 1);
        stateOut[stateSize - 1] = '\0';
    } else {
        strncpy(cityOut, label, citySize - 1);
        cityOut[citySize - 1] = '\0';
        stateOut[0] = '\0';
    }
}

void renderLocationScreen(const MenuViewState &state, const WeatherData &data) {
    (void)data;
    Paint_Clear(WHITE);
    drawMenuHeader("Menu > Location", "Rocker: Change   Menu: Apply   Exit: Back");

    int count = state.locationCount;
    if (count > MAX_LOCATIONS) count = MAX_LOCATIONS;
    if (!state.locations || count <= 0) {
        drawTextCentered(DISPLAY_W / 2, DISPLAY_H / 2, "No locations configured in config.h", 16, BLACK);
        return;
    }

    // Horizontal series of up to 5 square tiles centered across 792px
    const int tileSize = (count >= 5) ? 132 : 144;
    const int gap      = (count >= 5) ? 20  : 32;
    const int totalW   = count * tileSize + (count - 1) * gap;
    const int startX   = (DISPLAY_W - totalW) / 2;
    const int startY   = 62;

    for (int i = 0; i < count; i++) {
        int tx = startX + i * (tileSize + gap);
        int cx = tx + tileSize / 2;
        bool selected = (i == state.selectedLocation);
        bool active   = (i == state.activeLocation);
        uint16_t bg = selected ? BLACK : WHITE;
        uint16_t fg = selected ? WHITE : BLACK;

        if (selected) {
            drawRectOutline(tx - 5, startY - 5, tx + tileSize + 5, startY + tileSize + 5, BLACK);
            drawRectOutline(tx - 4, startY - 4, tx + tileSize + 4, startY + tileSize + 4, BLACK);
        }

        fillRect(tx, startY, tx + tileSize, startY + tileSize, bg);
        drawRectOutline(tx, startY, tx + tileSize, startY + tileSize, BLACK);
        drawRectOutline(tx + 1, startY + 1, tx + tileSize - 1, startY + tileSize - 1, BLACK);

        char cityBuf[32];
        char stateBuf[16];
        splitCityState(state.locations[i].label, cityBuf, sizeof(cityBuf),
                       stateBuf, sizeof(stateBuf));

        // Crisp 2-letter state code inside tile (falls back to pin if no comma)
        if (stateBuf[0] != '\0') {
            drawTextCentered(cx, startY + 32, stateBuf, 24, fg);
            fillRect(tx + 28, startY + 66, tx + tileSize - 28, startY + 66, fg);
        } else {
            drawLocationIcon(cx, startY + 46, fg, bg);
        }

        // City name fitted cleanly inside the square
        uint16_t citySize = (textWidth(cityBuf, 16) <= tileSize - 12) ? 16 : 12;
        drawTextCentered(cx, startY + tileSize - (citySize == 16 ? 34 : 28),
                         cityBuf, citySize, fg);

        // Coordinates below tile
        char coordBuf[32];
        snprintf(coordBuf, sizeof(coordBuf), "%.2f, %.2f",
                 state.locations[i].lat, state.locations[i].lon);
        drawTextCentered(cx, startY + tileSize + 12, coordBuf, 12, BLACK);

        if (active) {
            drawTextCentered(cx, startY + tileSize + 28, "[Active]", 12, BLACK);
        }
        if (selected) {
            drawSelectionTriangle(cx, startY + tileSize + (active ? 44 : 28), BLACK);
        }
    }
}

void renderStatusScreen(const char *title, const char *detail) {
    Paint_Clear(WHITE);
    fillRect(0, 0, DISPLAY_W - 1, HEADER_H - 1, BLACK);
    drawText(12, 6, "Weather Display", 16, WHITE);

    drawRectOutline(32, 56, DISPLAY_W - 33, DISPLAY_H - 40, BLACK);
    drawRectOutline(33, 57, DISPLAY_W - 34, DISPLAY_H - 41, BLACK);

    if (title && title[0] != '\0') {
        drawTextCentered(DISPLAY_W / 2, 102, title, 24, BLACK);
    }
    if (detail && detail[0] != '\0') {
        drawTextCentered(DISPLAY_W / 2, 152, detail, 16, BLACK);
    }
}

void renderSetupScreen(const MenuViewState &state) {
    Paint_Clear(WHITE);
    drawMenuHeader("Menu > Setup", "Web + Serial Setup   Exit: Back");
    drawRectOutline(28, 42, DISPLAY_W - 29, DISPLAY_H - 14, BLACK);
    drawRectOutline(29, 43, DISPLAY_W - 30, DISPLAY_H - 15, BLACK);

    char buf[80];
    if (state.setupApMode) {
        drawInfoRow(56, "Setup WiFi (Open)",
                    (state.setupApSsid && state.setupApSsid[0]) ? state.setupApSsid : "WeatherStation-Setup");
        drawInfoRow(88, "Web Setup URL",
                    (state.setupWebUrl && state.setupWebUrl[0]) ? state.setupWebUrl : "http://192.168.4.1");
    } else {
        drawInfoRow(56, "WiFi (Connected)",
                    (state.ssid && state.ssid[0]) ? state.ssid : "(not set)");
        const char *urlVal = (state.setupWebUrl && state.setupWebUrl[0])
            ? state.setupWebUrl
            : ((state.lastIp && state.lastIp[0]) ? state.lastIp : "--");
        drawInfoRow(88, "Web Setup URL", urlVal);
    }

    if (state.locations && state.locationCount > 0 &&
        state.activeLocation >= 0 && state.activeLocation < state.locationCount) {
        snprintf(buf, sizeof(buf), "[%d] %s (%s)",
                 state.activeLocation + 1,
                 state.locations[state.activeLocation].label,
                 (state.activeUnits == UNIT_IMPERIAL) ? "Imperial" : "Metric");
    } else {
        snprintf(buf, sizeof(buf), "--");
    }
    drawInfoRow(120, "Active Location", buf);

    if (state.setupApMode) {
        drawTextCentered(DISPLAY_W / 2, 156,
                         "1. Join open WiFi above, then open URL in browser", 16, BLACK);
    } else {
        drawTextCentered(DISPLAY_W / 2, 156,
                         "Open URL above in a browser on this WiFi network", 16, BLACK);
    }
    drawTextCentered(DISPLAY_W / 2, 184,
                     "Or connect USB Serial (115200 baud) and type 'help'", 12, BLACK);
    drawTextCentered(DISPLAY_W / 2, 204,
                     "WiFi: scan | ssid <name> | pass <pw> | connect | show | clear", 12, BLACK);
    drawTextCentered(DISPLAY_W / 2, 222,
                     "Loc:  locs | use <1-5> | loc <1-5> <City, ST> <lat> <lon> [tz]", 12, BLACK);
    drawTextCentered(DISPLAY_W / 2, 238,
                     "Ex:   loc 2 Los Angeles, CA 34.0522 -118.2437 PT (tz: PT/MT/AZ/CT/ET)", 12, BLACK);
}

void renderErrorScreen(const char *title, const char *detail, const char *hint) {
    Paint_Clear(WHITE);
    fillRect(0, 0, DISPLAY_W - 1, HEADER_H - 1, BLACK);
    drawText(12, 6, "Weather Display - Status", 16, WHITE);

    drawRectOutline(24, 52, DISPLAY_W - 25, DISPLAY_H - 36, BLACK);
    drawRectOutline(25, 53, DISPLAY_W - 26, DISPLAY_H - 37, BLACK);

    if (title && title[0] != '\0') {
        drawText(48, 80, title, 24, BLACK);
    }
    if (detail && detail[0] != '\0') {
        drawWrappedText(48, 124, detail, 16, DISPLAY_W - 96, 2, 4, BLACK);
    }
    if (hint && hint[0] != '\0') {
        drawWrappedText(48, 186, hint, 16, DISPLAY_W - 96, 2, 4, BLACK);
    }
}

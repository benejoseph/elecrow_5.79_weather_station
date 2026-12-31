# Elecrow CrowPanel 5.79" E-Ink Weather Station

![Elecrow CrowPanel 5.79" E-Ink Weather Station](elecrow579_weather_station.jpg)

An Arduino firmware sketch for the **Elecrow CrowPanel 5.79" E-Paper (ESP32-S3)** display that connects over Wi-Fi, fetches live weather and forecast data from the U.S. National Weather Service API (`https://api.weather.gov`), and renders two toggleable views on the 792×272 B/W e-ink screen between deep-sleep cycles.

## Features

- **Two Home Views** (toggled with the rocker switch without re-fetching over Wi-Fi):
  - **Summary View (default):** Current conditions on the left plus three forecast columns (`Today`, `Tonight`, `Tomorrow` / NWS period names) with vector weather icons, `High`/`Low`, auto-sizing `shortForecast` text (`16px` → `12px`), rain accumulation, and wind.
  - **Plots View:** Current conditions on the left plus a 16-hour temperature plot (labeled with 24-hour `Daily Low` / `Daily High`) and a 16-hour precipitation/PoP overlay (hollow bordered QPF accumulation blocks with a solid probability-of-precipitation line and `0%`–`100%` axis with dotted gridlines at `25%`, `50%`, `75%`).
- **On-Device Menu & Persistence (NVS):**
  - Switch between **Metric** (`°C`, `mm`, `km/h`) and **Imperial** (`°F`, `in`, `mph`).
  - Switch between up to **5 configured U.S. locations** (only the active location is fetched).
  - Settings persist across deep sleep and power loss in ESP32 NVS (`Preferences`).
- **Web & USB Serial Setup:** Configure Wi-Fi credentials (never hardcoded in source), units, and all 5 location slots either from a browser web form (served on the local IP when connected, or via an open `WeatherStation-Setup` AP at `http://192.168.4.1` when offline) or over USB serial (`115200` baud).
- **Deep Sleep & RTC Caching:** Wakes every `REFRESH_INTERVAL_MIN` minutes (default `30`), caches weather data and gridpoint metadata in RTC memory, and wakes immediately on Menu or Rocker button press.

## Hardware & Pinout

Designed for the **Elecrow CrowPanel 5.79" E-Paper ESP32-S3** (792×272 B/W, padded 800×272 framebuffer, dual SSD1683).

### Display (SPI)

| Signal | GPIO |
| --- | --- |
| `EPD_POWER_PIN` | `7` |
| `SCK` | `12` |
| `MOSI` | `11` |
| `RES` | `47` |
| `DC` | `46` |
| `CS` | `45` |
| `BUSY` | `48` |

### Buttons & Rocker (Active-LOW, RTC GPIOs)

| Control | GPIO | Role |
| --- | --- | --- |
| Menu (top button) | `2` | Open menu / select item |
| Rocker Up / Left | `6` | Toggle Home view / move selection |
| Rocker Press | `5` | Toggle Home view / select item |
| Rocker Down / Right | `4` | Toggle Home view / move selection |
| Exit (bottom button) | `1` | Back / return to Home |

## Dependencies

- **Arduino ESP32 core** `3.x` — Board: `esp32:esp32:esp32s3` (tested with `3.3.12`)
- **ArduinoJson** `7.x` (tested with `7.4.3`)

## Configuration (`config.h`)

No Wi-Fi credentials are stored in `config.h`.

> [!IMPORTANT]
> **Update `WEATHER_USER_AGENT` before flashing.** `api.weather.gov` requires a unique, descriptive `User-Agent` string containing your own contact email. In [config.h](config.h), change both the app identifier and the placeholder email to your own:
>
> ```cpp
> #define WEATHER_USER_AGENT  "(YourAppName, your-email@example.com)"
> ```

Other settings you can review in `config.h`:

- `CONFIGURED_LOCATIONS[]` — Up to `MAX_LOCATIONS` (`5`) default U.S. locations (`{ "City, ST", lat, lon, "POSIX_TZ" }`). Defaults are:
  1. `New York, NY`
  2. `Los Angeles, CA`
  3. `Chicago, IL`
  4. `San Francisco, CA`
  5. `Phoenix, AZ`
- `SETUP_AP_SSID` — Open Wi-Fi access point name hosted during Setup mode when the device is not connected to a Wi-Fi network (default `"WeatherStation-Setup"`).
- `TIMEZONE_POSIX` — Fallback POSIX timezone string if a location does not specify one.
- `REFRESH_INTERVAL_MIN` — Default wake/refresh interval in minutes (default `30`, overridable via Web Setup or Serial with a hard-coded minimum of `1` minute).
- `MENU_TIMEOUT_MS` — Inactivity timeout for standard menus (default `120000` ms / 2 minutes).
- `SETUP_TIMEOUT_MS` — Inactivity timeout while in Setup mode (default `300000` ms / 5 minutes).

## Building & Flashing

If you haven't set up Arduino IDE for the CrowPanel yet, follow Elecrow's guide: [Setting Up the Development Environment with CrowPanel](https://www.elecrow.com/blog/esp32-display-tutorial-setting-up-the-development-environment-with-crowpanel.html).

1. Open [elecrow_5.79_weather_station.ino](elecrow_5.79_weather_station.ino) in Arduino IDE (or compile with `arduino-cli`).
2. Update `WEATHER_USER_AGENT` in [config.h](config.h) with your own user agent name and email address.
3. Select board **ESP32S3 Dev Module** (`esp32:esp32:esp32s3`).
4. Ensure `ArduinoJson` v7 is installed.
5. Compile and upload to the board.

Example `arduino-cli` command:

```bash
arduino-cli compile --fqbn esp32:esp32:esp32s3 .
```

## Controls & Navigation

- **On Home:**
  - Press **Rocker** (`GPIO 4`, `5`, or `6`) to toggle between **Summary** and **Plots** views (no Wi-Fi fetch).
  - Press **Menu** (`GPIO 2`) to open the main menu (`Time`, `Units`, `Location`, `Setup`).
- **In Menus:**
  - Use **Rocker Left / Right** (`GPIO 6` / `4`) to change selection.
  - Press **Menu** (`GPIO 2`) or **Rocker Press** (`GPIO 5`) to confirm.
  - Press **Exit** (`GPIO 1`) to go back or return to Home.

## Web Setup & USB Serial Setup

Setup mode is active whenever you enter **Menu → Setup**, and automatically on boot when Wi-Fi is unconfigured or fails to connect. The 5-minute inactivity timer resets on every web request or valid serial command.

### Web Setup Form (Browser)

- **When already connected to Wi-Fi:** The device starts an HTTP server on its local IP and displays the URL (e.g., `http://192.168.1.50`) on the e-ink Setup screen. Open that URL from any browser on the same network.
- **When not connected to Wi-Fi:** The device starts an open Wi-Fi access point (`WeatherStation-Setup`, configurable via `SETUP_AP_SSID` in `config.h`) with captive-portal DNS and serves the setup page at `http://192.168.4.1`. Both the AP SSID and URL are shown on the e-ink screen.
- From the web form you can:
  - Toggle **Units** (`Metric` / `Imperial`)
  - Toggle **Time Format** (`24-hour` / `12-hour` AM/PM)
  - Override the **Refresh Interval** in minutes (minimum `1` min, max `1440` min) or reset to `config.h` default
  - Edit all **5 Location slots** (label, latitude, longitude, timezone alias or POSIX string), pick the active slot, or reset slots to `config.h` defaults
  - **Scan nearby Wi-Fi networks**, enter/update Wi-Fi SSID & password (stored passwords are never displayed back; saving an SSID immediately attempts to connect and updates the e-ink Setup screen, falling back to the open AP on failure), or clear the SSID to immediately switch to open AP mode
  - Click **Done & Refresh Display** to exit Setup mode and immediately apply changes

### USB Serial Setup (115200 baud)

USB Serial commands remain active alongside the web server:

### Wi-Fi Commands

| Command | Description |
| --- | --- |
| `scan` | Scan and list nearby Wi-Fi networks with RSSI, channel, and security mode |
| `ssid <name>` | Save Wi-Fi SSID to NVS (omit `<name>` to print current SSID) |
| `pass <password>` | Save Wi-Fi password to NVS (never echoed; prints byte length only) |
| `clearpass` | Clear password for an open network and save to NVS |
| `connect` | Attempt to connect using saved credentials |
| `clear` | Clear saved NVS Wi-Fi credentials |

### Location Commands (1-based slots `1`–`5`)

| Command | Description |
| --- | --- |
| `locs` (or `locations`) | List all 5 location slots and indicate the active slot |
| `use <1-5>` | Select the active location slot and persist in NVS |
| `loc <1-5> <City, ST> <lat> <lon> [tz]` | Override a slot in NVS. Quotes around the label are optional, multi-word cities are supported, and a trailing comma on `<lat>` is allowed |
| `clearlocs` | Remove NVS location overrides and revert to `config.h` defaults |

Supported `[tz]` aliases: `PT`/`PST`/`PDT`/`PACIFIC`, `MT`/`MST`/`MDT`/`MOUNTAIN`, `AZ`/`ARIZONA`, `CT`/`CST`/`CDT`/`CENTRAL`, `ET`/`EST`/`EDT`/`EASTERN`, `AK`/`ALASKA`, `HI`/`HAWAII`, `UTC`, or any raw POSIX timezone string.

Examples:

```text
loc 5 "Phoenix, AZ" 33.4484, -112.0740 AZ
loc 2 Los Angeles, CA 34.0522 -118.2437 PT
```

### General Commands

| Command | Description |
| --- | --- |
| `time [12 \| 24]` | Show or set clock format (`24`-hour default or `12`-hour AM/PM; aliases: `timefmt`, `clock`) |
| `refresh [min \| default]` | Show or override the refresh interval in minutes (minimum `1`, max `1440`), or reset to `config.h` default (alias: `interval`) |
| `show` (or `status`) | Print current Wi-Fi, active location, and refresh interval status (password is never shown) |
| `help` | Print command help |
| `exit` (or `quit`) | Exit Serial Setup |

## Unit Tests

A host-side test suite verifies JSON parsing (`weather_json.cpp`) and renders sample screens (`weather_render.cpp`) to `.pgm` files:

```bash
./unit-tests/run.sh
```

The script compiles with `g++ -std=c++17 -Wall -Wextra` and looks for `ArduinoJson` in `$ARDUINOJSON_DIR` or `$HOME/Arduino/libraries/ArduinoJson/src`. Generated binaries and `.pgm` previews are ignored by `.gitignore`.

## `api.weather.gov` Notes

- **U.S. coverage only:** `api.weather.gov` serves coordinates covered by the U.S. National Weather Service.
- **Precipitation blocks:** `quantitativePrecipitation` is typically published in `PT6H` (6-hour) intervals; the Plots view draws them at their native block width, and the Summary view sums them over each forecast period's `startTime`/`endTime`.
- **Observation fallbacks:** Because `/observations/latest` occasionally reports `null` values, the firmware checks up to **5 nearest stations** for a non-null temperature and falls back to METAR `rawMessage` parsing and `/gridpoints` current-hour wind when needed.

## Project Structure

```text
elecrow_5.79_weather_station/
├── elecrow_5.79_weather_station.ino   # Main sketch, Wi-Fi/HTTPS, NVS, RTC cache, sleep & menus
├── config.h                           # Default locations, User-Agent, pins & timing
├── weather_types.h                    # Shared data structures and enums
├── weather_json.h / .cpp              # ArduinoJson v7 parsers for api.weather.gov
├── weather_render.h / .cpp            # 792×272 B/W dashboard, summary, plots & menu renderer
├── web_setup.h / .cpp                 # Built-in ESP32 WebServer + SoftAP setup portal
├── EPD.h / .cpp                       # Vendor e-ink display driver
├── EPD_Init.h / .cpp                  # Vendor SSD1683 initialization sequences
├── EPDfont.h                          # Bitmap font tables
├── spi.h / .cpp                       # E-ink SPI pin definitions and helpers
└── unit-tests/                        # Host-side parser tests and preview renderer
```

#ifndef WEATHER_JSON_H
#define WEATHER_JSON_H

#include <stddef.h>
#include <stdint.h>
#include "weather_types.h"

// Minimal byte stream abstraction so the parser runs identically on ESP32
// WiFiClient/Stream and on host-side unit tests.
class ByteStream {
public:
    virtual ~ByteStream() {}
    // Returns 0..255 on success, or -1 on EOF / read error.
    virtual int readByte() = 0;
};

// In-memory ByteStream helper (useful for tests or buffered payloads).
class BufferByteStream : public ByteStream {
public:
    BufferByteStream(const char *data, size_t len) : data_(data), len_(len), pos_(0) {}
    int readByte() override {
        if (pos_ >= len_) return -1;
        return static_cast<unsigned char>(data_[pos_++]);
    }
private:
    const char *data_;
    size_t len_;
    size_t pos_;
};

// ISO-8601 parsing helpers
bool parseIso8601Utc(const char *str, int64_t *outEpochUtc);
bool parseIso8601Duration(const char *str, int64_t *outSeconds);
bool parseValidTimeInterval(const char *str, int64_t *outStartUtc, int64_t *outDurationSec);

// Unit conversion helpers
float convertTempToCelsius(float value, const char *uom);
float convertPrecipToMm(float value, const char *uom);
float convertWindToKmh(float value, const char *uom);

// Streaming api.weather.gov JSON response parsers
typedef bool (*JsonStreamParserFn)(ByteStream &stream, void *ctx);

bool parsePointsJson(ByteStream &stream, WeatherLocation &outLoc);
bool parseFirstStationJson(ByteStream &stream, char *outStationId, size_t outSize);
int parseStationsJson(ByteStream &stream, char outIds[][16], int maxCount);
bool parseLatestObservationJson(ByteStream &stream, CurrentConditions &outCur);
bool parseObservationsCollectionJson(ByteStream &stream, CurrentConditions &outCur);
bool parseGridpointsJson(ByteStream &stream, int64_t startHourUtc, WeatherData &outData);
bool parseForecastPeriodsJson(ByteStream &stream, WeatherData &outData);

#endif // WEATHER_JSON_H

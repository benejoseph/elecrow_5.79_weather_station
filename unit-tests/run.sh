#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"
ARDUINOJSON_DIR="${ARDUINOJSON_DIR:-$HOME/Arduino/libraries/ArduinoJson/src}"

g++ -std=c++17 -Wall -Wextra \
    -I. \
    -I.. \
    -I"$ARDUINOJSON_DIR" \
    host_test.cpp \
    ../weather_json.cpp \
    ../weather_render.cpp \
    -lm \
    -o host_test

./host_test

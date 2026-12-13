# Offline dependencies for XiaoZhi short-text networking

The `esp_websocket_client` and `cjson` directories reuse the existing official-source copies from the local ESP32-S3 test project's dependency cache. The S3 project was read only; no S3 firmware, credentials, or application code was copied. The original component source/header files and licenses are retained.

- ESP WebSocket client upstream: <https://github.com/espressif/esp-protocols/tree/master/components/esp_websocket_client>
- cJSON upstream: <https://github.com/DaveGamble/cJSON>

These local components allow this project to build without fetching a dependency during configuration. TLS, certificate verification, HTTP, Wi-Fi and NVS use the installed ESP-IDF v6.1 components. There is no local speech model, audio codec or Arduino dependency.

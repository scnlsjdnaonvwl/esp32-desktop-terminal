#pragma once

#include "lights_model.hpp"
#include "esp_http_server.h"

namespace lights_control {
struct State {
    Settings settings;
    Output emitted;  // Last RGB bytes sent by app_main, not an optical measurement.
    const char *owner = "LIGHTS";
    uint32_t generation = 0;
    uint32_t applied_generation = 0;
    uint32_t web_changes = 0;
    uint32_t key_changes = 0;
};
State snapshot();
void next_color(bool from_key);
// Publish from app_main only; HTTP handlers never touch GPIO, OLED or RMT.
void publish_output(const Output &emitted, const char *owner, uint32_t applied_generation);
esp_err_t page_get(httpd_req_t *req);
esp_err_t status_get(httpd_req_t *req);
// The shared HTTP server must authorize these POST handlers before calling them.
esp_err_t settings_post(httpd_req_t *req);
esp_err_t next_post(httpd_req_t *req);
}  // namespace lights_control

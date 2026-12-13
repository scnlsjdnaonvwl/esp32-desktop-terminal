#pragma once

#include <cstdint>
#include "esp_http_server.h"

namespace music_stream {
constexpr int kBands = 16;
constexpr uint16_t kPort = 4210;
struct State {
    uint8_t bands[kBands] = {};
    uint8_t level = 0;
    bool available = false;
    bool active = false;
    bool receiving = false;
    uint32_t token = 0;
    uint32_t packets = 0;
    int style = 0;
    int gain = 1;
};
bool start();
void set_active(bool active);
void set_style(int style);
void set_gain(int gain);
State snapshot();
esp_err_t page_get(httpd_req_t *req);
esp_err_t status_get(httpd_req_t *req);
esp_err_t settings_post(httpd_req_t *req);
}  // namespace music_stream

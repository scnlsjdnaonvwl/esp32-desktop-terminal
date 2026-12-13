#include "lights_control.hpp"

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

extern const uint8_t lights_html_start[] asm("_binary_lights_html_start");
extern const uint8_t lights_html_end[] asm("_binary_lights_html_end");

namespace lights_control {
namespace {
portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
State s_state;

esp_err_t reject(httpd_req_t *req, const char *status, const char *message) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    // Close malformed/partially read requests so unread bytes cannot become
    // another request on this persistent connection.
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, message);
    return ESP_FAIL;  // HTTP server closes the socket after sending the error.
}
}  // namespace

State snapshot() {
    portENTER_CRITICAL(&s_lock);
    const State result = s_state;
    portEXIT_CRITICAL(&s_lock);
    return result;
}

void next_color(bool from_key) {
    portENTER_CRITICAL(&s_lock);
    s_state.settings = next_preset(s_state.settings);
    ++s_state.generation;
    if (from_key) ++s_state.key_changes;
    else ++s_state.web_changes;
    portEXIT_CRITICAL(&s_lock);
}

void publish_output(const Output &emitted, const char *owner, uint32_t applied_generation) {
    // owner must be a static-lifetime literal (not an OLED rendering buffer).
    portENTER_CRITICAL(&s_lock);
    s_state.emitted = emitted;
    s_state.owner = owner;
    s_state.applied_generation = applied_generation;
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t page_get(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, reinterpret_cast<const char *>(lights_html_start),
                           lights_html_end - lights_html_start - 1);
}

esp_err_t status_get(httpd_req_t *req) {
    const State state = snapshot();
    const bool posting_enabled = strlen(CONFIG_TERMINAL_INBOX_PIN) >= 4 &&
                                 strlen(CONFIG_TERMINAL_INBOX_PIN) <= 16;
    char body[520];
    const int length = snprintf(body, sizeof(body),
        "{\"on\":%s,\"r\":%u,\"g\":%u,\"b\":%u,\"brightness\":%u,"
        "\"name\":\"%s\",\"owner\":\"%s\",\"emitted\":[%u,%u,%u],"
        "\"generation\":%" PRIu32 ",\"applied_generation\":%" PRIu32 ","
        "\"web_changes\":%" PRIu32 ",\"key_changes\":%" PRIu32 ","
        "\"posting_enabled\":%s,\"gpio\":17,\"uptime_s\":%" PRId64 "}",
        state.settings.on ? "true" : "false", state.settings.r, state.settings.g,
        state.settings.b, state.settings.brightness, color_name(state.settings), state.owner,
        state.emitted.r, state.emitted.g, state.emitted.b, state.generation,
        state.applied_generation, state.web_changes, state.key_changes,
        posting_enabled ? "true" : "false", esp_timer_get_time() / 1000000);
    if (length < 0 || static_cast<size_t>(length) >= sizeof(body)) return ESP_FAIL;
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, length);
}

esp_err_t settings_post(httpd_req_t *req) {
    if (req->content_len <= 0 || req->content_len >= 256)
        return reject(req, "413 Payload Too Large", "需要小于 256 字节的 RGB 设置");
    char type[64] = {};
    if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strncmp(type, "application/json", 16) != 0 || (type[16] != 0 && type[16] != ';'))
        return reject(req, "415 Unsupported Media Type", "请使用 application/json");
    char body[256];
    int received = 0;
    while (received < req->content_len) {
        const int count = httpd_req_recv(req, body + received, req->content_len - received);
        if (count <= 0) return reject(req, "408 Request Timeout", "RGB 设置接收不完整");
        received += count;
    }
    if (memchr(body, '\0', received))
        return reject(req, "400 Bad Request", "设置中不能包含 NUL");
    body[received] = '\0';
    Settings settings;
    if (!parse_settings(body, settings))
        return reject(req, "400 Bad Request", "需要 on 布尔值、r/g/b 0-255 整数、brightness 0-100 整数");
    portENTER_CRITICAL(&s_lock);
    s_state.settings = settings;
    ++s_state.generation;
    ++s_state.web_changes;
    portEXIT_CRITICAL(&s_lock);
    return status_get(req);  // Accepted, possibly waiting for app_main to apply.
}

esp_err_t next_post(httpd_req_t *req) {
    if (req->content_len != 0)
        return reject(req, "400 Bad Request", "切换颜色请发送空请求体");
    next_color(false);
    return status_get(req);
}
}  // namespace lights_control

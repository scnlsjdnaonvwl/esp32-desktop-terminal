#pragma once
#include <cstddef>
#include <cstdint>
#include "esp_http_server.h"
#include "chat_text.hpp"

namespace xiaozhi_chat {
constexpr size_t kAnswerBytes = 4096;
enum class Phase : uint8_t { Idle, Offline, Checking, Activation, Connecting, Ready, Waiting, Replying, Error };
struct State {
    bool active = false, bound = false, busy = false, truncated = false;
    Phase phase = Phase::Idle;
    char code[24] = {};
    char hint[192] = "在板上选择 AI_CHAT，或在网页中打开。";
    char question[chat_text::kQuestionBytes + 1] = {};
    char answer[kAnswerBytes + 1] = {};
    uint32_t generation = 0, request_id = 0, replies = 0, audio_bytes_discarded = 0;
    uint16_t characters = 0, page = 1, pages = 1;
};
bool start();
void set_wifi(bool connected);
void set_active(bool active);
bool take_open_request();
int take_page_request();
void publish_page(int page, int pages);
void snapshot(State &out);
const char *phase_name(Phase phase);
esp_err_t page_get(httpd_req_t *req);
esp_err_t status_get(httpd_req_t *req);
esp_err_t open_post(httpd_req_t *req);
esp_err_t send_post(httpd_req_t *req);
esp_err_t retry_post(httpd_req_t *req);
esp_err_t clear_post(httpd_req_t *req);
esp_err_t page_post(httpd_req_t *req);
}

#include "xiaozhi_chat.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <new>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sys/time.h"

namespace xiaozhi_chat {
namespace {
constexpr char kTag[] = "xiaozhi_chat";
constexpr char kOta[] = "https://api.tenclass.net/xiaozhi/ota/";
// Bootstrap the UUID used for the real-device binding diagnostic. It is NOT an
// access token. Other boards must generate their own identity, never clone it.
constexpr char kSeedMac[] = "20:50:0d:f3:34:b8";
constexpr char kSeedUuid[] = "dd090a8f-1cd2-4f00-929b-906dcd0b8bef";
constexpr size_t kReceiveBytes = 8192;
extern const char chat_html_start[] asm("_binary_chat_html_start");
extern const char chat_html_end[] asm("_binary_chat_html_end");
SemaphoreHandle_t s_lock = nullptr;
QueueHandle_t s_questions = nullptr;
State s_state;
std::atomic<bool> s_wifi{false}, s_open{false}, s_retry{false}, s_clear{false};
std::atomic<bool> s_connected{false}, s_hello{false}, s_lost{false}, s_bad_frame{false};
std::atomic<int> s_page_request{0};
char s_mac[18] = {}, s_uuid[37] = {}, s_url[256] = {}, s_token[1024] = {}, s_session[160] = {};
int s_protocol = 1;
esp_websocket_client_handle_t s_ws = nullptr;
char *s_rx = nullptr;
size_t s_rx_used = 0;
bool s_binary = false;
int64_t s_reply_deadline = 0;
struct Question { char text[chat_text::kQuestionBytes + 1]; };
struct HttpBuffer { char *data; size_t used = 0; bool overflow = false; };
int64_t now_ms() { return esp_timer_get_time() / 1000; }
void lock() { xSemaphoreTake(s_lock, portMAX_DELAY); }
void unlock() { xSemaphoreGive(s_lock); }
const char *string(cJSON *object, const char *name) {
    auto *item = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(item) ? item->valuestring : "";
}
void phase(Phase value, const char *hint) {
    lock(); s_state.phase = value;
    snprintf(s_state.hint, sizeof(s_state.hint), "%s", hint);
    ++s_state.generation; unlock();
}
void failure(const char *hint) {
    lock(); s_state.busy = false; s_state.phase = Phase::Error;
    snprintf(s_state.hint, sizeof(s_state.hint), "%s", hint);
    ++s_state.generation; unlock();
    ESP_LOGW(kTag, "%s", hint);
}
bool active() { lock(); const bool on = s_state.active; unlock(); return on; }
bool init_identity() {
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) return false;
    snprintf(s_mac, sizeof(s_mac), "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    nvs_handle_t handle;
    if (nvs_open("xiaozhi", NVS_READWRITE, &handle) != ESP_OK) return false;
    size_t size = sizeof(s_uuid);
    const auto err = nvs_get_str(handle, "uuid", s_uuid, &size);
    bool ok = err == ESP_OK && strlen(s_uuid) == 36;
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        if (!strcmp(s_mac, kSeedMac)) snprintf(s_uuid, sizeof(s_uuid), "%s", kSeedUuid);
        else {
            uint8_t b[16]; esp_fill_random(b, sizeof(b));
            b[6] = (b[6] & 15) | 0x40; b[8] = (b[8] & 63) | 0x80;
            snprintf(s_uuid, sizeof(s_uuid),
                "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                b[0],b[1],b[2],b[3],b[4],b[5],b[6],b[7],b[8],b[9],b[10],b[11],b[12],b[13],b[14],b[15]);
        }
        ok = nvs_set_str(handle, "uuid", s_uuid) == ESP_OK && nvs_commit(handle) == ESP_OK;
    }
    nvs_close(handle);
    return ok; // Never erase NVS or overwrite a pre-existing device identity.
}
esp_err_t http_event(esp_http_client_event_t *event) {
    auto *buffer = static_cast<HttpBuffer *>(event->user_data);
    if (event->event_id == HTTP_EVENT_ON_DATA && event->data_len > 0) {
        if (buffer->used + event->data_len >= kReceiveBytes) buffer->overflow = true;
        else if (!buffer->overflow) {
            memcpy(buffer->data + buffer->used, event->data, event->data_len);
            buffer->used += event->data_len; buffer->data[buffer->used] = 0;
        }
    }
    return ESP_OK;
}
cJSON *post_json(const char *url, const char *body, int &status) {
    std::unique_ptr<char[]> data(new (std::nothrow) char[kReceiveBytes]{});
    if (!data) return nullptr;
    HttpBuffer buffer{data.get()};
    esp_http_client_config_t config{};
    config.url = url; config.method = HTTP_METHOD_POST;
    config.timeout_ms = 12000; config.buffer_size = 1024;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.disable_auto_redirect = true; config.event_handler = http_event;
    config.user_data = &buffer;
    auto *http = esp_http_client_init(&config);
    if (!http) return nullptr;
    esp_http_client_set_header(http, "Activation-Version", "1");
    esp_http_client_set_header(http, "Device-Id", s_mac);
    esp_http_client_set_header(http, "Client-Id", s_uuid);
    esp_http_client_set_header(http, "User-Agent", "desktop_terminal/1 (ESP32)");
    esp_http_client_set_header(http, "Accept-Language", "zh-CN");
    esp_http_client_set_header(http, "Content-Type", "application/json");
    esp_http_client_set_post_field(http, body, strlen(body));
    const auto err = esp_http_client_perform(http);
    status = esp_http_client_get_status_code(http);
    esp_http_client_cleanup(http);
    // Cleanup TLS/HTTP BEFORE creating WebSocket: avoids two concurrent TLS heaps.
    if (err != ESP_OK || buffer.overflow || !buffer.used) return nullptr;
    return cJSON_ParseWithLength(data.get(), buffer.used + 1);
}
int check_official() {
    char body[768];
    snprintf(body, sizeof(body),
        "{\"version\":2,\"language\":\"zh-CN\",\"flash_size\":4194304,\"psram_size\":0,"
        "\"mac_address\":\"%s\",\"uuid\":\"%s\",\"chip_model_name\":\"esp32\","
        "\"application\":{\"name\":\"desktop_terminal\",\"version\":\"1\",\"idf_version\":\"v6.1\"},"
        "\"board\":{\"type\":\"desktop-terminal-esp32\",\"name\":\"desktop_terminal\"},"
        "\"display\":{\"width\":128,\"height\":64,\"monochrome\":true}}", s_mac, s_uuid);
    int status = 0; cJSON *root = post_json(kOta, body, status);
    if (!root || status != 200) { cJSON_Delete(root); failure("官方配置请求失败，稍后重试。检查网络能否上网。"); return -1; }
    auto *activation = cJSON_GetObjectItemCaseSensitive(root, "activation");
    if (cJSON_IsObject(activation) && string(activation, "code")[0]) {
        lock(); s_state.bound = false;
        snprintf(s_state.code, sizeof(s_state.code), "%s", string(activation, "code")); unlock();
        phase(Phase::Activation, "请在 xiaozhi.me 添加设备，输入 OLED/网页显示的设备码。");
        const bool challenge = string(activation, "challenge")[0];
        cJSON_Delete(root);
        if (challenge) { auto *reply = post_json("https://api.tenclass.net/xiaozhi/ota/activate", "{}", status); cJSON_Delete(reply); }
        return 0;
    }
    auto *ws = cJSON_GetObjectItemCaseSensitive(root, "websocket");
    const char *url = string(ws, "url"), *token = string(ws, "token");
    if (strncmp(url, "wss://", 6) || strlen(url) >= sizeof(s_url) || strlen(token) >= sizeof(s_token)) {
        cJSON_Delete(root); failure("官方未返回有效 WebSocket 配置。"); return -1;
    }
    snprintf(s_url, sizeof(s_url), "%s", url); snprintf(s_token, sizeof(s_token), "%s", token);
    auto *version = cJSON_GetObjectItemCaseSensitive(ws, "version");
    s_protocol = cJSON_IsNumber(version) ? version->valueint : 1;
    auto *server_time = cJSON_GetObjectItemCaseSensitive(root, "server_time");
    auto *timestamp = cJSON_GetObjectItemCaseSensitive(server_time, "timestamp");
    if (cJSON_IsNumber(timestamp) && timestamp->valuedouble > 1704067200000.0) {
        timeval time{}; time.tv_sec = static_cast<time_t>(timestamp->valuedouble / 1000.0);
        settimeofday(&time, nullptr);
    }
    cJSON_Delete(root);
    lock(); s_state.bound = true; s_state.code[0] = 0; ++s_state.generation; unlock();
    return 1;
}
void incoming_json(const char *json) {
    if (!active()) return;
    cJSON *root = cJSON_Parse(json);
    if (!root) { s_bad_frame = true; return; }
    const char *type = string(root, "type"), *state = string(root, "state");
    if (!strcmp(type, "hello") && !strcmp(string(root, "transport"), "websocket")) {
        snprintf(s_session, sizeof(s_session), "%s", string(root, "session_id"));
        s_hello = true;
        phase(Phase::Ready, "官方已连接。实验性短文本入口，每次最多 48 UTF-8 字节。");
    } else if (!strcmp(type, "alert") || !strcmp(type, "error")) {
        const char *message = string(root, "message");
        failure(message[0] ? message : "官方返回错误，请重新连接后重试。");
    } else if (!strcmp(type, "tts")) {
        lock();
        if (s_state.busy) {
            if (!strcmp(state, "start")) s_state.phase = Phase::Replying;
            else if (!strcmp(state, "sentence_start")) {
                s_state.truncated |= chat_text::append(s_state.answer, sizeof(s_state.answer), string(root, "text"));
                s_state.characters = chat_text::characters(s_state.answer);
                s_state.phase = Phase::Replying;
            } else if (!strcmp(state, "stop")) {
                s_state.busy = false;
                s_state.phase = s_state.characters ? Phase::Ready : Phase::Error;
                if (s_state.characters) ++s_state.replies;
                snprintf(s_state.hint, sizeof(s_state.hint), "%s", s_state.characters ?
                    "回复完成。K1/K2 翻页，K3 返回菜单。" : "官方结束响应，但没有收到回复文字。");
                ESP_LOGI(kTag, "Text reply complete: %u characters, heap=%lu", s_state.characters,
                         static_cast<unsigned long>(esp_get_free_heap_size()));
            }
            ++s_state.generation;
        }
        unlock();
    }
    // No audio decoding, microphone path, local TTS, OTA update, or remote reboot.
    cJSON_Delete(root);
}
void ws_event(void *, esp_event_base_t, int32_t id, void *value) {
    if (id == WEBSOCKET_EVENT_CONNECTED) { s_connected = true; return; }
    if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_ERROR ||
        id == WEBSOCKET_EVENT_CLOSED || id == WEBSOCKET_EVENT_FINISH) {
        // The official server also closes idle sessions cleanly. CLOSED is not
        // DISCONNECTED in this client; both must invalidate READY and reconnect.
        s_connected = false; s_hello = false; s_lost = true; return;
    }
    if (id != WEBSOCKET_EVENT_DATA || !s_rx) return;
    const auto *event = static_cast<esp_websocket_event_data_t *>(value);
    if (event->op_code >= 8) return;
    if (event->payload_offset == 0 && event->op_code == 1) { s_rx_used = 0; s_binary = false; }
    if (event->payload_offset == 0 && event->op_code == 2) { s_rx_used = 0; s_binary = true; }
    if (s_binary) {
        if (event->data_len > 0) { lock(); s_state.audio_bytes_discarded += event->data_len; unlock(); }
        return;
    }
    if (event->data_len < 0 || s_rx_used + event->data_len >= kReceiveBytes) { s_bad_frame = true; return; }
    if (event->data_len) { memcpy(s_rx + s_rx_used, event->data_ptr, event->data_len); s_rx_used += event->data_len; }
    if (event->fin && event->payload_offset + event->data_len >= event->payload_len) {
        s_rx[s_rx_used] = 0; incoming_json(s_rx); s_rx_used = 0;
    }
}
void close_ws() {
    if (s_ws) { esp_websocket_client_stop(s_ws); esp_websocket_client_destroy(s_ws); s_ws = nullptr; }
    delete[] s_rx; s_rx = nullptr; s_rx_used = 0;
    s_connected = false; s_hello = false; s_lost = false; s_bad_frame = false;
    s_session[0] = 0; s_reply_deadline = 0;
}
bool send_json(cJSON *root) {
    char *text = cJSON_PrintUnformatted(root);
    if (!text) return false;
    const int length = strlen(text);
    const int sent = s_ws ? esp_websocket_client_send_text(s_ws, text, length, pdMS_TO_TICKS(3000)) : -1;
    cJSON_free(text); return sent == length;
}
bool connect_ws() {
    phase(Phase::Connecting, "正在连接小智官方服务…");
    s_rx = new (std::nothrow) char[kReceiveBytes];
    if (!s_rx) return false;
    char headers[1400];
    const int length = snprintf(headers, sizeof(headers),
        "Protocol-Version: %d\r\nDevice-Id: %s\r\nClient-Id: %s\r\n%s%s%s\r\n",
        s_protocol, s_mac, s_uuid, s_token[0] ? "Authorization: " : "",
        s_token[0] && !strchr(s_token, ' ') ? "Bearer " : "", s_token);
    if (length < 0 || static_cast<size_t>(length) >= sizeof(headers)) return false;
    esp_websocket_client_config_t config{};
    config.uri = s_url; config.headers = headers; config.crt_bundle_attach = esp_crt_bundle_attach;
    config.disable_auto_reconnect = true; config.task_stack = 6144;
    config.buffer_size = 1024; config.network_timeout_ms = 10000; config.ping_interval_sec = 20;
    s_ws = esp_websocket_client_init(&config);
    if (!s_ws || esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, ws_event, nullptr) != ESP_OK ||
        esp_websocket_client_start(s_ws) != ESP_OK) return false;
    int64_t deadline = now_ms() + 15000;
    while (!s_connected && !s_lost && active() && s_wifi && now_ms() < deadline) vTaskDelay(pdMS_TO_TICKS(100));
    if (!s_connected || !active()) return false;
    cJSON *hello = cJSON_CreateObject();
    if (!hello) return false;
    cJSON_AddStringToObject(hello, "type", "hello"); cJSON_AddNumberToObject(hello, "version", s_protocol);
    cJSON_AddStringToObject(hello, "transport", "websocket");
    auto *features = cJSON_AddObjectToObject(hello, "features"); cJSON_AddBoolToObject(features, "mcp", false);
    auto *audio = cJSON_AddObjectToObject(hello, "audio_params");
    cJSON_AddStringToObject(audio, "format", "opus"); cJSON_AddNumberToObject(audio, "sample_rate", 16000);
    cJSON_AddNumberToObject(audio, "channels", 1); cJSON_AddNumberToObject(audio, "frame_duration", 60);
    const bool sent = send_json(hello); cJSON_Delete(hello);
    if (!sent) return false;
    deadline = now_ms() + 10000;
    while (!s_hello && !s_lost && active() && s_wifi && now_ms() < deadline) vTaskDelay(pdMS_TO_TICKS(100));
    if (s_hello) ESP_LOGI(kTag, "Official short-text session ready, heap=%lu", static_cast<unsigned long>(esp_get_free_heap_size()));
    return s_hello && active();
}
void worker(void *) {
    if (!init_identity()) { failure("无法初始化小智设备身份。未擦除任何 NVS 数据。"); vTaskDelete(nullptr); return; }
    int64_t retry_at = 0;
    while (true) {
        const bool clear = s_clear.exchange(false), retry = s_retry.exchange(false);
        if (clear || retry) {
            close_ws(); xQueueReset(s_questions); retry_at = 0;
            lock(); s_state.busy = false;
            if (clear) { s_state.answer[0] = 0; s_state.question[0] = 0; s_state.characters = 0; s_state.truncated = false; ++s_state.request_id; }
            ++s_state.generation; unlock();
        }
        if (!active()) {
            if (s_ws) close_ws();
            vTaskDelay(pdMS_TO_TICKS(100)); continue;
        }
        if (!s_wifi) {
            if (s_ws) close_ws();
            lock(); const bool changed = s_state.phase != Phase::Offline; s_state.busy = false; unlock();
            if (changed) phase(Phase::Offline, "Wi-Fi 尚未连接，离线功能仍可使用。");
            vTaskDelay(pdMS_TO_TICKS(200)); continue;
        }
        if (s_lost || s_bad_frame) {
            close_ws(); xQueueReset(s_questions); failure("连接断开或数据无效，10 秒后重连。"); retry_at = now_ms() + 10000;
        }
        if (!s_ws && now_ms() >= retry_at) {
            phase(Phase::Checking, "正在获取官方设备配置…");
            const int result = check_official();
            if (result != 1) retry_at = now_ms() + (result == 0 ? 5000 : 15000);
            else if (!connect_ws()) { close_ws(); failure("连接或握手失败，15 秒后重试。"); retry_at = now_ms() + 15000; }
        }
        Question question{};
        if (s_ws && s_hello && xQueueReceive(s_questions, &question, 0) == pdTRUE) {
            cJSON *request = cJSON_CreateObject();
            if (request) {
                cJSON_AddStringToObject(request, "session_id", s_session);
                cJSON_AddStringToObject(request, "type", "listen");
                cJSON_AddStringToObject(request, "state", "detect");
                cJSON_AddStringToObject(request, "text", question.text);
            }
            s_reply_deadline = now_ms() + 120000;
            const bool sent = request && send_json(request); cJSON_Delete(request);
            if (!sent) failure("发送失败，请重新连接后重试。");
            else ESP_LOGI(kTag, "Short-text question sent: %u bytes", static_cast<unsigned>(strlen(question.text)));
        }
        lock(); const bool busy = s_state.busy; unlock();
        if (busy && s_reply_deadline && now_ms() > s_reply_deadline) {
            failure("等待回复超时，请重新连接后重试。"); close_ws(); retry_at = now_ms() + 15000;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
esp_err_t reply(httpd_req_t *req, const char *status, const char *text) {
    httpd_resp_set_status(req, status); httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store"); return httpd_resp_sendstr(req, text);
}
}
const char *phase_name(Phase value) {
    static const char *names[] = {"IDLE", "OFFLINE", "CHECKING", "ACTIVATION", "CONNECTING", "READY", "WAITING", "REPLYING", "ERROR"};
    return names[static_cast<unsigned>(value)];
}
bool start() {
    if (s_lock) return true;
    s_lock = xSemaphoreCreateMutex(); s_questions = xQueueCreate(1, sizeof(Question));
    if (s_lock && s_questions && xTaskCreate(worker, "xiaozhi", 8192, nullptr, 4, nullptr) == pdPASS) return true;
    if (s_questions) { vQueueDelete(s_questions); s_questions = nullptr; }
    if (s_lock) { vSemaphoreDelete(s_lock); s_lock = nullptr; }
    return false;
}
void set_wifi(bool connected) { s_wifi = connected; }
void set_active(bool on) {
    if (!s_lock) return;
    lock();
    if (s_state.active != on) {
        s_state.active = on; ++s_state.generation;
        if (!on) { s_state.busy = false; s_state.phase = Phase::Idle; xQueueReset(s_questions); }
    }
    unlock();
}
bool take_open_request() { return s_open.exchange(false); }
int take_page_request() { return s_page_request.exchange(0); }
void publish_page(int page, int pages) {
    if (!s_lock) return;
    lock(); s_state.page = page; s_state.pages = pages; unlock();
}
void snapshot(State &out) {
    // Do NOT construct a 4KB temporary on the caller's stack: the IDF main task
    // has only 3584 bytes. Callers own pre-initialized static/heap State objects.
    if (!s_lock) {
        out.active = false; out.bound = false; out.busy = false;
        out.phase = Phase::Error;
        snprintf(out.hint, sizeof(out.hint), "%s", "聊天服务未启动，其他功能仍可使用。");
        return;
    }
    lock(); out = s_state; unlock();
}
esp_err_t page_get(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, chat_html_start, chat_html_end - chat_html_start - 1);
}
esp_err_t status_get(httpd_req_t *req) {
    std::unique_ptr<State> state(new (std::nothrow) State);
    if (!state) return reply(req, "503 Service Unavailable", "内存不足，请重试");
    snapshot(*state);
    cJSON *root = cJSON_CreateObject(); if (!root) return reply(req, "503 Service Unavailable", "内存不足");
    cJSON_AddBoolToObject(root, "active", state->active); cJSON_AddBoolToObject(root, "bound", state->bound);
    cJSON_AddBoolToObject(root, "busy", state->busy); cJSON_AddBoolToObject(root, "truncated", state->truncated);
    cJSON_AddStringToObject(root, "phase", phase_name(state->phase)); cJSON_AddStringToObject(root, "code", state->code);
    cJSON_AddStringToObject(root, "hint", state->hint); cJSON_AddStringToObject(root, "question", state->question);
    cJSON_AddStringToObject(root, "answer", state->answer); cJSON_AddNumberToObject(root, "request_id", state->request_id);
    cJSON_AddNumberToObject(root, "characters", state->characters); cJSON_AddNumberToObject(root, "replies", state->replies);
    cJSON_AddNumberToObject(root, "page", state->page); cJSON_AddNumberToObject(root, "pages", state->pages);
    cJSON_AddNumberToObject(root, "question_max_bytes", chat_text::kQuestionBytes);
    cJSON_AddNumberToObject(root, "free_heap", esp_get_free_heap_size());
    char *json = cJSON_PrintUnformatted(root); cJSON_Delete(root);
    if (!json) return reply(req, "503 Service Unavailable", "内存不足");
    httpd_resp_set_type(req, "application/json; charset=utf-8"); httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const auto err = httpd_resp_sendstr(req, json); cJSON_free(json); return err;
}
esp_err_t open_post(httpd_req_t *req) { s_open = true; return reply(req, "202 Accepted", "正在进入 AI_CHAT"); }
esp_err_t retry_post(httpd_req_t *req) { s_retry = true; return reply(req, "202 Accepted", "正在重新连接"); }
esp_err_t clear_post(httpd_req_t *req) { s_clear = true; return reply(req, "202 Accepted", "清空本地回复并建立新会话"); }
esp_err_t page_post(httpd_req_t *req) {
    if (req->content_len != 1) return reply(req, "400 Bad Request", "方向须为 + 或 -");
    char direction; if (httpd_req_recv(req, &direction, 1) != 1 || (direction != '+' && direction != '-'))
        return reply(req, "400 Bad Request", "方向须为 + 或 -");
    s_page_request = direction == '+' ? 1 : -1;
    return reply(req, "202 Accepted", "OLED 翻页请求已接收");
}
esp_err_t send_post(httpd_req_t *req) {
    if (!s_lock || !s_questions) return reply(req, "503 Service Unavailable", "聊天服务未启动");
    if (req->content_len <= 0 || req->content_len > static_cast<int>(chat_text::kQuestionBytes))
        return reply(req, "413 Payload Too Large", "短文本实验版每次最多 48 UTF-8 字节，约 16 个汉字");
    Question question{}; int used = 0;
    while (used < req->content_len) {
        const int n = httpd_req_recv(req, question.text + used, req->content_len - used);
        if (n <= 0) return reply(req, "400 Bad Request", "接收失败");
        used += n;
    }
    if (!chat_text::valid_question(question.text, used)) return reply(req, "400 Bad Request", "问题为空或包含无效 UTF-8/控制字符");
    lock();
    if (!s_state.active || s_state.phase != Phase::Ready || !s_hello || s_state.busy) {
        unlock(); return reply(req, "409 Conflict", "请进入 AI_CHAT，等待 READY 后再发送");
    }
    snprintf(s_state.question, sizeof(s_state.question), "%s", question.text);
    s_state.answer[0] = 0; s_state.characters = 0; s_state.truncated = false;
    s_state.busy = true; s_state.phase = Phase::Waiting; ++s_state.request_id; ++s_state.generation;
    snprintf(s_state.hint, sizeof(s_state.hint), "%s", "问题已提交，等待小智回复…");
    const bool queued = xQueueSend(s_questions, &question, 0) == pdTRUE;
    if (!queued) { s_state.busy = false; s_state.phase = Phase::Ready; }
    unlock();
    return reply(req, queued ? "202 Accepted" : "503 Service Unavailable", queued ? "已提交" : "服务忙，请重试");
}
}

#include "message_board.hpp"
#include "music_stream.hpp"
#include "lights_control.hpp"
#include "xiaozhi_chat.hpp"
#include <cinttypes>
#include <cstdint>
#include <cstring>
#include "esp_http_server.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

namespace message_board {
namespace {
constexpr char kTag[] = "message_board";
constexpr char kPage[] = R"HTML(<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>ESP32 桌面留言板</title>
<style>body{font:16px system-ui,sans-serif;max-width:580px;margin:35px auto;padding:0 16px;background:#f3f6fa;color:#17212b}main{background:white;border-radius:18px;padding:22px;box-shadow:0 6px 24px #0001}h1{font-size:24px;margin:0 0 8px}label{display:block;margin:18px 0 6px}textarea,input{box-sizing:border-box;width:100%;border:1px solid #b8c5d1;border-radius:9px;padding:10px;font:inherit}textarea{min-height:130px;resize:vertical}button{margin-top:16px;background:#1769aa;color:white;border:0;border-radius:9px;padding:11px 22px;font:inherit}button:disabled{opacity:.5}small{color:#526170}#status{min-height:25px;white-space:pre-wrap}</style></head>
<body><main><h1>ESP32 桌面留言板</h1><p>发送到同一局域网内的 OLED 屏幕。板上选 INBOX；短按 K1/K2 翻页，长按 0.7 秒查看较旧/较新留言，K3 返回菜单。</p>
<p><a href="/music">打开音乐频谱控制页 →</a></p>
<p><a href="/lights">打开 RGB 颜色与亮度控制页 →</a></p>
<p><a href="/chat">打开小智短文本聊天实验页 →</a></p>
<label for="pin">发送 PIN</label><input id="pin" type="password" autocomplete="off" maxlength="16" placeholder="在固件配置中设置的 PIN">
<label for="message">留言</label><textarea id="message" maxlength="96" placeholder="输入中文、英文或数字"></textarea>
<small>最多 96 个字符、288 字节；保存最近 5 条，断电即清空。OLED 仅支持 GB2312 字库，生僻字/表情显示方框。</small><br>
<button id="send">发送到屏幕</button><p id="status" role="status"></p>
<hr><p><small>仅供可信局域网使用；HTTP 与 PIN 均未加密，请勿用于敏感内容。</small></p></main>
<script>const q=id=>document.getElementById(id);q('send').onclick=async()=>{
const text=q('message').value.trim(),pin=q('pin').value;
if(!text){q('status').textContent='请先输入留言';return}
q('send').disabled=true;q('status').textContent='正在发送…';
try{const r=await fetch('/api/message',{method:'POST',headers:{'Content-Type':'text/plain; charset=utf-8','X-Inbox-Pin':pin},body:text});
const response=await r.text();q('status').textContent=r.ok?'已发送，OLED 的 INBOX 中可查看':'发送失败 ('+r.status+'): '+response;
if(r.ok)q('message').value='';}catch(e){q('status').textContent='连接失败：'+e.message}finally{q('send').disabled=false}};</script></body></html>)HTML";

SemaphoreHandle_t s_mutex = nullptr;
Message s_messages[kCapacity] = {};
int s_count = 0;
int s_next = 0;
uint32_t s_generation = 0;
httpd_handle_t s_server = nullptr;

void reply(httpd_req_t *req, const char *status, const char *text) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, text);
}

bool authorized(httpd_req_t *req) {
    const size_t expected = strlen(CONFIG_TERMINAL_INBOX_PIN);
    if (expected < 4 || expected > 16) {
        reply(req, "503 Service Unavailable", "请先在 menuconfig 中设置 4-16 位留言 PIN");
        return false;
    }
    char supplied[32] = {};
    if (httpd_req_get_hdr_value_str(req, "X-Inbox-Pin", supplied, sizeof(supplied)) != ESP_OK ||
        strcmp(supplied, CONFIG_TERMINAL_INBOX_PIN) != 0) {
        reply(req, "403 Forbidden", "PIN 错误");
        return false;
    }
    return true;
}

bool validate_and_clean(char *text, size_t length, uint16_t &characters) {
    size_t output = 0;
    characters = 0;
    for (size_t i = 0; i < length;) {
        const uint8_t first = static_cast<uint8_t>(text[i]);
        if (first == '\r' || first == '\n' || first == '\t') {
            text[output++] = ' ';
            ++i;
            ++characters;
            continue;
        }
        if (first < 0x20 || first == 0x7F) return false;
        const int bytes = first < 0x80 ? 1 : first >= 0xF0 && first <= 0xF4 ? 4
                        : first >= 0xE0 && first <= 0xEF ? 3
                        : first >= 0xC2 && first <= 0xDF ? 2 : 0;
        if (!bytes || i + bytes > length) return false;
        uint32_t code = first & (bytes == 1 ? 0x7F : (1U << (7 - bytes)) - 1);
        for (int n = 1; n < bytes; ++n) {
            const uint8_t b = static_cast<uint8_t>(text[i + n]);
            if ((b & 0xC0) != 0x80) return false;
            code = (code << 6) | (b & 0x3F);
        }
        if ((bytes == 2 && code < 0x80) || (bytes == 3 && code < 0x800) ||
            (bytes == 4 && code < 0x10000) || (code >= 0xD800 && code <= 0xDFFF) ||
            code > 0x10FFFF) return false;
        for (int n = 0; n < bytes; ++n) text[output++] = text[i++];
        if (++characters > kMaxCharacters) return false;
    }
    while (output && text[output - 1] == ' ') { --output; --characters; }
    text[output] = 0;
    return characters != 0;
}

esp_err_t page_get(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, kPage, HTTPD_RESP_USE_STRLEN);
}

esp_err_t message_post(httpd_req_t *req) {
    if (!authorized(req)) return ESP_OK;
    if (req->content_len <= 0 || req->content_len > static_cast<int>(kMaxBytes)) {
        reply(req, "413 Payload Too Large", "留言不能为空且不得超过 288 字节");
        return ESP_OK;
    }
    Message message = {};
    int received = 0;
    while (received < req->content_len) {
        const int n = httpd_req_recv(req, message.text + received, req->content_len - received);
        if (n <= 0) {
            reply(req, "400 Bad Request", "接收留言失败");
            return ESP_OK;
        }
        received += n;
    }
    if (!validate_and_clean(message.text, received, message.characters)) {
        reply(req, "400 Bad Request", "无效 UTF-8 或超过 96 个字符");
        return ESP_OK;
    }
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        reply(req, "503 Service Unavailable", "留言板忙，请重试");
        return ESP_OK;
    }
    message.sequence = ++s_generation;
    s_messages[s_next] = message;
    s_next = (s_next + 1) % kCapacity;
    if (s_count < kCapacity) ++s_count;
    xSemaphoreGive(s_mutex);
    ESP_LOGI(kTag, "Received message #%" PRIu32 " (%u characters)",
             message.sequence, message.characters);
    reply(req, "200 OK", "OK");
    return ESP_OK;
}

esp_err_t music_settings_post(httpd_req_t *req) {
    if (!authorized(req)) return ESP_OK;
    return music_stream::settings_post(req);
}

esp_err_t lights_settings_post(httpd_req_t *req) {
    if (!authorized(req)) return ESP_FAIL;  // Close, including any unread request body.
    return lights_control::settings_post(req);
}

esp_err_t lights_next_post(httpd_req_t *req) {
    if (!authorized(req)) return ESP_FAIL;
    return lights_control::next_post(req);
}

esp_err_t chat_status_get(httpd_req_t *req) {
    if (!authorized(req)) return ESP_FAIL;
    return xiaozhi_chat::status_get(req);
}
esp_err_t chat_send_post(httpd_req_t *req) {
    if (!authorized(req)) return ESP_FAIL;
    return xiaozhi_chat::send_post(req);
}
esp_err_t chat_page_post(httpd_req_t *req) {
    if (!authorized(req)) return ESP_FAIL;
    return xiaozhi_chat::page_post(req);
}
esp_err_t chat_command_post(httpd_req_t *req) {
    if (!authorized(req)) return ESP_FAIL;
    if (req->content_len != 0) {
        reply(req, "400 Bad Request", "该命令不接受请求体");
        return ESP_FAIL;
    }
    if (!strcmp(req->uri, "/api/chat/open")) return xiaozhi_chat::open_post(req);
    if (!strcmp(req->uri, "/api/chat/clear")) return xiaozhi_chat::clear_post(req);
    return xiaozhi_chat::retry_post(req);
}
}  // namespace

bool posting_enabled() {
    const size_t length = strlen(CONFIG_TERMINAL_INBOX_PIN);
    return length >= 4 && length <= 16;
}

bool start() {
    if (s_server) return true;
    if (!s_mutex) s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return false;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;
    config.max_uri_handlers = 16;
    config.lru_purge_enable = true;
    if (httpd_start(&s_server, &config) != ESP_OK) return false;
    httpd_uri_t page = {};
    page.uri = "/";
    page.method = HTTP_GET;
    page.handler = page_get;
    httpd_uri_t post = {};
    post.uri = "/api/message";
    post.method = HTTP_POST;
    post.handler = message_post;
    httpd_uri_t music_page = {};
    music_page.uri = "/music";
    music_page.method = HTTP_GET;
    music_page.handler = music_stream::page_get;
    httpd_uri_t music_status = {};
    music_status.uri = "/api/music/status";
    music_status.method = HTTP_GET;
    music_status.handler = music_stream::status_get;
    httpd_uri_t music_settings = {};
    music_settings.uri = "/api/music/settings";
    music_settings.method = HTTP_POST;
    music_settings.handler = music_settings_post;
    httpd_uri_t lights_page = {};
    lights_page.uri = "/lights";
    lights_page.method = HTTP_GET;
    lights_page.handler = lights_control::page_get;
    httpd_uri_t lights_status = {};
    lights_status.uri = "/api/lights/status";
    lights_status.method = HTTP_GET;
    lights_status.handler = lights_control::status_get;
    httpd_uri_t lights_settings = {};
    lights_settings.uri = "/api/lights/settings";
    lights_settings.method = HTTP_POST;
    lights_settings.handler = lights_settings_post;
    httpd_uri_t lights_next = {};
    lights_next.uri = "/api/lights/next";
    lights_next.method = HTTP_POST;
    lights_next.handler = lights_next_post;
    if (httpd_register_uri_handler(s_server, &page) != ESP_OK ||
        httpd_register_uri_handler(s_server, &post) != ESP_OK ||
        httpd_register_uri_handler(s_server, &music_page) != ESP_OK ||
        httpd_register_uri_handler(s_server, &music_status) != ESP_OK ||
        httpd_register_uri_handler(s_server, &music_settings) != ESP_OK ||
        httpd_register_uri_handler(s_server, &lights_page) != ESP_OK ||
        httpd_register_uri_handler(s_server, &lights_status) != ESP_OK ||
        httpd_register_uri_handler(s_server, &lights_settings) != ESP_OK ||
        httpd_register_uri_handler(s_server, &lights_next) != ESP_OK) {
        httpd_stop(s_server);
        s_server = nullptr;
        return false;
    }
    const httpd_uri_t chat_routes[] = {
        {.uri="/chat", .method=HTTP_GET, .handler=xiaozhi_chat::page_get, .user_ctx=nullptr},
        {.uri="/api/chat/status", .method=HTTP_GET, .handler=chat_status_get, .user_ctx=nullptr},
        {.uri="/api/chat/open", .method=HTTP_POST, .handler=chat_command_post, .user_ctx=nullptr},
        {.uri="/api/chat/send", .method=HTTP_POST, .handler=chat_send_post, .user_ctx=nullptr},
        {.uri="/api/chat/retry", .method=HTTP_POST, .handler=chat_command_post, .user_ctx=nullptr},
        {.uri="/api/chat/clear", .method=HTTP_POST, .handler=chat_command_post, .user_ctx=nullptr},
        {.uri="/api/chat/page", .method=HTTP_POST, .handler=chat_page_post, .user_ctx=nullptr},
    };
    for (const auto &route : chat_routes) {
        if (httpd_register_uri_handler(s_server, &route) != ESP_OK) {
            httpd_stop(s_server); s_server = nullptr; return false;
        }
    }
    ESP_LOGI(kTag, "LAN message board started, posting %s",
             posting_enabled() ? "enabled" : "disabled until PIN configured");
    ESP_LOGI(kTag, "LIGHTS web control: http://<board-ip>/lights (uses the same PIN)");
    ESP_LOGI(kTag, "AI_CHAT experiment: http://<board-ip>/chat (48 UTF-8 bytes/question, same PIN)");
    return true;
}

int count() {
    if (!s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return 0;
    const int result = s_count;
    xSemaphoreGive(s_mutex);
    return result;
}

uint32_t generation() {
    if (!s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return 0;
    const uint32_t result = s_generation;
    xSemaphoreGive(s_mutex);
    return result;
}

bool snapshot(int age_from_newest, Message &out) {
    if (!s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    const bool found = age_from_newest >= 0 && age_from_newest < s_count;
    if (found) out = s_messages[(s_next + kCapacity - 1 - age_from_newest) % kCapacity];
    xSemaphoreGive(s_mutex);
    return found;
}
}  // namespace message_board

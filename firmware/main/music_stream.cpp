#include "music_stream.hpp"

#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/time.h>
#include <unistd.h>
#include "lwip/sockets.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace music_stream {
namespace {
constexpr char kTag[] = "music_stream";
constexpr int kPacketBytes = 29;  // SPC1, token u32 LE, sequence u32 LE, 16 bands, level.
constexpr int64_t kTimeoutMs = 1200;
SemaphoreHandle_t s_mutex = nullptr;
std::atomic<bool> s_available{false};
std::atomic<int> s_style{0};
std::atomic<int> s_gain{1};
bool s_active = false;
bool s_has_sequence = false;
uint32_t s_token = 0;
uint32_t s_sequence = 0;
uint32_t s_packets = 0;
int64_t s_last_packet_ms = 0;
uint8_t s_bands[kBands] = {};
uint8_t s_level = 0;
int s_socket = -1;

int64_t now_ms() { return esp_timer_get_time() / 1000; }
uint32_t little32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

void receiver(void *) {
    uint8_t packet[64];
    while (true) {
        const int bytes = recv(s_socket, packet, sizeof(packet), 0);
        if (bytes < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            ESP_LOGE(kTag, "UDP receive failed: errno=%d", errno);
            break;
        }
        if (bytes != kPacketBytes || memcmp(packet, "SPC1", 4) != 0) continue;
        if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) != pdTRUE) continue;
        const uint32_t token = little32(packet + 4);
        const uint32_t sequence = little32(packet + 8);
        if (s_active && token == s_token &&
            (!s_has_sequence || int32_t(sequence - s_sequence) > 0)) {
            memcpy(s_bands, packet + 12, kBands);
            s_level = packet[28];
            s_sequence = sequence;
            s_has_sequence = true;
            s_last_packet_ms = now_ms();
            ++s_packets;
        }
        xSemaphoreGive(s_mutex);
    }
    close(s_socket);
    s_socket = -1;
    s_available = false;
    vTaskDelete(nullptr);
}

constexpr char kPage[] = R"HTML(<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>音乐频谱</title>
<style>body{font:16px system-ui;max-width:650px;margin:30px auto;padding:0 16px;background:#f3f6fa;color:#17212b}main{background:white;border-radius:16px;padding:22px}canvas{width:100%;background:#122538;border-radius:10px}label{display:block;margin:14px 0 6px}select,input{box-sizing:border-box;width:100%;padding:10px;font:inherit;border:1px solid #b8c5d1;border-radius:8px}button{margin-top:16px;padding:10px 18px;background:#1769aa;color:white;border:0;border-radius:8px;font:inherit}small{color:#526170}</style></head>
<body><main><a href="/">← 留言板</a><h1>电脑音乐频谱</h1>
<p>在板子菜单中进入 MUSIC，再运行电脑发送程序。离开 MUSIC 后，电脑会自动暂停。</p>
<canvas id="plot" width="608" height="190"></canvas><p id="live">正在连接…</p>
<form id="settings"><label>显示效果</label><select id="style"><option value="0">频谱柱状图</option><option value="1">镜像频谱</option><option value="2">低／中／高频能量</option></select>
<label>灵敏度</label><select id="gain"><option value="0">0.7 倍</option><option value="1" selected>1 倍</option><option value="2">1.5 倍</option><option value="3">2 倍</option><option value="4">3 倍</option></select>
<label>设置 PIN（与留言板相同）</label><input id="pin" type="password" maxlength="16" autocomplete="off">
<button>应用设置</button></form><p id="result"></p><small>板上 K1 切换效果，K2 调节灵敏度，K3 返回。这里只传输频谱和音量，不传输或保存原始音频。</small>
<script>const q=id=>document.getElementById(id),ctx=q('plot').getContext('2d');let initialized=false;
async function update(){try{const r=await fetch('/api/music/status',{cache:'no-store'});if(!r.ok)throw Error(r.status);const s=await r.json();
q('live').textContent=!s.available?'接收服务未启动':!s.active?'板子当前在其他页面，发送已暂停':s.receiving?'正在接收，数据包：'+s.packets:'MUSIC 已打开，等待电脑发送';
if(!initialized&&s){q('style').value=s.style;q('gain').value=s.gain;initialized=true}
ctx.fillStyle='#122538';ctx.fillRect(0,0,608,190);for(let i=0;i<16;i++){const h=Math.min(160,s.bands[i]/255*160*[.7,1,1.5,2,3][s.gain]);ctx.fillStyle='hsl('+(190-i*8)+',80%,65%)';ctx.fillRect(8+i*37,178-h,27,h)}
}catch(e){q('live').textContent='连接中断：'+e.message}setTimeout(update,500)}update();
q('settings').onsubmit=async e=>{e.preventDefault();try{const r=await fetch('/api/music/settings',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded','X-Inbox-Pin':q('pin').value},body:new URLSearchParams({style:q('style').value,gain:q('gain').value})});q('result').textContent=r.ok?'设置已应用':await r.text()}catch(e){q('result').textContent=e.message}};
</script></main></body></html>)HTML";
}  // namespace

bool start() {
    if (s_available) return true;
    if (!s_mutex) s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return false;
    s_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_socket < 0) return false;
    timeval timeout = {};
    timeout.tv_usec = 200000;
    if (setsockopt(s_socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0) {
        close(s_socket);
        s_socket = -1;
        return false;
    }
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(kPort);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s_socket, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
        ESP_LOGE(kTag, "UDP bind failed: errno=%d", errno);
        close(s_socket);
        s_socket = -1;
        return false;
    }
    s_available = true;
    if (xTaskCreate(receiver, "music_udp", 3072, nullptr, 4, nullptr) != pdPASS) {
        s_available = false;
        close(s_socket);
        s_socket = -1;
        return false;
    }
    ESP_LOGI(kTag, "Spectrum receiver ready on UDP %u", kPort);
    return true;
}

void set_active(bool active) {
    if (!s_mutex) return;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) != pdTRUE) return;
    if (active != s_active) {
        s_active = active;
        s_has_sequence = false;
        s_last_packet_ms = 0;
        s_packets = 0;
        s_level = 0;
        memset(s_bands, 0, sizeof(s_bands));
        s_token = active ? esp_random() : 0;
        if (active && !s_token) s_token = 1;
        ESP_LOGI(kTag, "MUSIC %s", active ? "active" : "paused");
    }
    xSemaphoreGive(s_mutex);
}

void set_style(int style) { if (style >= 0 && style < 3) s_style = style; }
void set_gain(int gain) { if (gain >= 0 && gain < 5) s_gain = gain; }

State snapshot() {
    State state;
    state.available = s_available.load();
    state.style = s_style.load();
    state.gain = s_gain.load();
    if (!s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) != pdTRUE) return state;
    state.active = s_active;
    state.token = s_token;
    state.packets = s_packets;
    state.receiving = s_active && s_has_sequence && now_ms() - s_last_packet_ms < kTimeoutMs;
    if (state.receiving) {
        memcpy(state.bands, s_bands, kBands);
        state.level = s_level;
    }
    xSemaphoreGive(s_mutex);
    return state;
}

esp_err_t page_get(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, kPage, HTTPD_RESP_USE_STRLEN);
}

esp_err_t status_get(httpd_req_t *req) {
    const State state = snapshot();
    char response[512];
    int used = snprintf(response, sizeof(response),
        "{\"available\":%s,\"active\":%s,\"receiving\":%s,\"token\":%" PRIu32
        ",\"port\":%u,\"style\":%d,\"gain\":%d,\"packets\":%" PRIu32
        ",\"level\":%u,\"bands\":[",
        state.available ? "true" : "false", state.active ? "true" : "false",
        state.receiving ? "true" : "false", state.token, kPort, state.style,
        state.gain, state.packets, state.level);
    for (int i = 0; i < kBands; ++i)
        used += snprintf(response + used, sizeof(response) - used, "%s%u",
                         i ? "," : "", state.bands[i]);
    snprintf(response + used, sizeof(response) - used, "]}");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, response);
}

esp_err_t settings_post(httpd_req_t *req) {
    if (req->content_len <= 0 || req->content_len > 80)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid settings");
    char body[81] = {};
    int received = 0;
    while (received < req->content_len) {
        const int n = httpd_req_recv(req, body + received, req->content_len - received);
        if (n <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Incomplete body");
        received += n;
    }
    char style_value[8], gain_value[8];
    if (httpd_query_key_value(body, "style", style_value, sizeof(style_value)) != ESP_OK ||
        httpd_query_key_value(body, "gain", gain_value, sizeof(gain_value)) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing style/gain");
    char *style_end = nullptr, *gain_end = nullptr;
    const long style = strtol(style_value, &style_end, 10);
    const long gain = strtol(gain_value, &gain_end, 10);
    if (!style_value[0] || !gain_value[0] || *style_end || *gain_end ||
        style < 0 || style >= 3 || gain < 0 || gain >= 5)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid style/gain");
    set_style(static_cast<int>(style));
    set_gain(static_cast<int>(gain));
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, "OK");
}
}  // namespace music_stream

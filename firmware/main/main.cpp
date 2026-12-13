#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>

#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_chip_info.h"
#include "esp_event.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "display.hpp"
#include "message_board.hpp"
#include "music_stream.hpp"
#include "bt_remote.hpp"
#include "lights_control.hpp"
#include "xiaozhi_chat.hpp"

namespace {
constexpr char kTag[] = "desktop_terminal";
constexpr gpio_num_t kRgbPin = GPIO_NUM_17;
constexpr int64_t kDebounceMs = 35;
constexpr int64_t kInboxLongPressMs = 700;
constexpr int64_t kRenderIntervalMs = 200;
constexpr uint32_t kRmtResolutionHz = 10000000;
constexpr char kMenuLabels[][12] = {
    "CLOCK", "STOPWATCH", "WIFI", "LIGHTS", "POMODORO", "REACTION", "INBOX", "SYSTEM",
    "MUSIC", "BT_REMOTE", "AI_CHAT"
};
constexpr int kMenuCount = sizeof(kMenuLabels) / sizeof(kMenuLabels[0]);
constexpr int kMenuPageSize = 4;
constexpr int kFocusMinutes[] = {25, 1, 50};
constexpr int kBreakMinutes[] = {5, 1, 10};
constexpr int kPresetCount = sizeof(kFocusMinutes) / sizeof(kFocusMinutes[0]);

enum class Screen : uint8_t {
    Menu, Clock, Stopwatch, Wifi, Lights, Pomodoro, Reaction, Inbox, System, Music, BtRemote, AiChat
};
enum class PomoPhase : uint8_t { Focus, Break };
enum class ReactionPhase : uint8_t { Idle, Waiting, Go, Result, FalseStart };

struct PomodoroState {
    int preset = 0;  // Default: 25-minute focus, 5-minute break.
    PomoPhase phase = PomoPhase::Focus;
    bool running = false;
    int64_t remaining_ms = 25 * 60000;
    int64_t started_ms = 0;
    uint32_t completed_focus = 0;
};
struct ReactionState {
    ReactionPhase phase = ReactionPhase::Idle;
    int64_t ready_at_ms = 0;
    int64_t go_at_ms = 0;
    uint32_t last_ms = 0;
    uint32_t best_ms = 0;
};

struct Button {
    gpio_num_t pin;
    bool raw_pressed = false;
    bool stable_pressed = false;
    int64_t changed_ms = 0;
    uint32_t count = 0;
    int64_t pressed_ms = 0;
    bool inbox_pending = false;
    bool remote_pending = false;
    bool long_press_handled = false;
};
Button s_buttons[] = {{GPIO_NUM_32}, {GPIO_NUM_33}, {GPIO_NUM_4}};

struct Color {
    const char *name;
    uint8_t red, green, blue;
};
constexpr Color kColors[] = {
    {"OFF", 0, 0, 0}, {"RED", 32, 0, 0}, {"GREEN", 0, 32, 0},
    {"BLUE", 0, 0, 32}, {"YELLOW", 32, 32, 0}, {"CYAN", 0, 32, 32},
    {"PURPLE", 32, 0, 32}, {"WHITE", 20, 20, 20}
};
constexpr gpio_num_t kBaseLedPins[] = {GPIO_NUM_25, GPIO_NUM_26, GPIO_NUM_27};

Screen s_screen = Screen::Menu;
int s_menu_index = 0;
uint32_t s_lights_observed_generation = 0;
uint32_t s_lights_applied_generation = 0;
int s_led_pattern = 0;  // 0=off, 1/2/3=one LED, 4=all three.
bool s_clock_24h = true;
bool s_system_page_2 = false;
bool s_stopwatch_running = false;
int64_t s_stopwatch_saved_ms = 0;
int64_t s_stopwatch_start_ms = 0;
PomodoroState s_pomodoro;
ReactionState s_reaction;
bool s_dirty = true;
int64_t s_last_render_ms = 0;
bool s_wifi_enabled = false;
bool s_inbox_unread = false;
bool s_board_ready = false;
uint32_t s_inbox_generation = 0;
int s_inbox_age = 0;
int s_inbox_page = 0;
music_stream::State s_music_state;
float s_music_bands[music_stream::kBands] = {};
float s_music_peaks[music_stream::kBands] = {};
int64_t s_music_service_ms = -40;
bool s_music_was_active = false;
constexpr float kMusicGains[] = {0.7f, 1.0f, 1.5f, 2.0f, 3.0f};
bt_remote::State s_remote_state;
const char *s_remote_action = "NONE";
int64_t s_remote_flash_until_ms = 0;
uint8_t s_remote_flash_mask = 0;
xiaozhi_chat::State s_chat_state;
uint32_t s_chat_generation = 0, s_chat_request = 0;
int s_chat_page = 0;
std::atomic<bool> s_wifi_connected{false};
std::atomic<bool> s_sntp_started{false};
std::atomic<uint32_t> s_ip_addr{0};
rmt_channel_handle_t s_rgb_channel = nullptr;
rmt_encoder_handle_t s_rgb_encoder = nullptr;

int64_t uptime_ms() { return esp_timer_get_time() / 1000; }

const char *rgb_owner() {
    switch (s_screen) {
    case Screen::Pomodoro: return "POMODORO";
    case Screen::Reaction: return "REACTION";
    case Screen::Music: return "MUSIC";
    case Screen::BtRemote: return "BT_REMOTE";
    case Screen::AiChat: return "AI_CHAT";
    default: return "LIGHTS";
    }
}

void apply_base_led_pattern() {
    for (int i = 0; i < 3; ++i) {
        const bool on = s_led_pattern == 4 || s_led_pattern == i + 1;
        ESP_ERROR_CHECK(gpio_set_level(kBaseLedPins[i], on ? 0 : 1));
    }
}

void init_buttons_leds() {
    gpio_config_t leds = {};
    leds.pin_bit_mask = (1ULL << GPIO_NUM_25) | (1ULL << GPIO_NUM_26) |
                        (1ULL << GPIO_NUM_27);
    leds.mode = GPIO_MODE_OUTPUT;
    ESP_ERROR_CHECK(gpio_config(&leds));
    apply_base_led_pattern();

    gpio_config_t keys = {};
    keys.pin_bit_mask = (1ULL << GPIO_NUM_32) | (1ULL << GPIO_NUM_33) |
                        (1ULL << GPIO_NUM_4);
    keys.mode = GPIO_MODE_INPUT;
    keys.pull_up_en = GPIO_PULLUP_ENABLE;
    keys.pull_down_en = GPIO_PULLDOWN_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&keys));
    const int64_t now = uptime_ms();
    for (Button &button : s_buttons) {
        button.raw_pressed = gpio_get_level(button.pin) == 0;
        button.stable_pressed = button.raw_pressed;
        button.changed_ms = now;
    }
}

void write_rgb_color(const Color &color) {
    const uint8_t grb[] = {color.green, color.red, color.blue};
    rmt_transmit_config_t config = {};
    ESP_ERROR_CHECK(rmt_encoder_reset(s_rgb_encoder));
    ESP_ERROR_CHECK(rmt_transmit(s_rgb_channel, s_rgb_encoder, grb, sizeof(grb), &config));
    ESP_ERROR_CHECK(rmt_tx_wait_all_done(s_rgb_channel, 100));
    esp_rom_delay_us(80);
    lights_control::publish_output({color.red, color.green, color.blue},
                                   rgb_owner(), s_lights_applied_generation);
}

void show_rgb() {
    const auto state = lights_control::snapshot();
    const auto color = lights_control::output(state.settings);
    s_lights_applied_generation = state.generation;
    write_rgb_color({"LIGHTS", color.r, color.g, color.b});
}

void service_lights() {
    const auto state = lights_control::snapshot();
    if (state.generation == s_lights_observed_generation) return;
    s_lights_observed_generation = state.generation;
    s_dirty = true;
    // HTTP only changes settings. The single app task owns all RMT/OLED writes.
    if (s_screen != Screen::Pomodoro && s_screen != Screen::Reaction &&
        s_screen != Screen::Music && s_screen != Screen::BtRemote &&
        s_screen != Screen::AiChat) show_rgb();
}

void init_rgb() {
    rmt_tx_channel_config_t channel = {};
    channel.clk_src = RMT_CLK_SRC_DEFAULT;
    channel.gpio_num = kRgbPin;
    channel.mem_block_symbols = 64;
    channel.resolution_hz = kRmtResolutionHz;
    channel.trans_queue_depth = 1;
    ESP_ERROR_CHECK(rmt_new_tx_channel(&channel, &s_rgb_channel));
    rmt_bytes_encoder_config_t encoder = {};
    encoder.bit0.level0 = 1;
    encoder.bit0.duration0 = 3;
    encoder.bit0.level1 = 0;
    encoder.bit0.duration1 = 9;
    encoder.bit1.level0 = 1;
    encoder.bit1.duration0 = 9;
    encoder.bit1.level1 = 0;
    encoder.bit1.duration1 = 3;
    encoder.flags.msb_first = 1;
    ESP_ERROR_CHECK(rmt_new_bytes_encoder(&encoder, &s_rgb_encoder));
    ESP_ERROR_CHECK(rmt_enable(s_rgb_channel));
    show_rgb();
}

void show_base_mask(uint8_t mask) {
    for (int i = 0; i < 3; ++i) {
        ESP_ERROR_CHECK(gpio_set_level(kBaseLedPins[i], (mask & (1U << i)) ? 0 : 1));
    }
}

void apply_screen_outputs() {
    if (s_screen == Screen::Pomodoro) {
        write_rgb_color(s_pomodoro.phase == PomoPhase::Focus
                            ? kColors[1] : kColors[2]);  // Red focus, green break.
        const uint8_t stage = s_pomodoro.phase == PomoPhase::Focus ? 0x01 : 0x02;
        show_base_mask(stage | (s_pomodoro.running ? 0x04 : 0));
    } else if (s_screen == Screen::Reaction) {
        switch (s_reaction.phase) {
        case ReactionPhase::Idle:
            write_rgb_color(kColors[0]);
            show_base_mask(0);
            break;
        case ReactionPhase::Waiting:
            write_rgb_color(kColors[4]);  // Yellow: wait.
            show_base_mask(0x01);
            break;
        case ReactionPhase::Go:
            write_rgb_color(kColors[2]);  // Green: press now.
            show_base_mask(0x02);
            break;
        case ReactionPhase::Result:
            write_rgb_color(kColors[5]);
            show_base_mask(0x04);
            break;
        case ReactionPhase::FalseStart:
            write_rgb_color(kColors[1]);
            show_base_mask(0x07);
            break;
        }
    } else if (s_screen == Screen::BtRemote) {
        if (s_remote_state.ready) write_rgb_color(kColors[5]);  // Cyan: remote ready.
        else write_rgb_color(kColors[4]);  // Yellow: pairing / waiting.
        show_base_mask(uptime_ms() < s_remote_flash_until_ms ? s_remote_flash_mask : 0);
    } else if (s_screen == Screen::AiChat) {
        const auto phase = s_chat_state.phase;
        const int color = phase == xiaozhi_chat::Phase::Ready ? 2 :
            phase == xiaozhi_chat::Phase::Error ? 1 :
            phase == xiaozhi_chat::Phase::Replying ? 5 :
            phase == xiaozhi_chat::Phase::Waiting ? 6 : 4;
        write_rgb_color(kColors[color]);
        show_base_mask((s_wifi_connected ? 1 : 0) | (s_chat_state.busy ? 2 : 0) |
                       (s_chat_state.characters ? 4 : 0));
    } else if (s_screen == Screen::Music) {
        write_rgb_color(kColors[0]);
        show_base_mask(0);
    } else {
        show_rgb();
        apply_base_led_pattern();
    }
}

void service_pomodoro() {
    if (!s_pomodoro.running) return;
    const int64_t now = uptime_ms();
    if (now - s_pomodoro.started_ms < s_pomodoro.remaining_ms) return;
    if (s_pomodoro.phase == PomoPhase::Focus) {
        ++s_pomodoro.completed_focus;
        s_pomodoro.phase = PomoPhase::Break;
        s_pomodoro.remaining_ms = int64_t{kBreakMinutes[s_pomodoro.preset]} * 60000;
        ESP_LOGI(kTag, "Focus finished; break started");
    } else {
        s_pomodoro.phase = PomoPhase::Focus;
        s_pomodoro.remaining_ms = int64_t{kFocusMinutes[s_pomodoro.preset]} * 60000;
        ESP_LOGI(kTag, "Break finished; focus started");
    }
    s_pomodoro.started_ms = now;
    // Show the new phase even if the user was viewing another menu.
    s_screen = Screen::Pomodoro;
    s_dirty = true;
    apply_screen_outputs();
}

void service_reaction() {
    if (s_screen != Screen::Reaction ||
        s_reaction.phase != ReactionPhase::Waiting ||
        uptime_ms() < s_reaction.ready_at_ms) return;
    s_reaction.phase = ReactionPhase::Go;
    apply_screen_outputs();
    s_reaction.go_at_ms = uptime_ms();  // Start timing after the LED cue.
    s_dirty = true;
    ESP_LOGI(kTag, "Reaction cue: GO");
}

void service_inbox() {
    if (!s_board_ready) return;
    const uint32_t generation = message_board::generation();
    if (generation != s_inbox_generation) {
        s_inbox_generation = generation;
        s_inbox_age = 0;
        s_inbox_page = 0;
        s_inbox_unread = s_screen != Screen::Inbox;
        s_dirty = true;
    }
}

float music_group(int start, int end) {
    float value = 0;
    for (int i = start; i < end; ++i) value += s_music_bands[i];
    return value / (end - start);
}

void service_music() {
    const bool active = s_screen == Screen::Music;
    if (active != s_music_was_active) {
        music_stream::set_active(active);
        s_music_was_active = active;
        for (int i = 0; i < music_stream::kBands; ++i) {
            s_music_bands[i] = 0;
            s_music_peaks[i] = 0;
        }
        s_music_service_ms = -40;
    }
    if (!active || uptime_ms() - s_music_service_ms < 40) return;
    s_music_service_ms = uptime_ms();
    s_music_state = music_stream::snapshot();
    for (int i = 0; i < music_stream::kBands; ++i) {
        float target = s_music_state.bands[i] * kMusicGains[s_music_state.gain];
        if (target > 255) target = 255;
        s_music_bands[i] = target * 0.6f + s_music_bands[i] * 0.4f;
        s_music_peaks[i] -= 5.0f;
        if (s_music_peaks[i] < s_music_bands[i]) s_music_peaks[i] = s_music_bands[i];
        if (s_music_peaks[i] < 0) s_music_peaks[i] = 0;
    }
    const float low = music_group(0, 5), mid = music_group(5, 11), high = music_group(11, 16);
    if (s_music_state.receiving) {
        const Color color = {"MUSIC", static_cast<uint8_t>(low * 40 / 255),
                             static_cast<uint8_t>(mid * 40 / 255),
                             static_cast<uint8_t>(high * 40 / 255)};
        write_rgb_color(color);
        show_base_mask((low > 80 ? 1 : 0) | (mid > 80 ? 2 : 0) | (high > 80 ? 4 : 0));
    } else {
        write_rgb_color(kColors[0]);
        show_base_mask(0);
    }
    s_dirty = true;
}

void service_remote() {
    bt_remote::set_active(s_screen == Screen::BtRemote);
    bt_remote::service();  // Also finishes pending key releases after leaving this page.
    if (s_screen != Screen::BtRemote) return;
    const bt_remote::State state = bt_remote::snapshot();
    const bool changed = state.ready != s_remote_state.ready ||
                         state.connected != s_remote_state.connected ||
                         state.advertising != s_remote_state.advertising;
    const bool tx_changed = state.notifications != s_remote_state.notifications ||
                            state.notification_errors != s_remote_state.notification_errors;
    s_remote_state = state;
    if (tx_changed) s_dirty = true;  // Refresh counters without cancelling the LED flash.
    if (changed || (s_remote_flash_until_ms && uptime_ms() >= s_remote_flash_until_ms)) {
        s_remote_flash_until_ms = 0;
        s_dirty = true;
        apply_screen_outputs();
    }
}

void send_remote_command(bt_remote::Command command, int key_index) {
    const bool sent = bt_remote::send(command);
    s_remote_action = sent ? bt_remote::command_name(command) : "NOT READY";
    s_remote_flash_mask = sent ? (1U << key_index) : 0x07;
    s_remote_flash_until_ms = uptime_ms() + 180;
    s_dirty = true;
    apply_screen_outputs();
}

void service_chat() {
    xiaozhi_chat::set_wifi(s_wifi_connected.load());
    if (xiaozhi_chat::take_open_request()) { s_screen = Screen::AiChat; s_chat_page = 0; s_dirty = true; }
    xiaozhi_chat::set_active(s_screen == Screen::AiChat);
    xiaozhi_chat::snapshot(s_chat_state);
    if (s_chat_request != s_chat_state.request_id) { s_chat_request = s_chat_state.request_id; s_chat_page = 0; }
    const int pages = s_chat_state.characters ? (s_chat_state.characters + 23) / 24 : 1;
    const int delta = xiaozhi_chat::take_page_request();
    if (s_screen == Screen::AiChat && delta) { s_chat_page += delta; s_dirty = true; }
    if (s_chat_page < 0) s_chat_page = 0;
    if (s_chat_page >= pages) s_chat_page = pages - 1;
    xiaozhi_chat::publish_page(s_chat_page + 1, pages);
    if (s_chat_generation != s_chat_state.generation) {
        s_chat_generation = s_chat_state.generation;
        if (s_screen == Screen::AiChat) { s_dirty = true; apply_screen_outputs(); }
    }
}

void wifi_event(void *, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_connected = false;
        s_ip_addr = 0;
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const auto *event = static_cast<ip_event_got_ip_t *>(data);
        s_ip_addr = event->ip_info.ip.addr;
        s_wifi_connected = true;
        ESP_LOGI(kTag, "Wi-Fi connected, IP=" IPSTR, IP2STR(&event->ip_info.ip));
        if (!s_sntp_started.exchange(true)) {
            esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
            const esp_err_t err = esp_netif_sntp_init(&config);
            if (err != ESP_OK) {
                s_sntp_started = false;
                ESP_LOGW(kTag, "SNTP init failed: %s", esp_err_to_name(err));
            }
        }
    }
}

bool start_wifi() {
    if (CONFIG_TERMINAL_WIFI_SSID[0] == '\0') {
        ESP_LOGI(kTag, "Wi-Fi not configured; offline features remain available");
        return false;
    }
    // Never erase NVS automatically: it may contain user settings from other firmware.
    const esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err != ESP_OK) {
        ESP_LOGE(kTag, "NVS unavailable (%s); Wi-Fi disabled", esp_err_to_name(nvs_err));
        return false;
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, nullptr));
    wifi_config_t config = {};
    snprintf(reinterpret_cast<char *>(config.sta.ssid), sizeof(config.sta.ssid),
             "%s", CONFIG_TERMINAL_WIFI_SSID);
    snprintf(reinterpret_cast<char *>(config.sta.password), sizeof(config.sta.password),
             "%s", CONFIG_TERMINAL_WIFI_PASSWORD);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(kTag, "Connecting to SSID: %s", CONFIG_TERMINAL_WIFI_SSID);
    return true;
}

void handle_pomodoro_button(int index) {
    if (index == 0) {
        const int64_t now = uptime_ms();
        if (s_pomodoro.running) {
            const int64_t elapsed = now - s_pomodoro.started_ms;
            s_pomodoro.remaining_ms =
                elapsed < s_pomodoro.remaining_ms ? s_pomodoro.remaining_ms - elapsed : 1;
            s_pomodoro.running = false;
            ESP_LOGI(kTag, "Pomodoro paused");
        } else {
            s_pomodoro.started_ms = now;
            s_pomodoro.running = true;
            ESP_LOGI(kTag, "Pomodoro started");
        }
    } else {
        s_pomodoro.preset = (s_pomodoro.preset + 1) % kPresetCount;
        s_pomodoro.phase = PomoPhase::Focus;
        s_pomodoro.running = false;
        s_pomodoro.remaining_ms = int64_t{kFocusMinutes[s_pomodoro.preset]} * 60000;
        ESP_LOGI(kTag, "Pomodoro preset: focus %d min, break %d min",
                 kFocusMinutes[s_pomodoro.preset], kBreakMinutes[s_pomodoro.preset]);
    }
    apply_screen_outputs();
}

void handle_reaction_button(int index) {
    if (s_reaction.phase == ReactionPhase::Waiting) {
        s_reaction.phase = ReactionPhase::FalseStart;
        ESP_LOGI(kTag, "Reaction: too early");
    } else if (index == 0 && s_reaction.phase == ReactionPhase::Go) {
        s_reaction.last_ms = static_cast<uint32_t>(uptime_ms() - s_reaction.go_at_ms);
        if (s_reaction.best_ms == 0 || s_reaction.last_ms < s_reaction.best_ms)
            s_reaction.best_ms = s_reaction.last_ms;
        s_reaction.phase = ReactionPhase::Result;
        ESP_LOGI(kTag, "Reaction: %" PRIu32 " ms, best %" PRIu32 " ms",
                 s_reaction.last_ms, s_reaction.best_ms);
    } else if (index == 0) {
        s_reaction.phase = ReactionPhase::Waiting;
        s_reaction.ready_at_ms = uptime_ms() + 1800 + esp_random() % 2401;
        ESP_LOGI(kTag, "Reaction: wait for green");
    } else if (s_reaction.phase != ReactionPhase::Go) {
        s_reaction.best_ms = 0;
        s_reaction.last_ms = 0;
        s_reaction.phase = ReactionPhase::Idle;
        ESP_LOGI(kTag, "Reaction record cleared");
    }
    apply_screen_outputs();
}

void on_button_press(int index) {
    s_dirty = true;
    ESP_LOGI(kTag, "KEY%d GPIO%d press #%" PRIu32, index + 1,
             s_buttons[index].pin, s_buttons[index].count);
    if (s_screen == Screen::Menu) {
        if (index == 0) s_menu_index = (s_menu_index + kMenuCount - 1) % kMenuCount;
        else if (index == 1) s_menu_index = (s_menu_index + 1) % kMenuCount;
        else {
            s_screen = static_cast<Screen>(s_menu_index + 1);
            if (s_screen == Screen::Reaction) s_reaction.phase = ReactionPhase::Idle;
            if (s_screen == Screen::Inbox) {
                s_inbox_unread = false;
                s_inbox_page = 0;
            }
            if (s_screen == Screen::BtRemote) {
                bt_remote::set_active(true);
                bt_remote::start();
                s_remote_state = bt_remote::snapshot();
                s_remote_action = "NONE";
                s_remote_flash_until_ms = 0;
            }
            apply_screen_outputs();
        }
        return;
    }
    if (s_screen == Screen::BtRemote) {
        constexpr bt_remote::Command commands[] = {bt_remote::Command::Previous,
            bt_remote::Command::PlayPause, bt_remote::Command::Next};
        send_remote_command(commands[index], index);
        return;
    }
    if (index == 2) {
        s_screen = Screen::Menu;
        if (s_reaction.phase == ReactionPhase::Waiting ||
            s_reaction.phase == ReactionPhase::Go)
            s_reaction.phase = ReactionPhase::Idle;
        apply_screen_outputs();
        return;
    }
    switch (s_screen) {
    case Screen::Clock:
        if (index == 0) s_clock_24h = !s_clock_24h;
        break;
    case Screen::Stopwatch:
        if (index == 0) {
            if (s_stopwatch_running) {
                s_stopwatch_saved_ms += uptime_ms() - s_stopwatch_start_ms;
                s_stopwatch_running = false;
            } else {
                s_stopwatch_start_ms = uptime_ms();
                s_stopwatch_running = true;
            }
        } else {
            s_stopwatch_running = false;
            s_stopwatch_saved_ms = 0;
        }
        break;
    case Screen::Wifi:
        if (index == 0 && s_wifi_enabled && !s_wifi_connected) {
            esp_wifi_connect();
            ESP_LOGI(kTag, "Manual Wi-Fi reconnect requested");
        }
        break;
    case Screen::Lights:
        if (index == 0) {
            lights_control::next_color(true);
            show_rgb();
            const auto state = lights_control::snapshot();
            ESP_LOGI(kTag, "LIGHTS RGB=%s #%02X%02X%02X, brightness=%u%%",
                     lights_control::color_name(state.settings), state.settings.r,
                     state.settings.g, state.settings.b, state.settings.brightness);
        } else {
            s_led_pattern = (s_led_pattern + 1) % 5;
            apply_base_led_pattern();
            ESP_LOGI(kTag, "Base LEDs pattern=%d", s_led_pattern);
        }
        break;
    case Screen::Pomodoro:
        handle_pomodoro_button(index);
        break;
    case Screen::Reaction:
        handle_reaction_button(index);
        break;
    case Screen::Inbox: {
        message_board::Message message = {};
        if (!message_board::snapshot(s_inbox_age, message)) break;
        const int pages = (message.characters + 23) / 24;
        if (index == 0 && s_inbox_page > 0) --s_inbox_page;
        if (index == 1 && s_inbox_page + 1 < pages) ++s_inbox_page;
        ESP_LOGI(kTag, "Inbox page %d/%d", s_inbox_page + 1, pages);
        break;
    }
    case Screen::System:
        s_system_page_2 = !s_system_page_2;
        break;
    case Screen::Music: {
        const music_stream::State state = music_stream::snapshot();
        if (index == 0) music_stream::set_style((state.style + 1) % 3);
        else music_stream::set_gain((state.gain + 1) % 5);
        ESP_LOGI(kTag, "MUSIC %s changed", index == 0 ? "style" : "gain");
        break;
    }
    case Screen::AiChat: {
        const int pages = s_chat_state.characters ? (s_chat_state.characters + 23) / 24 : 1;
        if (index == 0 && s_chat_page > 0) --s_chat_page;
        if (index == 1 && s_chat_page + 1 < pages) ++s_chat_page;
        ESP_LOGI(kTag, "AI_CHAT OLED page %d/%d", s_chat_page + 1, pages);
        break;
    }
    case Screen::Menu:
    case Screen::BtRemote:
        break;
    }
}

void on_inbox_long_press(int index) {
    const int messages = message_board::count();
    if (index == 0 && s_inbox_age + 1 < messages) ++s_inbox_age;
    if (index == 1 && s_inbox_age > 0) --s_inbox_age;
    s_inbox_page = 0;
    s_dirty = true;
    ESP_LOGI(kTag, "Inbox message %d/%d (KEY%d long press)",
             messages ? s_inbox_age + 1 : 0, messages, index + 1);
}

void on_remote_long_press(int index) {
    if (index == 2) {
        s_screen = Screen::Menu;
        s_dirty = true;
        apply_screen_outputs();
    } else {
        send_remote_command(index == 0 ? bt_remote::Command::VolumeDown :
                            bt_remote::Command::VolumeUp, index);
    }
}

void poll_buttons() {
    const int64_t now = uptime_ms();
    for (int i = 0; i < 3; ++i) {
        Button &button = s_buttons[i];
        const bool pressed = gpio_get_level(button.pin) == 0;
        if (pressed != button.raw_pressed) {
            button.raw_pressed = pressed;
            button.changed_ms = now;
        }
        if (pressed != button.stable_pressed && now - button.changed_ms >= kDebounceMs) {
            button.stable_pressed = pressed;
            if (pressed) {
                ++button.count;
                button.pressed_ms = now;
                button.long_press_handled = false;
                // Inbox and BT_REMOTE distinguish short/long presses; all other
                // screens retain their immediate response on the press edge.
                button.inbox_pending = s_screen == Screen::Inbox && i < 2;
                button.remote_pending = s_screen == Screen::BtRemote;
                if (!button.inbox_pending && !button.remote_pending) on_button_press(i);
            } else {
                if (button.inbox_pending && !button.long_press_handled &&
                    s_screen == Screen::Inbox) {
                    if (now - button.pressed_ms >= kInboxLongPressMs)
                        on_inbox_long_press(i);
                    else
                        on_button_press(i);
                }
                if (button.remote_pending && !button.long_press_handled &&
                    s_screen == Screen::BtRemote) {
                    if (now - button.pressed_ms >= kInboxLongPressMs)
                        on_remote_long_press(i);
                    else
                        on_button_press(i);
                }
                button.inbox_pending = false;
                button.remote_pending = false;
            }
        }
        if (button.inbox_pending && !button.long_press_handled &&
            button.stable_pressed && button.raw_pressed &&
            now - button.pressed_ms >= kInboxLongPressMs) {
            button.long_press_handled = true;
            if (s_screen == Screen::Inbox) on_inbox_long_press(i);
        }
        if (button.remote_pending && !button.long_press_handled &&
            button.stable_pressed && button.raw_pressed &&
            now - button.pressed_ms >= kInboxLongPressMs) {
            button.long_press_handled = true;
            if (s_screen == Screen::BtRemote) on_remote_long_press(i);
        }
    }
}

void title(const char *name) {
    display::text(2, 2, name);
    display::hline(11);
}

void render_menu() {
    const int page_start = (s_menu_index / kMenuPageSize) * kMenuPageSize;
    char heading[24];
    snprintf(heading, sizeof(heading), "DESKTOP %d/%d", page_start / kMenuPageSize + 1,
             (kMenuCount + kMenuPageSize - 1) / kMenuPageSize);
    title(heading);
    if (s_inbox_unread) display::text(102, 2, "NEW");
    for (int row = 0; row < kMenuPageSize; ++row) {
        const int item = page_start + row;
        if (item >= kMenuCount) break;
        if (item == s_menu_index) display::text(2, 15 + row * 10, ">");
        display::text(13, 15 + row * 10, kMenuLabels[item]);
    }
    display::text(2, 55, "K1 UP K2 DN K3 OK");
}

void render_clock() {
    title("CLOCK");
    const time_t epoch = time(nullptr);
    if (epoch > 1704067200) {
        struct tm local = {};
        localtime_r(&epoch, &local);
        char date[16], clock[16];
        strftime(date, sizeof(date), "%Y-%m-%d", &local);
        strftime(clock, sizeof(clock), s_clock_24h ? "%H:%M:%S" : "%I:%M:%S", &local);
        display::text(20, 16, date);
        display::text(16, 29, clock, 2);
        if (!s_clock_24h) display::text(104, 35, local.tm_hour < 12 ? "AM" : "PM");
    } else {
        display::text(20, 18, "NTP WAITING");
        display::text(16, 31, "--:--:--", 2);
    }
    display::text(2, 49, s_wifi_connected ? "WIFI CONNECTED" : "WIFI OFFLINE");
    display::text(2, 57, "K1 12/24 K3 BACK");
}

void render_stopwatch() {
    title("STOPWATCH");
    int64_t elapsed = s_stopwatch_saved_ms;
    if (s_stopwatch_running) elapsed += uptime_ms() - s_stopwatch_start_ms;
    const uint64_t deciseconds = static_cast<uint64_t>(elapsed / 100);
    char value[20];
    snprintf(value, sizeof(value), "%02" PRIu64 ":%02" PRIu64 ".%" PRIu64,
             (deciseconds / 600) % 100, (deciseconds / 10) % 60, deciseconds % 10);
    display::text(16, 21, value, 2);
    display::text(2, 44, s_stopwatch_running ? "RUNNING" : "PAUSED");
    display::text(2, 55, "K1 GO/STOP K2 CLR");
}

void render_wifi() {
    title("WIFI");
    char line[32];
    if (!s_wifi_enabled) {
        display::text(2, 17, "NOT CONFIGURED");
        display::text(2, 29, "SET SSID IN CONFIG");
    } else {
        snprintf(line, sizeof(line), "SSID:%.15s", CONFIG_TERMINAL_WIFI_SSID);
        display::text(2, 15, line);
        if (s_wifi_connected) {
            esp_ip4_addr_t addr = {};
            addr.addr = s_ip_addr.load();
            snprintf(line, sizeof(line), "IP:" IPSTR, IP2STR(&addr));
            display::text(2, 26, line);
            wifi_ap_record_t ap = {};
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                snprintf(line, sizeof(line), "RSSI:%d DBM", ap.rssi);
                display::text(2, 37, line);
            }
        } else {
            display::text(2, 27, "CONNECTING...");
        }
    }
    display::text(2, 55, "K1 RETRY K3 BACK");
}

void render_lights() {
    title("LIGHTS");
    char line[28];
    const auto settings = lights_control::snapshot().settings;
    snprintf(line, sizeof(line), "%s #%02X%02X%02X", settings.on ? "ON" : "OFF",
             settings.r, settings.g, settings.b);
    display::text(2, 14, line);
    snprintf(line, sizeof(line), "R%03u G%03u B%03u", settings.r, settings.g, settings.b);
    display::text(2, 24, line);
    const char *patterns[] = {"OFF", "LED1", "LED2", "LED3", "ALL"};
    snprintf(line, sizeof(line), "BRT:%u%% LED:%s", settings.brightness, patterns[s_led_pattern]);
    display::text(2, 34, line);
    display::text(2, 44, "WEB: /lights");
    display::text(2, 55, "K1RGB K2LED K3BACK");
}

void render_pomodoro() {
    title("POMODORO");
    char line[30];
    snprintf(line, sizeof(line), "%s %d/%d MIN",
             s_pomodoro.phase == PomoPhase::Focus ? "FOCUS" : "BREAK",
             kFocusMinutes[s_pomodoro.preset], kBreakMinutes[s_pomodoro.preset]);
    display::text(2, 16, line);
    display::text(101, 16, s_pomodoro.running ? "RUN" : "STOP");
    int64_t remaining = s_pomodoro.remaining_ms;
    if (s_pomodoro.running) remaining -= uptime_ms() - s_pomodoro.started_ms;
    if (remaining < 0) remaining = 0;
    const int64_t seconds = (remaining + 999) / 1000;
    snprintf(line, sizeof(line), "%02" PRId64 ":%02" PRId64,
             seconds / 60, seconds % 60);
    display::text(28, 28, line, 2);
    snprintf(line, sizeof(line), "DONE:%" PRIu32, s_pomodoro.completed_focus);
    display::text(2, 45, line);
    display::text(2, 56, "K1 RUN K2 SET K3 BK");
}

void render_reaction() {
    title("REACTION");
    char line[30];
    switch (s_reaction.phase) {
    case ReactionPhase::Idle:
        display::text(2, 17, "TEST YOUR REFLEX");
        display::text(2, 29, "K1 START");
        break;
    case ReactionPhase::Waiting:
        display::text(9, 19, "WAIT FOR GREEN");
        display::text(23, 36, "DONT PRESS");
        break;
    case ReactionPhase::Go:
        display::text(37, 19, "GO", 3);
        display::text(23, 47, "K1 PRESS NOW");
        break;
    case ReactionPhase::Result:
        snprintf(line, sizeof(line), "LAST:%" PRIu32 " MS", s_reaction.last_ms);
        display::text(2, 16, line);
        display::text(2, 42, "K1 AGAIN");
        break;
    case ReactionPhase::FalseStart:
        display::text(21, 20, "TOO EARLY");
        display::text(23, 36, "K1 AGAIN");
        break;
    }
    if (s_reaction.best_ms) {
        snprintf(line, sizeof(line), "BEST:%" PRIu32 " MS", s_reaction.best_ms);
        display::text(2, s_reaction.phase == ReactionPhase::Result ? 29 : 45, line);
    }
    if (s_reaction.phase != ReactionPhase::Go)
        display::text(2, 56, "K2 CLR K3 BACK");
}

void render_inbox() {
    const int messages = message_board::count();
    if (!messages) {
        title("INBOX 0/5");
        display::text(2, 17, s_board_ready ? "NO MESSAGES" : "WIFI NOT SET");
        if (!message_board::posting_enabled())
            display::text(2, 31, "SET PIN IN SDKCFG");
        else if (s_wifi_connected) {
            esp_ip4_addr_t addr = {};
            addr.addr = s_ip_addr.load();
            char line[28];
            snprintf(line, sizeof(line), "IP:" IPSTR, IP2STR(&addr));
            display::text(2, 31, line);
        } else display::text(2, 31, "WAIT FOR WIFI");
        display::text(2, 55, "K3 BACK");
        return;
    }
    if (s_inbox_age >= messages) s_inbox_age = messages - 1;
    message_board::Message message = {};
    if (!message_board::snapshot(s_inbox_age, message)) return;
    const int pages = (message.characters + 23) / 24;
    if (s_inbox_page >= pages) s_inbox_page = 0;
    char heading[64];
    snprintf(heading, sizeof(heading), "MSG %d/%d P%d/%d",
             s_inbox_age + 1, messages, s_inbox_page + 1, pages);
    title(heading);
    display::message_page(message.text, static_cast<size_t>(s_inbox_page) * 24);
}

void render_system() {
    title("SYSTEM");
    char line[30];
    if (!s_system_page_2) {
        esp_chip_info_t chip = {};
        esp_chip_info(&chip);
        snprintf(line, sizeof(line), "ESP32 CORES:%d", chip.cores);
        display::text(2, 14, line);
        uint32_t flash_size = 0;
        if (esp_flash_get_size(nullptr, &flash_size) == ESP_OK) {
            snprintf(line, sizeof(line), "FLASH:%" PRIu32 "MB", flash_size / (1024 * 1024));
            display::text(2, 24, line);
        }
        snprintf(line, sizeof(line), "HEAP:%" PRIu32 "KB", esp_get_free_heap_size() / 1024);
        display::text(2, 34, line);
        snprintf(line, sizeof(line), "UP:%" PRId64 " MIN", uptime_ms() / 60000);
        display::text(2, 44, line);
    } else {
        for (int i = 0; i < 3; ++i) {
            snprintf(line, sizeof(line), "KEY%d:%" PRIu32, i + 1, s_buttons[i].count);
            display::text(2, 15 + i * 11, line);
        }
        display::text(2, 48, "RGB:GPIO17");
    }
    display::text(2, 56, "K1/2 PAGE K3 BACK");
}

void render_music() {
    const char *styles[] = {"BARS", "MIRROR", "LEVEL"};
    const char *gains[] = {".7", "1", "1.5", "2", "3"};
    char heading[32];
    snprintf(heading, sizeof(heading), "MUSIC %s X%s",
             styles[s_music_state.style], gains[s_music_state.gain]);
    title(heading);
    if (!s_music_state.receiving) {
        display::text(2, 17, s_wifi_connected ? "WAIT FOR PC AUDIO" : "WIFI OFFLINE");
        display::text(2, 30, s_music_state.available ? "RUN PC SENDER" : "UDP NOT AVAILABLE");
        display::text(2, 42, "PORT:4210");
    } else if (s_music_state.style == 2) {
        const char *labels[] = {"LOW", "MID", "HIGH"};
        const float groups[] = {music_group(0, 5), music_group(5, 11), music_group(11, 16)};
        for (int i = 0; i < 3; ++i) {
            const int height = static_cast<int>(groups[i] * 28 / 255);
            display::text(5 + i * 41, 15, labels[i]);
            display::rect(5 + i * 41, 51 - height, 32, height);
        }
    } else {
        for (int i = 0; i < music_stream::kBands; ++i) {
            const int height = static_cast<int>(s_music_bands[i] *
                (s_music_state.style == 1 ? 18 : 36) / 255);
            if (s_music_state.style == 1) display::rect(i * 8 + 1, 33 - height, 6, height * 2);
            else {
                display::rect(i * 8 + 1, 51 - height, 6, height);
                const int peak = static_cast<int>(s_music_peaks[i] * 36 / 255);
                if (peak > 0) display::rect(i * 8 + 1, 51 - peak, 6, 1);
            }
        }
        if (s_music_state.style == 1) display::hline(33);
    }
    display::text(2, 56, "K1MODE K2GAIN K3BK");
}

void render_remote() {
    title("BT MUSIC REMOTE");
    if (s_remote_state.error) {
        char error[28];
        snprintf(error, sizeof(error), "BT ERROR:0X%X", s_remote_state.error);
        display::text(2, 15, error);
        display::text(2, 26, "CHECK SERIAL LOG");
    } else {
        display::text(2, 15, s_remote_state.ready ? "READY:CONNECTED" :
            s_remote_state.connected ? "LINK:PAIRING..." : "PAIR IN BT SETTINGS");
        char tx[32];
        snprintf(tx, sizeof(tx), "TX:%" PRIu32 " FAIL:%" PRIu32,
                 s_remote_state.notifications, s_remote_state.notification_errors);
        display::text(2, 25, tx);
    }
    display::text(2, 35, s_remote_action);
    display::text(2, 45, "K1PRE K2PLAY K3NEXT");
    display::text(2, 55, "HOLD:-VOL +VOL BACK");
}

void render_chat() {
    char line[36];
    if (s_chat_state.answer[0]) {
        const int pages = (s_chat_state.characters + 23) / 24;
        snprintf(line, sizeof(line), "AI %s P%d/%d", s_chat_state.busy ? "..." : "CHAT", s_chat_page + 1, pages);
        title(line);
        display::message_page(s_chat_state.answer, static_cast<size_t>(s_chat_page) * 24);
        return;
    }
    title("AI_CHAT EXPERIMENT");
    if (s_chat_state.code[0]) {
        display::text(2, 15, "ADD AT XIAOZHI.ME");
        display::text(20, 30, s_chat_state.code, 2);
    } else {
        display::text(2, 15, xiaozhi_chat::phase_name(s_chat_state.phase));
        esp_ip4_addr_t ip{}; ip.addr = s_ip_addr.load();
        snprintf(line, sizeof(line), IPSTR, IP2STR(&ip));
        display::text(2, 26, s_wifi_connected ? line : "WAIT FOR WIFI");
        display::text(2, 37, "WEB: /CHAT");
        display::text(2, 46, "MAX 48 UTF8 BYTES");
    }
    display::text(2, 56, "K1PRE K2NEXT K3BK");
}

void render() {
    if (!display::ready()) return;
    display::clear();
    switch (s_screen) {
    case Screen::Menu: render_menu(); break;
    case Screen::Clock: render_clock(); break;
    case Screen::Stopwatch: render_stopwatch(); break;
    case Screen::Wifi: render_wifi(); break;
    case Screen::Lights: render_lights(); break;
    case Screen::Pomodoro: render_pomodoro(); break;
    case Screen::Reaction: render_reaction(); break;
    case Screen::Inbox: render_inbox(); break;
    case Screen::System: render_system(); break;
    case Screen::Music: render_music(); break;
    case Screen::BtRemote: render_remote(); break;
    case Screen::AiChat: render_chat(); break;
    }
    display::present();
    s_last_render_ms = uptime_ms();
    s_dirty = false;
}
}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(kTag, "ESP32 desktop terminal starting");
    init_buttons_leds();
    init_rgb();
    if (!display::begin()) ESP_LOGW(kTag, "OLED not found; retry every 3 s");
    setenv("TZ", "CST-8", 1);
    tzset();
    s_wifi_enabled = start_wifi();
    if (!xiaozhi_chat::start()) ESP_LOGE(kTag, "AI_CHAT service failed to start; other features remain available");
    if (s_wifi_enabled) {
        if (!music_stream::start()) ESP_LOGE(kTag, "Music receiver failed to start");
        s_board_ready = message_board::start();
        if (!s_board_ready) ESP_LOGE(kTag, "Message board HTTP server failed to start");
    }
    ESP_LOGI(kTag, "MENU: KEY1 up, KEY2 down, KEY3 enter; APP: KEY3 back");
    while (true) {
        service_pomodoro();
        service_reaction();
        service_inbox();
        service_chat();
        poll_buttons();
        service_lights();
        service_remote();
        service_music();
        display::service();
        const int64_t render_interval = s_screen == Screen::Music ? 40 : kRenderIntervalMs;
        if (s_dirty || uptime_ms() - s_last_render_ms >= render_interval) render();
        vTaskDelay(s_screen == Screen::Music ? 1 : pdMS_TO_TICKS(10));
    }
}

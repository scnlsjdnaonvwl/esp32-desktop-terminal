#include "display.hpp"

#include <cstdint>
#include <cstring>
#include <initializer_list>

extern "C" const uint8_t _binary_han16_bin_start[];
extern "C" const uint8_t _binary_han16_bin_end[];

#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace display {
namespace {
constexpr char kTag[] = "display";
constexpr int kWidth = 128;
constexpr int kPages = 8;
constexpr int64_t kRetryMs = 3000;
struct Glyph {
    char letter;
    uint8_t rows[7];
};
constexpr Glyph kFont[] = {
    {' ', {0, 0, 0, 0, 0, 0, 0}},
    {'-', {0, 0, 0, 0x1F, 0, 0, 0}},
    {'.', {0, 0, 0, 0, 0, 0x0C, 0x0C}},
    {':', {0, 0x0C, 0x0C, 0, 0x0C, 0x0C, 0}},
    {'/', {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}},
    {'+', {0, 0x04, 0x04, 0x1F, 0x04, 0x04, 0}},
    {'=', {0, 0x1F, 0, 0x1F, 0, 0, 0}},
    {'?', {0x0E, 0x11, 0x01, 0x02, 0x04, 0, 0x04}},
    {'>', {0x10, 0x08, 0x04, 0x02, 0x04, 0x08, 0x10}},
    {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
    {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
    {'3', {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
    {'5', {0x1F, 0x10, 0x10, 0x1E, 0x01, 0x01, 0x1E}},
    {'6', {0x0E, 0x10, 0x10, 0x1E, 0x11, 0x11, 0x0E}},
    {'7', {0x1F, 0x01, 0x02, 0x04, 0x04, 0x04, 0x04}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
    {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x0E}},
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0F, 0x10, 0x10, 0x10, 0x10, 0x10, 0x0F}},
    {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
    {'G', {0x0F, 0x10, 0x10, 0x17, 0x11, 0x11, 0x0F}},
    {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'I', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x1F}},
    {'J', {0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C}},
    {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
    {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}},
    {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
    {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
    {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
};

uint8_t s_framebuffer[kWidth * kPages] = {};
uint8_t s_transmit_buffer[kWidth * kPages] = {};
bool s_present_pending = false;
i2c_master_bus_handle_t s_bus = nullptr;
i2c_master_dev_handle_t s_device = nullptr;
bool s_ready = false;
uint8_t s_next_page = kPages;
int64_t s_last_probe_ms = -kRetryMs;

int64_t uptime_ms() { return esp_timer_get_time() / 1000; }

bool commands(const uint8_t *values, size_t count) {
    if (!s_device || count > 31) return false;
    uint8_t packet[32] = {0x00};
    memcpy(packet + 1, values, count);
    return i2c_master_transmit(s_device, packet, count + 1, 100) == ESP_OK;
}

bool send_page(uint8_t page) {
    const uint8_t position[] = {static_cast<uint8_t>(0xB0 | page), 0x00, 0x10};
    if (!commands(position, sizeof(position))) return false;
    for (int x = 0; x < kWidth; x += 16) {
        uint8_t packet[17] = {0x40};
        memcpy(packet + 1, s_transmit_buffer + page * kWidth + x, 16);
        if (i2c_master_transmit(s_device, packet, sizeof(packet), 100) != ESP_OK) return false;
    }
    return true;
}

void pixel(int x, int y) {
    if (x < 0 || x >= kWidth || y < 0 || y >= 64) return;
    s_framebuffer[x + (y / 8) * kWidth] |= static_cast<uint8_t>(1U << (y % 8));
}

void disconnect() {
    s_ready = false;
    if (s_device) {
        i2c_master_bus_rm_device(s_device);
        s_device = nullptr;
    }
    s_last_probe_ms = uptime_ms();
    ESP_LOGW(kTag, "OLED unavailable; retrying");
}

uint16_t little16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | (uint16_t(p[1]) << 8));
}

uint32_t next_utf8(const char *&p) {
    const uint8_t a = static_cast<uint8_t>(*p++);
    if (a < 0x80) return a;
    int trailing = a >= 0xF0 ? 3 : a >= 0xE0 ? 2 : a >= 0xC2 ? 1 : 0;
    if (!trailing) return 0xFFFD;
    uint32_t code = a & ((1U << (6 - trailing)) - 1);
    for (int i = 0; i < trailing; ++i) {
        if (!*p || (static_cast<uint8_t>(*p) & 0xC0) != 0x80) return 0xFFFD;
        code = (code << 6) | (static_cast<uint8_t>(*p++) & 0x3F);
    }
    return code;
}

const uint8_t *find_han_glyph(uint32_t code) {
    const uint8_t *base = _binary_han16_bin_start;
    const size_t length = _binary_han16_bin_end - base;
    if (length < 6 || memcmp(base, "H16F", 4) != 0 || code > 0xFFFF) return nullptr;
    const uint16_t count = little16(base + 4);
    if (length < 6U + size_t(count) * 34U) return nullptr;
    const uint8_t *index = base + 6;
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (little16(index + mid * 2) < code) lo = mid + 1;
        else hi = mid;
    }
    if (lo == count || little16(index + lo * 2) != code) return nullptr;
    return index + size_t(count) * 2 + lo * 32;
}

void draw_han_cell(int x, int y, uint32_t code) {
    if (code == ' ') return;
    const uint8_t *glyph = find_han_glyph(code);
    for (int row = 0; row < 16; ++row) {
        const uint16_t bits = glyph ? (uint16_t(glyph[row * 2]) << 8) | glyph[row * 2 + 1]
                                    : (row == 0 || row == 15 ? 0xFFFF : 0x8001);
        for (int col = 0; col < 16; ++col)
            if (bits & (0x8000U >> col)) pixel(x + col, y + row);
    }
}
}  // namespace

bool ready() { return s_ready; }

bool begin() {
    s_last_probe_ms = uptime_ms();
    if (!s_bus) {
        i2c_master_bus_config_t bus = {};
        bus.i2c_port = I2C_NUM_0;
        bus.sda_io_num = GPIO_NUM_21;
        bus.scl_io_num = GPIO_NUM_22;
        bus.clk_source = I2C_CLK_SRC_DEFAULT;
        bus.glitch_ignore_cnt = 7;
        bus.flags.enable_internal_pullup = true;
        if (i2c_new_master_bus(&bus, &s_bus) != ESP_OK) return false;
    }
    uint8_t address = 0;
    for (uint8_t candidate : {0x3C, 0x3D}) {
        if (i2c_master_probe(s_bus, candidate, 50) == ESP_OK) {
            address = candidate;
            break;
        }
    }
    if (!address) return false;
    i2c_device_config_t dev = {};
    dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev.device_address = address;
    dev.scl_speed_hz = 100000;
    if (i2c_master_bus_add_device(s_bus, &dev, &s_device) != ESP_OK) return false;
    const uint8_t init[] = {
        0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40,
        0xA1, 0xC8, 0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1,
        0xDB, 0x30, 0xA4, 0xA6, 0x8D, 0x14, 0x20, 0x02, 0xAF
    };
    if (!commands(init, sizeof(init))) {
        disconnect();
        return false;
    }
    s_ready = true;
    clear();
    present();
    ESP_LOGI(kTag, "OLED at 0x%02X, SDA=21 SCL=22", address);
    return true;
}

void clear() { memset(s_framebuffer, 0, sizeof(s_framebuffer)); }

void text(int x, int y, const char *value, int scale) {
    if (!value || scale < 1) return;
    while (*value && x < kWidth) {
        char ch = *value++;
        if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
        const Glyph *glyph = nullptr;
        for (const Glyph &item : kFont) {
            if (item.letter == ch) { glyph = &item; break; }
        }
        if (glyph) {
            for (int row = 0; row < 7; ++row) {
                for (int col = 0; col < 5; ++col) {
                    if ((glyph->rows[row] & (0x10 >> col)) == 0) continue;
                    for (int dy = 0; dy < scale; ++dy) {
                        for (int dx = 0; dx < scale; ++dx) {
                            pixel(x + col * scale + dx, y + row * scale + dy);
                        }
                    }
                }
            }
        }
        x += 6 * scale;
    }
}

void message_page(const char *utf8, size_t first_character) {
    if (!utf8) return;
    const char *p = utf8;
    size_t position = 0;
    while (*p && position < first_character + 24) {
        const uint32_t code = next_utf8(p);
        if (position >= first_character) {
            const size_t cell = position - first_character;
            draw_han_cell(static_cast<int>(cell % 8) * 16,
                          14 + static_cast<int>(cell / 8) * 16, code);
        }
        ++position;
    }
}

void hline(int y) {
    for (int x = 0; x < kWidth; ++x) pixel(x, y);
}

void rect(int x, int y, int width, int height) {
    for (int row = 0; row < height; ++row)
        for (int col = 0; col < width; ++col) pixel(x + col, y + row);
}

void present() {
    if (!s_ready) return;
    if (s_next_page < kPages) {
        s_present_pending = true;
        return;
    }
    memcpy(s_transmit_buffer, s_framebuffer, sizeof(s_framebuffer));
    s_present_pending = false;
    s_next_page = 0;
}

void service() {
    if (!s_ready) {
        if (uptime_ms() - s_last_probe_ms >= kRetryMs) begin();
        return;
    }
    if (s_next_page < kPages) {
        if (!send_page(s_next_page)) disconnect();
        else {
            ++s_next_page;
            if (s_next_page == kPages && s_present_pending) {
                memcpy(s_transmit_buffer, s_framebuffer, sizeof(s_framebuffer));
                s_present_pending = false;
                s_next_page = 0;
            }
        }
    }
}
}  // namespace display

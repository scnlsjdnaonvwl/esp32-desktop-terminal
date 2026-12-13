#pragma once

#include <cstdint>
#include <cstring>

namespace lights_control {
struct Settings {
    bool on = false;
    uint8_t r = 255, g = 255, b = 255;
    uint8_t brightness = 13;  // Close to the previous 32/255 palette intensity.
};
struct Output { uint8_t r = 0, g = 0, b = 0; };
struct Preset { const char *name; uint8_t r, g, b; };
constexpr Preset kPresets[] = {
    {"RED", 255, 0, 0}, {"GREEN", 0, 255, 0}, {"BLUE", 0, 0, 255},
    {"YELLOW", 255, 255, 0}, {"CYAN", 0, 255, 255},
    {"PURPLE", 255, 0, 255}, {"WHITE", 255, 255, 255}
};
constexpr int kPresetCount = sizeof(kPresets) / sizeof(kPresets[0]);

constexpr uint8_t scale(uint8_t channel, uint8_t brightness) {
    return static_cast<uint8_t>((uint32_t{channel} * brightness + 50) / 100);
}
constexpr Output output(const Settings &settings) {
    return settings.on ? Output{scale(settings.r, settings.brightness),
                                scale(settings.g, settings.brightness),
                                scale(settings.b, settings.brightness)} : Output{};
}
inline int preset_index(const Settings &settings) {
    for (int i = 0; i < kPresetCount; ++i)
        if (settings.r == kPresets[i].r && settings.g == kPresets[i].g &&
            settings.b == kPresets[i].b) return i;
    return -1;
}
inline const char *color_name(const Settings &settings) {
    if (!settings.on) return "OFF";
    const int index = preset_index(settings);
    return index < 0 ? "CUSTOM" : kPresets[index].name;
}
inline Settings next_preset(Settings settings) {
    const int next = settings.on ? preset_index(settings) + 1 : 0;
    if (next == kPresetCount) {
        settings.on = false;  // Retain color and brightness while switched off.
    } else {
        settings.on = true;
        settings.r = kPresets[next].r;
        settings.g = kPresets[next].g;
        settings.b = kPresets[next].b;
    }
    return settings;
}

inline void skip_space(const char *&cursor) {
    while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n') ++cursor;
}
// Strict, bounded five-field JSON schema. No allocation or third-party parser.
// Only commit a candidate after the entire object has passed validation.
inline bool parse_settings(const char *body, Settings &settings) {
    if (!body) return false;
    const char *p = body;
    Settings candidate;
    unsigned seen = 0;
    skip_space(p);
    if (*p++ != '{') return false;
    for (;;) {
        skip_space(p);
        if (*p++ != '"') return false;
        char key[12] = {};
        unsigned length = 0;
        while (*p && *p != '"') {
            if (length >= sizeof(key) - 1 || *p < 'a' || *p > 'z') return false;
            key[length++] = *p++;
        }
        if (*p++ != '"') return false;
        unsigned field = 0;
        if (strcmp(key, "on") == 0) field = 0;
        else if (strcmp(key, "r") == 0) field = 1;
        else if (strcmp(key, "g") == 0) field = 2;
        else if (strcmp(key, "b") == 0) field = 3;
        else if (strcmp(key, "brightness") == 0) field = 4;
        else return false;
        if (seen & (1U << field)) return false;
        seen |= 1U << field;
        skip_space(p);
        if (*p++ != ':') return false;
        skip_space(p);
        if (field == 0) {
            if (strncmp(p, "true", 4) == 0) { candidate.on = true; p += 4; }
            else if (strncmp(p, "false", 5) == 0) { candidate.on = false; p += 5; }
            else return false;
        } else {
            if (*p < '0' || *p > '9') return false;
            if (*p == '0' && p[1] >= '0' && p[1] <= '9') return false;
            unsigned value = 0;
            const unsigned limit = field == 4 ? 100 : 255;
            do {
                value = value * 10 + static_cast<unsigned>(*p++ - '0');
                if (value > limit) return false;
            } while (*p >= '0' && *p <= '9');
            if (field == 1) candidate.r = value;
            else if (field == 2) candidate.g = value;
            else if (field == 3) candidate.b = value;
            else candidate.brightness = value;
        }
        skip_space(p);
        if (*p == '}') { ++p; break; }
        if (*p++ != ',') return false;
    }
    skip_space(p);
    if (seen != 31 || *p != '\0') return false;
    settings = candidate;
    return true;
}
}  // namespace lights_control

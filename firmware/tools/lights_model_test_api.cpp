#include "lights_model.hpp"

#ifdef _WIN32
#define TEST_EXPORT extern "C" __declspec(dllexport)
#else
#define TEST_EXPORT extern "C"
#endif
using lights_control::Settings;

static void pack(const Settings &settings, unsigned char *values) {
    values[0] = settings.on;
    values[1] = settings.r;
    values[2] = settings.g;
    values[3] = settings.b;
    values[4] = settings.brightness;
}

TEST_EXPORT int lights_test_parse(const char *body, unsigned char *values) {
    Settings settings{true, 11, 22, 33, 44};
    const bool result = lights_control::parse_settings(body, settings);
    pack(settings, values);
    return result;
}

TEST_EXPORT unsigned lights_test_scale(unsigned char channel, unsigned char brightness) {
    return lights_control::scale(channel, brightness);
}

TEST_EXPORT void lights_test_output(const unsigned char *values, unsigned char *out) {
    const Settings settings{values[0] != 0, values[1], values[2], values[3], values[4]};
    const auto result = lights_control::output(settings);
    out[0] = result.r;
    out[1] = result.g;
    out[2] = result.b;
}

TEST_EXPORT void lights_test_next(unsigned char *values) {
    const Settings settings{values[0] != 0, values[1], values[2], values[3], values[4]};
    pack(lights_control::next_preset(settings), values);
}

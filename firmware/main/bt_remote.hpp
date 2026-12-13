#pragma once

#include <cstdint>

namespace bt_remote {
constexpr char kDeviceName[] = "ESP32 Music Remote";
enum class Command : uint16_t {
    Previous = 0xB6, PlayPause = 0xCD, Next = 0xB5,
    VolumeDown = 0xEA, VolumeUp = 0xE9
};
struct State {
    bool started = false;
    bool advertising = false;
    bool connected = false;
    bool encrypted = false;
    bool ready = false;
    int error = 0;
    uint32_t sent = 0;
    // Stack notification status only; does not prove the host executed a key.
    uint32_t notifications = 0;
    uint32_t notification_errors = 0;
};
// Initialize on first entry only; never erase NVS automatically.
bool start();
void set_active(bool active);
void service();
bool send(Command command);
State snapshot();
const char *command_name(Command command);
}  // namespace bt_remote

#pragma once

#include "bt_remote.hpp"

namespace bt_remote::media_report {
constexpr uint8_t kReportId = 0x03;
constexpr uint8_t kReportBytes = 1;
// Consumer Control only. Each explicitly declared usage has its own bit;
// the other three bits are padding. Zero releases every media key.
constexpr uint8_t kReportMap[] = {
    0x05, 0x0C,        // Usage Page: Consumer
    0x09, 0x01,        // Usage: Consumer Control
    0xA1, 0x01,        // Collection: Application
    0x85, kReportId,
    0x15, 0x00,        // Logical minimum: 0
    0x25, 0x01,        // Logical maximum: 1
    0x75, 0x01,        // Report size: 1 bit
    0x95, 0x05,        // Five independent media keys
    0x09, 0xB5,        // bit 0: Next Track
    0x09, 0xB6,        // bit 1: Previous Track
    0x09, 0xCD,        // bit 2: Play/Pause
    0x09, 0xE9,        // bit 3: Volume Increment
    0x09, 0xEA,        // bit 4: Volume Decrement
    0x81, 0x02,        // Input: Data, Variable, Absolute
    0x75, 0x03,        // Three padding bits
    0x95, 0x01,
    0x81, 0x03,        // Input: Constant
    0xC0
};

constexpr uint8_t encode(Command command) {
    switch (command) {
    case Command::Next: return 0x01;
    case Command::Previous: return 0x02;
    case Command::PlayPause: return 0x04;
    case Command::VolumeUp: return 0x08;
    case Command::VolumeDown: return 0x10;
    }
    return 0;
}
static_assert(encode(Command::Next) == 1U << 0);
static_assert(encode(Command::Previous) == 1U << 1);
static_assert(encode(Command::PlayPause) == 1U << 2);
static_assert(encode(Command::VolumeUp) == 1U << 3);
static_assert(encode(Command::VolumeDown) == 1U << 4);
}  // namespace bt_remote::media_report

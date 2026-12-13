#pragma once
#include <cstddef>
#include <cstdint>
namespace message_board {
constexpr size_t kMaxBytes = 288;
constexpr size_t kMaxCharacters = 96;
constexpr int kCapacity = 5;
struct Message { char text[kMaxBytes + 1]; uint16_t characters; uint32_t sequence; };
bool start();
int count();
uint32_t generation();
bool snapshot(int age_from_newest, Message &out);
bool posting_enabled();
}

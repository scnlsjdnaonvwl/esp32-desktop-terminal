#pragma once

#include <cstddef>

namespace display {
bool begin();
bool ready();
void clear();
void text(int x, int y, const char *value, int scale = 1);
void message_page(const char *utf8, size_t first_character);
void hline(int y);
void rect(int x, int y, int width, int height);
void present();
void service();
}  // namespace display

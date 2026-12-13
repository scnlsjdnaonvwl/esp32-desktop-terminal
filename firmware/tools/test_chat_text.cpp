#include "../main/chat_text.hpp"
#include <cassert>
#include <cstdio>
#include <string>
int main() {
    using namespace chat_text;
    const char *question = "天空为什么是蓝色？";
    assert(valid_question(question, strlen(question)));
    const char *boundary = "请用一句话解释天空为什么是蓝色？";
    assert(strlen(boundary) == 48 && valid_question(boundary, strlen(boundary)));
    assert(!valid_question("你好，请用一句简短的中文介绍你自己。", 54));
    assert(!valid_question("", 0));
    assert(!valid_question("   ", 3));
    assert(!valid_question("A\nB", 3));
    assert(!valid_question("A\0B", 3));
    assert(!valid_question("\xed\xa0\x80", 3));
    assert(!valid_question("\xe0\x80\x80", 3));
    assert(!valid_question("\xf4\x90\x80\x80", 4));
    assert(!valid_question("\xe4\xb8", 2));
    assert(valid_question("\xf0\x9f\x98\x80", 4));
    assert(characters("你好，ESP32！") == 9);
    char output[8]{};
    assert(append(output, sizeof(output), "你好世"));
    assert(std::string(output) == "你好");
    assert(!append(output, sizeof(output), "!"));
    assert(std::string(output) == "你好!");
    char lines[32]{};
    assert(!append(lines, sizeof(lines), "你好\n世界"));
    assert(std::string(lines) == "你好 世界");
    puts("chat_text: UTF-8 validation, 48-byte bound, and complete-codepoint truncation passed");
}

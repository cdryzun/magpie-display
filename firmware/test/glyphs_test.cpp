#include <magpie/glyphs.h>

#include <cstdlib>
#include <iostream>

namespace {
int checks = 0;

void check(bool condition, const char* expr, int line) {
  ++checks;
  if (!condition) {
    std::cerr << "FAIL line " << line << ": " << expr << '\n';
    std::exit(EXIT_FAILURE);
  }
}
#define CHECK(expr) check((expr), #expr, __LINE__)
}  // namespace

int main() {
  using namespace magpie::glyphs;

  const char* bodyWords[] = {
      "今日概览", "用量统计", "剩余额度", "代理排行", "提供商额度",
      "输入输出缓存推理", "调用错误成功率", "在线离线过期等待",
      "已用刷新中正常异常", "次秒万亿分时天", "总量"};
  for (const char* word : bodyWords) {
    for (const char* cursor = word; *cursor != '\0'; cursor += 3) {
      CHECK(findBody(cursor) >= 0);
    }
  }

  const char* titleWords[] = {
      "今日概览", "用量统计", "剩余额度", "代理排行", "提供商额度"};
  for (const char* word : titleWords) {
    for (const char* cursor = word; *cursor != '\0'; cursor += 3) {
      CHECK(findTitle(cursor) >= 0);
    }
  }

  CHECK(findBody(nullptr) == -1);
  CHECK(findTitle(nullptr) == -1);
  CHECK(findBody("龙") == -1);
  CHECK(findTitle("总") == -1);

  CHECK(sizeof(kBodyBitmaps) == static_cast<size_t>(kBodyCount) * 128);
  CHECK(sizeof(kTitleBitmaps) == static_cast<size_t>(kTitleCount) * 288);

  // Every generated body and title glyph must contain visible ink.
  for (uint8_t idx = 0; idx < kBodyCount; ++idx) {
    bool hasInk = false;
    const uint8_t* glyph = kBodyBitmaps + static_cast<size_t>(idx) * 128;
    for (size_t b = 0; b < 128; ++b) {
      if (glyph[b] != 0) hasInk = true;
    }
    CHECK(hasInk);
  }
  for (uint8_t idx = 0; idx < kTitleCount; ++idx) {
    bool hasInk = false;
    const uint8_t* glyph = kTitleBitmaps + static_cast<size_t>(idx) * 288;
    for (size_t b = 0; b < 288; ++b) {
      if (glyph[b] != 0) hasInk = true;
    }
    CHECK(hasInk);
  }

  CHECK(chineseTextWidth(nullptr) == 0);
  CHECK(chineseTextWidth("") == 0);
  CHECK(chineseTextWidth("今日概览") == 64);
  CHECK(chineseTextWidth("12万次") == 2 * 8 + 2 * 16);

  std::cout << "PASS glyphs_test (" << checks << " checks)\n";
  return 0;
}

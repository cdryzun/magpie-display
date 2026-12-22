#pragma once
// Self-contained host TFT_eSPI mock for firmware/test/display_test.cpp.
// Include before ArduinoJson so Arduino-only String/Stream/Print/PROGMEM hooks
// stay disabled under -DARDUINO=10819.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#define ARDUINOJSON_ENABLE_ARDUINO_STRING 0
#define ARDUINOJSON_ENABLE_ARDUINO_STREAM 0
#define ARDUINOJSON_ENABLE_ARDUINO_PRINT 0
#define ARDUINOJSON_ENABLE_PROGMEM 0
#define MAGPIE_TFT_ESPI_PROVIDED 1

#ifndef PROGMEM
#define PROGMEM
#endif

#define TL_DATUM 0
#define TC_DATUM 1
#define TR_DATUM 2
#define ML_DATUM 3
#define MC_DATUM 4
#define MR_DATUM 5
#define BL_DATUM 6
#define BC_DATUM 7
#define BR_DATUM 8

#if defined(__has_include) && \
    __has_include("../../.pio/libdeps/nodemcuv2/TFT_eSPI/Fonts/Font16.c") && \
    __has_include("../../.pio/libdeps/nodemcuv2/TFT_eSPI/Fonts/Font32rle.c") && \
    __has_include("../../.pio/libdeps/nodemcuv2/TFT_eSPI/Fonts/Font64rle.c")
#define MAGPIE_MOCK_REAL_FONTS 1
namespace magpie_mock_fonts {
#include "../../.pio/libdeps/nodemcuv2/TFT_eSPI/Fonts/Font16.c"
#include "../../.pio/libdeps/nodemcuv2/TFT_eSPI/Fonts/Font32rle.c"
#include "../../.pio/libdeps/nodemcuv2/TFT_eSPI/Fonts/Font64rle.c"
}  // namespace magpie_mock_fonts
#else
#define MAGPIE_MOCK_REAL_FONTS 0
#endif

class TFT_eSPI {
 public:
  static constexpr int kWidth = 240;
  static constexpr int kHeight = 240;

  struct TextDraw {
    std::string text;
    int x;
    int y;
    int font;
    uint16_t color;
  };

  std::vector<uint16_t> pixels = std::vector<uint16_t>(kWidth * kHeight, 0);
  int violations = 0;
  size_t fullRepaints = 0;
  std::vector<TextDraw> textDraws;

  void init() {}
  void begin() {}
  void setRotation(uint8_t) {}
  void setSwapBytes(bool) {}
  void setTextSize(int size) { textSize_ = size < 1 ? 1 : size; }
  void setTextPadding(int) {}
  void setTextDatum(uint8_t datum) { datum_ = datum; }
  void setTextFont(int font) { font_ = font; }
  void setTextColor(uint16_t fg, uint16_t bg) {
    fg_ = fg;
    bg_ = bg;
  }

  void fillScreen(uint16_t color) {
    std::fill(pixels.begin(), pixels.end(), color);
    ++fullRepaints;
  }

  void fillRect(int x, int y, int w, int h, uint16_t color) {
    for (int r = 0; r < h; ++r) {
      for (int c = 0; c < w; ++c) pixel(x + c, y + r, color);
    }
  }

  void drawRect(int x, int y, int w, int h, uint16_t color) {
    for (int c = 0; c < w; ++c) {
      pixel(x + c, y, color);
      pixel(x + c, y + h - 1, color);
    }
    for (int r = 0; r < h; ++r) {
      pixel(x, y + r, color);
      pixel(x + w - 1, y + r, color);
    }
  }

  void pushImage(int x, int y, int w, int h, const uint16_t* data) {
    for (int r = 0; r < h; ++r) {
      for (int c = 0; c < w; ++c) pixel(x + c, y + r, data[r * w + c]);
    }
  }

  int glyphWidth(uint8_t code, int font) const {
    if (code < 32 || code > 127) return 0;
#if MAGPIE_MOCK_REAL_FONTS
    if (font == 4) return magpie_mock_fonts::widtbl_f32[code - 32];
    if (font == 6) return magpie_mock_fonts::widtbl_f64[code - 32];
    if (font == 2) return magpie_mock_fonts::widtbl_f16[code - 32];
    return 0;
#else
    if (font == 6) return code == '.' ? 12 : 26;
    if (font == 4) return 14;
    if (font == 2) return 8;
    return 0;
#endif
  }

  int fontHeight(int font) const {
    const int base = (font == 6) ? 48 : (font == 4) ? 26 : (font == 2) ? 16 : 0;
    return base * textSize_;
  }

  int textWidth(const char* text, int font = 0) const {
    if (text == nullptr) return 0;
    const int active = font ? font : font_;
    int width = 0;
    for (; *text != '\0'; ++text) {
      width += glyphWidth(static_cast<uint8_t>(*text), active);
    }
    return width * textSize_;
  }

  int drawChar(uint16_t code, int x, int y, int font) {
    const int w = glyphWidth(static_cast<uint8_t>(code), font);
    if (w == 0) return 0;
    const int sz = textSize_;
    const int h = fontHeight(font) / sz;
    fillRect(x, y, w * sz, h * sz, bg_);
#if MAGPIE_MOCK_REAL_FONTS
    if (font == 2) {
      const int stride = (w + 6) / 8;
      const uint8_t* rows =
          magpie_mock_fonts::chrtbl_f16[static_cast<int>(code) - 32];
      for (int r = 0; r < h; ++r) {
        for (int c = 0; c < w; ++c) {
          const int byteIdx = c / 8;
          if (byteIdx >= stride) break;
          if (rows[r * stride + byteIdx] & (0x80 >> (c % 8))) {
            fillRect(x + c * sz, y + r * sz, sz, sz, fg_);
          }
        }
      }
    } else {
      const uint8_t* runs =
          (font == 6)
              ? magpie_mock_fonts::chrtbl_f64[static_cast<int>(code) - 32]
              : magpie_mock_fonts::chrtbl_f32[static_cast<int>(code) - 32];
      int idx = 0;
      for (int px = 0; px < w * h;) {
        const uint8_t token = runs[idx++];
        const int run = (token & 127) + 1;
        const bool lit = (token & 128) != 0;
        for (int step = 0; step < run && px < w * h; ++step, ++px) {
          if (lit) fillRect(x + (px % w) * sz, y + (px / w) * sz, sz, sz, fg_);
        }
      }
    }
#else
    if (code != ' ') {
      fillRect(x + sz, y + sz, std::max(1, (w - 2) * sz),
               std::max(1, (h - 2) * sz), fg_);
    }
#endif
    return w * sz;
  }

  int drawString(const char* text, int x, int y, int font = 2) {
    if (text == nullptr) return 0;
    const int w = textWidth(text, font);
    const int h = fontHeight(font);
    switch (datum_) {
      case TC_DATUM: x -= w / 2; break;
      case TR_DATUM: x -= w; break;
      case ML_DATUM: y -= h / 2; break;
      case MC_DATUM: x -= w / 2; y -= h / 2; break;
      case MR_DATUM: x -= w; y -= h / 2; break;
      case BL_DATUM: y -= h; break;
      case BC_DATUM: x -= w / 2; y -= h; break;
      case BR_DATUM: x -= w; y -= h; break;
      default: break;
    }
    textDraws.push_back(TextDraw{text, x, y, font, fg_});
    int cursor = x;
    for (; *text != '\0'; ++text) {
      cursor += drawChar(static_cast<uint8_t>(*text), cursor, y, font);
    }
    return w;
  }

 private:
  void pixel(int x, int y, uint16_t color) {
    if (x >= 0 && x < kWidth && y >= 0 && y < kHeight) {
      pixels[static_cast<size_t>(y) * kWidth + static_cast<size_t>(x)] = color;
    } else {
      ++violations;
    }
  }

  int datum_ = TL_DATUM;
  int font_ = 2;
  int textSize_ = 1;
  uint16_t fg_ = 0xFFFF;
  uint16_t bg_ = 0x0000;
};

#pragma once
#ifndef MAGPIE_PREVIEW_TFT_ESPI_H
#define MAGPIE_PREVIEW_TFT_ESPI_H

// Host 240x240 RGB565 framebuffer shim implementing the TFT_eSPI drawing API.
// Include before <ArduinoJson.h> so Arduino-only String/Stream/Print/PROGMEM
// adapters remain disabled under -DARDUINO=10819.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifndef ARDUINOJSON_ENABLE_ARDUINO_STRING
#define ARDUINOJSON_ENABLE_ARDUINO_STRING 0
#endif
#ifndef ARDUINOJSON_ENABLE_ARDUINO_STREAM
#define ARDUINOJSON_ENABLE_ARDUINO_STREAM 0
#endif
#ifndef ARDUINOJSON_ENABLE_ARDUINO_PRINT
#define ARDUINOJSON_ENABLE_ARDUINO_PRINT 0
#endif
#ifndef ARDUINOJSON_ENABLE_PROGMEM
#define ARDUINOJSON_ENABLE_PROGMEM 0
#endif

#ifndef PROGMEM
#define PROGMEM
#endif
#ifndef pgm_read_byte
#define pgm_read_byte(addr) (*reinterpret_cast<const uint8_t*>(addr))
#endif
#ifndef pgm_read_word
#define pgm_read_word(addr) (*reinterpret_cast<const uint16_t*>(addr))
#endif
#ifndef pgm_read_dword
#define pgm_read_dword(addr) (*reinterpret_cast<const uint32_t*>(addr))
#endif
#ifndef F
#define F(literal) (literal)
#endif

#define TL_DATUM 0
#define TC_DATUM 1
#define TR_DATUM 2
#define ML_DATUM 3
#define CL_DATUM 3
#define MC_DATUM 4
#define CC_DATUM 4
#define MR_DATUM 5
#define CR_DATUM 5
#define BL_DATUM 6
#define BC_DATUM 7
#define BR_DATUM 8
#define L_BASELINE 9
#define C_BASELINE 10
#define R_BASELINE 11

#ifndef TFT_BLACK
#define TFT_BLACK       0x0000
#define TFT_NAVY        0x000F
#define TFT_DARKGREEN   0x03E0
#define TFT_DARKCYAN    0x03EF
#define TFT_MAROON      0x7800
#define TFT_PURPLE      0x780F
#define TFT_OLIVE       0x7BE0
#define TFT_LIGHTGREY   0xD69A
#define TFT_DARKGREY    0x7BEF
#define TFT_BLUE        0x001F
#define TFT_GREEN       0x07E0
#define TFT_CYAN        0x07FF
#define TFT_RED         0xF800
#define TFT_MAGENTA     0xF81F
#define TFT_YELLOW      0xFFE0
#define TFT_WHITE       0xFFFF
#define TFT_ORANGE      0xFDA0
#define TFT_GREENYELLOW 0xB7E0
#define TFT_PINK        0xFE19
#endif

extern uint32_t previewClock;
extern std::vector<std::string> previewSerialLog;
inline uint32_t millis() { return previewClock; }

struct PreviewSerial {
  void printf(const char* text) {
    if (text != nullptr) previewSerialLog.emplace_back(text);
  }
  template <typename... Args>
  void printf(const char* format, Args... args) {
    char line[256];
    std::snprintf(line, sizeof(line), format, args...);
    previewSerialLog.emplace_back(line);
  }
  void println(const char* text = "") {
    previewSerialLog.emplace_back(text != nullptr ? text : "");
  }
  void print(const char* text) {
    if (text != nullptr) previewSerialLog.emplace_back(text);
  }
};
extern PreviewSerial Serial;

namespace native_fonts {
#include "../../.pio/libdeps/nodemcuv2/TFT_eSPI/Fonts/Font16.c"
#include "../../.pio/libdeps/nodemcuv2/TFT_eSPI/Fonts/Font32rle.c"
#include "../../.pio/libdeps/nodemcuv2/TFT_eSPI/Fonts/Font64rle.c"
}  // namespace native_fonts

namespace magpie_preview {

inline bool writePpm(const char* path, int width, int height,
                     const std::vector<uint16_t>& pixels) {
  if (path == nullptr || width <= 0 || height <= 0) return false;
  if (pixels.size() < static_cast<size_t>(width) * static_cast<size_t>(height)) {
    return false;
  }
  std::FILE* out = std::fopen(path, "wb");
  if (out == nullptr) return false;
  if (std::fprintf(out, "P6\n%d %d\n255\n", width, height) < 0) {
    std::fclose(out);
    return false;
  }
  std::vector<unsigned char> row(static_cast<size_t>(width) * 3U);
  for (int y = 0; y < height; ++y) {
    const size_t base = static_cast<size_t>(y) * static_cast<size_t>(width);
    for (int x = 0; x < width; ++x) {
      const uint16_t c = pixels[base + static_cast<size_t>(x)];
      row[static_cast<size_t>(x) * 3U + 0U] =
          static_cast<unsigned char>(((c >> 11) & 0x1FU) * 255U / 31U);
      row[static_cast<size_t>(x) * 3U + 1U] =
          static_cast<unsigned char>(((c >> 5) & 0x3FU) * 255U / 63U);
      row[static_cast<size_t>(x) * 3U + 2U] =
          static_cast<unsigned char>((c & 0x1FU) * 255U / 31U);
    }
    if (std::fwrite(row.data(), 1, row.size(), out) != row.size()) {
      std::fclose(out);
      return false;
    }
  }
  return std::fclose(out) == 0;
}

inline bool writeSheetPpm(const char* path,
                          const std::vector<std::vector<uint16_t>>& frames,
                          int frameWidth, int frameHeight, int perRow = 4,
                          int scale = 2, int gutter = 8, int margin = 8,
                          uint16_t backdrop = 0x0000) {
  if (frames.empty() || frameWidth <= 0 || frameHeight <= 0 || perRow <= 0 ||
      scale <= 0) {
    return false;
  }
  const int cols =
      static_cast<int>(frames.size()) < perRow ? static_cast<int>(frames.size()) : perRow;
  const int rows =
      (static_cast<int>(frames.size()) + cols - 1) / cols;
  const int cellW = frameWidth * scale;
  const int cellH = frameHeight * scale;
  const int sheetW = margin * 2 + cols * cellW + (cols - 1) * gutter;
  const int sheetH = margin * 2 + rows * cellH + (rows - 1) * gutter;
  std::vector<uint16_t> sheet(
      static_cast<size_t>(sheetW) * static_cast<size_t>(sheetH), backdrop);

  for (size_t idx = 0; idx < frames.size(); ++idx) {
    const std::vector<uint16_t>& src = frames[idx];
    if (src.size() < static_cast<size_t>(frameWidth) * static_cast<size_t>(frameHeight)) {
      return false;
    }
    const int ox = margin + static_cast<int>(idx % static_cast<size_t>(cols)) * (cellW + gutter);
    const int oy = margin + static_cast<int>(idx / static_cast<size_t>(cols)) * (cellH + gutter);
    for (int y = 0; y < cellH; ++y) {
      const size_t srcRow = static_cast<size_t>(y / scale) * static_cast<size_t>(frameWidth);
      const size_t dstRow = static_cast<size_t>(oy + y) * static_cast<size_t>(sheetW);
      for (int x = 0; x < cellW; ++x) {
        sheet[dstRow + static_cast<size_t>(ox + x)] =
            src[srcRow + static_cast<size_t>(x / scale)];
      }
    }
  }
  return writePpm(path, sheetW, sheetH, sheet);
}

}  // namespace magpie_preview

class TFT_eSPI {
 public:
  static constexpr int32_t kWidth = 240;
  static constexpr int32_t kHeight = 240;

  struct TextDraw {
    std::string text;
    int32_t x;
    int32_t y;
    int font;
    uint16_t color;
  };

  std::vector<uint16_t> pixels =
      std::vector<uint16_t>(static_cast<size_t>(kWidth * kHeight), 0);
  int violations = 0;
  size_t fullRepaints = 0;
  std::vector<TextDraw> textDraws;

  explicit TFT_eSPI(int16_t w = kWidth, int16_t h = kHeight)
      : width_(w), height_(h) {}

  void init(uint8_t = 0) { initialized_ = true; }
  void begin(uint8_t tc = 0) { init(tc); }

  void setRotation(uint8_t r) { rotation_ = static_cast<uint8_t>(r & 3U); }
  uint8_t getRotation() const { return rotation_; }

  int16_t width() const { return width_; }
  int16_t height() const { return height_; }

  void setSwapBytes(bool swap) { swapBytes_ = swap; }
  bool getSwapBytes() const { return swapBytes_; }

  static uint16_t color565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) |
                                 (b >> 3));
  }

  void drawPixel(int32_t x, int32_t y, uint32_t color) {
    putPixel(x, y, static_cast<uint16_t>(color));
  }

  void fillScreen(uint32_t color) {
    std::fill(pixels.begin(), pixels.end(), static_cast<uint16_t>(color));
    ++fullRepaints;
  }

  void drawFastHLine(int32_t x, int32_t y, int32_t w, uint32_t color) {
    if (w <= 0) return;
    const uint16_t c = static_cast<uint16_t>(color);
    for (int32_t i = 0; i < w; ++i) putPixel(x + i, y, c);
  }

  void drawFastVLine(int32_t x, int32_t y, int32_t h, uint32_t color) {
    if (h <= 0) return;
    const uint16_t c = static_cast<uint16_t>(color);
    for (int32_t i = 0; i < h; ++i) putPixel(x, y + i, c);
  }

  void fillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    const uint16_t c = static_cast<uint16_t>(color);
    for (int32_t row = 0; row < h; ++row) {
      for (int32_t col = 0; col < w; ++col) {
        putPixel(x + col, y + row, c);
      }
    }
  }

  void drawRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    drawFastHLine(x, y, w, color);
    if (h > 1) drawFastHLine(x, y + h - 1, w, color);
    if (h > 2) {
      drawFastVLine(x, y + 1, h - 2, color);
      if (w > 1) drawFastVLine(x + w - 1, y + 1, h - 2, color);
    }
  }

  void drawCircle(int32_t x0, int32_t y0, int32_t r, uint32_t color) {
    if (r < 0) return;
    const uint16_t c = static_cast<uint16_t>(color);
    if (r == 0) {
      putPixel(x0, y0, c);
      return;
    }
    int32_t f = 1 - r;
    int32_t ddFx = 1;
    int32_t ddFy = -2 * r;
    int32_t x = 0;
    int32_t y = r;

    putPixel(x0, y0 + r, c);
    putPixel(x0, y0 - r, c);
    putPixel(x0 + r, y0, c);
    putPixel(x0 - r, y0, c);

    while (x < y) {
      if (f >= 0) {
        --y;
        ddFy += 2;
        f += ddFy;
      }
      ++x;
      ddFx += 2;
      f += ddFx;

      putPixel(x0 + x, y0 + y, c);
      putPixel(x0 - x, y0 + y, c);
      putPixel(x0 + x, y0 - y, c);
      putPixel(x0 - x, y0 - y, c);
      putPixel(x0 + y, y0 + x, c);
      putPixel(x0 - y, y0 + x, c);
      putPixel(x0 + y, y0 - x, c);
      putPixel(x0 - y, y0 - x, c);
    }
  }

  void fillCircle(int32_t x0, int32_t y0, int32_t r, uint32_t color) {
    if (r < 0) return;
    if (r == 0) {
      putPixel(x0, y0, static_cast<uint16_t>(color));
      return;
    }
    drawFastHLine(x0 - r, y0, 2 * r + 1, color);
    for (int32_t dy = 1; dy <= r; ++dy) {
      int32_t dx = r;
      while (dx > 0 && dx * dx + dy * dy > r * r) --dx;
      drawFastHLine(x0 - dx, y0 - dy, 2 * dx + 1, color);
      drawFastHLine(x0 - dx, y0 + dy, 2 * dx + 1, color);
    }
  }

  void drawRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r,
                     uint32_t color) {
    if (w <= 0 || h <= 0) return;
    const int32_t maxR = (w < h ? w : h) / 2;
    if (r < 0) r = 0;
    if (r > maxR) r = maxR;
    if (r == 0) {
      drawRect(x, y, w, h, color);
      return;
    }
    drawFastHLine(x + r, y, w - 2 * r, color);
    drawFastHLine(x + r, y + h - 1, w - 2 * r, color);
    drawFastVLine(x, y + r, h - 2 * r, color);
    drawFastVLine(x + w - 1, y + r, h - 2 * r, color);

    const uint16_t c = static_cast<uint16_t>(color);
    const int32_t xl = x + r;
    const int32_t xr = x + w - r - 1;
    const int32_t yt = y + r;
    const int32_t yb = y + h - r - 1;

    int32_t f = 1 - r;
    int32_t ddFx = 1;
    int32_t ddFy = -2 * r;
    int32_t cx = 0;
    int32_t cy = r;
    while (cx < cy) {
      if (f >= 0) {
        --cy;
        ddFy += 2;
        f += ddFy;
      }
      ++cx;
      ddFx += 2;
      f += ddFx;

      putPixel(xr + cx, yt - cy, c);
      putPixel(xr + cy, yt - cx, c);
      putPixel(xr + cx, yb + cy, c);
      putPixel(xr + cy, yb + cx, c);
      putPixel(xl - cx, yb + cy, c);
      putPixel(xl - cy, yb + cx, c);
      putPixel(xl - cx, yt - cy, c);
      putPixel(xl - cy, yt - cx, c);
    }
  }

  void fillRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r,
                     uint32_t color) {
    if (w <= 0 || h <= 0) return;
    const int32_t maxR = (w < h ? w : h) / 2;
    if (r < 0) r = 0;
    if (r > maxR) r = maxR;
    if (r == 0) {
      fillRect(x, y, w, h, color);
      return;
    }
    fillRect(x, y + r, w, h - 2 * r, color);
    for (int32_t dy = 1; dy <= r; ++dy) {
      int32_t dx = r;
      while (dx > 0 && dx * dx + dy * dy > r * r) --dx;
      const int32_t inset = r - dx;
      const int32_t span = w - 2 * inset;
      if (span > 0) {
        drawFastHLine(x + inset, y + r - dy, span, color);
        drawFastHLine(x + inset, y + h - 1 - r + dy, span, color);
      }
    }
  }

  void setTextDatum(uint8_t datum) { datum_ = datum; }
  uint8_t getTextDatum() const { return datum_; }

  void setTextColor(uint16_t fg) {
    ink_ = fg;
    background_ = fg;
    hasBackground_ = false;
  }

  void setTextColor(uint16_t fg, uint16_t bg, bool bgfill = false) {
    ink_ = fg;
    background_ = bg;
    hasBackground_ = bgfill || (fg != bg);
  }

  void setTextFont(uint8_t font) { font_ = font > 0 ? font : 2; }
  void setTextSize(uint8_t size) { textSize_ = size < 1 ? 1 : size; }
  void setTextPadding(uint16_t padX) { padX_ = padX; }
  uint16_t getTextPadding() const { return padX_; }

  int16_t glyphWidth(uint8_t code, int font) const {
    if (code < 32 || code > 127) return 0;
    const int active = font > 0 ? font : font_;
    if (active == 4) return native_fonts::widtbl_f32[code - 32];
    if (active == 6) return native_fonts::widtbl_f64[code - 32];
    if (active == 2) return native_fonts::widtbl_f16[code - 32];
    return 0;
  }

  int16_t fontHeight(int16_t font) const {
    const int active = font > 0 ? font : font_;
    const int base =
        active == 6 ? 48 : active == 4 ? 26 : active == 2 ? 16 : 8;
    return static_cast<int16_t>(base * textSize_);
  }

  int16_t fontHeight() const { return fontHeight(font_); }

  int16_t textWidth(const char* text, uint8_t font) const {
    if (text == nullptr) return 0;
    int32_t total = 0;
    for (const char* p = text; *p != '\0'; ++p) {
      total += glyphWidth(static_cast<uint8_t>(*p), font);
    }
    return static_cast<int16_t>(total * textSize_);
  }

  int16_t textWidth(const char* text) const { return textWidth(text, font_); }

  int16_t drawChar(uint16_t code, int32_t x, int32_t y, uint8_t font) {
    const int active = font > 0 ? font : font_;
    const int32_t width = glyphWidth(static_cast<uint8_t>(code), active);
    if (width <= 0) return 0;
    const int32_t size = textSize_;
    const int32_t height = fontHeight(static_cast<int16_t>(active)) / size;
    if (hasBackground_) {
      fillRect(x, y, width * size, height * size, background_);
    }
    if (active == 2) {
      const int32_t stride = (width + 6) / 8;
      const uint8_t* rows =
          native_fonts::chrtbl_f16[static_cast<int>(code) - 32];
      for (int32_t row = 0; row < height; ++row) {
        for (int32_t col = 0; col < width; ++col) {
          const int32_t byteIdx = col / 8;
          if (byteIdx >= stride) break;
          if ((rows[row * stride + byteIdx] & (0x80U >> (col % 8))) != 0) {
            fillRect(x + col * size, y + row * size, size, size, ink_);
          }
        }
      }
    } else if (active == 4 || active == 6) {
      const uint8_t* runs =
          active == 6 ? native_fonts::chrtbl_f64[static_cast<int>(code) - 32]
                      : native_fonts::chrtbl_f32[static_cast<int>(code) - 32];
      int32_t idx = 0;
      const int32_t totalPixels = width * height;
      for (int32_t px = 0; px < totalPixels;) {
        const uint8_t entry = runs[idx++];
        const int32_t runLen = static_cast<int32_t>(entry & 0x7FU) + 1;
        const bool lit = (entry & 0x80U) != 0;
        for (int32_t step = 0; step < runLen && px < totalPixels; ++step, ++px) {
          if (lit) {
            fillRect(x + (px % width) * size, y + (px / width) * size, size,
                     size, ink_);
          }
        }
      }
    }
    return static_cast<int16_t>(width * size);
  }

  int16_t drawChar(uint16_t code, int32_t x, int32_t y) {
    return drawChar(code, x, y, font_);
  }

  void drawChar(int32_t x, int32_t y, uint16_t code, uint32_t color,
                uint32_t bg, uint8_t size) {
    const uint16_t savedInk = ink_;
    const uint16_t savedBg = background_;
    const bool savedHasBg = hasBackground_;
    const uint8_t savedSize = textSize_;
    setTextColor(static_cast<uint16_t>(color), static_cast<uint16_t>(bg),
                 color != bg);
    setTextSize(size);
    drawChar(code, x, y, font_);
    ink_ = savedInk;
    background_ = savedBg;
    hasBackground_ = savedHasBg;
    textSize_ = savedSize;
  }

  int16_t drawString(const char* text, int32_t x, int32_t y, uint8_t font) {
    if (text == nullptr) return 0;
    const uint8_t active = font > 0 ? font : font_;
    const int32_t w = textWidth(text, active);
    const int32_t h = fontHeight(active);
    int32_t dx = x;
    int32_t dy = y;
    int32_t padX = x;

    switch (datum_) {
      case TC_DATUM:
        dx -= w / 2;
        padX -= static_cast<int32_t>(padX_) / 2;
        break;
      case TR_DATUM:
        dx -= w;
        padX -= static_cast<int32_t>(padX_);
        break;
      case ML_DATUM:
        dy -= h / 2;
        break;
      case MC_DATUM:
        dx -= w / 2;
        dy -= h / 2;
        padX -= static_cast<int32_t>(padX_) / 2;
        break;
      case MR_DATUM:
        dx -= w;
        dy -= h / 2;
        padX -= static_cast<int32_t>(padX_);
        break;
      case BL_DATUM:
      case L_BASELINE:
        dy -= h;
        break;
      case BC_DATUM:
      case C_BASELINE:
        dx -= w / 2;
        dy -= h;
        padX -= static_cast<int32_t>(padX_) / 2;
        break;
      case BR_DATUM:
      case R_BASELINE:
        dx -= w;
        dy -= h;
        padX -= static_cast<int32_t>(padX_);
        break;
      default:
        break;
    }

    if (hasBackground_ && static_cast<int32_t>(padX_) > w) {
      const int32_t clipX0 = std::max<int32_t>(0, padX);
      const int32_t clipY0 = std::max<int32_t>(0, dy);
      const int32_t clipX1 =
          std::min<int32_t>(kWidth, padX + static_cast<int32_t>(padX_));
      const int32_t clipY1 = std::min<int32_t>(kHeight, dy + h);
      if (clipX1 > clipX0 && clipY1 > clipY0) {
        fillRect(clipX0, clipY0, clipX1 - clipX0, clipY1 - clipY0, background_);
      }
    }

    textDraws.push_back(TextDraw{text, dx, dy, active, ink_});
    int32_t cursor = dx;
    for (const char* p = text; *p != '\0'; ++p) {
      cursor += drawChar(static_cast<uint8_t>(*p), cursor, dy, active);
    }
    return static_cast<int16_t>(w);
  }

  int16_t drawString(const char* text, int32_t x, int32_t y) {
    return drawString(text, x, y, font_);
  }

  void pushImage(int32_t x, int32_t y, int32_t w, int32_t h,
                 const uint16_t* data) {
    if (data == nullptr || w <= 0 || h <= 0) return;
    for (int32_t row = 0; row < h; ++row) {
      for (int32_t col = 0; col < w; ++col) {
        putPixel(x + col, y + row,
                 data[static_cast<size_t>(row) * static_cast<size_t>(w) +
                      static_cast<size_t>(col)]);
      }
    }
  }

  void pushImage(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t* data) {
    pushImage(x, y, w, h, static_cast<const uint16_t*>(data));
  }

  bool savePpm(const char* path) const {
    return magpie_preview::writePpm(path, kWidth, kHeight, pixels);
  }

  static bool writeSheetPpm(
      const char* path, const std::vector<std::vector<uint16_t>>& frames,
      int perRow = 4, int scale = 2, int gutter = 8, int margin = 8) {
    return magpie_preview::writeSheetPpm(path, frames, kWidth, kHeight, perRow,
                                         scale, gutter, margin);
  }

 private:
  void putPixel(int32_t x, int32_t y, uint16_t color) {
    if (x >= 0 && x < kWidth && y >= 0 && y < kHeight) {
      pixels[static_cast<size_t>(y) * static_cast<size_t>(kWidth) +
             static_cast<size_t>(x)] = color;
    } else {
      ++violations;
    }
  }

  int16_t width_ = kWidth;
  int16_t height_ = kHeight;
  bool initialized_ = false;
  uint8_t rotation_ = 0;
  bool swapBytes_ = false;
  uint8_t datum_ = TL_DATUM;
  uint8_t font_ = 2;
  uint8_t textSize_ = 1;
  uint16_t padX_ = 0;
  uint16_t ink_ = 0xFFFF;
  uint16_t background_ = 0x0000;
  bool hasBackground_ = true;
};

#endif  // MAGPIE_PREVIEW_TFT_ESPI_H

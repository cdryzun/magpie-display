// TFT_eSPI 2.5.0 panel configuration for 1.3" 240x240 ST7789 (7-pin SPI, no CS/MISO).
// TFT_eSPI discovers this file automatically via __has_include(<tft_setup.h>).
// Wiring (NodeMCU v2 / ESP8266): DC=D3, RST=D4, MOSI/SDA=D7, SCLK=D5, BL=D1.
#pragma once

#define USER_SETUP_ID 24

#define ST7789_DRIVER

#define TFT_WIDTH  240
#define TFT_HEIGHT 240

#define TFT_DC   PIN_D3
#define TFT_RST  PIN_D4
#define TFT_MOSI PIN_D7
#define TFT_SCLK PIN_D5
#define TFT_BL   PIN_D1

// Guard marker verified by firmware/src/main.cpp to ensure TFT_eSPI actually
// consumed this configuration rather than silently falling back to defaults.
#define MAGPIE_TFT_SETUP 1

#define LOAD_GLCD    // Font 1: 8 px classic Adafruit font
#define LOAD_FONT2   // Font 2: 16 px small font
#define LOAD_FONT4   // Font 4: 26 px medium font
#define LOAD_FONT6   // Font 6: 48 px large numeric font
#define LOAD_FONT7   // Font 7: 48 px 7-segment font
#define LOAD_FONT8   // Font 8: 75 px extra-large numeric font
#define LOAD_GFXFF   // FreeFonts
#define SMOOTH_FONT

#define SPI_FREQUENCY       40000000
#define SPI_READ_FREQUENCY  20000000

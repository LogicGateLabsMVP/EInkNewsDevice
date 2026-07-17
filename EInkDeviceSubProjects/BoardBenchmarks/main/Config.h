#pragma once

// ---------- Screen support ----------
// Master switch:
#define SUPPORT_SCREEN 1

// Select exactly one screen type (default: 128x32 OLED)
#ifndef SCREEN_128X32_OLED
  #define SCREEN_128X32_OLED 0
#endif
#ifndef SCREEN_128X64_OLED
  #define SCREEN_128X64_OLED 1
#endif

// I2C pins (change per board). For ESP8266 NodeMCU defaults:
#if defined(ARDUINO_ARCH_ESP8266)
// NodeMCU defaults (Wire supports pin args)
  #ifndef SCREEN_I2C_SDA_PIN
    #define SCREEN_I2C_SDA_PIN D2
  #endif
  #ifndef SCREEN_I2C_SCL_PIN
    #define SCREEN_I2C_SCL_PIN D1
  #endif

#elif defined(ARDUINO_ARCH_ESP32)
// ESP32 also supports Wire.begin(SDA,SCL)
  #ifndef SCREEN_I2C_SDA_PIN
    #define SCREEN_I2C_SDA_PIN 21
  #endif
  #ifndef SCREEN_I2C_SCL_PIN
    #define SCREEN_I2C_SCL_PIN 22
  #endif

#elif defined(ARDUINO_ARCH_AVR)
// Leonardo/UNO/Mega… use core defaults; pins are fixed by the core.
// Leonardo physical mapping: SDA=D2, SCL=D3
  #ifndef SCREEN_I2C_SDA_PIN
    #define SCREEN_I2C_SDA_PIN 2
  #endif
  #ifndef SCREEN_I2C_SCL_PIN
    #define SCREEN_I2C_SCL_PIN 3
  #endif

#else
// Other cores: let Wire pick defaults
  #ifndef SCREEN_I2C_SDA_PIN
    #define SCREEN_I2C_SDA_PIN -1
  #endif
  #ifndef SCREEN_I2C_SCL_PIN
    #define SCREEN_I2C_SCL_PIN -1
  #endif
#endif

#define INCLUDE_INT_MATH_TEST 1
#define INCLUDE_FLOAT_MATH_TEST 1
#define INCLUDE_SORT_TEST 1
#define INCLUDE_MATRIX_TEST 1
#define INCLUDE_CRC32_TEST 1
#define INCLUDE_MEM_TEST 1
#define INCLUDE_GPIO_TEST 1
#define INCLUDE_MULTITASK_TEST 0

// I2C address for SSD1306
#ifndef SCREEN_I2C_ADDR
  #define SCREEN_I2C_ADDR 0x3C
#endif

// ---------- GPIO benchmark ----------
#ifndef BENCH_GPIO_PIN
  #if defined(LED_BUILTIN)
    #define BENCH_GPIO_PIN LED_BUILTIN
  #else
    #define BENCH_GPIO_PIN 2
  #endif
#endif


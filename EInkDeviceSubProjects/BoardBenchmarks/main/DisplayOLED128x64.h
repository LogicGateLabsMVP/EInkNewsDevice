#pragma once
#include "Config.h"
#include "Display.h"

#if SUPPORT_SCREEN && SCREEN_128X64_OLED
  #include <Wire.h>
  #include <Adafruit_GFX.h>
  #include <Adafruit_SSD1306.h>

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

class FDisplayOLED128x64 : public FDisplay 
{
public:

  FDisplayOLED128x64(){}

  bool Begin() override 
  {
#if (defined(ARDUINO_ARCH_ESP8266) || defined(ARDUINO_ARCH_ESP32))
      Wire.begin(SCREEN_I2C_SDA_PIN, SCREEN_I2C_SCL_PIN);
#else
      Wire.begin(); // AVR/Leonardo: SDA=D2, SCL=D3 chosen by the core
#endif

    if (!display.begin(SSD1306_SWITCHCAPVCC, SCREEN_I2C_ADDR)) 
    {
      Serial.println(F("SSD1306 allocation failed"));
      for (;;);
    }

    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 0);

    return true;
  }

  void Clear() override 
  {
    display.clearDisplay();
  }

  void Show(bool bWrapText) override 
  {
    String formattedText = bWrapText ? WrapText(GetText(), display.width()) : GetText();
    display.print(formattedText);
    display.display();
  }

private:

  String WrapText(String text, int maxWidth) 
  {
    String wrappedText = "";
    String currentLine = "";
    String word = "";

    for (int i = 0; i < text.length(); i++) {
      char c = text.charAt(i);
      if (c == ' ' || i == text.length() - 1) {
        if (i == text.length() - 1) {
          word += c;
        }

        int16_t x1, y1;
        uint16_t w, h;
        
        // Test if the current line + the new word fits
        display.getTextBounds(currentLine + word, 0, 0, &x1, &y1, &w, &h);
  
        if (w > maxWidth) {
          // The new word makes the line too long, so break here
          wrappedText += currentLine + '\n';
          currentLine = word + ' ';
        } else {
          // The new word fits, add it to the current line
          currentLine += word + ' ';
        }
        word = ""; // Reset for the next word
      } else {
        word += c;
      }
    }

    // Add the last remaining line
    wrappedText += currentLine;
    return wrappedText;
  }

};
#endif

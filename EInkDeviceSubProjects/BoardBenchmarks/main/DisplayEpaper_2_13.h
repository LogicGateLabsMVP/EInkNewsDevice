#pragma once
#include "Config.h"
#include "Display.h"

#if SUPPORT_SCREEN && SCREEN_EPAPER_2_13
#include <GxEPD2_BW.h>
#include <GxEPD2_3C.h>
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeMonoBold12pt7b.h>

#define MAX_DISPLAY_BUFFER_SIZE 800 // safe for NodeMCU RAM
#define MAX_HEIGHT(EPD) (EPD::HEIGHT <= (MAX_DISPLAY_BUFFER_SIZE / (EPD::WIDTH / 8)) ? EPD::HEIGHT : (MAX_DISPLAY_BUFFER_SIZE / (EPD::WIDTH / 8)))

  class FDisplayOLED128x64 : public FDisplay 
  {
  public:
    FDisplayOLED128x64() {}
    bool Begin() override 
	{
      
      return true;
    }

    void Clear() override {  }
    void Show() override  {  }

    void DrawBenchmark(const char* name, const char* result) override 
    {
    }
    
  private:
  };
#endif

#include <Arduino.h>
#include "Config.h"

#include "Benchmark.h"

#if INCLUDE_INT_MATH_TEST
static Benchmark_IntMath          gIntMath;
#endif
#if INCLUDE_FLOAT_MATH_TEST
static Benchmark_FloatMath        gFloatMath;
#endif
#if INCLUDE_MEM_TEST
static Benchmark_MemCopy          gMemCopy;
#endif
#if INCLUDE_CRC32_TEST
static Benchmark_CRC32            gCRC;
#endif
#if INCLUDE_SORT_TEST
static Benchmark_Sort             gSort;
#endif
#if INCLUDE_MATRIX_TEST
static Benchmark_MatrixMul4x4     gMatMul;
#endif
#if INCLUDE_GPIO_TEST
static Benchmark_GPIO_Toggle      gGPIO;
#endif
#if INCLUDE_MULTITASK_TEST
static Benchmark_Multitask_ESP32  gMT_ESP32;
#endif

#include "Display.h"

#if SUPPORT_SCREEN && SCREEN_128X32_OLED
  #include "DisplayOLED128x32.h"
#elif SUPPORT_SCREEN && SCREEN_128X64_OLED
  #include "DisplayOLED128x64.h"
#endif

// =================== DISPLAY HANDLE ======================
#if SUPPORT_SCREEN
static FDisplay* gDisplay = nullptr;
#endif

static FBenchmark* gBenches[] = 
{
#if INCLUDE_INT_MATH_TEST
  &gIntMath,
#endif
#if INCLUDE_FLOAT_MATH_TEST
  &gFloatMath,
#endif
#if INCLUDE_SORT_TEST
  &gSort,
#endif
#if INCLUDE_MATRIX_TEST
  &gMatMul,
#endif
#if INCLUDE_CRC32_TEST
  &gCRC,
#endif
#if INCLUDE_MEM_TEST
  &gMemCopy,
#endif
#if INCLUDE_GPIO_TEST
  &gGPIO,
#endif
#if INCLUDE_MULTITASK_TEST
  &gMT_ESP32,   // on non‑ESP32 it returns "N/A"-ish numbers (ops=0), still okay
#endif
};
static const size_t gBenchCount = sizeof(gBenches)/sizeof(gBenches[0]);

// =================== RUN STATE ===========================
static size_t   gNextBench = 0;       // index of the next benchmark to run

// =================== ARDUINO LIFECYCLE ===================
void setup() 
{
  Serial.begin(115200);
  delay(200);

#if SUPPORT_SCREEN
  #if SCREEN_128X32_OLED
    static FDisplayOLED128x32 disp; 
    gDisplay = &disp;
  #elif SCREEN_128X64_OLED
    static FDisplayOLED128x64 disp; 
    gDisplay = &disp;
  #else
    gDisplay = nullptr;
  #endif

  gDisplay = &disp;
  gDisplay->Begin();
#else
  Serial.println(F("[Display] disabled; using Serial only."));
#endif

  // Prepare GPIO bench pin once
  pinMode(BENCH_GPIO_PIN, OUTPUT);
  digitalWrite(BENCH_GPIO_PIN, LOW);

  gDisplay->Clear();
}

void loop() 
{
  if (gNextBench < gBenchCount) 
  {
    FBenchmark* b = gBenches[gNextBench];

    b->RunBenchmark();
    String name = b->GetBenchmarkName();
    String res  = b->GetResultString();
    if (gDisplay)
    {
      //gDisplay->Clear();
      gDisplay->SetText(String(name) + " - " + res + "ms\n");
      gDisplay->Show();
    }

    gNextBench++;
  }
  
  delay(1000);
}

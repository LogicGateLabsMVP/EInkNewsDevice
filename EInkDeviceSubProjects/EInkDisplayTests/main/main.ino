/* ======================================================================
   E-Paper Diagnostic Suite (NodeMCU ESP8266 + 2.13" SSD1680 / GxEPD2)
   Unreal-Style Naming: FTypes, PascalCase functions, b* booleans.
   Includes SD BMP viewer (/image.bmp, 24-bit uncompressed).
   - NEW: Fresh 3D pipeline (camera + perspective)
   - Cube & Sphere sized sanely, far from camera
   - SD image logs remain for easy debugging
   ====================================================================== */

#include <FS.h>
#include <SPI.h>
#include <SD.h>
#include <math.h>
#include <vector>

#include <GxEPD2_BW.h>
#include <U8g2_for_Adafruit_GFX.h>
#include <u8g2_fonts.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif
#ifndef M_PI_2
#define M_PI_2 1.57079632679489661923f
#endif

/* A small camera + perspective mapper */
struct FCamera
{
  float   Focal{200.0f};   // pixels *at z=1*
  float   CamDist{6.5f};   // camera is +Z away from origin
  int16_t CX{125};         // screen center X
  int16_t CY{70};          // screen center Y

  FCamera() = default;
  FCamera(float InFocal, float InCamDist, int16_t InCX, int16_t InCY)
    : Focal(InFocal), CamDist(InCamDist), CX(InCX), CY(InCY) {}
};

/* ----------------------------
   Math / 3D Helpers (tiny)
   ---------------------------- */
class FVector3
{
public:
  float X{0}, Y{0}, Z{0};
  FVector3() = default;
  FVector3(float InX,float InY,float InZ):X(InX),Y(InY),Z(InZ){}
};

static FVector3 RotateXYZ(const FVector3& V, float Rx, float Ry, float Rz)
{
  // Rz
  const float cz = cosf(Rz), sz = sinf(Rz);
  float x =  V.X*cz - V.Y*sz;
  float y =  V.X*sz + V.Y*cz;
  float z =  V.Z;

  // Ry
  const float cy = cosf(Ry), sy = sinf(Ry);
  float x2 =  x*cy + z*sy;
  float z2 = -x*sy + z*cy;
  float y2 =  y;

  // Rx
  const float cx = cosf(Rx), sx = sinf(Rx);
  float y3 =  y2*cx - z2*sx;
  float z3 =  y2*sx + z2*cx;

  return FVector3(x2, y3, z3);
}

static bool ProjectPersp(const FVector3& Pw, const FCamera& C, int16_t& OutX, int16_t& OutY)
{
  // Translate world -> camera: camera looks toward -Z; our model sits near origin.
  const float zc = Pw.Z + C.CamDist;     // push scene away from camera
  if (zc <= 0.1f) return false;          // behind/too close to near plane
  const float px = (C.Focal * Pw.X) / zc;
  const float py = (C.Focal * Pw.Y) / zc;
  OutX = (int16_t)(C.CX + px);
  OutY = (int16_t)(C.CY - py);
  return true;
}

/* ----------------------------
   Board / Pins (ESP8266 NodeMCU)
   ---------------------------- */
static constexpr uint8_t PIN_SD_CS   = D4;
static constexpr uint8_t PIN_SD_MOSI = D7;
static constexpr uint8_t PIN_SD_MISO = D6;
static constexpr uint8_t PIN_SD_SCK  = D5;

static constexpr uint8_t PIN_EP_CS   = D8; // e-paper
static constexpr uint8_t PIN_EP_DC   = D2;
static constexpr uint8_t PIN_EP_RST  = D1;
static constexpr uint8_t PIN_EP_BUSY = D0;

/* Panel (2.13" DEPG0213BN 122x250, SSD1680) */
using TPanel = GxEPD2_213_BN;

/* ----------------------------
   Small Helpers
   ---------------------------- */
static inline uint32_t SecToMs(uint32_t S) { return S * 1000UL; }

/* ----------------------------
   Display Wrapper
   ---------------------------- */
class FEInkCanvas
{
public:
  FEInkCanvas(uint8_t Cs, uint8_t Dc, uint8_t Rst, uint8_t Busy)
  : Display(TPanel(Cs, Dc, Rst, Busy))
  {}

  void Initialize()
  {
    pinMode(PIN_EP_CS, OUTPUT);
    digitalWrite(PIN_EP_CS, HIGH);

    Display.init(115200, true, 50, false);
    Display.setRotation(1); // Landscape: 250 x 122

    U8.begin(Display);
    U8.setFontDirection(0);

    SetColorScheme(/*bBlackBg=*/false);
  }

  void SetColorScheme(bool bBlackBg)
  {
    if (bBlackBg) { Fg = GxEPD_WHITE; Bg = GxEPD_BLACK; }
    else          { Fg = GxEPD_BLACK; Bg = GxEPD_WHITE; }
    U8.setForegroundColor(Fg);
    U8.setBackgroundColor(Bg);
  }

  int32_t Width()  const { return Display.width();  }
  int32_t Height() const { return Display.height(); }

  void DrawHeader(const char* Title)
  {
    U8.setFont(u8g2_font_10x20_t_cyrillic);
    const int Ascent = U8.getFontAscent();
    const int Descent= U8.getFontDescent();
    const int MarginX = 6, MarginY = 6;
    const int BaselineY = MarginY + Ascent;

    U8.drawUTF8(MarginX, BaselineY, Title ? Title : "");
    const int LineY = BaselineY - Descent + 4;
    Display.drawLine(MarginX, LineY, Width() - MarginX, LineY, Fg);
  }

  template<typename TFunc>
  void DrawPage(TFunc Fn)
  {
    Display.setFullWindow();
    Display.firstPage();
    do
    {
      Display.fillScreen(Bg);
      Fn();
      yield();
    }
    while (Display.nextPage());
  }

  GxEPD2_BW<TPanel, TPanel::HEIGHT> Display;
  U8G2_FOR_ADAFRUIT_GFX             U8;

  uint16_t Fg = GxEPD_BLACK;
  uint16_t Bg = GxEPD_WHITE;
};

/* ----------------------------
   Pattern Helpers
   ---------------------------- */

// 4x4 Bayer matrix, scaled 0..15
static const uint8_t GBayer4[4][4] =
{
  {  0,  8,  2, 10 },
  { 12,  4, 14,  6 },
  {  3, 11,  1,  9 },
  { 15,  7, 13,  5 }
};

static bool BayerPass(uint8_t Level0_255, int X, int Y)
{
  uint8_t Threshold = GBayer4[Y & 3][X & 3] * 16; // 0..240
  return (Level0_255 > Threshold);
}

/* ----------------------------
   SD Image Loader (BMP 24-bit) + Logs
   ---------------------------- */
struct FImage
{
  bool   bTried{false};
  bool   bLoaded{false};
  int    W{0};
  int    H{0};
  String Log; // step-by-step diagnostics
  // 1 byte per pixel, 0=white, 1=black
  std::vector<uint8_t> Pixels;
};

class FSDImage
{
public:
  explicit FSDImage(const char* InPath) : Path(InPath) {}

  bool EnsureLoaded()
  {
    if (Img.bTried) return Img.bLoaded;
    Img.bTried = true;
    Img.Log = "";

    AddLog("Begin SD image load");

    // Keep e-paper deselected while SD uses SPI
    pinMode(PIN_EP_CS, OUTPUT);
    digitalWrite(PIN_EP_CS, HIGH);

    pinMode(PIN_SD_CS, OUTPUT);
    digitalWrite(PIN_SD_CS, HIGH);

  #if defined(ARDUINO_ARCH_ESP8266)
    SPI.pins(PIN_SD_SCK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);
  #endif

    AddLog("SD.begin(...)");
    if (!SD.begin(PIN_SD_CS)) { AddLog("ERROR: SD.begin failed"); return false; }
    AddLog("SD OK");

    bool bOk = LoadBmp24(Path);
    if (bOk) AddLog("SUCCESS");
    return (Img.bLoaded = bOk);
  }

  const FImage& Get() const { return Img; }

private:
  const char* Path;
  FImage      Img;

  void AddLog(const char* s)
  {
    if (Img.Log.length() > 0) Img.Log += '\n';
    Img.Log += s;
  }

  static uint16_t ReadLE16(File& f)
  {
    uint8_t b0 = f.read();
    uint8_t b1 = f.read();
    return (uint16_t)b0 | ((uint16_t)b1 << 8);
  }

  static uint32_t ReadLE32(File& f)
  {
    uint32_t b0 = f.read();
    uint32_t b1 = f.read();
    uint32_t b2 = f.read();
    uint32_t b3 = f.read();
    return b0 | (b1<<8) | (b2<<16) | (b3<<24);
  }

  bool LoadBmp24(const char* FilePath)
  {
    AddLog("Open file");
    File f = SD.open(FilePath, FILE_READ);
    if (!f) { AddLog("ERROR: open(/image.bmp) failed"); return false; }

    int b0 = f.read(), b1 = f.read();
    if (b0 != 'B' || b1 != 'M') { AddLog("ERROR: Not a BMP (signature)"); f.close(); return false; }
    (void)ReadLE32(f); // file size
    (void)ReadLE16(f);
    (void)ReadLE16(f);
    uint32_t PixelOffset = ReadLE32(f);

    uint32_t HeaderSize = ReadLE32(f); // DIB header
    if (HeaderSize < 40) { AddLog("ERROR: DIB header < 40"); f.close(); return false; }

    int32_t  BmpW   = (int32_t)ReadLE32(f);
    int32_t  BmpH   = (int32_t)ReadLE32(f);
    uint16_t Planes = ReadLE16(f);
    uint16_t Bpp    = ReadLE16(f);
    uint32_t Comp   = ReadLE32(f);
    (void)ReadLE32(f); // image size
    (void)ReadLE32(f); // xppm
    (void)ReadLE32(f); // yppm
    (void)ReadLE32(f); // colors
    (void)ReadLE32(f); // important

    if (Planes != 1) { AddLog("ERROR: Planes != 1"); f.close(); return false; }
    if (Comp != 0)   { AddLog("ERROR: Compressed BMP not supported"); f.close(); return false; }
    if (Bpp != 24)   { AddLog("ERROR: Only 24bpp supported"); f.close(); return false; }

    bool bTopDown = (BmpH < 0);
    if (BmpH < 0) BmpH = -BmpH;

    if (BmpW <= 0 || BmpH <= 0 || BmpW > 800 || BmpH > 800) { AddLog("ERROR: Invalid/too large dimensions"); f.close(); return false; }

    Img.W = BmpW;
    Img.H = BmpH;
    Img.Pixels.assign((size_t)Img.W * (size_t)Img.H, 0);

    // Jump to pixel array
    f.seek(PixelOffset);

    // Each row: padded to 4-byte boundary
    uint32_t RowSize = ((BmpW * 3 + 3) & ~3);

    // Read line by line
    char buf[32];
    snprintf(buf, sizeof(buf), "Reading %dx%d", Img.W, Img.H);
    AddLog(buf);

    for (int y = 0; y < BmpH; ++y)
    {
      uint32_t RowPos = bTopDown ? y : (BmpH - 1 - y);

      for (int x = 0; x < BmpW; ++x)
      {
        int B = f.read();
        int G = f.read();
        int R = f.read();
        if (B < 0 || G < 0 || R < 0) { AddLog("ERROR: Short read in pixel data"); f.close(); return false; }

        // Luma to mono
        uint16_t L = (uint16_t)((R * 299U + G * 587U + B * 114U) / 1000U);
        uint8_t  bw = (L < 128) ? 1 : 0; // 1=black, 0=white

        Img.Pixels[(size_t)RowPos * (size_t)BmpW + (size_t)x] = bw;
      }

      // Skip row padding
      uint32_t consumed = (uint32_t)BmpW * 3U;
      uint32_t pad = RowSize - consumed;
      while (pad--) { if (f.read() < 0) { AddLog("ERROR: Short read in row padding"); f.close(); return false; } }

      if ((y & 7) == 0) yield();
    }

    f.close();
    AddLog("Decode OK");
    return true;
  }
};

/* ----------------------------
   Diagnostics
   ---------------------------- */
class FEPaperDiagnostics
{
public:
  explicit FEPaperDiagnostics(FEInkCanvas& InCanvas)
  : Canvas(InCanvas), ImgViewer("/image.bmp")
  {}

  void Begin()
  {
    LastSwitchMs = millis();
    DrawCurrentPage();
  }

  void Tick()
  {
    const uint32_t Now = millis();
    if (Now - LastSwitchMs >= SecToMs(ScreenSeconds))
    {
      PageIndex = (PageIndex + 1) % PageCount;
      LastSwitchMs = Now;
      DrawCurrentPage();
    }
  }

  void DrawCurrentPage()
  {
    switch (PageIndex)
    {
      case 0:  DrawWelcome();         break;
      case 1:  DrawImageIfAny();      break; // SD image test with logs
      case 2:  DrawTextSizes();       break;
      case 3:  DrawTextAlignWrap();   break;
      case 4:  DrawRulersGrid();      break;
      case 5:  DrawPrimitives2D();    break;
      case 6:  DrawPatternFills();    break;
      case 7:  DrawDitherGradient();  break;
      case 8:  DrawWireCubePose(0);   break;
      case 9:  DrawWireCubePose(1);   break;
      case 10: DrawWireCubePose(2);   break;
      case 11: DrawWireSphere();      break;
    }
  }

private:
  FEInkCanvas& Canvas;

  uint8_t  PageIndex   = 0;
  uint32_t LastSwitchMs= 0;
  static constexpr uint8_t PageCount     = 12;
  static constexpr uint8_t ScreenSeconds = 7;

  // SD image
  FSDImage ImgViewer;

  /* ---------- Pages ---------- */

  void DrawWelcome()
  {
    Canvas.DrawPage([&]()
    {
      Canvas.DrawHeader("E-Paper Diagnostics");
      // Title only; clean canvas
    });
  }

  void DrawImageIfAny()
  {
    const bool bHave = ImgViewer.EnsureLoaded() && ImgViewer.Get().bLoaded;

    Canvas.DrawPage([&]()
    {
      Canvas.DrawHeader("SD Image");

      const int Margin  = 6;
      const int HeaderH = 28;

      if (!bHave) {
        // Show logs so you can see where it failed
        const FImage& I = ImgViewer.Get();
        Canvas.U8.setFont(u8g2_font_6x12_tf);
        DrawWrapped(I.Log.length() ? I.Log.c_str() : "No SD or /image.bmp (24bpp) not found",
                    Margin, HeaderH + 6, Canvas.Width() - 2*Margin, Canvas.Height() - (HeaderH + 12));
        return;
      }

      const FImage& I = ImgViewer.Get();

      // Fit image into inner area with margins
      const int DestW  = Canvas.Width()  - 2*Margin;
      const int DestH  = Canvas.Height() - HeaderH - Margin; // below header
      const int X0     = Margin;
      const int Y0     = HeaderH;

      // Keep aspect ratio
      float sx = (float)DestW / (float)I.W;
      float sy = (float)DestH / (float)I.H;
      float s  = (sx < sy) ? sx : sy;
      if (s > 1.0f) s = 1.0f; // no upscale

      int Wdraw = (int)(I.W * s);
      int Hdraw = (int)(I.H * s);
      int Xoff  = X0 + (DestW - Wdraw)/2;
      int Yoff  = Y0 + (DestH - Hdraw)/2;

      // Nearest-neighbor scaling
      for (int y = 0; y < Hdraw; ++y)
      {
        int syi = (int)((float)y / s);
        for (int x = 0; x < Wdraw; ++x)
        {
          int sxi = (int)((float)x / s);
          uint8_t bw = I.Pixels[(size_t)syi * (size_t)I.W + (size_t)sxi];
          if (bw) Canvas.Display.drawPixel(Xoff + x, Yoff + y, Canvas.Fg);
        }
        if ((y & 7) == 0) yield();
      }
    });
  }

  void DrawTextSizes()
  {
    Canvas.DrawPage([&]()
    {
      Canvas.DrawHeader("Text Sizes");

      int y = 34;

      Canvas.U8.setFont(u8g2_font_6x12_tf);
      Canvas.U8.drawUTF8(6, y,  "6x12  The quick brown fox…"); y += 14;

      Canvas.U8.setFont(u8g2_font_9x18_tf);
      Canvas.U8.drawUTF8(6, y,  "9x18  The quick brown fox…"); y += 20;

      Canvas.U8.setFont(u8g2_font_10x20_t_cyrillic);
      Canvas.U8.drawUTF8(6, y,  "10x20 Cyrillic: Привіт світе!"); y += 22;

      Canvas.U8.setFont(u8g2_font_lubBI12_tf);
      Canvas.U8.drawUTF8(6, y,  "LubBI12 italic bold sample"); y += 18;

      Canvas.U8.setFont(u8g2_font_unifont_t_cyrillic);
      Canvas.U8.drawUTF8(6, y,  "Unifont — wide unicode coverage");
    });
  }

  void DrawTextAlignWrap()
  {
    Canvas.DrawPage([&]()
    {
      Canvas.DrawHeader("Alignment & Wrap");

      const int W = Canvas.Width();

      Canvas.U8.setFont(u8g2_font_9x18_tf);

      const char* L = "Left";
      const char* C = "Center";
      const char* R = "Right";

      int Y = 40;
      Canvas.U8.drawUTF8(6,  Y, L);
      int TwC = Canvas.U8.getUTF8Width(C);
      Canvas.U8.drawUTF8((W - TwC)/2, Y, C);
      int TwR = Canvas.U8.getUTF8Width(R);
      Canvas.U8.drawUTF8(W - TwR - 6, Y, R);

      Canvas.U8.setFont(u8g2_font_unifont_t_cyrillic);
      const char* Para = "This paragraph demonstrates pseudo word-wrapping on the e-paper surface. "
                         "Long words will flow to the next line. Cyrillic: пример текста.";

      const int Margin = 6;
      const int BoxY   = 58;
      const int BoxH   = Canvas.Height() - BoxY - Margin;
      const int BoxW   = W - 2*Margin;

      DrawWrapped(Para, Margin, BoxY, BoxW, BoxH);
    });
  }

  void DrawRulersGrid()
  {
    Canvas.DrawPage([&]()
    {
      Canvas.DrawHeader("Rulers & Grid");

      const int W = Canvas.Width();
      const int H = Canvas.Height();

      Canvas.Display.drawRect(4, 28, W-8, H-34, Canvas.Fg);

      for (int x = 6; x < W-6; x += 10)
        Canvas.Display.drawLine(x, 28, x, H-6, Canvas.Fg);
      for (int y = 30; y < H-6; y += 10)
        Canvas.Display.drawLine(4, y, W-4, y, Canvas.Fg);

      for (int x = 6; x < W-6; x += 5)
        for (int y = 30; y < H-6; y += 5)
          Canvas.Display.drawPixel(x, y, Canvas.Fg);
    });
  }

  void DrawPrimitives2D()
  {
    Canvas.DrawPage([&]()
    {
      Canvas.DrawHeader("2D Primitives");

      Canvas.Display.drawLine(8, 40, 120, 80, Canvas.Fg);
      Canvas.Display.drawLine(120, 80, 8, 110, Canvas.Fg);
      Canvas.Display.drawLine(8, 110, 8, 40, Canvas.Fg);

      Canvas.Display.drawTriangle(130, 35, 200, 70, 140, 115, Canvas.Fg);

      Canvas.Display.drawRect(210, 34, 30, 20, Canvas.Fg);
      Canvas.Display.fillRect(210, 60, 30, 20, Canvas.Fg);

      Canvas.Display.drawCircle(45, 95, 14, Canvas.Fg);
      Canvas.Display.fillCircle(78, 95, 12, Canvas.Fg);

      Canvas.Display.drawRoundRect(160, 90, 40, 22, 6, Canvas.Fg);
    });
  }

  void DrawPatternFills()
  {
    Canvas.DrawPage([&]()
    {
      Canvas.DrawHeader("Pattern Fills");

      DrawChecker(8, 36, 80, 80, 8);
      DrawHatch(96, 36, 70, 80, 6, /*bCross=*/false);
      DrawHatch(176,36, 70, 80, 6, /*bCross=*/true);
    });
  }

  void DrawDitherGradient()
  {
    Canvas.DrawPage([&]()
    {
      Canvas.DrawHeader("Bayer Dither Gradient");

      const int X0 = 6;
      const int Y0 = 36;
      const int W  = Canvas.Width() - 12;
      const int H  = Canvas.Height() - 42;

      for (int y = 0; y < H; ++y)
      {
        for (int x = 0; x < W; ++x)
        {
          uint8_t Level = (uint8_t)((x * 255) / (W - 1));
          bool bOn = BayerPass(Level, x, y);
          if (bOn) Canvas.Display.drawPixel(X0 + x, Y0 + y, Canvas.Fg);
        }
      }
    });
  }

  /* -------- NEW 3D: Cube with camera farther away -------- */
  void DrawWireCubePose(uint8_t PoseIndex)
  {
    Canvas.DrawPage([&]()
    {
      Canvas.DrawHeader("3D Wireframe Cube");

      // Camera further away + centered
      const FCamera Cam(/*Focal*/200.0f, /*CamDist*/6.5f,
                        /*CX*/Canvas.Width()/2, /*CY*/(Canvas.Height()/2 + 6));

      // A slightly larger-than-unit cube, then rotated
      const float ModelScale = 1.20f;
      static const FVector3 BaseVerts[8] =
      {
        {-1,-1,-1},{+1,-1,-1},{+1,+1,-1},{-1,+1,-1},
        {-1,-1,+1},{+1,-1,+1},{+1,+1,+1},{-1,+1,+1}
      };

      static const uint8_t Edges[12][2] =
      {
        {0,1},{1,2},{2,3},{3,0},
        {4,5},{5,6},{6,7},{7,4},
        {0,4},{1,5},{2,6},{3,7}
      };

      // Three pleasant poses
      const float Ang[3][3] =
      {
        { 0.45f, 0.70f, 0.15f },
        { 0.95f, 0.30f, 0.35f },
        { 1.35f, 0.90f, 0.55f }
      };

      const float Rx = Ang[PoseIndex % 3][0];
      const float Ry = Ang[PoseIndex % 3][1];
      const float Rz = Ang[PoseIndex % 3][2];

      // Transform and project vertices
      FVector3 Vw[8];
      int16_t  Px[8], Py[8];
      bool     Ok[8];

      for (int i=0;i<8;++i)
      {
        FVector3 v = BaseVerts[i];
        v.X *= ModelScale; v.Y *= ModelScale; v.Z *= ModelScale;
        FVector3 r = RotateXYZ(v, Rx, Ry, Rz);      // world space
        Vw[i] = r;
        Ok[i] = ProjectPersp(r, Cam, Px[i], Py[i]); // screen space
      }

      // Draw edges if both endpoints visible
      for (int e = 0; e < 12; ++e)
      {
        uint8_t a = Edges[e][0];
        uint8_t b = Edges[e][1];
        if (Ok[a] && Ok[b])
          Canvas.Display.drawLine(Px[a], Py[a], Px[b], Py[b], Canvas.Fg);
      }
    });
  }

  /* -------- NEW 3D: Sphere with camera farther away -------- */
  void DrawWireSphere()
  {
    Canvas.DrawPage([&](){
      Canvas.DrawHeader("3D Wireframe Sphere");

      const FCamera Cam(/*Focal*/200.0f, /*CamDist*/6.5f,
                        /*CX*/Canvas.Width()/2, /*CY*/(Canvas.Height()/2 + 6));

      const float R  = 1.20f;     // sphere radius in model space
      const float Rx = 0.8f;      // nice static pose
      const float Ry = 0.35f;
      const float Rz = 0.0f;

      // Parallels (latitude)
      const int ParSteps = 9;   // excluding poles
      const int Segs     = 36;  // curve resolution

      for (int p = 1; p < ParSteps; ++p)
      {
        float t = (float)p / (float)ParSteps;       // 0..1
        float theta = t * (float)M_PI - (float)M_PI_2; // -pi/2..+pi/2

        int16_t lx = 0, ly = 0; bool havePrev=false;

        for (int s = 0; s <= Segs; ++s)
        {
          float u = (float)s / (float)Segs;     // 0..1
          float phi = u * 2.0f * (float)M_PI;

          float x = R * cosf(theta) * cosf(phi);
          float y = R * sinf(theta);
          float z = R * cosf(theta) * sinf(phi);

          FVector3 r = RotateXYZ(FVector3(x,y,z), Rx, Ry, Rz);
          int16_t px, py;
          if (ProjectPersp(r, Cam, px, py))
          {
            if (havePrev) Canvas.Display.drawLine(lx, ly, px, py, Canvas.Fg);
            lx = px; ly = py; havePrev = true;
          }
        }
      }

      // Meridians (longitude)
      const int MerSteps = 12;
      for (int m = 0; m < MerSteps; ++m)
      {
        float phi0 = ((float)m / (float)MerSteps) * 2.0f * (float)M_PI;

        int16_t lx = 0, ly = 0; bool havePrev=false;
        for (int s = 0; s <= Segs; ++s)
        {
          float v = (float)s / (float)Segs;        // 0..1
          float theta = v * (float)M_PI - (float)M_PI_2;

          float x = R * cosf(theta) * cosf(phi0);
          float y = R * sinf(theta);
          float z = R * cosf(theta) * sinf(phi0);

          FVector3 r = RotateXYZ(FVector3(x,y,z), Rx, Ry, Rz);
          int16_t px, py;
          if (ProjectPersp(r, Cam, px, py))
          {
            if (havePrev) Canvas.Display.drawLine(lx, ly, px, py, Canvas.Fg);
            lx = px; ly = py; havePrev = true;
          }
        }
      }
    });
  }

  /* ---------- Helpers for pages ---------- */

  void DrawWrapped(const char* Text, int X, int Y, int W, int H)
  {
    const int Ascent  = Canvas.U8.getFontAscent();
    const int Descent = Canvas.U8.getFontDescent();
    const int LineH   = Ascent - Descent;

    int CursorY = Y + Ascent;
    String Current, Word;

    for (const char* p = Text; ; ++p)
    {
      const char c = *p;
      const bool bEnd      = (c == '\0');
      const bool bNewline  = (c == '\n');
      const bool bSplitter = (c == ' ' || bNewline || bEnd);

      if (!bSplitter) Word += c;

      if (bSplitter)
      {
        String Candidate = Current;
        if (Current.length() > 0 && Word.length() > 0) Candidate += ' ';
        Candidate += Word;

        if (Canvas.U8.getUTF8Width(Candidate.c_str()) > W && Current.length() > 0)
        {
          Canvas.U8.drawUTF8(X, CursorY, Current.c_str());
          Current = Word;
          CursorY += LineH;
        }
        else
        {
          Current = Candidate;
        }
        Word = "";

        if (bNewline)
        {
          Canvas.U8.drawUTF8(X, CursorY, Current.c_str());
          Current = "";
          CursorY += LineH;
        }

        if (bEnd)
        {
          if (Current.length() > 0) Canvas.U8.drawUTF8(X, CursorY, Current.c_str());
          break;
        }

        if (CursorY + (-Descent) + LineH > Y + H)
        {
          Canvas.U8.drawUTF8(X, CursorY, "…");
          break;
        }
      }
    }
  }

  void DrawChecker(int X, int Y, int W, int H, int Cell)
  {
    for (int yy = 0; yy < H; ++yy)
    {
      for (int xx = 0; xx < W; ++xx)
      {
        bool bOn = (((xx/Cell) + (yy/Cell)) & 1) == 0;
        if (bOn) Canvas.Display.drawPixel(X+xx, Y+yy, Canvas.Fg);
      }
    }
  }

  void DrawHatch(int X, int Y, int W, int H, int Step, bool bCross)
  {
    // "/" family
    for (int k = 0; k <= (W - 1 + H - 1); k += Step)
    {
      int x0 = (k - (H - 1) > 0) ? (k - (H - 1)) : 0;
      int x1 = (k < (W - 1)) ? k : (W - 1);
      int y0 = k - x0;
      int y1 = k - x1;
      Canvas.Display.drawLine(X + x0, Y + y0, X + x1, Y + y1, Canvas.Fg);
    }

    if (bCross)
    {
      // "\" family
      for (int c = -(H - 1); c <= (W - 1); c += Step)
      {
        int x0 = (c > 0) ? c : 0;
        int x1 = (c + H - 1 < W) ? (c + H - 1) : (W - 1);
        int y0 = x0 - c;
        int y1 = x1 - c;
        Canvas.Display.drawLine(X + x0, Y + y0, X + x1, Y + y1, Canvas.Fg);
      }
    }
  }
};

/* ----------------------------
   Globals & Arduino Hooks
   ---------------------------- */
static FEInkCanvas        GCanvas(PIN_EP_CS, PIN_EP_DC, PIN_EP_RST, PIN_EP_BUSY);
static FEPaperDiagnostics GDiag(GCanvas);

void setup()
{
  Serial.begin(115200);
  delay(30);

  GCanvas.Initialize();
  // GCanvas.SetColorScheme(true); // uncomment to invert (white-on-black)

  GDiag.Begin();
}

void loop()
{
  GDiag.Tick();
  yield();
}

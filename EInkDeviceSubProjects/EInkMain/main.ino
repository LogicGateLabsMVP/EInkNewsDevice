/* ===========================
   Includes
   =========================== */

#include <FS.h>
#include <SD.h>
#include <SPI.h>
#include <ArduinoJson.h>

#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecureBearSSL.h>
#include <user_interface.h> // for deep sleep constants (optional)

#include <GxEPD2_BW.h>

#include <U8g2_for_Adafruit_GFX.h>
#include <u8g2_fonts.h>

#include <vector>
#include <memory>

/* ===========================
   Board / Pins (ESP8266 NodeMCU)
   =========================== */

/* I2C defaults are kept for reference / other boards */
#if defined(ARDUINO_ARCH_ESP8266)
  #ifndef SCREEN_I2C_SDA_PIN
    #define SCREEN_I2C_SDA_PIN D2
  #endif
  #ifndef SCREEN_I2C_SCL_PIN
    #define SCREEN_I2C_SCL_PIN D1
  #endif
#elif defined(ARDUINO_ARCH_AVR)
  #ifndef SCREEN_I2C_SDA_PIN
    #define SCREEN_I2C_SDA_PIN 2
  #endif
  #ifndef SCREEN_I2C_SCL_PIN
    #define SCREEN_I2C_SCL_PIN 3
  #endif
#else
  #ifndef SCREEN_I2C_SDA_PIN
    #define SCREEN_I2C_SDA_PIN -1
  #endif
  #ifndef SCREEN_I2C_SCL_PIN
    #define SCREEN_I2C_SCL_PIN -1
  #endif
#endif

/* SD card SPI pins (NodeMCU) */
static constexpr uint8_t PIN_SD_CS   = D4; // GPIO2 (boot must be HIGH) -> keep CS HIGH when idle
static constexpr uint8_t PIN_SD_MOSI = D7;
static constexpr uint8_t PIN_SD_MISO = D6;
static constexpr uint8_t PIN_SD_SCK  = D5;

/* ePaper pins (NodeMCU) */
static constexpr uint8_t PIN_EP_CS   = D8; // GPIO15 (boot must be LOW)
static constexpr uint8_t PIN_EP_DC   = D2;
static constexpr uint8_t PIN_EP_RST  = D1;
static constexpr uint8_t PIN_EP_BUSY = D0;

/* Panel type (2.13" DEPG0213BN 122x250, SSD1680) */
using TPanel = GxEPD2_213_BN;

/* Small helpers */
static inline uint32_t SecToMs(uint32_t s) { return s * 1000UL; }
static inline uint64_t SecToUs(uint32_t s) { return (uint64_t)s * 1000000ULL; }
static inline uint32_t MaxU32(uint32_t a, uint32_t b) { return (a > b) ? a : b; }

/* ===========================
   Config structures
   =========================== */

enum class EDeviceMode  : uint8_t { Default = 0, DeepSleep = 1 };
enum class EColorScheme : uint8_t { WhiteBg = 0, BlackBg  = 1 };

struct WiFiCred
{
  String SSID;
  String Password;
};

struct NewsServiceCfg
{
  String Name;
  String Address;  // full URL (may include query)
  String APIKey;
  uint32_t UpdateCooldownSeconds = 1800; // default 30 min
};

struct AppConfig
{
  std::vector<WiFiCred> WiFiList;
  NewsServiceCfg   News;
  uint32_t         RotateSeconds = 30;    // article rotation
  bool             DebugLogs = true;
  EDeviceMode      DeviceMode = EDeviceMode::Default;
  EColorScheme     ColorScheme = EColorScheme::WhiteBg; // NEW
};

/* ===========================
   FEInkDisplay
   =========================== */

class FEInkDisplay
{
public:
  FEInkDisplay(uint8_t Cs, uint8_t Dc, uint8_t Rst, uint8_t Busy)
  : Display(TPanel(Cs, Dc, Rst, Busy))
  {}

  void Initialize()
  {
    // Make sure both CS lines are idled HIGH before any SPI clients talk
    pinMode(PIN_SD_CS, OUTPUT);
    digitalWrite(PIN_SD_CS, HIGH);
    pinMode(PIN_EP_CS, OUTPUT);
    digitalWrite(PIN_EP_CS, HIGH);

    Display.init(115200, true, 50, false);
    Display.setRotation(1); // Landscape: width=250, height=122

    U8g2.begin(Display);
    U8g2.setFontDirection(0);
    // default scheme on boot; can be overridden via SetColorScheme()
    fg = GxEPD_BLACK; bg = GxEPD_WHITE;
    U8g2.setForegroundColor(fg);
    U8g2.setBackgroundColor(bg);
  }

  // Switch between white/black background (and flip text color)
  void SetColorScheme(EColorScheme scheme)
  {
    if (scheme == EColorScheme::BlackBg) { fg = GxEPD_WHITE; bg = GxEPD_BLACK; }
    else                                  { fg = GxEPD_BLACK; bg = GxEPD_WHITE; }
    U8g2.setForegroundColor(fg);
    U8g2.setBackgroundColor(bg);
  }

  void ShowSplash(const char* line1, const char* line2)
  {
    SafeLog(line1, line2);
  }

  // Throttled e-ink log (avoids back-to-back full refreshes)
  void SafeLog(const String& Title, const String& Body, uint32_t minGapMs = 600)
  {
    const uint32_t now = millis();
    if (now - LastLogMs < minGapMs && Title == LastTitle && Body == LastBody)
      return; // same message too soon – skip

    yield();
    delay(5);

    DrawTitleDescription(Title.c_str(), Body.c_str());

    LastLogMs = millis();
    LastTitle = Title;
    LastBody  = Body;

    yield();
    delay(5);
  }

  void DrawTitleDescription(const char* Title, const char* Description)
  {
    Display.setFullWindow();
    yield();
    Display.firstPage();
    do
    {
      Display.fillScreen(bg);
      const int MarginX = 6;
      const int MarginY = 6;

      // ----- Title (bold-ish + larger) -----
      U8g2.setFont(u8g2_font_10x20_t_cyrillic);
      const int tAscent  = U8g2.getFontAscent();
      const int tDescent = U8g2.getFontDescent();

      const int TitleBaselineY = MarginY + tAscent;
      const int TitleX         = MarginX;
      DrawUTF8(TitleX, TitleBaselineY, Title ? Title : "");

      const int TitleBottomY = TitleBaselineY - tDescent;

      // Separator (use foreground color)
      const int LineY = TitleBottomY + 4;
      Display.drawLine(MarginX, LineY, Display.width() - MarginX, LineY, fg);

      // ----- Description (regular) -----
      U8g2.setFont(u8g2_font_unifont_t_cyrillic);
      const int dAscent  = U8g2.getFontAscent();
      const int dDescent = U8g2.getFontDescent();
      const int dLineH   = dAscent - dDescent;

      const int ParagraphX      = MarginX;
      const int ParagraphYStart = LineY + 6;
      const int ParagraphWidth  = Display.width() - 2 * MarginX;
      const int ParagraphYEnd   = Display.height() - MarginY;

      RenderParagraphUTF8(Description ? Description : "", ParagraphX, ParagraphYStart, ParagraphWidth,
                          ParagraphYEnd, dLineH, dAscent, dDescent);
      yield();
    }
    while (Display.nextPage());
  }

private:
  GxEPD2_BW<TPanel, TPanel::HEIGHT> Display;
  U8G2_FOR_ADAFRUIT_GFX             U8g2;

  // current colors (foreground/text and background)
  uint16_t fg = GxEPD_BLACK;
  uint16_t bg = GxEPD_WHITE;

  // last log state to coalesce duplicates
  uint32_t LastLogMs = 0;
  String   LastTitle;
  String   LastBody;

  int TextWidthUTF8(const String& s) { return U8g2.getUTF8Width(s.c_str()); }

  void DrawUTF8(int x, int baselineY, const char* text)
  {
    U8g2.drawUTF8(x, baselineY, text ? text : "");
  }

  // Greedy UTF-8 word-wrap
  void RenderParagraphUTF8(const char* Text,
                           int X, int YStart,
                           int Width, int YEnd,
                           int lineH, int ascent, int descent)
  {
    if (!Text) return;

    int CursorY = YStart + ascent;  // baseline of first line
    String Current;
    String Word;

    for (const char* p = Text; ; ++p)
    {
      char c = *p;
      bool bEnd      = (c == '\0');
      bool bNewline  = (c == '\n');
      bool bSplitter = (c == ' ' || bNewline || bEnd);

      if (!bSplitter)
        Word += c;

      if (bSplitter)
      {
        String Candidate = Current;
        if (Current.length() > 0 && Word.length() > 0)
          Candidate += ' ';
        Candidate += Word;

        if (TextWidthUTF8(Candidate) > Width && Current.length() > 0)
        {
          U8g2.drawUTF8(X, CursorY, Current.c_str());
          Current = Word;
          CursorY += lineH;
        }
        else
        {
          Current = Candidate;
        }

        Word = "";

        if (bNewline)
        {
          U8g2.drawUTF8(X, CursorY, Current.c_str());
          Current = "";
          CursorY += lineH;
        }

        if (bEnd)
        {
          if (Current.length() > 0)
          {
            U8g2.drawUTF8(X, CursorY, Current.c_str());
            CursorY += lineH;
          }
          break;
        }

        // Stop if out of space
        if (CursorY + (-descent) + lineH > YEnd)
        {
          U8g2.drawUTF8(X, CursorY, "…");
          break;
        }
      }
    }
  }
};

/* ===========================
   Storage (SD /config.json)
   =========================== */

struct AppConfig;

class FStorage
{
public:
  bool Initialize()
  {
  #if defined(ARDUINO_ARCH_ESP8266)
    SPI.pins(PIN_SD_SCK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);
  #endif
    // Make sure e-paper CS is HIGH (idle) while SD init toggles the bus
    pinMode(PIN_EP_CS, OUTPUT);
    digitalWrite(PIN_EP_CS, HIGH);
    yield();

    return SD.begin(PIN_SD_CS);
  }

  // Reads config, compatible with your original JSON
  bool LoadConfig(const char* Path, AppConfig& Out)
  {
    File F = SD.open(Path, FILE_READ);
    if (!F) return false;

    StaticJsonDocument<4096> Doc;
    auto err = deserializeJson(Doc, F);
    F.close();
    if (err) return false;

    // WiFi list
    JsonArray nets = Doc["WiFiData"]["NetworksToTry"].as<JsonArray>();
    if (!nets.isNull())
    {
      for (JsonObject n : nets)
      {
        WiFiCred c;
        c.SSID     = n["Login"]    | String();
        c.Password = n["Password"] | String();
        if (c.SSID.length() > 0)
          Out.WiFiList.push_back(c);
      }
    }

    // News service
    JsonArray services = Doc["NewsData"]["Services"].as<JsonArray>();
    if (!services.isNull() && services.size() > 0)
    {
      JsonObject s = services[0];
      Out.News.Name      = s["Name"]    | "NewsAPIOrg";
      Out.News.Address   = s["Address"] | "https://newsapi.org/v2/top-headlines?country=us&pageSize=5";
      Out.News.APIKey    = s["APIKey"]  | String();
      Out.News.UpdateCooldownSeconds = s["UpdateCooldownSeconds"] | 1800;
    }

    // UI / rotation config
    Out.RotateSeconds = Doc["UI"]["RotateSeconds"] | 30;

    // Background color (NEW)
    {
      String bg = Doc["UI"]["BackgroundColor"] | "white";
      bg.trim(); bg.toLowerCase();
      if (bg == "black") Out.ColorScheme = EColorScheme::BlackBg;
      else               Out.ColorScheme = EColorScheme::WhiteBg;
    }

    // Runtime: debug + device mode
    Out.DebugLogs = Doc["Runtime"]["DebugLogs"] | true;
    String mode = Doc["Runtime"]["DeviceMode"] | String("Default");
    mode.trim(); mode.toLowerCase();
    if (mode == "deepsleep") Out.DeviceMode = EDeviceMode::DeepSleep;
    else Out.DeviceMode = EDeviceMode::Default;

    // Trim accidental whitespace/newlines from URL and key
    Out.News.Address.trim();
    Out.News.APIKey.trim();

    return true;
  }
};

/* ===========================
   Network / News client
   =========================== */

struct Article { String title; String description; String source; };

static String ExtractHostFromUrl(const String& url)
{
  int s = url.indexOf("://");
  s = (s >= 0) ? s + 3 : 0;
  int e = url.indexOf('/', s);
  if (e < 0) e = url.length();
  String host = url.substring(s, e);
  if (host.startsWith("www.")) host.remove(0, 4);
  return host;
}

class FNewsClient
{
public:
  explicit FNewsClient(const NewsServiceCfg& cfg) : Cfg(cfg) {}

  // Ensures Wi-Fi. If not connected, tries scan-preferred SSID,
  // then falls back to sequential infinite cycling through the list.
  bool EnsureWiFi(const std::vector<WiFiCred>& creds, FEInkDisplay* DisplayForLogs = nullptr, uint32_t timeoutMs = 20000)
  {
    if (WiFi.status() == WL_CONNECTED) return true;

    if (creds.empty())
    {
      if (DisplayForLogs) DisplayForLogs->SafeLog("Wi-Fi", "No SSIDs configured.");
      return false;
    }

    WiFi.mode(WIFI_STA);
    WiFi.disconnect(true);
    delay(100);
    yield();

    if (DisplayForLogs) DisplayForLogs->SafeLog("Wi-Fi", "Scanning networks…");
    int n = WiFi.scanNetworks(/*async=*/false, /*hidden=*/true);

    // Try best known SSID from scan first (one-shot)
    if (n > 0)
    {
      int bestIndex = -1;
      int bestRSSI  = -1000;
      String bestSSID, bestPass;

      for (int i = 0; i < n; ++i)
      {
        String ssid = WiFi.SSID(i);
        int rssi    = WiFi.RSSI(i);
        for (size_t k = 0; k < creds.size(); ++k)
        {
          if (ssid == creds[k].SSID && rssi > bestRSSI)
          {
            bestRSSI = rssi;
            bestSSID = creds[k].SSID;
            bestPass = creds[k].Password;
            bestIndex = i;
          }
        }
      }

      if (bestIndex >= 0)
      {
        if (DisplayForLogs) DisplayForLogs->SafeLog("Wi-Fi", String("Connecting (scan):\n") + bestSSID);
        bool ok = connectOne(bestSSID.c_str(), bestPass.c_str(), timeoutMs);
        if (ok)
        {
          delay(150);
          yield();
          if (DisplayForLogs) DisplayForLogs->SafeLog("Wi-Fi", String("Connected: ") + bestSSID + "\nIP: " + WiFi.localIP().toString());
          delay(150);
          yield();
          return true;
        }
      }
      else
      {
        if (DisplayForLogs) DisplayForLogs->SafeLog("Wi-Fi", "No known SSID in scan.\nCycling list…");
      }
    }
    else
    {
      if (DisplayForLogs) DisplayForLogs->SafeLog("Wi-Fi", "No scan results.\nCycling list…");
    }

    // Infinite round-robin over configured SSIDs until connected
    return connectSequentialLoop(creds, DisplayForLogs, timeoutMs, /*pauseMs=*/1200);
  }

  bool FetchArticles(std::vector<Article>& outArticles, FEInkDisplay* Log = nullptr)
  {
    String url = Cfg.Address; url.trim();
    String apiKey = Cfg.APIKey; apiKey.trim();
    if (apiKey.isEmpty() || url.isEmpty()) {
      if (Log) Log->SafeLog("News","Missing API key or URL.");
      return false;
    }

    auto readAll = [&](HTTPClient& http, WiFiClient* stream, String& out)->bool {
      const int contentLen = http.getSize();     // -1 if unknown
      const uint32_t tmoMs = 25000;
      uint32_t tStart = millis();

      if (contentLen > 0) out.reserve((size_t)contentLen);
      else out.reserve(16384);                   // best effort

      // Read until Content-Length bytes (if known) or until close/timeout
      while ((contentLen < 0 || (int)out.length() < contentLen) &&
             (millis() - tStart) < tmoMs)
      {
        int avail = stream->available();
        if (avail <= 0) { delay(5); yield(); continue; }

        char buf[512];
        size_t toRead = (avail > (int)sizeof(buf)) ? sizeof(buf) : (size_t)avail;
        size_t n = stream->readBytes(buf, toRead);
        if (n > 0) {
          out.concat(buf, (unsigned int)n);
          tStart = millis(); // activity resets timeout
        }
        yield();
      }

      if (contentLen > 0 && (int)out.length() < contentLen) return false;
      return out.length() > 0;
    };

    // ----- Attempt 1: header key, HTTP/1.1 -----
    if (Log) Log->SafeLog("News","Starting fetch… (header)");
    std::unique_ptr<BearSSL::WiFiClientSecure> c1(new BearSSL::WiFiClientSecure);
    c1->setInsecure();
    c1->setBufferSizes(4096, 1024);
    c1->setTimeout(20000);

    HTTPClient h1;
    h1.setReuse(false);
    h1.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    h1.setUserAgent(F("ESP8266-EInkNews/1.4"));
    h1.addHeader("Connection","close");
    h1.addHeader("Accept-Encoding","identity");   // force no gzip

    if (h1.begin(*c1, url)) {
      h1.addHeader("X-Api-Key", apiKey);
      if (Log) Log->SafeLog("News","GET … (header)");
      int code = h1.GET();
      if (Log) Log->SafeLog("News", String("HTTP status: ")+code);

      if (code == HTTP_CODE_OK) {
        if (Log) Log->SafeLog("News","Streaming payload… (1)");
        WiFiClient* stream = h1.getStreamPtr();
        String payload;
        if (!readAll(h1, stream, payload)) { h1.end(); return false; }
        h1.end();
        return parseArticles(payload, outArticles, Log);
      }
      if (code <= 0 && Log) Log->SafeLog("News error", String("Transport: ")+h1.errorToString(code));
      h1.end();
    } else {
      if (Log) Log->SafeLog("News error","http.begin() failed.");
    }

    // ----- Attempt 2: HTTP/1.0 + apiKey in query + identity + streaming -----
    String altUrl = url;
    if (altUrl.indexOf("apiKey=") < 0) altUrl += (altUrl.indexOf('?')>=0? "&":"?") + String("apiKey=")+apiKey;

    if (Log) Log->SafeLog("News","Retry… (HTTP/1.0, query)");
    std::unique_ptr<BearSSL::WiFiClientSecure> c2(new BearSSL::WiFiClientSecure);
    c2->setInsecure();
    c2->setBufferSizes(4096, 1024);
    c2->setTimeout(25000);

    HTTPClient h2;
    h2.setReuse(false);
    h2.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    h2.setUserAgent(F("ESP8266-EInkNews/1.4"));
    h2.addHeader("Connection","close");
    h2.addHeader("Accept-Encoding","identity");   // no gzip
    h2.useHTTP10(true);                           // avoid chunked

    if (!h2.begin(*c2, altUrl)) { if (Log) Log->SafeLog("News error","http.begin(alt) failed."); return false; }
    if (Log) Log->SafeLog("News","GET … (HTTP/1.0)");
    int code2 = h2.GET();
    if (Log) Log->SafeLog("News", String("HTTP status: ")+code2);
    if (code2 != HTTP_CODE_OK) { h2.end(); return false; }

    if (Log) Log->SafeLog("News","Streaming payload… (2)");
    WiFiClient* stream2 = h2.getStreamPtr();
    String payload2;
    if (!readAll(h2, stream2, payload2)) { h2.end(); return false; }
    h2.end();

    return parseArticles(payload2, outArticles, Log);
  }

  uint32_t CooldownSeconds() const { return Cfg.UpdateCooldownSeconds; }

private:
  NewsServiceCfg Cfg;

  bool connectOne(const char* ssid, const char* pass, uint32_t timeoutMs)
  {
    WiFi.begin(ssid, pass);
    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start) < timeoutMs)
    {
      delay(250);
      yield(); // avoid WDT
    }
    return WiFi.status() == WL_CONNECTED;
  }

  // Keep trying all SSIDs in order, forever, until one connects.
  bool connectSequentialLoop(const std::vector<WiFiCred>& creds, FEInkDisplay* DisplayForLogs,
                             uint32_t timeoutMs, uint32_t pauseMs)
  {
    if (creds.empty()) return false;

    for (;;)
    {
      for (size_t i = 0; i < creds.size(); ++i)
      {
        if (DisplayForLogs) DisplayForLogs->SafeLog("Wi-Fi", String("Connecting (list):\n") + creds[i].SSID);

        if (connectOne(creds[i].SSID.c_str(), creds[i].Password.c_str(), timeoutMs))
        {
          delay(150);
          yield();
          if (DisplayForLogs) DisplayForLogs->SafeLog("Wi-Fi", String("Connected: ") + creds[i].SSID + "\nIP: " + WiFi.localIP().toString());
          delay(150);
          yield();
          return true;
        }
        yield();
      }

      if (DisplayForLogs) DisplayForLogs->SafeLog("Wi-Fi", "All SSIDs failed.\nRetrying…");
      delay(pauseMs);
      yield();
    }
  }

public:
  // JSON parsing with filter; maps source->title and title->description
  bool parseArticles(const String& payload, std::vector<Article>& outArticles, FEInkDisplay* DisplayForLogs)
  {
    if (DisplayForLogs) {
      DisplayForLogs->SafeLog("News", "Parsing JSON…");
    }

    // Build filter correctly (articles is an array)
    StaticJsonDocument<512> filter;
    filter["status"] = true;
    JsonArray fArr = filter.createNestedArray("articles");
    JsonObject fObj = fArr.createNestedObject();
    fObj["title"] = true;
    fObj["description"] = true;
    fObj["url"] = true;
    JsonObject fSrc = fObj.createNestedObject("source");
    fSrc["name"] = true;

    DynamicJsonDocument doc(16 * 1024);
    DeserializationError err = deserializeJson(doc, payload, DeserializationOption::Filter(filter));
    if (err) {
      if (DisplayForLogs) DisplayForLogs->SafeLog("News error", String("JSON parse: ") + err.c_str());
      return false;
    }

    const char* status = doc["status"];
    if (!status) {
      if (DisplayForLogs) DisplayForLogs->SafeLog("News error", "No 'status' field.");
      return false;
    }
    if (String(status) != "ok") {
      const char* msg = doc["message"];
      if (DisplayForLogs) {
        DisplayForLogs->SafeLog("News error", String("status='") + status + "'" + (msg ? String("\n") + msg : String()));
      }
      return false;
    }

    JsonArray arts = doc["articles"].as<JsonArray>();
    if (arts.isNull()) {
      if (DisplayForLogs) DisplayForLogs->SafeLog("News error", "No 'articles' array.");
      return false;
    }

    outArticles.clear();
    for (JsonObject a : arts)
    {
      Article ar;

      // Title = source.name (short)
      String srcName = a["source"]["name"] | String();
      if (srcName.length() == 0) {
        String url = a["url"] | String();
        String host = ExtractHostFromUrl(url);
        srcName = (host.length() > 0) ? host : String("News");
      }
      ar.title = srcName;

      // Description = original title text
      ar.description = a["title"] | String("(no title)");

      ar.source = srcName;

      outArticles.push_back(ar);
      if (outArticles.size() >= 12) break;
    }

    if (DisplayForLogs) {
      DisplayForLogs->SafeLog("News", String("Parsed articles: ") + String((unsigned)outArticles.size()));
    }
    return !outArticles.empty();
  }
};

/* ===========================
   App
   =========================== */

class FApp
{
public:
  FApp()
  : Display(PIN_EP_CS, PIN_EP_DC, PIN_EP_RST, PIN_EP_BUSY)
  , NewsClient(Config.News) // will be re-bound after config load
  {}

  void Setup()
  {
    Serial.begin(115200);
    delay(50);

    Display.Initialize();

    // Minimal boot message if debug off
    if (Config.DebugLogs) Display.ShowSplash("Booting…", "Initializing SD and Wi-Fi…");
    else                  Display.DrawTitleDescription("Fetching news…", "Please wait.");

    // SD and config
    if (!Storage.Initialize())
    {
      Display.SafeLog("SD Error", "Card failed or not present.");
      return;
    }
    if (Config.DebugLogs) Display.SafeLog("SD", "Card initialized OK.");

    if (!Storage.LoadConfig("/config.json", Config))
    {
      Display.SafeLog("Config", "Failed to read /config.json.\nUsing defaults.");
      // defaults if config missing
      Config.News.Name    = "NewsAPIOrg";
      Config.News.Address = "https://newsapi.org/v2/top-headlines?country=us&pageSize=5";
      Config.News.APIKey  = "";
      Config.News.UpdateCooldownSeconds = 1800;
      Config.RotateSeconds = 30;
      Config.DebugLogs = true;
      Config.DeviceMode = EDeviceMode::Default;
      Config.ColorScheme = EColorScheme::WhiteBg;
    }
    else
    {
      if (Config.DebugLogs) {
        Display.SafeLog("Config",
          String("Read OK: /config.json\nSSIDs: ") + String((unsigned)Config.WiFiList.size()) +
          String("\nService: ") + Config.News.Name +
          String("\nMode: ") + (Config.DeviceMode == EDeviceMode::DeepSleep ? "DeepSleep" : "Default")
        );
      } else {
        // keep the simple message on screen
        Display.DrawTitleDescription("Fetching news…", "Please wait.");
      }
    }

    // Apply color scheme from config (after load)
    Display.SetColorScheme(Config.ColorScheme);

    // Rebind NewsClient after Config is populated
    NewsClient = FNewsClient(Config.News);

    // Wi-Fi (verbose only if DebugLogs)
    NewsClient.EnsureWiFi(Config.WiFiList, Config.DebugLogs ? &Display : nullptr);

    // Breather before HTTP/e-ink
    delay(200);
    yield();

    // Initial fetch and draw (logs only if DebugLogs)
    FetchAndRotateReset(Config.DebugLogs);
    lastFetchMs  = millis();
    lastRotateMs = millis();

    // If DeepSleep, show one item then sleep for RotateSeconds
    if (Config.DeviceMode == EDeviceMode::DeepSleep)
    {
      EnterDeepSleepAndHalt(Config.RotateSeconds);
    }
  }

  void Tick()
  {
    if (Config.DeviceMode == EDeviceMode::DeepSleep)
    {
      // Should never really run, we sleep in Setup().
      delay(1000);
      return;
    }

    const uint32_t now = millis();

    // Periodic fetch
    if (Elapsed(now, lastFetchMs, MaxU32(5000UL, SecToMs(Config.News.UpdateCooldownSeconds))))
    {
      FetchAndRotateReset(Config.DebugLogs);
      lastFetchMs = now;
    }

    // Rotate article
    if (Elapsed(now, lastRotateMs, MaxU32(5000UL, SecToMs(Config.RotateSeconds))))
    {
      ShowNextArticle();
      lastRotateMs = now;
    }
  }

private:
  FEInkDisplay  Display;
  FStorage      Storage;
  AppConfig     Config;

  FNewsClient   NewsClient;

  std::vector<Article> Articles;
  size_t        CurrentIndex = 0;

  uint32_t lastFetchMs  = 0;
  uint32_t lastRotateMs = 0;

  static bool Elapsed(uint32_t now, uint32_t last, uint32_t period)
  {
    return (uint32_t)(now - last) >= period;
  }

  void EnterDeepSleepAndHalt(uint32_t sleepSeconds)
  {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    delay(50);
    ESP.deepSleep(SecToUs(sleepSeconds), WAKE_RF_DEFAULT);
    while (true) { delay(1000); }
  }

  void FetchAndRotateReset(bool showLogs)
  {
    // Only attempt reconnect if actually disconnected
    if (WiFi.status() != WL_CONNECTED)
      NewsClient.EnsureWiFi(Config.WiFiList, showLogs ? &Display : nullptr);

    std::vector<Article> newArticles;
    if (NewsClient.FetchArticles(newArticles, showLogs ? &Display : nullptr))
    {
      Articles.swap(newArticles);
      CurrentIndex = 0;

      if (showLogs)
      {
        Display.SafeLog("News", String("Fetched articles: ") + String((unsigned)Articles.size()) +
                                 String("\nNext fetch in ") + String((unsigned)Config.News.UpdateCooldownSeconds) + "s");
      }

      delay(120);
      yield();

      ShowCurrent();
    }
    else
    {
      if (Articles.empty())
      {
        Display.SafeLog("News error", "Failed to fetch articles.");
      }
      else if (showLogs)
      {
        Display.SafeLog("News", "Fetch failed.\nKeeping previous batch.");
      }
    }
  }

  void ShowCurrent()
  {
    if (Articles.empty())
    {
      Display.SafeLog("No articles", "Nothing to display yet.");
      return;
    }

    const Article& a = Articles[CurrentIndex % Articles.size()];

    // Show: Title = source; Description = headline
    const String titleCombined = a.title;
    Display.DrawTitleDescription(titleCombined.c_str(), a.description.c_str());
  }

  void ShowNextArticle()
  {
    if (Articles.empty()) return;
    CurrentIndex = (CurrentIndex + 1) % Articles.size();
    ShowCurrent();
  }
};

/* ===========================
   Global App & Arduino hooks
   =========================== */

static FApp GApp;

void setup() { GApp.Setup(); }
void loop()  { GApp.Tick(); }

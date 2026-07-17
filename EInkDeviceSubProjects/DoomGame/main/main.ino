#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <pgmspace.h>

// ---------- Display ----------
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET    -1
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

// ---------- Map ----------
static const uint8_t worldMap[8][8] PROGMEM = {
  {1,1,1,1,1,1,1,1},
  {1,0,0,0,0,0,0,1},
  {1,0,1,1,1,0,0,1},
  {1,0,1,0,1,0,0,1},
  {1,0,1,0,1,1,0,1},
  {1,0,0,0,0,0,0,1},
  {1,0,1,1,1,0,0,1},
  {1,1,1,1,1,1,1,1}
};

// ---------- Player ----------
float playerX = 3.5f, playerY = 3.5f;
float playerA = 0.0f;
const float FOV        = 60.0f * PI/180.0f;
const float MOVE_SPEED = 0.05f;
const float ROT_SPEED  = 3.0f * PI/180.0f;

// ---------- Input via resistor keypad on A0 ----------
enum EBtn : uint8_t { BTN_RIGHT=0, BTN_FWD=1, BTN_BACK=2, BTN_LEFT=3, BTN_FIRE=4, BTN_NONE=255 };

// Adjust these thresholds for your keypad.
// Read your raw analog value and plug exact cutoffs below.
static const int TH_RIGHT = 700;  // v<700 → Right
static const int TH_BACK  = 500;  // v<500 → Back
static const int TH_FWD   = 300;  // v<300 → Forward
static const int TH_LEFT  = 100;  // v<100 → Left
static const int TH_FIRE  = 900;  // v<900 → Fire (else none)
// Order matters above: we test from low to high for clarity.

uint8_t readControl()
{
  int v = analogRead(A0); // 0..1023 on ESP8266
  // Map voltage "buckets" to buttons. Tweak thresholds for your pad.
  if      (v < TH_LEFT)   return BTN_LEFT;    // rotate left
  else if (v < TH_FWD)    return BTN_FWD;     // forward
  else if (v < TH_BACK)   return BTN_BACK;    // backward
  else if (v < TH_RIGHT)  return BTN_RIGHT;   // rotate right
  else if (v < TH_FIRE)   return BTN_FIRE;    // fire
  else                    return BTN_NONE;
}

// ---------- Gun sprites (ASCII matrix) ----------
// 32x16 sprites. '#' = pixel on, '.' = off.
// Idle pistol (front view, with hand)
static const char PROGMEM GUN_IDLE[16][33] = {
  "................................",
  "...............##...............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  ".............######.............",
  "............########............",
  "...........##########...........",
  "...........##.####.##...........",
  "..........##..####..##.........."
};

// Recoil frame (gun pushed down into hand)
static const char PROGMEM GUN_RECOIL[16][33] = {
  "................................",
  "...............##...............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  "..............####..............",
  ".............######.............",
  "............########............",
  "...........##########...........",
  "...........##.####.##...........",
  "..........###.####.###..........",
  "..........##..####..##..........",
  "..........##..####..##..........",
  "..........##..####..##.........."
};

// Muzzle flash (overlay) 24x10, centered above gun
static const char PROGMEM MUZZLE[10][25] = {
  "........................",
  "...........##...........",
  "..........####..........",
  ".....##..######..##.....",
  "....##############......",
  ".....##..######..##.....",
  "..........####..........",
  "...........##...........",
  "...........##...........",
  "........................"
};


// Helper to draw ASCII sprite from PROGMEM
void drawAsciiSprite_P(const char (*sprite)[33], uint8_t w, uint8_t h, int16_t x, int16_t y)
{
  // Each row is a C-string in PROGMEM; read chars one by one
  for (uint8_t r = 0; r < h; ++r) {
    for (uint8_t c = 0; c < w; ++c) {
      char ch = pgm_read_byte(&(sprite[r][c]));
      if (ch == '#') display.drawPixel(x + c, y + r, SSD1306_WHITE);
    }
  }
}

void drawAsciiSprite_P_24x10(const char (*sprite)[25], int16_t x, int16_t y)
{
  for (uint8_t r = 0; r < 10; ++r) {
    for (uint8_t c = 0; c < 24; ++c) {
      char ch = pgm_read_byte(&(sprite[r][c]));
      if (ch == '#') display.drawPixel(x + c, y + r, SSD1306_WHITE);
    }
  }
}

// ---------- Fire animation state ----------
bool     isFiring       = false;
uint32_t fireStartMs    = 0;
const   uint16_t FIRE_ANIM_MS   = 140;  // total duration
const   uint16_t MUZZLE_MS      = 60;   // muzzle flash timing
uint8_t lastBtn         = BTN_NONE;

// ---------- Setup ----------
void setup()
{
  Wire.begin(D2, D1); // I2C SDA=SCL mapping for NodeMCU
  display.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  display.clearDisplay();
  display.display();

  // Optional: uncomment to sanity-check A0 values in text
  // Serial.begin(115200);
}

// ---------- Main loop ----------
void loop()
{
  // ---- 1) Input with rising-edge for fire ----
  uint8_t btn = readControl();

  // Movement / rotation
  switch (btn) {
    case BTN_FWD: {
      float nx = playerX + cos(playerA)*MOVE_SPEED;
      float ny = playerY + sin(playerA)*MOVE_SPEED;
      uint8_t mx = (uint8_t)nx, my = (uint8_t)ny;
      if (!pgm_read_byte(&worldMap[my][mx])) { playerX = nx; playerY = ny; }
    } break;

    case BTN_BACK: {
      float nx = playerX - cos(playerA)*MOVE_SPEED;
      float ny = playerY - sin(playerA)*MOVE_SPEED;
      uint8_t mx = (uint8_t)nx, my = (uint8_t)ny;
      if (!pgm_read_byte(&worldMap[my][mx])) { playerX = nx; playerY = ny; }
    } break;

    case BTN_RIGHT: playerA += ROT_SPEED; break;
    case BTN_LEFT:  playerA -= ROT_SPEED; break;
    default: break;
  }

  // Fire rising edge
  if (btn == BTN_FIRE && lastBtn != BTN_FIRE && !isFiring) {
    isFiring = true;
    fireStartMs = millis();
  }
  lastBtn = btn;

  // ---- 2) Raycast render ----
  display.clearDisplay();
  for (int x = 0; x < SCREEN_WIDTH; x += 2) {
    float rayA = playerA - FOV/2 + FOV * (float)x / (float)SCREEN_WIDTH;
    float rx = playerX, ry = playerY;
    float dx = cos(rayA) * 0.08f; // step
    float dy = sin(rayA) * 0.08f;
    float dist = 0.02f;

    while (true) {
      rx += dx; ry += dy; dist += 0.08f;
      int mx = (int)rx, my = (int)ry;
      if (mx < 0 || mx >= 8 || my < 0 || my >= 8) break;
      if (pgm_read_byte(&worldMap[my][mx])) break;
      if (dist > 20.0f) break; // clamp far plane
    }

    int h = (int)(SCREEN_HEIGHT / dist);
    if (h > SCREEN_HEIGHT) h = SCREEN_HEIGHT;
    int y0 = (SCREEN_HEIGHT - h) / 2;
    int y1 = y0 + h;
    display.drawLine(x, y0, x, y1, SSD1306_WHITE);
  }

  // ---- 3) Weapon overlay (idle / recoil + muzzle) ----
  // Base position bottom-center
  const int gunW = 32, gunH = 16;
  int gunX = (SCREEN_WIDTH - gunW) / 2;
  int gunY = SCREEN_HEIGHT - gunH - 2;

  // Recoil offset + muzzle flash window
  bool showMuzzle = false;
  if (isFiring) {
    uint32_t t = millis() - fireStartMs;
    if (t < MUZZLE_MS) showMuzzle = true;
    // Simple recoil curve: down then return
    int recoil = (t < FIRE_ANIM_MS/2)
                ? map(t, 0, FIRE_ANIM_MS/2, 0, 4)
                : map(t, FIRE_ANIM_MS/2, FIRE_ANIM_MS, 4, 0);
    gunY += recoil;

    // Draw recoil sprite
    drawAsciiSprite_P(GUN_RECOIL, gunW, gunH, gunX, gunY);

    if (t >= FIRE_ANIM_MS) {
      isFiring = false;
    }
  } else {
    // Idle
    drawAsciiSprite_P(GUN_IDLE, gunW, gunH, gunX, gunY);
  }

  // Muzzle flash overlay (24x10) centered a bit above the gun
  if (showMuzzle) {
    int mx = (SCREEN_WIDTH - 24) / 2;
    int my = gunY - 10; // above gun
    if (my < 0) my = 0;
    drawAsciiSprite_P_24x10(MUZZLE, mx, my);
  }

  // ---- 4) Present ----
  display.display();

  // ~50 FPS
  delay(20);
}

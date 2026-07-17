/* ==========================================================
   TETRIX — NodeMCU ESP8266 + 2.13" E-Ink (GxEPD2)
   - Board: 10x20 Tetris grid (partial updates on every change)
   - Sidebar: score/level/lines/next piece (partial updates)
   - Input: 5-button analog keypad on A0 (thresholds below)
   - Full refresh on new game & game over to clear ghosting
   - No SD / Wi-Fi

   Panel: 2.13" DEPG0213BN (122x250), SSD1680
   ========================================================== */

#include <ESP8266WiFi.h>   // for yield()/timing only
#include <GxEPD2_BW.h>
#include <U8g2_for_Adafruit_GFX.h>
#include <u8g2_fonts.h>
#include <vector>
#include <algorithm>

/* ===========================
   E-Paper Panel / Pins
   =========================== */
static constexpr uint8_t PIN_EP_CS   = D8;
static constexpr uint8_t PIN_EP_DC   = D2;
static constexpr uint8_t PIN_EP_RST  = D1;
static constexpr uint8_t PIN_EP_BUSY = D0;

using TPanel = GxEPD2_213_BN;

/* ===========================
   Keypad thresholds (A0)
   =========================== */
enum EBtn : uint8_t { BTN_RIGHT=0, BTN_TOP=1, BTN_DOWN=2, BTN_LEFT=3, BTN_ACCEPT=4, BTN_NONE=255 };

static const int TH_RIGHT  = 700;  // v<700  → Right
static const int TH_DOWN   = 500;  // v<500  → Down
static const int TH_TOP    = 300;  // v<300  → Up (Rotate)
static const int TH_LEFT   = 100;  // v<100  → Left
static const int TH_ACCEPT = 900;  // v<900  → Accept (Hard drop)

static const uint32_t BTN_DEBOUNCE_MS = 120;
static const uint32_t BTN_REPEAT_MS   = 250;

uint8_t readControlRaw() {
  int v = analogRead(A0);
  if      (v < TH_LEFT)   return BTN_LEFT;
  else if (v < TH_TOP)    return BTN_TOP;
  else if (v < TH_DOWN)   return BTN_DOWN;
  else if (v < TH_RIGHT)  return BTN_RIGHT;
  else if (v < TH_ACCEPT) return BTN_ACCEPT;
  else                    return BTN_NONE;
}

enum class Key { None, Up, Down, Left, Right, Select };

class ButtonReader {
public:
  Key readEvent() {
    uint32_t now = millis();
    EBtn b = (EBtn)readControlRaw();
    if (b == lastBtn) {
      if (b == BTN_NONE) return Key::None;
      if (now - lastEmit >= (emitted ? BTN_REPEAT_MS : BTN_DEBOUNCE_MS)) {
        lastEmit = now; emitted = true; return mapBtn(b);
      }
      return Key::None;
    } else {
      lastBtn = b; emitted = false;
      if (b != BTN_NONE) { lastEmit = now; return mapBtn(b); }
      return Key::None;
    }
  }
private:
  EBtn lastBtn = BTN_NONE; uint32_t lastEmit=0; bool emitted=false;
  Key mapBtn(EBtn b){
    switch(b){
      case BTN_TOP: return Key::Up; case BTN_DOWN: return Key::Down;
      case BTN_LEFT: return Key::Left; case BTN_RIGHT: return Key::Right;
      case BTN_ACCEPT: return Key::Select; default: return Key::None;
    }
  }
};

/* ===========================
   Display wrapper (partials)
   =========================== */
class FEInkDisplay {
public:
  FEInkDisplay(uint8_t Cs, uint8_t Dc, uint8_t Rst, uint8_t Busy) : Gx(TPanel(Cs,Dc,Rst,Busy)) {}
  void begin() {
    Gx.init(115200, true, 50, false);
    Gx.setRotation(1); // 250x122 landscape
    U8.begin(Gx);
    U8.setFontDirection(0);
    U8.setForegroundColor(GxEPD_BLACK);
    U8.setBackgroundColor(GxEPD_WHITE);
  }
  int width() const { return Gx.width(); }
  int height() const { return Gx.height(); }

  template<typename Fn>
  void full(Fn fn){
    Gx.setFullWindow();
    Gx.firstPage(); do { Gx.fillScreen(GxEPD_WHITE); fn(); yield(); } while(Gx.nextPage());
  }

  template<typename Fn>
  void partial(int x,int y,int w,int h, Fn fn){
    int x0 = (x<0)?0:(x & ~7); int x1 = std::min(width(), x+w);
    int y0 = std::max(0,y);    int y1 = std::min(height(), y+h);
    int ww = x1 - x0; int hh = y1 - y0; if (ww<=0||hh<=0) return;
    Gx.setPartialWindow(x0,y0,ww,hh);
    Gx.firstPage(); do { fn(); yield(); } while(Gx.nextPage());
  }

  U8G2_FOR_ADAFRUIT_GFX& u8(){ return U8; }
  GxEPD2_BW<TPanel, TPanel::HEIGHT>& gx(){ return Gx; }
private:
  GxEPD2_BW<TPanel, TPanel::HEIGHT> Gx;
  U8G2_FOR_ADAFRUIT_GFX U8;
};

/* ===========================
   Tetrix core
   =========================== */
static const int COLS = 10;
static const int ROWS = 20;
static const int CELL = 6;     // 20*6 = 120px height fits in 122
static const int BOARD_W = COLS*CELL; // 60px
static const int BOARD_H = ROWS*CELL; // 120px

// Layout
static const int BOARD_LEFT = 6;
static const int BOARD_TOP  = 1;
static const int SIDE_LEFT  = BOARD_LEFT + BOARD_W + 10;

// Piece definitions (4x4 masks, 4 rotations). 1 = block, 0 = empty.
struct Shape { uint16_t rot[4]; uint8_t size; }; // rot: 16-bit for 4x4 grid
constexpr uint16_t R4(int a,int b,int c,int d){ return (a<<3)|(b<<2)|(c<<1)|(d<<0); }
constexpr uint16_t MAKESHAPE(uint16_t r0,uint16_t r1,uint16_t r2,uint16_t r3){
  return (r0<<12)|(r1<<8)|(r2<<4)|(r3<<0);
}

// Rotations precomputed: I O T S Z J L
static const Shape SHAPES[7] = {
  {{ MAKESHAPE(R4(0,0,0,0), R4(1,1,1,1), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,0,1,0), R4(0,0,1,0), R4(0,0,1,0), R4(0,0,1,0)),
     MAKESHAPE(R4(0,0,0,0), R4(1,1,1,1), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,0,1,0), R4(0,0,1,0), R4(0,0,1,0), R4(0,0,1,0)) }, 4},
  {{ MAKESHAPE(R4(0,1,1,0), R4(0,1,1,0), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,1,0), R4(0,1,1,0), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,1,0), R4(0,1,1,0), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,1,0), R4(0,1,1,0), R4(0,0,0,0), R4(0,0,0,0)) }, 2},
  {{ MAKESHAPE(R4(0,1,0,0), R4(1,1,1,0), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,0,0), R4(0,1,1,0), R4(0,1,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,0,0,0), R4(1,1,1,0), R4(0,1,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,0,0), R4(1,1,0,0), R4(0,1,0,0), R4(0,0,0,0)) }, 3},
  {{ MAKESHAPE(R4(0,1,1,0), R4(1,1,0,0), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,0,0), R4(0,1,1,0), R4(0,0,1,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,1,0), R4(1,1,0,0), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,0,0), R4(0,1,1,0), R4(0,0,1,0), R4(0,0,0,0)) }, 3},
  {{ MAKESHAPE(R4(1,1,0,0), R4(0,1,1,0), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,0,1,0), R4(0,1,1,0), R4(0,1,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(1,1,0,0), R4(0,1,1,0), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,0,1,0), R4(0,1,1,0), R4(0,1,0,0), R4(0,0,0,0)) }, 3},
  {{ MAKESHAPE(R4(1,0,0,0), R4(1,1,1,0), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,1,0), R4(0,1,0,0), R4(0,1,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,0,0,0), R4(1,1,1,0), R4(0,0,1,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,0,0), R4(0,1,0,0), R4(1,1,0,0), R4(0,0,0,0)) }, 3},
  {{ MAKESHAPE(R4(0,0,1,0), R4(1,1,1,0), R4(0,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,1,0,0), R4(0,1,0,0), R4(0,1,1,0), R4(0,0,0,0)),
     MAKESHAPE(R4(0,0,0,0), R4(1,1,1,0), R4(1,0,0,0), R4(0,0,0,0)),
     MAKESHAPE(R4(1,1,0,0), R4(0,1,0,0), R4(0,1,0,0), R4(0,0,0,0)) }, 3}
};

// Bag randomizer
class Bag {
public:
  void refill(){
    pool.clear(); for(int i=0;i<7;++i) pool.push_back(i);
    for (int i=0;i<50;++i){ int a=random(0,7), b=random(0,7); std::swap(pool[a],pool[b]); }
    idx=0;
  }
  int next(){
    if (idx>= (int)pool.size()) refill();
    return pool[idx++];
  }
private:
  std::vector<int> pool; int idx=7;
};

struct Piece { int type=0, rot=0, x=3, y=ROWS-2; };

class Tetrix {
public:
  Tetrix(FEInkDisplay& d):D(d){}
  void begin(){
    memset(grid,0,sizeof(grid));
    score=0; lines=0; level=1;
    fallMs = levelFall(level);
    bag.refill();
    nextType = bag.next();
    spawn();
    D.full([&](){ drawAll(); });
    lastFall = millis();
  }

  void updateEveryTick(){
    uint32_t now=millis();
    if (now - lastFall >= fallMs){
      if (stepDown()) {
        redrawBoard();                 // show gravity step
      } else {
        lockAndClear();
        spawnOrGameOver();
      }
      lastFall = now;
    }
  }

  void moveLeft()  { if (tryMove(cur.x-1, cur.y, cur.rot)) redrawBoard(); }
  void moveRight() { if (tryMove(cur.x+1, cur.y, cur.rot)) redrawBoard(); }
  void softDown()  { if (tryMove(cur.x, cur.y-1, cur.rot)) { score+=1; redrawAllHud(); } else { lockAndClear(); spawnOrGameOver(); } }
  void rotateCW()  { int r=(cur.rot+1)&3; if (tryKick(cur.x,cur.y,r)) redrawBoard(); }
  void hardDrop()  {
    int drop=0; while (tryMove(cur.x,cur.y-1,cur.rot)){ ++drop; }
    score += 2*drop;
    redrawAllHud();
    lockAndClear();
    spawnOrGameOver();
  }

  bool gameOver() const { return over; }
  void newGame(){
    over=false;
    memset(grid,0,sizeof(grid));
    score=0; lines=0; level=1; fallMs=levelFall(level);
    bag.refill(); nextType = bag.next();
    spawn();
    D.full([&](){ drawAll(); });
    lastFall = millis();
  }

private:
  FEInkDisplay& D;

  uint8_t grid[ROWS][COLS]; // 0 empty, 1 filled
  Piece cur;
  int nextType=0;
  Bag bag;
  unsigned score=0, lines=0, level=1;
  bool over=false;

  uint32_t fallMs=700, lastFall=0;

  static uint32_t levelFall(unsigned lvl){
    uint32_t t = 800 - (lvl-1)*60;
    if (t<120) t=120; return t;
  }

  void drawAll(){ drawBoard(); drawSidebar(); }

  void redrawBoard(){
    D.partial(BOARD_LEFT-2, BOARD_TOP-2, BOARD_W+4, BOARD_H+4, [&](){ drawBoard(); });
  }
  void redrawSidebar(){
    D.partial(SIDE_LEFT-4, 2, D.width()-(SIDE_LEFT-4)-2, D.height()-4, [&](){
      D.gx().fillRect(SIDE_LEFT-4, 2, D.width()-(SIDE_LEFT-4)-2, D.height()-4, GxEPD_WHITE);
      D.gx().drawRect(SIDE_LEFT-4, 2, D.width()-(SIDE_LEFT-4)-2, D.height()-4, GxEPD_BLACK);
      drawSidebar();
    });
  }
  void redrawAllHud(){ redrawBoard(); redrawSidebar(); }

  void drawBoard(){
    D.gx().drawRect(BOARD_LEFT-2, BOARD_TOP-2, BOARD_W+4, BOARD_H+4, GxEPD_BLACK);
    for (int r=0;r<ROWS;++r){
      for (int c=0;c<COLS;++c){ drawCell(c,r, grid[r][c]); }
    }
    forEachBlock(cur.type, cur.rot, cur.x, cur.y, [&](int x,int y){
      if (y>=0 && y<ROWS) drawCell(x,y, 2);
    });
    for (int c=0;c<=COLS;++c){
      int x=BOARD_LEFT + c*CELL;
      D.gx().drawLine(x, BOARD_TOP, x, BOARD_TOP+BOARD_H, GxEPD_BLACK);
    }
    for (int r=0;r<=ROWS;++r){
      int y=BOARD_TOP + r*CELL;
      D.gx().drawLine(BOARD_LEFT, y, BOARD_LEFT+BOARD_W, y, GxEPD_BLACK);
    }
  }

  void drawCell(int c,int r, uint8_t v){
    int px = BOARD_LEFT + c*CELL;
    int py = BOARD_TOP  + (ROWS-1 - r)*CELL;
    D.gx().fillRect(px,py,CELL,CELL,GxEPD_WHITE);
    if (v==0) return;
    if (v==1){
      for (int yy=0; yy<CELL; ++yy)
        for (int xx=0; xx<CELL; ++xx)
          if (((xx+yy)&1)==0) D.gx().drawPixel(px+xx,py+yy,GxEPD_BLACK);
      D.gx().drawRect(px,py,CELL,CELL,GxEPD_BLACK);
    } else {
      D.gx().fillRect(px+1,py+1,CELL-2,CELL-2,GxEPD_BLACK);
      D.gx().drawRect(px,py,CELL,CELL,GxEPD_BLACK);
    }
  }

  void drawSidebar(){
    auto &u = D.u8();
    u.setFont(u8g2_font_6x12_tf);

    // LOWERED TITLE POSITION (was y=6)
    int x=SIDE_LEFT, y=12;
    u.drawUTF8(x,y,"TETRIX");
    y += 16;

    char b[48];
    snprintf(b,sizeof(b),"Score: %u", score); u.drawUTF8(x,y,b); y+=12;
    snprintf(b,sizeof(b),"Lines: %u", lines); u.drawUTF8(x,y,b); y+=12;
    snprintf(b,sizeof(b),"Level: %u", level); u.drawUTF8(x,y,b); y+=16;

    // Label + properly aligned 4x4 preview
    u.drawUTF8(x,y,"Next:");
    y += 12;
    drawNextPiecePreview(x, y);     // y is now top of 4x4 box
    y += CELL*4 + 10;

    u.drawUTF8(x,y,"Controls:"); y+=12;
    u.drawUTF8(x,y,"Left/Right = Move"); y+=12;
    u.drawUTF8(x,y,"Up = Rotate"); y+=12;
    u.drawUTF8(x,y,"Down = Soft drop"); y+=12;
    u.drawUTF8(x,y,"Accept = Hard drop");
  }

  // FIXED PREVIEW ALIGNMENT — piece sits inside 4x4 grid
  void drawNextPiecePreview(int x,int yTop){
    const int boxW = CELL*4, boxH = CELL*4;

    // frame & clear
    D.gx().drawRect(x-2, yTop-2, boxW+4, boxH+4, GxEPD_BLACK);
    D.gx().fillRect(x, yTop, boxW, boxH, GxEPD_WHITE);

    // determine bounding box of rotation 0
    int minx=99,maxx=-99,miny=99,maxy=-99;
    forEachBlock(nextType, 0, 0, 0, [&](int bx,int by){
      if (bx<minx) minx=bx; if (bx>maxx) maxx=bx;
      if (by<miny) miny=by; if (by>maxy) maxy=by;
    });
    int w = maxx-minx+1;
    int h = maxy-miny+1;

    // center inside 4x4 box
    int offX = ((4 - w) / 2) - minx;
    int offY = ((4 - h) / 2) - miny;

    // draw blocks aligned to 4x4 grid with top-left at (x,yTop)
    forEachBlock(nextType, 0, offX, offY, [&](int bx,int by){
      int px = x + bx*CELL;
      int py = yTop + (3 - by)*CELL;         // 0..3 bottom->top
      D.gx().fillRect(px+1,py+1,CELL-2,CELL-2,GxEPD_BLACK);
      D.gx().drawRect(px,py,CELL,CELL,GxEPD_BLACK);
    });

    // grid lines on top
    for (int c=0;c<=4;++c){
      int gx = x + c*CELL;
      D.gx().drawLine(gx, yTop, gx, yTop+boxH, GxEPD_BLACK);
    }
    for (int r=0;r<=4;++r){
      int gy = yTop + r*CELL;
      D.gx().drawLine(x, gy, x+boxW, gy, GxEPD_BLACK);
    }
  }

  template<typename F>
  void forEachBlock(int type,int rot,int ox,int oy, F f){
    uint16_t m = SHAPES[type].rot[rot&3];
    for (int ry=0; ry<4; ++ry){
      uint16_t rowMask = (m >> ((3-ry)*4)) & 0xF;     // top row first
      for (int rx=0; rx<4; ++rx){
        if (rowMask & (1<<(3-rx))){
          int bx = ox + rx;
          int by = oy + (3-ry);                       // 0..3 bottom->top
          f(bx, by);
        }
      }
    }
  }

  bool collide(int nx,int ny,int nrot){
    bool ok=true;
    forEachBlock(cur.type, nrot, nx, ny, [&](int x,int y){
      if (x<0 || x>=COLS || y<0) ok=false;
      else if (y<ROWS && grid[y][x]) ok=false;
    });
    return !ok;
  }

  bool tryMove(int nx,int ny,int nrot){
    if (!collide(nx,ny,nrot)){ cur.x=nx; cur.y=ny; cur.rot=nrot; return true; }
    return false;
  }
  bool tryKick(int nx,int ny,int nrot){
    if (tryMove(nx,ny,nrot)) return true;
    if (tryMove(nx-1,ny,nrot)) return true;
    if (tryMove(nx+1,ny,nrot)) return true;
    return false;
  }
  bool stepDown(){ return tryMove(cur.x, cur.y-1, cur.rot); }

  void lockAndClear(){
    forEachBlock(cur.type, cur.rot, cur.x, cur.y, [&](int x,int y){
      if (y>=0 && y<ROWS && x>=0 && x<COLS) grid[y][x] = 1;
    });
    int cleared=0;
    for (int r=0;r<ROWS;++r){
      bool full=true; for (int c=0;c<COLS;++c){ if (!grid[r][c]) { full=false; break; } }
      if (full){
        ++cleared;
        for (int rr=r; rr<ROWS-1; ++rr)
          for (int c=0;c<COLS;++c) grid[rr][c]=grid[rr+1][c];
        for (int c=0;c<COLS;++c) grid[ROWS-1][c]=0;
        --r;
      }
    }
    if (cleared>0){
      static const int LINE_SCORE[5]={0,40,100,300,1200};
      score += LINE_SCORE[cleared]*level;
      lines += cleared;
      unsigned newLvl = 1 + lines/10;
      if (newLvl != level){ level=newLvl; fallMs = levelFall(level); }
    }
    redrawAllHud();
  }

  void spawnOrGameOver(){
    cur.type = nextType; cur.rot=0; cur.x=3; cur.y=ROWS-2;
    nextType = bag.next();
    if (collide(cur.x,cur.y,cur.rot)){
      over=true;
      D.full([&](){
        drawAll();
        auto &u=D.u8();
        u.setFont(u8g2_font_10x20_tf);
        u.drawUTF8(BOARD_LEFT+6, BOARD_TOP+BOARD_H/2, "GAME OVER");
        u.setFont(u8g2_font_6x12_tf);
        u.drawUTF8(SIDE_LEFT, 12+16+12+12+16+CELL*4+22, "Press Accept to restart");
      });
      waitRestart();
      newGame();
      return;
    }
    redrawAllHud();
  }

  void spawn(){ cur.type = nextType; cur.rot=0; cur.x=3; cur.y=ROWS-2; nextType = bag.next(); }

  void waitRestart(){
    uint32_t t0=millis(); while (millis()-t0<200){ delay(5); yield(); }
    for(;;){
      Key k = keys.readEvent();
      if (k==Key::Select) break;
      delay(8); yield();
    }
  }

  class LocalKeys : public ButtonReader {} keys;
};

/* ===========================
   App glue
   =========================== */
class App {
public:
  App():Disp(PIN_EP_CS,PIN_EP_DC,PIN_EP_RST,PIN_EP_BUSY), game(Disp) {}
  void setup(){
    Serial.begin(115200); delay(50);
    Disp.begin();
    randomSeed(analogRead(A0)^micros());
    game.begin();
  }
  void loop(){
    Key k = keys.readEvent();
    if (k!=Key::None){
      switch(k){
        case Key::Left:  game.moveLeft();  break;
        case Key::Right: game.moveRight(); break;
        case Key::Up:    game.rotateCW();  break;
        case Key::Down:  game.softDown();  break;
        case Key::Select:game.hardDrop();  break;
        default: break;
      }
    }
    if (!game.gameOver()) game.updateEveryTick();
    delay(8); yield();
  }
private:
  FEInkDisplay Disp;
  Tetrix game;
  ButtonReader keys;
};

/* ===========================
   Global & Arduino hooks
   =========================== */
static App G;
void setup(){ G.setup(); }
void loop(){  G.loop();  }

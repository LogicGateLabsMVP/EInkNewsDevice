/* ===========================================
   E-Ink Chess (NodeMCU ESP8266 + 2.13" GxEPD2)
   - Left: chessboard (partial updates)
   - Right: score & info (partial updates)
   - Input: 5-button analog keypad on A0 (thresholds below)
   - Simple AI (depth 2) vs Human (White)
   - No SD / Wi-Fi required

   Upgrades vs previous:
   1) Inputs via A0 with BTN_* thresholds requested
   2) Pieces drawn from per-piece 2D bitmaps (5x7 glyphs, scaled 2x)
   3) Circular cursor overlay
   4) Partial refresh for cursor/moves/selection/side panel

   Limitations:
   - No castling, no en passant
   - Promotion auto-queen
   =========================================== */

#include <ESP8266WiFi.h>       // for yield()/timing only
#include <GxEPD2_BW.h>
#include <U8g2_for_Adafruit_GFX.h>
#include <u8g2_fonts.h>
#include <vector>
#include <algorithm>

/* ===========================
   E-Paper Panel / Pins
   =========================== */
/* 2.13" DEPG0213BN 122x250, SSD1680 */
static constexpr uint8_t PIN_EP_CS   = D8;
static constexpr uint8_t PIN_EP_DC   = D2;
static constexpr uint8_t PIN_EP_RST  = D1;
static constexpr uint8_t PIN_EP_BUSY = D0;

using TPanel = GxEPD2_213_BN;

/* ===========================
   Pieces: white > 0, black < 0
   =========================== */
enum Piece : int8_t {
  EMPTY=0,
  WP=1, WN=2, WB=3, WR=4, WQ=5, WK=6,
  BP=-1, BN=-2, BB=-3, BR=-4, BQ=-5, BK=-6
};

struct Move {
  int from = -1;
  int to   = -1;
  int captured = 0;
  int promotion = 0; // to piece code (e.g., WQ/BQ). 0 if none
};

/* ===========================
   Position / Engine
   =========================== */
struct Position {
  int8_t board[64];
  bool whiteToMove = true;

  void setStart()
  {
    const int8_t start2[64] = {
      WR,WN,WB,WQ,WK,WB,WN,WR,  // a1..h1
      WP,WP,WP,WP,WP,WP,WP,WP,  // a2..h2
      0,0,0,0,0,0,0,0,
      0,0,0,0,0,0,0,0,
      0,0,0,0,0,0,0,0,
      0,0,0,0,0,0,0,0,
      BP,BP,BP,BP,BP,BP,BP,BP,  // a7..h7
      BR,BN,BB,BQ,BK,BB,BN,BR   // a8..h8
    };
    for (int i=0;i<64;++i) board[i]=start2[i];
    whiteToMove = true;
  }
};

/* ===========================
   Button / A0 thresholds (as requested)
   =========================== */
enum EBtn : uint8_t { BTN_RIGHT=0, BTN_TOP=1, BTN_DOWN=2, BTN_LEFT=3, BTN_ACCEPT=4, BTN_NONE=255 };

static const int TH_RIGHT  = 700;  // v<700  → Right
static const int TH_DOWN   = 500;  // v<500  → Down (Back)
static const int TH_TOP    = 300;  // v<300  → Up (Forward)
static const int TH_LEFT   = 100;  // v<100  → Left
static const int TH_ACCEPT = 900;  // v<900  → Select/Accept (else none)

// debouncing & repeat
static const uint32_t BTN_DEBOUNCE_MS = 120;
static const uint32_t BTN_REPEAT_MS   = 250;

uint8_t readControlRaw()
{
  int v = analogRead(A0); // 0..1023 on ESP8266
  if      (v < TH_LEFT)   return BTN_LEFT;
  else if (v < TH_TOP)    return BTN_TOP;
  else if (v < TH_DOWN)   return BTN_DOWN;
  else if (v < TH_RIGHT)  return BTN_RIGHT;
  else if (v < TH_ACCEPT) return BTN_ACCEPT;
  else                    return BTN_NONE;
}

EBtn readControl() { return (EBtn)readControlRaw(); }

/* Convert BTN_* to movement/select semantics used by the game */
enum class Key { None, Up, Down, Left, Right, Select };

class ButtonReader {
public:
  Key readEvent()
  {
    uint32_t now = millis();
    EBtn b = readControl();

    if (b == lastBtn) {
      if (b == BTN_NONE) return Key::None;
      if (now - lastEmit >= (emitted ? BTN_REPEAT_MS : BTN_DEBOUNCE_MS)) {
        lastEmit = now; emitted = true;
        return mapBtn(b);
      }
      return Key::None;
    } else {
      lastBtn = b; emitted = false;
      if (b != BTN_NONE) {
        lastEmit = now;
        return mapBtn(b);
      }
      return Key::None;
    }
  }

private:
  EBtn lastBtn = BTN_NONE;
  uint32_t lastEmit = 0;
  bool emitted = false;

  Key mapBtn(EBtn b) {
    switch (b) {
      case BTN_TOP:    return Key::Up;
      case BTN_DOWN:   return Key::Down;
      case BTN_LEFT:   return Key::Left;
      case BTN_RIGHT:  return Key::Right;
      case BTN_ACCEPT: return Key::Select;
      default:         return Key::None;
    }
  }
};

/* ===========================
   Glyph bitmaps (icon style, 11x11) for each piece
   - Pawn: big dot
   - Rook: battlements
   - Knight: horse head
   - Bishop: mitre
   - Queen: 3-point crown
   - King: 5-point crown
   Stored row-major as 0/1, PROGMEM
   Will be auto-scaled to fit the square
   =========================== */
#include <pgmspace.h>

#define GLYPH_W 11
#define GLYPH_H 11

// helper macro for 11-wide rows
#define R11(a,b,c,d,e,f,g,h,i,j,k) a,b,c,d,e,f,g,h,i,j,k

// --- PAWN (big dot/circle) ---
const uint8_t GLYPH_WP[GLYPH_H*GLYPH_W] PROGMEM = {
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,1,1,1,1,1,0,0,0),
  R11(0,0,1,1,1,1,1,1,1,0,0),
  R11(0,1,1,1,1,1,1,1,1,1,0),
  R11(0,1,1,1,1,1,1,1,1,1,0),
  R11(0,1,1,1,1,1,1,1,1,1,0),
  R11(0,1,1,1,1,1,1,1,1,1,0),
  R11(0,0,1,1,1,1,1,1,1,0,0),
  R11(0,0,0,1,1,1,1,1,0,0,0),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,0,1,0,0,0,0,0),
};
const uint8_t GLYPH_BP[GLYPH_H*GLYPH_W] PROGMEM = { // same shape
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,1,1,1,1,1,0,0,0),
  R11(0,0,1,1,1,1,1,1,1,0,0),
  R11(0,1,1,1,1,1,1,1,1,1,0),
  R11(0,1,1,1,1,1,1,1,1,1,0),
  R11(0,1,1,1,1,1,1,1,1,1,0),
  R11(0,1,1,1,1,1,1,1,1,1,0),
  R11(0,0,1,1,1,1,1,1,1,0,0),
  R11(0,0,0,1,1,1,1,1,0,0,0),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,0,1,0,0,0,0,0),
};

// --- ROOK (castle battlements) ---
const uint8_t GLYPH_WR[GLYPH_H*GLYPH_W] PROGMEM = {
  R11(1,0,1,0,1,0,1,0,1,0,1),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(1,0,0,0,0,0,0,0,0,0,1),
  R11(1,0,1,1,1,1,1,1,1,0,1),
  R11(1,0,1,0,0,0,0,0,1,0,1),
  R11(1,0,1,0,0,0,0,0,1,0,1),
  R11(1,0,1,0,0,0,0,0,1,0,1),
  R11(1,0,1,1,1,1,1,1,1,0,1),
  R11(1,0,0,0,0,0,0,0,0,0,1),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(0,0,0,0,0,0,0,0,0,0,0),
};
const uint8_t GLYPH_BR[GLYPH_H*GLYPH_W] PROGMEM = { // same outline
  R11(1,0,1,0,1,0,1,0,1,0,1),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(1,0,0,0,0,0,0,0,0,0,1),
  R11(1,0,1,1,1,1,1,1,1,0,1),
  R11(1,0,1,0,0,0,0,0,1,0,1),
  R11(1,0,1,0,0,0,0,0,1,0,1),
  R11(1,0,1,0,0,0,0,0,1,0,1),
  R11(1,0,1,1,1,1,1,1,1,0,1),
  R11(1,0,0,0,0,0,0,0,0,0,1),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(0,0,0,0,0,0,0,0,0,0,0),
};

// --- KNIGHT (horse head) ---
const uint8_t GLYPH_WN[GLYPH_H*GLYPH_W] PROGMEM = {
  R11(0,0,0,1,1,1,1,0,0,0,0),
  R11(0,0,1,1,0,0,1,1,0,0,0),
  R11(0,1,1,0,0,1,0,1,1,0,0),
  R11(1,1,0,0,1,1,0,0,1,1,0),
  R11(1,0,0,1,1,0,0,0,0,1,0),
  R11(1,0,1,1,0,0,0,0,0,1,0),
  R11(1,1,1,0,0,0,0,0,1,1,0),
  R11(1,0,0,0,0,0,0,1,1,0,0),
  R11(1,1,1,1,1,1,1,1,0,0,0),
  R11(0,1,1,1,1,1,1,0,0,0,0),
  R11(0,0,0,0,0,0,0,0,0,0,0),
};
const uint8_t GLYPH_BN[GLYPH_H*GLYPH_W] PROGMEM = {
  R11(0,0,0,1,1,1,1,0,0,0,0),
  R11(0,0,1,1,0,0,1,1,0,0,0),
  R11(0,1,1,0,0,1,0,1,1,0,0),
  R11(1,1,0,0,1,1,0,0,1,1,0),
  R11(1,0,0,1,1,0,0,0,0,1,0),
  R11(1,0,1,1,0,0,0,0,0,1,0),
  R11(1,1,1,0,0,0,0,0,1,1,0),
  R11(1,0,0,0,0,0,0,1,1,0,0),
  R11(1,1,1,1,1,1,1,1,0,0,0),
  R11(0,1,1,1,1,1,1,0,0,0,0),
  R11(0,0,0,0,0,0,0,0,0,0,0),
};

// --- BISHOP (mitre with diagonal) ---
const uint8_t GLYPH_WB[GLYPH_H*GLYPH_W] PROGMEM = {
  R11(0,0,0,0,1,1,0,0,0,0,0),
  R11(0,0,0,1,1,1,1,0,0,0,0),
  R11(0,0,1,1,1,1,1,1,0,0,0),
  R11(0,1,1,1,0,1,1,1,1,0,0),
  R11(1,1,1,0,1,0,1,1,1,1,0),
  R11(1,1,0,1,0,1,0,1,1,1,0),
  R11(1,1,1,1,1,1,1,1,1,1,0),
  R11(0,0,0,0,1,1,0,0,0,0,0),
  R11(0,0,0,0,1,1,0,0,0,0,0),
  R11(0,0,0,1,1,1,1,0,0,0,0),
  R11(0,0,0,0,0,0,0,0,0,0,0),
};
const uint8_t GLYPH_BB[GLYPH_H*GLYPH_W] PROGMEM = {
  R11(0,0,0,0,1,1,0,0,0,0,0),
  R11(0,0,0,1,1,1,1,0,0,0,0),
  R11(0,0,1,1,1,1,1,1,0,0,0),
  R11(0,1,1,1,0,1,1,1,1,0,0),
  R11(1,1,1,0,1,0,1,1,1,1,0),
  R11(1,1,0,1,0,1,0,1,1,1,0),
  R11(1,1,1,1,1,1,1,1,1,1,0),
  R11(0,0,0,0,1,1,0,0,0,0,0),
  R11(0,0,0,0,1,1,0,0,0,0,0),
  R11(0,0,0,1,1,1,1,0,0,0,0),
  R11(0,0,0,0,0,0,0,0,0,0,0),
};

// --- QUEEN (3-point crown) ---
const uint8_t GLYPH_WQ[GLYPH_H*GLYPH_W] PROGMEM = {
  R11(0,0,1,0,0,1,0,0,1,0,0),
  R11(0,1,1,1,0,1,0,1,1,1,0),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(1,0,1,0,1,1,1,0,1,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,0,0,0,0,0,0,0),
};
const uint8_t GLYPH_BQ[GLYPH_H*GLYPH_W] PROGMEM = {
  R11(0,0,1,0,0,1,0,0,1,0,0),
  R11(0,1,1,1,0,1,0,1,1,1,0),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(1,0,1,0,1,1,1,0,1,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,0,0,0,0,0,0,0),
};

// --- KING (5-point crown) ---
const uint8_t GLYPH_WK[GLYPH_H*GLYPH_W] PROGMEM = {
  R11(0,1,0,1,0,1,0,1,0,1,0),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(1,0,1,0,1,1,1,0,1,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,0,0,0,0,0,0,0),
};
const uint8_t GLYPH_BK[GLYPH_H*GLYPH_W] PROGMEM = {
  R11(0,1,0,1,0,1,0,1,0,1,0),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(1,0,1,0,1,1,1,0,1,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,0,0,0,1,1,1,0,0,0,1),
  R11(1,1,1,1,1,1,1,1,1,1,1),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,1,1,1,0,0,0,0),
  R11(0,0,0,0,0,0,0,0,0,0,0),
};

#undef R11

/* ===========================
   Helpers / Engine constants
   =========================== */
static constexpr int AI_DEPTH = 2;

inline int fileOf(int sq) { return sq % 8; }
inline int rankOf(int sq) { return sq / 8; }
bool onBoard(int f, int r) { return f>=0 && f<8 && r>=0 && r<8; }
int  toSq(int f, int r)    { return r*8 + f; }

static inline bool isWhite(int p) { return p > 0; }
static inline bool isBlack(int p) { return p < 0; }
static inline bool sameColor(int a, int b) { if(a==0||b==0) return false; return (a>0 && b>0) || (a<0 && b<0); }

static const int PIECE_VAL[7] = {0, 100, 320, 330, 500, 900, 20000}; // [0,P,N,B,R,Q,K]
inline int mirrorIdx(int idx) { return (7 - rankOf(idx)) * 8 + fileOf(idx); }

/* ===========================
   Display wrapper
   =========================== */
class FEInkDisplay
{
public:
  FEInkDisplay(uint8_t Cs, uint8_t Dc, uint8_t Rst, uint8_t Busy)
  : Gx(TPanel(Cs, Dc, Rst, Busy)) {}

  void begin()
  {
    Gx.init(115200, true, 50, false);
    Gx.setRotation(1); // Landscape: 250x122
    U8g2.begin(Gx);
    U8g2.setFontDirection(0);
    U8g2.setForegroundColor(GxEPD_BLACK);
    U8g2.setBackgroundColor(GxEPD_WHITE);
  }

  int width()  const { return Gx.width(); }
  int height() const { return Gx.height(); }

  // Full screen redraw with provided lambda
  template<typename DrawFn>
  void redrawFull(DrawFn fn)
  {
    Gx.setFullWindow();
    Gx.firstPage();
    do {
      Gx.fillScreen(GxEPD_WHITE);
      fn();
      yield();
    } while (Gx.nextPage());
  }

  // Partial redraw in a given region. X must start on 8-pixel boundary on SSD1680.
  template<typename DrawFn>
  void redrawPartial(int x, int y, int w, int h, DrawFn fn)
  {
    // align x to 8px boundary, expand width as needed, clamp to screen
    int x0 = (x < 0) ? 0 : (x & ~7);
    int x1 = x + w;
    if (x1 > width()) x1 = width();
    int wA = x1 - x0;
    if (wA <= 0) return;

    int y0 = std::max(0, y);
    int y1 = std::min(height(), y + h);
    int hA = y1 - y0;
    if (hA <= 0) return;

    Gx.setPartialWindow(x0, y0, wA, hA);
    Gx.firstPage();
    do {
      fn();
      yield();
    } while (Gx.nextPage());
  }

  U8G2_FOR_ADAFRUIT_GFX& u8() { return U8g2; }
  GxEPD2_BW<TPanel, TPanel::HEIGHT>& gx() { return Gx; }

private:
  GxEPD2_BW<TPanel, TPanel::HEIGHT> Gx;
  U8G2_FOR_ADAFRUIT_GFX U8g2;
};

int eval(const Position& P)
{
  int s = 0;
  for (int sq=0; sq<64; ++sq) {
    int p = P.board[sq];
    if (p == EMPTY) continue;
    int absP = (p>0)?p:-p;
    int val = PIECE_VAL[absP];
    // very light PSQ for pawns/knights
    static const int PSQ_PAWN[64] = {
       0,  0,  0,  0,  0,  0,  0,  0,
      50, 50, 50, 50, 50, 50, 50, 50,
      10, 10, 20, 30, 30, 20, 10, 10,
       5,  5, 10, 25, 25, 10,  5,  5,
       0,  0,  0, 20, 20,  0,  0,  0,
       5, -5,-10,  0,  0,-10, -5,  5,
       5, 10, 10,-20,-20, 10, 10,  5,
       0,  0,  0,  0,  0,  0,  0,  0
    };
    static const int PSQ_KNIGHT[64] = {
     -50,-40,-30,-30,-30,-30,-40,-50,
     -40,-20,  0,  0,  0,  0,-20,-40,
     -30,  0, 10, 15, 15, 10,  0,-30,
     -30,  5, 15, 20, 20, 15,  5,-30,
     -30,  0, 15, 20, 20, 15,  0,-30,
     -30,  5, 10, 15, 15, 10,  5,-30,
     -40,-20,  0,  5,  5,  0,-20,-40,
     -50,-40,-30,-30,-30,-30,-40,-50
    };
    if (absP == WP || absP == BP) {
      int idx = (p>0) ? sq : mirrorIdx(sq);
      val += PSQ_PAWN[idx]/5;
    } else if (absP == WN || absP == BN) {
      int idx = (p>0) ? sq : mirrorIdx(sq);
      val += PSQ_KNIGHT[idx]/5;
    }
    s += (p>0) ? val : -val;
  }
  return s;
}

bool isSquareAttacked(const Position& P, int sq, bool byWhite);

void genPseudo(const Position& P, bool white, std::vector<Move>& out)
{
  out.clear();
  for (int sq=0; sq<64; ++sq) {
    int p = P.board[sq];
    if (p==EMPTY) continue;
    if (white && !isWhite(p)) continue;
    if (!white && !isBlack(p)) continue;

    int f = fileOf(sq), r = rankOf(sq);

    switch (p) {
      case WP: {
        int r1 = r+1;
        // single step
        if (onBoard(f,r1) && P.board[toSq(f,r1)]==EMPTY) {
          Move m{sq, toSq(f,r1), 0, 0};
          if (r1==7) m.promotion = WQ;
          out.push_back(m);

          // double step from rank 1 → to rank 3 (r+2), both squares empty
          if (r==1) {
            int r2 = r+2;
            if (onBoard(f,r2) && P.board[toSq(f,r2)]==EMPTY && P.board[toSq(f,r1)]==EMPTY)
              out.push_back(Move{sq,toSq(f,r2),0,0});
          }
        }
        // captures
        for (int df=-1; df<=1; df+=2) {
          int f1 = f+df;
          if (onBoard(f1,r1)) {
            int t = toSq(f1,r1);
            int tp = P.board[t];
            if (tp!=EMPTY && isBlack(tp)) {
              Move m{sq,t,tp,0};
              if (r1==7) m.promotion = WQ;
              out.push_back(m);
            }
          }
        }
      } break;

      case BP: {
        int r1 = r-1;
        // single step
        if (onBoard(f,r1) && P.board[toSq(f,r1)]==EMPTY) {
          Move m{sq, toSq(f,r1), 0, 0};
          if (r1==0) m.promotion = BQ;
          out.push_back(m);

          // double step from rank 6 → to rank 4 (r-2), both squares empty
          if (r==6) {
            int r2 = r-2;
            if (onBoard(f,r2) && P.board[toSq(f,r2)]==EMPTY && P.board[toSq(f,r1)]==EMPTY)
              out.push_back(Move{sq,toSq(f,r2),0,0});
          }
        }
        // captures
        for (int df=-1; df<=1; df+=2) {
          int f1 = f+df;
          if (onBoard(f1,r1)) {
            int t = toSq(f1,r1);
            int tp = P.board[t];
            if (tp!=EMPTY && isWhite(tp)) {
              Move m{sq,t,tp,0};
              if (r1==0) m.promotion = BQ;
              out.push_back(m);
            }
          }
        }
      } break;

      case WN: case BN: {
        static const int d[8][2]={{1,2},{2,1},{2,-1},{1,-2},{-1,-2},{-2,-1},{-2,1},{-1,2}};
        for (auto& o:d) {
          int f1=f+o[0], r1=r+o[1];
          if (!onBoard(f1,r1)) continue;
          int t = toSq(f1,r1);
          int tp = P.board[t];
          if (tp==EMPTY || !sameColor(p,tp)) out.push_back(Move{sq,t,(tp==EMPTY?0:tp),0});
        }
      } break;

      case WB: case BB:
      case WR: case BR:
      case WQ: case BQ: {
        auto slide = [&](int df, int dr){
          int f1=f+df, r1=r+dr;
          while (onBoard(f1,r1)) {
            int t=toSq(f1,r1);
            int tp=P.board[t];
            if (tp==EMPTY) out.push_back(Move{sq,t,0,0});
            else {
              if (!sameColor(p,tp)) out.push_back(Move{sq,t,tp,0});
              break;
            }
            f1+=df; r1+=dr;
          }
        };
        bool bishop = (p==WB||p==BB||p==WQ||p==BQ);
        bool rook   = (p==WR||p==BR||p==WQ||p==BQ);
        if (bishop) { slide(1,1); slide(1,-1); slide(-1,1); slide(-1,-1); }
        if (rook)   { slide(1,0); slide(-1,0); slide(0,1);  slide(0,-1);  }
      } break;

      case WK: case BK: {
        for (int df=-1; df<=1; ++df)
          for (int dr=-1; dr<=1; ++dr) {
            if (df==0 && dr==0) continue;
            int f1=f+df, r1=r+dr;
            if (!onBoard(f1,r1)) continue;
            int t=toSq(f1,r1);
            int tp=P.board[t];
            if (tp==EMPTY || !sameColor(p,tp)) out.push_back(Move{sq,t,(tp==EMPTY?0:tp),0});
          }
      } break;
    }
    yield();
  }
}

Position applyMove(const Position& P, const Move& m)
{
  Position Q = P;
  int p = Q.board[m.from];
  Q.board[m.to] = (m.promotion!=0 ? m.promotion : p);
  Q.board[m.from] = EMPTY;
  Q.whiteToMove = !P.whiteToMove;
  return Q;
}

int findKing(const Position& P, bool white)
{
  int target = white ? WK : BK;
  for (int i=0;i<64;++i) if (P.board[i]==target) return i;
  return -1;
}

bool isSquareAttacked(const Position& P, int sq, bool byWhite)
{
  int f=fileOf(sq), r=rankOf(sq);
  // Pawns
  if (byWhite) {
    int r0=r-1;
    for (int df=-1; df<=1; df+=2) {
      int f0=f+df;
      if (onBoard(f0,r0) && P.board[toSq(f0,r0)]==WP) return true;
    }
  } else {
    int r0=r+1;
    for (int df=-1; df<=1; df+=2) {
      int f0=f+df;
      if (onBoard(f0,r0) && P.board[toSq(f0,r0)]==BP) return true;
    }
  }
  // Knights
  static const int nd[8][2]={{1,2},{2,1},{2,-1},{1,-2},{-1,-2},{-2,-1},{-2,1},{-1,2}};
  for (auto& o:nd){
    int f1=f+o[0], r1=r+o[1];
    if (onBoard(f1,r1)) {
      int p=P.board[toSq(f1,r1)];
      if (byWhite && p==WN) return true;
      if (!byWhite && p==BN) return true;
    }
  }
  // Bishops/Queens (diagonals)
  auto ray=[&](int df,int dr,int t1,int t2){
    int f1=f+df, r1=r+dr;
    while(onBoard(f1,r1)){
      int p=P.board[toSq(f1,r1)];
      if (p!=EMPTY){
        if (byWhite && (p==WB||p==WQ)) return true;
        if (!byWhite && (p==BB||p==BQ)) return true;
        return false;
      }
      f1+=df; r1+=dr;
    }
    return false;
  };
  if (ray(1,1,WB,WQ)) return true;
  if (ray(1,-1,WB,WQ)) return true;
  if (ray(-1,1,WB,WQ)) return true;
  if (ray(-1,-1,WB,WQ)) return true;

  // Rooks/Queens (orthogonals)
  auto rayR=[&](int df,int dr,int t1,int t2){
    int f1=f+df, r1=r+dr;
    while(onBoard(f1,r1)){
      int p=P.board[toSq(f1,r1)];
      if (p!=EMPTY){
        if (byWhite && (p==WR||p==WQ)) return true;
        if (!byWhite && (p==BR||p==BQ)) return true;
        return false;
      }
      f1+=df; r1+=dr;
    }
    return false;
  };
  if (rayR(1,0,WR,WQ)) return true;
  if (rayR(-1,0,WR,WQ)) return true;
  if (rayR(0,1,WR,WQ)) return true;
  if (rayR(0,-1,WR,WQ)) return true;

  // King
  for (int df=-1; df<=1; ++df)
    for (int dr=-1; dr<=1; ++dr) {
      if (df==0 && dr==0) continue;
      int f1=f+df, r1=r+dr;
      if (!onBoard(f1,r1)) continue;
      int p=P.board[toSq(f1,r1)];
      if (byWhite && p==WK) return true;
      if (!byWhite && p==BK) return true;
    }

  return false;
}

void genLegal(const Position& P, std::vector<Move>& out)
{
  std::vector<Move> tmp;
  genPseudo(P, P.whiteToMove, tmp);
  out.clear();
  const bool white = P.whiteToMove;
  int kingSq = findKing(P, white);

  for (const Move& m : tmp) {
    Position Q = applyMove(P, m);
    int newKing = kingSq;
    if ((white && P.board[m.from]==WK) || (!white && P.board[m.from]==BK)) newKing = m.to;
    if (!isSquareAttacked(Q, newKing, !white)) out.push_back(m);
    yield();
  }
}

int search(Position& P, int depth, int alpha, int beta)
{
  if (depth == 0) return eval(P);

  std::vector<Move> moves;
  genLegal(P, moves);

  if (moves.empty()) {
    int ksq = findKing(P, P.whiteToMove);
    if (isSquareAttacked(P, ksq, !P.whiteToMove)) {
      return P.whiteToMove ? -30000 : 30000;
    } else {
      return 0;
    }
  }

  if (P.whiteToMove) {
    int best = -32000;
    for (const Move& m : moves) {
      Position Q = applyMove(P, m);
      int sc = search(Q, depth-1, alpha, beta);
      if (sc > best) best = sc;
      if (best > alpha) alpha = best;
      if (alpha >= beta) break;
      yield();
    }
    return best;
  } else {
    int best = 32000;
    for (const Move& m : moves) {
      Position Q = applyMove(P, m);
      int sc = search(Q, depth-1, alpha, beta);
      if (sc < best) best = sc;
      if (best < beta) beta = best;
      if (alpha >= beta) break;
      yield();
    }
    return best;
  }
}

bool findBestMove(Position& P, Move& bestOut)
{
  std::vector<Move> moves;
  genLegal(P, moves);
  if (moves.empty()) return false;

  int bestScore = P.whiteToMove ? -32000 : 32000;
  Move best = moves[0];

  for (const Move& m : moves) {
    Position Q = applyMove(P, m);
    int sc = search(Q, AI_DEPTH-1, -32000, 32000);
    if (P.whiteToMove) {
      if (sc > bestScore) { bestScore = sc; best = m; }
    } else {
      if (sc < bestScore) { bestScore = sc; best = m; }
    }
    yield();
  }
  bestOut = best;
  return true;
}

static const char* sqName(int sq, char buf[6])
{
  int f=fileOf(sq), r=rankOf(sq);
  buf[0] = 'a'+f;
  buf[1] = '1'+r;
  buf[2] = 0;
  return buf;
}

/* ===========================
   UI / Board drawing with partials
   =========================== */
class ChessUI
{
public:
  ChessUI(FEInkDisplay& d) : D(d) {}

  void begin()
  {
    BoardTop = 5;
    BoardLeft = 5;
    Square = 14;               // 8*14 = 112 (fits in 122)
    BoardSize = Square*8;
    SideLeft  = BoardLeft + BoardSize + 8;
    SideTop   = 4;
    CursorR   = 5;             // cursor ring radius
  }

  // full draw
  void drawAll(const Position& P, int cursor, int selFrom, const std::vector<int>& legalTargets,
               const char* info1, const char* info2, int evalCp, int moveCount, const char* lastMove)
  {
    D.redrawFull([&](){
      drawBoardAll(P, cursor, selFrom, legalTargets);
      drawSidebar(P, evalCp, moveCount, lastMove, info1, info2);
    });
  }

  // partial update: only a single square (with overlays)
  void updateSquare(const Position& P, int sq, int cursor, int selFrom, const std::vector<int>& legalTargets)
  {
    int f=fileOf(sq), r=rankOf(sq);
    auto rect = squareRect(f,r);
    D.redrawPartial(rect.x, rect.y, rect.w, rect.h, [&](){
      drawOneSquare(P, f,r);
      drawOverlays(P, f,r, cursor, selFrom, legalTargets);
    });
  }

  // partial update: multiple squares
  void updateSquares(const Position& P, const std::vector<int>& squares, int cursor, int selFrom, const std::vector<int>& legalTargets)
  {
    for (int sq : squares) updateSquare(P, sq, cursor, selFrom, legalTargets);
  }

  // partial update: sidebar only
  void updateSidebar(const Position& P, int evalCp, int moveCount, const char* lastMove,
                     const char* info1, const char* info2)
  {
    int x = SideLeft-4;
    int y = 2;
    int w = D.width() - x - 2;
    int h = D.height() - 4;
    D.redrawPartial(x, y, w, h, [&](){
      // clear area
      D.gx().fillRect(x, y, w, h, GxEPD_WHITE);
      // border
      D.gx().drawRect(x, y, w, h, GxEPD_BLACK);
      drawSidebar(P, evalCp, moveCount, lastMove, info1, info2);
    });
  }

  // mapping from piece to glyph pointer
  const uint8_t* glyphForPiece(int p) const
  {
    switch (p) {
      case WP: return GLYPH_WP; case WN: return GLYPH_WN; case WB: return GLYPH_WB;
      case WR: return GLYPH_WR; case WQ: return GLYPH_WQ; case WK: return GLYPH_WK;
      case BP: return GLYPH_BP; case BN: return GLYPH_BN; case BB: return GLYPH_BB;
      case BR: return GLYPH_BR; case BQ: return GLYPH_BQ; case BK: return GLYPH_BK;
      default: return nullptr;
    }
  }

  // public helpers for app
  int squareSize() const { return Square; }
  int boardLeft()  const { return BoardLeft; }
  int boardTop()   const { return BoardTop; }
  int sideLeft()   const { return SideLeft; }

private:
  FEInkDisplay& D;

  int BoardTop=0, BoardLeft=0, Square=14, BoardSize=0;
  int SideLeft=0, SideTop=0;
  int CursorR=5;

  struct Rect { int x,y,w,h; };

  Rect squareRect(int f, int r) const
  {
    int x = BoardLeft + f*Square;
    int y = BoardTop  + (7-r)*Square;
    // a tiny margin to redraw borders nicely
    return { x-1, y-1, Square+2, Square+2 };
  }

  void drawBoardAll(const Position& P, int cursor, int selFrom, const std::vector<int>& legalTargets)
  {
    // draw squares & pieces
    for (int r=0;r<8;++r) {
      for (int f=0;f<8;++f) {
        drawOneSquare(P, f,r);
      }
    }
    // overlays: selection, legal dots, cursor
    drawOverlaysAll(P, cursor, selFrom, legalTargets);
    // coords
    drawCoordinates();
  }

  // ‘dark’ squares as stipple so black glyphs stay visible
  void fillStippleRect(int x, int y, int w, int h)
  {
    for (int yy=y; yy<y+h; ++yy)
      for (int xx=x; xx<x+w; ++xx)
        if (((xx + yy) & 1) == 0) D.gx().drawPixel(xx, yy, GxEPD_BLACK);
  }

  void drawOneSquare(const Position& P, int f, int r)
  {
    int x = BoardLeft + f*Square;
    int y = BoardTop  + (7-r)*Square;
    bool dark = ((f + r) & 1) != 0;

    // base
    D.gx().fillRect(x, y, Square, Square, GxEPD_WHITE);
    if (dark) fillStippleRect(x, y, Square, Square);

    // square border
    D.gx().drawRect(x, y, Square, Square, GxEPD_BLACK);

    // piece glyph (if any)
    int sq = toSq(f,r);
    int p = P.board[sq];
    if (p != EMPTY) drawPieceGlyphInSquare(x, y, p);
  }

  void drawPieceGlyphInSquare(int sx, int sy, int piece)
  {
    const uint8_t* g = glyphForPiece(piece);
    if (!g) return;

    // auto-scale to fit Square neatly
    int gw = GLYPH_W, gh = GLYPH_H;
    int maxW = Square - 2, maxH = Square - 2;
    int scale = std::max(1, std::min(maxW / gw, maxH / gh));
    int pw = gw*scale, ph = gh*scale;
    int ox = sx + (Square - pw)/2;
    int oy = sy + (Square - ph)/2;

    for (int ry=0; ry<gh; ++ry) {
      for (int rx=0; rx<gw; ++rx) {
        uint8_t v = pgm_read_byte(g + ry*gw + rx);
        if (v) {
          for (int dy=0; dy<scale; ++dy)
            for (int dx=0; dx<scale; ++dx)
              D.gx().drawPixel(ox + rx*scale + dx, oy + ry*scale + dy, GxEPD_BLACK);
        }
      }
    }
  }

  void drawOverlaysAll(const Position& P, int cursor, int selFrom, const std::vector<int>& legalTargets)
  {
    // selection highlight
    if (selFrom >= 0) drawSelectionOnSquare(selFrom);
    // legal targets
    for (int t : legalTargets) drawLegalDotOnSquare(t);
    // cursor ring
    if (cursor >= 0) drawCursorOnSquare(cursor);
  }

  void drawOverlays(const Position& P, int f, int r, int cursor, int selFrom, const std::vector<int>& legalTargets)
  {
    int sq = toSq(f,r);
    if (selFrom == sq) drawSelectionOnSquare(sq);
    if (cursor == sq) drawCursorOnSquare(sq);
    if (std::find(legalTargets.begin(), legalTargets.end(), sq) != legalTargets.end())
      drawLegalDotOnSquare(sq);
  }

  void drawSelectionOnSquare(int sq)
  {
    int f=fileOf(sq), r=rankOf(sq);
    int x = BoardLeft + f*Square;
    int y = BoardTop  + (7-r)*Square;
    D.gx().drawRect(x+1, y+1, Square-2, Square-2, GxEPD_BLACK);
    D.gx().drawRect(x+2, y+2, Square-4, Square-4, GxEPD_BLACK);
  }

  void drawCursorOnSquare(int sq)
  {
    int f=fileOf(sq), r=rankOf(sq);
    int cx = BoardLeft + f*Square + Square/2;
    int cy = BoardTop  + (7-r)*Square + Square/2;
    D.gx().drawCircle(cx, cy, CursorR, GxEPD_BLACK);
    D.gx().drawCircle(cx, cy, CursorR-1, GxEPD_BLACK);
  }

  void drawLegalDotOnSquare(int sq)
  {
    int f=fileOf(sq), r=rankOf(sq);
    int cx = BoardLeft + f*Square + Square/2;
    int cy = BoardTop  + (7-r)*Square + Square/2;
    D.gx().fillRect(cx-2, cy-2, 4, 4, GxEPD_BLACK);
  }

  void drawCoordinates()
  {
    D.u8().setFont(u8g2_font_5x8_tf);
    for (int f=0;f<8;++f) {
      char s[2] = { (char)('a'+f), 0 };
      int x = BoardLeft + f*Square + Square-7;
      int y = BoardTop + BoardSize + 9;
      D.u8().drawUTF8(x,y,s);
    }
    for (int r=0;r<8;++r) {
      char s[2] = { (char)('1'+r), 0 };
      int x = BoardLeft - 8;
      int y = BoardTop + (7-r)*Square + 10;
      D.u8().drawUTF8(x,y,s);
    }
  }

  void drawSidebar(const Position& P, int evalCp, int moveCount, const char* lastMove,
                   const char* info1, const char* info2)
  {
    int x = SideLeft, y = SideTop;
    D.u8().setFont(u8g2_font_6x12_tf);
    D.u8().drawUTF8(x, y, "E-INK CHESS");
    y += 14;

    D.u8().drawUTF8(x, y, P.whiteToMove ? "To move: White" : "To move: Black");
    y += 12;

    char buf[64];
    snprintf(buf, sizeof(buf), "Eval: %d cp", evalCp);
    D.u8().drawUTF8(x, y, buf);
    y += 12;

    snprintf(buf, sizeof(buf), "Moves: %d", moveCount);
    D.u8().drawUTF8(x, y, buf);
    y += 12;

    if (lastMove && lastMove[0]) {
      D.u8().drawUTF8(x, y, "Last:");
      y += 12;
      D.u8().drawUTF8(x, y, lastMove);
      y += 14;
    } else {
      y += 2;
    }

    if (info1 && info1[0]) { D.u8().drawUTF8(x, y, info1); y += 12; }
    if (info2 && info2[0]) { D.u8().drawUTF8(x, y, info2); y += 12; }

    y += 6;
    D.u8().drawUTF8(x, y, "Keys:");
    y += 12;
    D.u8().drawUTF8(x, y, "Up/Down/Left/Right");
    y += 12;
    D.u8().drawUTF8(x, y, "Accept: pick/place");
  }
};

/* ===========================
   App
   =========================== */
class App
{
public:
  App(): Disp(PIN_EP_CS, PIN_EP_DC, PIN_EP_RST, PIN_EP_BUSY), UI(Disp) {}

  void setup()
  {
    Serial.begin(115200);
    delay(50);

    Disp.begin();
    UI.begin();

    Pos.setStart();
    Cursor = toSq(4,1); // around e2
    PrevCursor = Cursor;
    Selected = -1;
    LastMoveStr[0] = 0;
    MoveCount = 0;

    UI.drawAll(Pos, Cursor, Selected, LegalTargets, "Welcome!", "You are White.", EvalCp, MoveCount, LastMoveStr);
  }

  void loop()
  {
    Key k = Buttons.readEvent();
    if (k != Key::None) {
      handleKey(k);
    }
    delay(8);
    yield();
  }

private:
  FEInkDisplay Disp;
  ChessUI UI;
  ButtonReader Buttons;

  Position Pos;

  int Cursor = 0;         // current cursor square
  int PrevCursor = -1;    // to redraw old square cursor ring
  int Selected = -1;      // selected source square or -1
  std::vector<int> LegalTargets;      // for current Selected
  std::vector<int> PrevLegalTargets;  // to erase dots when selection changes

  int EvalCp = 0;
  int MoveCount = 0;
  char LastMoveStr[16];

  void handleKey(Key k)
  {
    switch (k) {
      case Key::Up:    moveCursor(0, +1); break;
      case Key::Down:  moveCursor(0, -1); break;
      case Key::Left:  moveCursor(-1, 0); break;
      case Key::Right: moveCursor(+1, 0); break;
      case Key::Select: handleSelect();   return;
      default: break;
    }
    // partial redraw for cursor movement (old & new squares only)
    if (Cursor != PrevCursor) {
      std::vector<int> squares = { PrevCursor, Cursor };
      UI.updateSquares(Pos, squares, Cursor, Selected, LegalTargets);
      PrevCursor = Cursor;
    }
  }

  void moveCursor(int df, int dr)
  {
    int f = fileOf(Cursor), r = rankOf(Cursor);
    f = std::max(0, std::min(7, f+df));
    r = std::max(0, std::min(7, r+dr));
    Cursor = toSq(f,r);
  }

  void listLegalFrom(int from, std::vector<int>& outs)
  {
    outs.clear();
    if (from < 0) return;
    // generate all legal, filter for 'from'
    std::vector<Move> ms;
    Position P = Pos;
    genLegal(P, ms);
    for (const Move& m : ms) if (m.from == from) outs.push_back(m.to);
  }

  bool isHumanTurn() const { return Pos.whiteToMove; } // Human=White

  void handleSelect()
  {
    if (!isHumanTurn()) return; // wait for AI

    if (Selected < 0) {
      // Try select a white piece
      int p = Pos.board[Cursor];
      if (isWhite(p)) {
        // new selection
        Selected = Cursor;
        PrevLegalTargets = LegalTargets;
        listLegalFrom(Selected, LegalTargets);
        // partial redraw: selected square + dots for previous and current
        std::vector<int> changed;
        changed.push_back(Selected);
        changed.insert(changed.end(), PrevLegalTargets.begin(), PrevLegalTargets.end());
        changed.insert(changed.end(), LegalTargets.begin(), LegalTargets.end());
        dedupeSquares(changed);
        UI.updateSquares(Pos, changed, Cursor, Selected, LegalTargets);
      }
      return;
    }

    // If pressing again on same square → deselect
    if (Cursor == Selected) {
      int oldSel = Selected;
      Selected = -1;
      // clear dots
      std::vector<int> changed = PrevLegalTargets = LegalTargets;
      changed.push_back(oldSel);
      dedupeSquares(changed);
      LegalTargets.clear();
      UI.updateSquares(Pos, changed, Cursor, Selected, LegalTargets);
      return;
    }

    // Is Cursor a legal target?
    if (std::find(LegalTargets.begin(), LegalTargets.end(), Cursor) != LegalTargets.end()) {
      // Build move
      Move chosen;
      chosen.from = Selected;
      chosen.to   = Cursor;
      int p = Pos.board[Selected];
      int tr = rankOf(Cursor);
      if (p==WP && tr==7) chosen.promotion = WQ;
      if (p==BP && tr==0) chosen.promotion = BQ;

      char bf[6], bt[6];
      snprintf(LastMoveStr, sizeof(LastMoveStr), "%s-%s", sqName(chosen.from,bf), sqName(chosen.to,bt));

      // Apply human move
      int src = chosen.from, dst = chosen.to;
      Pos = applyMove(Pos, chosen);
      ++MoveCount;
      Selected = -1;
      PrevLegalTargets = LegalTargets;
      LegalTargets.clear();
      EvalCp = eval(Pos);

      // partial redraw for move: src & dst squares + sidebar
      UI.updateSquare(Pos, src, Cursor, Selected, LegalTargets);
      UI.updateSquare(Pos, dst, Cursor, Selected, LegalTargets);
      UI.updateSidebar(Pos, EvalCp, MoveCount, LastMoveStr, "", "");

      // FULL REFRESH at end of White's turn
      UI.drawAll(Pos, Cursor, Selected, LegalTargets, "", "", EvalCp, MoveCount, LastMoveStr);

      // AI move (Black)
      aiTurn();
      return;
    }

    // Otherwise, if we clicked another own piece, switch selection
    if (isWhite(Pos.board[Cursor])) {
      int oldSel = Selected;
      Selected = Cursor;
      PrevLegalTargets = LegalTargets;
      listLegalFrom(Selected, LegalTargets);
      std::vector<int> changed;
      changed.push_back(oldSel);
      changed.push_back(Selected);
      changed.insert(changed.end(), PrevLegalTargets.begin(), PrevLegalTargets.end());
      changed.insert(changed.end(), LegalTargets.begin(), LegalTargets.end());
      dedupeSquares(changed);
      UI.updateSquares(Pos, changed, Cursor, Selected, LegalTargets);
      return;
    }
    // else ignore
  }

  void aiTurn()
  {
    if (Pos.whiteToMove) return; // not Black's turn
    UI.updateSidebar(Pos, EvalCp, MoveCount, LastMoveStr, "AI is thinking…", "");

    Move ai;
    if (!findBestMove(Pos, ai)) {
      // no moves: checkmate/stalemate
      if (isMate(Pos)) {
        UI.updateSidebar(Pos, EvalCp, MoveCount, LastMoveStr, "Checkmate!", "You win.");
      } else {
        UI.updateSidebar(Pos, EvalCp, MoveCount, LastMoveStr, "Stalemate.", "");
      }
      // Full refresh to freeze final position nicely
      UI.drawAll(Pos, Cursor, Selected, LegalTargets, "", "", EvalCp, MoveCount, LastMoveStr);
      return;
    }

    char bf[6], bt[6];
    snprintf(LastMoveStr, sizeof(LastMoveStr), "%s-%s", sqName(ai.from,bf), sqName(ai.to,bt));

    int src = ai.from, dst = ai.to;
    Pos = applyMove(Pos, ai);
    ++MoveCount;
    EvalCp = eval(Pos);

    // update 2 squares + sidebar only
    UI.updateSquare(Pos, src, Cursor, Selected, LegalTargets);
    UI.updateSquare(Pos, dst, Cursor, Selected, LegalTargets);
    UI.updateSidebar(Pos, EvalCp, MoveCount, LastMoveStr, "", "");

    // FULL REFRESH at end of Black's turn
    UI.drawAll(Pos, Cursor, Selected, LegalTargets, "", "", EvalCp, MoveCount, LastMoveStr);
  }

  bool isMate(const Position& P)
  {
    std::vector<Move> m;
    Position Q = P;
    genLegal(Q, m);
    if (!m.empty()) return false;
    int ksq = findKing(Q, Q.whiteToMove);
    return isSquareAttacked(Q, ksq, !Q.whiteToMove);
  }

  static void dedupeSquares(std::vector<int>& v)
  {
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
  }
};

/* ===========================
   Global & Arduino hooks
   =========================== */

static App GApp;

void setup() { GApp.setup(); }
void loop()  { GApp.loop(); }

// ============================================================================
// MiniMu - OLED Music Player UI (4 Buttons) + Emoji GIF Screensaver
// Display : SSD1306 128x64 I2C (SDA=23, SCL=19)
// Buttons : BTN1=16 (UP/PREV), BTN2=18 (DOWN/NEXT),
//           BTN3=17 (OK/PLAY-PAUSE), BTN4=32 (BACK/MENU)
// ============================================================================

#include <Arduino.h>
#include <U8g2lib.h>
#include <Wire.h>
#include <math.h>
#include "bitmaps.h"  // 90 frame GIF emoji (epd_bitmap_00 .. epd_bitmap_89)

// ------------------------- PIN MAPPING -------------------------
#define I2C_SDA        23
#define I2C_SCL        19

#define BTN1_PIN       16  // UP / PREV
#define BTN2_PIN       18  // DOWN / NEXT
#define BTN3_PIN       17  // OK / PLAY-PAUSE
#define BTN4_PIN       32  // BACK / MENU

// Set 1 jika tombol terhubung ke GND (INPUT_PULLUP, aktif LOW)
// Set 0 jika tombol aktif HIGH dengan pull-down eksternal
#define BTN_ACTIVE_LOW 1

// ------------------------- PENGATURAN -------------------------
#define FRAME_MS           33     // ~30 fps untuk UI & animasi
#define GIF_FRAME_MS       33     // kecepatan frame GIF screensaver (~30 fps)
#define BTN_LOCKOUT_MS     120    // jeda minimum antar klik baru (anti-bounce)
#define BTN_RELEASE_MS     20     // durasi stabil lepas tombol (ms)
#define BTN_REPEAT_DELAY   450    // tahan tombol sebelum auto-repeat (ms)
#define BTN_REPEAT_RATE    130    // interval auto-repeat (ms)
#define DEBUG_BTN_SERIAL   0      // set 1 untuk cek status tombol di Serial Monitor (115200)

U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(
  U8G2_R0,
  /* reset=*/ U8X8_PIN_NONE,
  /* clock=*/ I2C_SCL,
  /* data=*/  I2C_SDA
);

// ============================================================================
// DATA DUMMY MUSIC PLAYER (UI & NAVIGASI SAJA)
// ============================================================================
struct Track {
  const char *title;
  const char *artist;
  uint16_t durationSec;
};

const Track PLAYLIST[] = {
  { "Midnight City",     "M83",              243 },
  { "Nightcall",         "Kavinsky",         258 },
  { "Lofi Rainy Days",   "ChilledCow",       185 },
  { "Tokyo Drift Beat",  "Teriyaki Synth",   214 },
  { "Neon Highway",      "RetroWave Club",   198 },
  { "Coffee & Vinyl",    "Sunday Morning",   167 }
};
const uint8_t TRACK_COUNT = sizeof(PLAYLIST) / sizeof(PLAYLIST[0]);

const char *EQ_NAMES[] = { "Normal", "Pop", "Rock", "Jazz", "Bass", "Vocal" };
const uint8_t EQ_PRESETS[][5] = {
  { 5, 5, 5, 5, 5 },  // Normal
  { 4, 7, 8, 6, 5 },  // Pop
  { 8, 6, 4, 6, 8 },  // Rock
  { 6, 5, 7, 6, 4 },  // Jazz
  { 9, 8, 5, 4, 3 },  // Bass
  { 3, 5, 8, 8, 5 }   // Vocal
};
const uint8_t EQ_COUNT = sizeof(EQ_NAMES) / sizeof(EQ_NAMES[0]);

const char *REPEAT_NAMES[] = { "Off", "One", "All" };
enum RepeatMode : uint8_t { RPT_OFF = 0, RPT_ONE, RPT_ALL, RPT_COUNT };

const unsigned long SS_TIMEOUT_VALS[] = { 10000, 15000, 30000, 60000, 0 };
const char *SS_TIMEOUT_LABELS[]       = { "10s", "15s", "30s", "60s", "Off" };
const uint8_t SS_TIMEOUT_COUNT = sizeof(SS_TIMEOUT_VALS) / sizeof(SS_TIMEOUT_VALS[0]);

enum ScreensaverStyle : uint8_t { SS_AUTO = 0, SS_EMOJI, SS_GIF, SS_STYLE_COUNT };
const char *SS_STYLE_LABELS[] = { "Auto", "Emoji", "GIF" };

// ------------------------- MENU UTAMA -------------------------
const char *MENU_ITEMS[] = {
  "Now Playing",
  "Playlist",
  "Volume",
  "Equalizer",
  "Playback Mode",
  "Screensaver",
  "Settings"
};
const uint8_t MENU_COUNT = sizeof(MENU_ITEMS) / sizeof(MENU_ITEMS[0]);

enum Screen : uint8_t {
  SCR_MENU = 0,
  SCR_NOW_PLAYING,
  SCR_PLAYLIST,
  SCR_VOLUME,
  SCR_EQUALIZER,
  SCR_PLAYMODE,
  SCR_SETTINGS,
  SCR_SCREENSAVER
};

enum Mood : uint8_t {
  M_NEUTRAL, M_HAPPY, M_SLEEPY, M_SLEEP, M_SURPRISED,
  M_SAD, M_ANGRY, M_LOVE, M_WINK, M_SMUG, M_MUSIC, M_COUNT
};

// ------------------------- STATE PLAYER & UI -------------------------
Screen currentScreen = SCR_MENU;
Screen screenBeforeSS = SCR_MENU;

uint8_t menuIndex      = 0;
uint8_t menuScroll     = 0;
uint8_t playlistIndex  = 0;
uint8_t playlistScroll = 0;
uint8_t playModeIndex  = 0;
uint8_t settingsIndex  = 0;

uint8_t currentTrack   = 0;
bool    isPlaying      = true;
uint16_t elapsedSec    = 0;
unsigned long lastSecTick = 0;

int8_t  volumeLevel    = 70;
bool    isMuted        = false;
uint8_t eqIndex        = 0;
RepeatMode repeatMode  = RPT_ALL;
bool    shuffleOn      = false;

uint8_t ssTimeoutIdx   = 1;         // default 15s
ScreensaverStyle ssStyle = SS_AUTO; // default Auto (Tidur saat standby, Musik/Senang/GIF saat play)
unsigned long lastActivityMs = 0;
unsigned long lastFrameMs    = 0;

// State GIF screensaver (non-blocking)
int gifFrameIdx = 0;
unsigned long lastGifFrameMs = 0;
bool ssMixShowGif = true;
unsigned long ssMixSwitchMs = 0;

// ============================================================================
// SISTEM TOMBOL (4 BUTTON + INTERRUPT LATCH + ANTI-BOUNCE + AUTO-REPEAT)
// ============================================================================
enum BtnId : uint8_t { BTN_1 = 0, BTN_2, BTN_3, BTN_4, BTN_COUNT };

struct ButtonState {
  uint8_t pin;
  bool pressed;
  unsigned long pressStartMs;
  unsigned long lastPressMs;
  unsigned long lastSeenPressedMs;
  unsigned long lastReleaseMs;
  unsigned long lastRepeatMs;
  bool waitRelease;
};

ButtonState buttons[BTN_COUNT] = {
  { BTN1_PIN, false, 0, 0, 0, 0, 0, false },
  { BTN2_PIN, false, 0, 0, 0, 0, 0, false },
  { BTN3_PIN, false, 0, 0, 0, 0, 0, false },
  { BTN4_PIN, false, 0, 0, 0, 0, 0, false }
};

volatile bool btnLatched[BTN_COUNT] = { false, false, false, false };

void IRAM_ATTR isrBtn0() { btnLatched[0] = true; }
void IRAM_ATTR isrBtn1() { btnLatched[1] = true; }
void IRAM_ATTR isrBtn2() { btnLatched[2] = true; }
void IRAM_ATTR isrBtn3() { btnLatched[3] = true; }

bool readButtonRaw(uint8_t pin) {
#if BTN_ACTIVE_LOW
  return digitalRead(pin) == LOW;
#else
  return digitalRead(pin) == HIGH;
#endif
}

// Mengembalikan true jika tombol baru ditekan (atau auto-repeat jika allowRepeat=true)
bool pollButton(BtnId id, unsigned long now, bool allowRepeat) {
  ButtonState &b = buttons[id];

  // Ambil & reset latch interrupt secara aman
  bool wasLatched = btnLatched[id];
  if (wasLatched) btnLatched[id] = false;

  bool raw = readButtonRaw(b.pin);

  if (!b.pressed) {
    // Deteksi penekanan langsung pada sisi awal (leading-edge) agar tap cepat tidak terlewat
    if ((wasLatched || raw) &&
        (now - b.lastPressMs >= BTN_LOCKOUT_MS) &&
        (now - b.lastReleaseMs >= BTN_RELEASE_MS)) {
      b.pressed = true;
      b.pressStartMs = now;
      b.lastPressMs = now;
      b.lastSeenPressedMs = now;
      b.lastRepeatMs = now;
      if (!b.waitRelease) {
#if DEBUG_BTN_SERIAL
        Serial.printf("BTN%d PRESS (GPIO %d)\n", id + 1, b.pin);
#endif
        return true;
      }
    }
  } else {
    if (raw) {
      b.lastSeenPressedMs = now;
      if (allowRepeat && !b.waitRelease &&
          (now - b.pressStartMs >= BTN_REPEAT_DELAY) &&
          (now - b.lastRepeatMs >= BTN_REPEAT_RATE)) {
        b.lastRepeatMs = now;
        return true;
      }
    } else if (now - b.lastSeenPressedMs >= BTN_RELEASE_MS) {
      b.pressed = false;
      b.waitRelease = false;
      b.lastReleaseMs = now;
    }
  }
  return false;
}

void ignoreAllButtonsUntilRelease() {
  for (int i = 0; i < BTN_COUNT; i++) {
    btnLatched[i] = false;
    if (buttons[i].pressed) buttons[i].waitRelease = true;
  }
}

// ============================================================================
// SCREENSAVER: PROCEDURAL EMOJI FACE (OPSI "Emoji" / "Mix")
// ============================================================================
#define ARC_UP   (U8G2_DRAW_UPPER_LEFT  | U8G2_DRAW_UPPER_RIGHT)
#define ARC_DOWN (U8G2_DRAW_LOWER_LEFT  | U8G2_DRAW_LOWER_RIGHT)

const int EYE_L_X = 15, EYE_R_X = 112, EYE_Y = 21;
const int EYE_W = 12, EYE_H = 28;

Mood mood = M_NEUTRAL;
int8_t pendingMood = -1;
unsigned long pendingAt = 0, pendingDur = 0, moodUntil = 0;
unsigned long nextBlink = 0, blinkEnd = 0, nextLook = 0;
float openCur = 1.0f;
float lookX = 0, lookY = 0, tLookX = 0, tLookY = 0;

void thickArc(int cx, int cy, int r, uint8_t opt, int t) {
  for (int i = 0; i < t; i++) {
    if (r - i > 0) u8g2.drawCircle(cx, cy, r - i, opt);
  }
}

void drawEye(int cx, int cy, int w, int h, bool isLeft, int slant) {
  if (h < 2) h = 2;
  int r = (min(w, h) - 2) / 2;
  if (r > 5) r = 5;
  if (r < 1) u8g2.drawBox(cx - w / 2, cy - h / 2, w, h);
  else       u8g2.drawRBox(cx - w / 2, cy - h / 2, w, h, r);
  if (slant != 0) {
    int x0 = cx - w / 2 - 1, x1 = cx + w / 2 + 1;
    int top = cy - h / 2 - 1, s = abs(slant);
    bool coverRight = (isLeft == (slant > 0));
    u8g2.setDrawColor(0);
    if (coverRight) u8g2.drawTriangle(x0, top, x1, top, x1, top + s);
    else            u8g2.drawTriangle(x0, top, x1, top, x0, top + s);
    u8g2.setDrawColor(1);
  }
}

void drawHeart(int cx, int cy, int r) {
  int yc = cy - r / 2;
  u8g2.drawDisc(cx - r, yc, r);
  u8g2.drawDisc(cx + r, yc, r);
  u8g2.drawTriangle(cx - 2 * r + 1, yc + 1, cx + 2 * r - 1, yc + 1, cx, yc + 2 * r + 3);
}

void blush(int x, int y) {
  for (int i = 0; i < 3; i++) u8g2.drawLine(x + i * 4, y + 3, x + i * 4 + 2, y);
}

void mouthCat(int cx, int y)           { thickArc(cx - 5, y, 5, ARC_DOWN, 2); thickArc(cx + 5, y, 5, ARC_DOWN, 2); }
void mouthSmile(int cx, int cy, int r) { thickArc(cx, cy, r, ARC_DOWN, 2); }
void mouthFrown(int cx, int cy, int r) { thickArc(cx, cy, r, ARC_UP, 2); }
void mouthOpen(int cx, int cy, int r)  { u8g2.drawDisc(cx, cy, r, ARC_DOWN); }
void mouthSmirk(int cx, int y) {
  u8g2.drawBox(cx - 10, y, 16, 2);
  u8g2.drawLine(cx + 6, y, cx + 10, y - 3);
  u8g2.drawLine(cx + 6, y + 1, cx + 10, y - 2);
}

void zzz(unsigned long now) {
  int n = (now / 600) % 4;
  if (n >= 1) { u8g2.setFont(u8g2_font_5x7_tr);    u8g2.drawStr(72, 36, "z"); }
  if (n >= 2) { u8g2.setFont(u8g2_font_6x10_tr);   u8g2.drawStr(80, 28, "Z"); }
  if (n >= 3) { u8g2.setFont(u8g2_font_helvB10_tr); u8g2.drawStr(90, 18, "Z"); }
}

void drawMusicNote(int x, int y) {
  u8g2.drawDisc(x, y, 2);
  u8g2.drawVLine(x + 2, y - 8, 8);
  u8g2.drawLine(x + 2, y - 8, x + 6, y - 6);
  u8g2.drawLine(x + 2, y - 7, x + 6, y - 5);
}

void updateFace(unsigned long now) {
  // Standby (musik pause/stop): selalu mode tidur
  if (!isPlaying) {
    mood = M_SLEEP;
    pendingMood = -1;
    openCur = 1.0f;
    lookX = 0;
    lookY = 0;
    return;
  }

  // Musik sedang diputar: bergantian antara M_MUSIC (dengar musik) dan M_HAPPY (senang)
  if (mood != M_MUSIC && mood != M_HAPPY) {
    mood = M_MUSIC;
    pendingMood = -1;
    moodUntil = now + 7000;
  }

  if (pendingMood >= 0 && now >= pendingAt) {
    mood = (Mood)pendingMood;
    pendingMood = -1;
    moodUntil = now + pendingDur;
  } else if (pendingMood < 0 && now >= moodUntil) {
    Mood nxt = (mood == M_MUSIC) ? M_HAPPY : M_MUSIC;
    unsigned long dur = (nxt == M_MUSIC) ? random(6000, 9000) : random(4000, 6000);
    pendingMood = nxt;
    pendingDur = dur;
    pendingAt = now + 120;
    blinkEnd = now + 240;
  }

  if (now >= nextBlink) {
    blinkEnd = now + 140;
    nextBlink = now + random(2500, 5500);
  }
  float target = (now < blinkEnd) ? 0.05f : 1.0f;
  openCur += (target - openCur) * 0.55f;

  // Lirikan halus mengikuti irama
  tLookX = sinf(now * 0.004f) * 3.0f;
  tLookY = sinf(now * 0.008f) * 1.5f;
  lookX += (tLookX - lookX) * 0.35f;
  lookY += (tLookY - lookY) * 0.35f;
}

void drawFace(unsigned long now) {
  int ox = (int)roundf(lookX), oy = (int)roundf(lookY);
  int lx = EYE_L_X + ox, rx = EYE_R_X + ox, cy = EYE_Y + oy;
  int mx = 64 + ox / 2;
  int h = (int)(EYE_H * openCur);
  if (h < 2) h = 2;

  switch (mood) {
    case M_NEUTRAL:
      drawEye(lx, cy, EYE_W, h, true, 0);
      drawEye(rx, cy, EYE_W, h, false, 0);
      mouthCat(mx, 47);
      break;
    case M_HAPPY: {
      int bob = (int)roundf(sinf(now * 0.010f) * 2.0f);
      thickArc(lx, cy + 6 + bob, 8, ARC_UP, 3);
      thickArc(rx, cy + 6 + bob, 8, ARC_UP, 3);
      mouthOpen(mx, 42 + bob, 8);
      blush(24, 41 + bob); blush(94, 41 + bob);
      // Not musik kecil melayang saat musik diputar
      int ny = 24 - (int)((now / 90) % 14);
      drawMusicNote(60 + (int)(sinf(now * 0.008f) * 6.0f), ny);
    } break;
    case M_MUSIC: {
      int bob = (int)roundf(sinf(now * 0.011f) * 2.5f);

      // Headphone di sisi kiri & kanan + headband atas
      u8g2.drawRBox(0, 14 + bob, 6, 22, 2);
      u8g2.drawVLine(7, 17 + bob, 16);
      u8g2.drawRBox(122, 14 + bob, 6, 22, 2);
      u8g2.drawVLine(120, 17 + bob, 16);
      u8g2.drawLine(3, 14 + bob, 14, 3 + bob);
      u8g2.drawLine(3, 15 + bob, 14, 4 + bob);
      u8g2.drawLine(124, 14 + bob, 113, 3 + bob);
      u8g2.drawLine(124, 15 + bob, 113, 4 + bob);
      u8g2.drawHLine(14, 3 + bob, 100);
      u8g2.drawHLine(14, 4 + bob, 100);

      // Mata asyik mendengarkan musik
      thickArc(25 + ox / 2, 28 + bob, 8, ARC_UP, 3);
      thickArc(103 + ox / 2, 28 + bob, 8, ARC_UP, 3);
      blush(28, 42 + bob);
      blush(88, 42 + bob);

      // Mulut bernyanyi / tersenyum mengikuti beat
      if (((now / 320) % 2) == 0) mouthOpen(64, 42 + bob, 7);
      else                        mouthSmile(64, 40 + bob, 9);

      // Dua not musik melayang naik
      int n1y = 26 - (int)((now / 85) % 14);
      int n2y = 26 - (int)(((now / 85) + 7) % 14);
      drawMusicNote(46 + (int)(sinf(now * 0.009f) * 3.0f), n1y);
      drawMusicNote(78 - (int)(sinf(now * 0.009f) * 3.0f), n2y);
    } break;
    case M_SLEEPY: {
      int hs = (int)(EYE_H * 0.4f * openCur) + 2;
      drawEye(lx, cy + 8, EYE_W, hs, true, -4);
      drawEye(rx, cy + 8, EYE_W, hs, false, -4);
      mouthCat(mx, 49);
    } break;
    case M_SLEEP: {
      thickArc(lx, cy - 2, 8, ARC_DOWN, 3);
      thickArc(rx, cy - 2, 8, ARC_DOWN, 3);
      int r = 2 + (int)((sinf(now * 0.003f) + 1.0f) * 1.5f);
      u8g2.drawCircle(64, 50, r);
      zzz(now);
    } break;
    case M_SURPRISED: {
      int hs = (int)(34 * openCur);
      if (hs < 2) hs = 2;
      drawEye(lx, cy, 14, hs, true, 0);
      drawEye(rx, cy, 14, hs, false, 0);
      u8g2.drawCircle(mx, 50, 5);
      u8g2.drawCircle(mx, 50, 4);
    } break;
    case M_SAD: {
      int hs = (int)(EYE_H * 0.9f * openCur);
      drawEye(lx, cy, EYE_W, hs, true, -10);
      drawEye(rx, cy, EYE_W, hs, false, -10);
      mouthFrown(mx, 58, 8);
      int ty = 37 + (now / 70) % 22;
      u8g2.drawDisc(lx + 2, ty, 2);
    } break;
    case M_ANGRY: {
      int j = ((now / 70) % 2) ? 1 : -1;
      int hs = (int)(EYE_H * 0.85f * openCur);
      drawEye(lx + j, cy, EYE_W, hs, true, 10);
      drawEye(rx + j, cy, EYE_W, hs, false, 10);
      mouthFrown(mx, 56, 7);
    } break;
    case M_LOVE: {
      int r = 5 + ((now / 300) % 2);
      drawHeart(lx, cy, r);
      drawHeart(rx, cy, r);
      mouthSmile(mx, 40, 10);
      blush(24, 41); blush(94, 41);
    } break;
    case M_WINK:
      drawEye(lx, cy, EYE_W, h, true, 0);
      thickArc(rx, cy + 6, 8, ARC_UP, 3);
      mouthSmile(mx, 40, 10);
      blush(94, 41);
      break;
    case M_SMUG: {
      int hs = (int)(EYE_H * 0.5f * openCur) + 2;
      drawEye(lx, cy + 5, EYE_W, hs, true, 4);
      drawEye(rx, cy + 5, EYE_W, hs, false, 4);
      mouthSmirk(mx, 50);
    } break;
    default: break;
  }
}

// ============================================================================
// HELPER UI MUSIC PLAYER
// ============================================================================
void formatTime(char *buf, size_t len, uint16_t sec) {
  snprintf(buf, len, "%02u:%02u", sec / 60, sec % 60);
}

void drawScrollText(int x, int y, int w, const char *txt, const uint8_t *font) {
  if (!txt || txt[0] == '\0') return;
  u8g2.setFont(font);
  int tw = u8g2.getStrWidth(txt);
  u8g2.setClipWindow(x, 0, x + w, 63);
  if (tw <= w) {
    u8g2.drawStr(x, y, txt);
  } else {
    const int gap = 24, hold = 35;
    int cyc = tw + gap;
    int t = (millis() / 35) % (cyc + hold);
    int off = (t < hold) ? 0 : (t - hold);
    u8g2.drawStr(x - off, y, txt);
    u8g2.drawStr(x - off + cyc, y, txt);
  }
  u8g2.setMaxClipWindow();
}

void drawHeader(const char *title, const char *rightText) {
  // Zona kuning OLED dual-color: y = 0..15
  u8g2.setFont(u8g2_font_6x10_tr);
  u8g2.drawStr(2, 11, title);
  if (rightText && rightText[0] != '\0') {
    u8g2.setFont(u8g2_font_5x7_tr);
    int rw = u8g2.getStrWidth(rightText);
    u8g2.drawStr(126 - rw, 11, rightText);
  }
  u8g2.drawHLine(0, 15, 128);
}

void drawScrollbar(uint8_t totalItems, uint8_t visibleItems, uint8_t scrollTop) {
  if (totalItems <= visibleItems) return;
  const int trackY = 17, trackH = 46;
  u8g2.drawVLine(126, trackY, trackH);
  int thumbH = (trackH * visibleItems) / totalItems;
  if (thumbH < 6) thumbH = 6;
  int maxScroll = totalItems - visibleItems;
  int thumbY = trackY + ((trackH - thumbH) * scrollTop) / maxScroll;
  u8g2.drawBox(125, thumbY, 3, thumbH);
}

void drawPlayIcon(int x, int y, bool playing) {
  if (playing) {
    // Pause bars (sedang play)
    u8g2.drawBox(x, y, 2, 6);
    u8g2.drawBox(x + 4, y, 2, 6);
  } else {
    // Play triangle (sedang pause)
    u8g2.drawTriangle(x, y, x, y + 6, x + 5, y + 3);
  }
}

void nextTrack(bool autoAdvance) {
  if (autoAdvance && repeatMode == RPT_ONE) {
    elapsedSec = 0;
    return;
  }
  if (shuffleOn && TRACK_COUNT > 1) {
    uint8_t nxt = currentTrack;
    while (nxt == currentTrack) nxt = random(TRACK_COUNT);
    currentTrack = nxt;
  } else {
    if (currentTrack + 1 < TRACK_COUNT) {
      currentTrack++;
    } else if (!autoAdvance || repeatMode == RPT_ALL) {
      currentTrack = 0;
    } else {
      isPlaying = false;
      elapsedSec = PLAYLIST[currentTrack].durationSec;
      return;
    }
  }
  elapsedSec = 0;
}

void prevTrack() {
  if (elapsedSec > 3) {
    elapsedSec = 0;
    return;
  }
  if (currentTrack == 0) currentTrack = TRACK_COUNT - 1;
  else currentTrack--;
  elapsedSec = 0;
}

void enterScreensaver(unsigned long now) {
  if (currentScreen == SCR_SCREENSAVER) return;
  screenBeforeSS = currentScreen;
  currentScreen = SCR_SCREENSAVER;
  gifFrameIdx = 0;
  lastGifFrameMs = now;
  ssMixShowGif = false;
  ssMixSwitchMs = now + 10000;
  if (!isPlaying) {
    mood = M_SLEEP;
    pendingMood = -1;
  } else {
    mood = M_MUSIC;
    pendingMood = -1;
    moodUntil = now + 7000;
  }
}

// ============================================================================
// RENDER SETIAP LAYAR UI
// ============================================================================
void drawMenuScreen() {
  char statusBuf[12];
  snprintf(statusBuf, sizeof(statusBuf), "%s %u/%u",
           isPlaying ? ">" : "||", currentTrack + 1, TRACK_COUNT);
  drawHeader("MUSIC PLAYER", statusBuf);

  const uint8_t visible = 4;
  u8g2.setFont(u8g2_font_6x10_tr);
  for (uint8_t i = 0; i < visible; i++) {
    uint8_t idx = menuScroll + i;
    if (idx >= MENU_COUNT) break;
    int y = 16 + i * 12;
    bool sel = (idx == menuIndex);

    if (sel) {
      u8g2.drawRBox(1, y, 121, 11, 2);
      u8g2.setDrawColor(0);
    }
    u8g2.drawStr(6, y + 9, MENU_ITEMS[idx]);
    if (sel) {
      u8g2.drawStr(114, y + 9, ">");
      u8g2.setDrawColor(1);
    }
  }
  drawScrollbar(MENU_COUNT, visible, menuScroll);
}

void drawNowPlayingScreen(unsigned long now) {
  const Track &tr = PLAYLIST[currentTrack];

  // Top bar (zona kuning: y = 0..15)
  char leftBuf[12], rightBuf[16];
  snprintf(leftBuf, sizeof(leftBuf), "%02u/%02u", currentTrack + 1, TRACK_COUNT);
  if (isMuted) snprintf(rightBuf, sizeof(rightBuf), "MUTE");
  else         snprintf(rightBuf, sizeof(rightBuf), "V:%d%%", volumeLevel);

  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(2, 11, leftBuf);

  // Mode badge di tengah top bar
  const char *badge = "";
  if (shuffleOn && repeatMode != RPT_OFF) badge = "SHF+RPT";
  else if (shuffleOn)                     badge = "SHF";
  else if (repeatMode == RPT_ONE)         badge = "RPT1";
  else if (repeatMode == RPT_ALL)         badge = "RPTA";
  if (badge[0] != '\0') {
    int bw = u8g2.getStrWidth(badge);
    u8g2.drawStr((128 - bw) / 2, 11, badge);
  }

  int rw = u8g2.getStrWidth(rightBuf);
  u8g2.drawStr(126 - rw, 11, rightBuf);
  u8g2.drawHLine(0, 15, 128);

  // Kotak album art / mini visualizer (kiri, zona biru: y = 17..37)
  u8g2.drawRFrame(2, 17, 24, 21, 3);
  if (isPlaying) {
    // 4 bar equalizer animasi
    for (int b = 0; b < 4; b++) {
      int barH = 3 + (int)((sinf(now * 0.012f + b * 1.4f) + 1.0f) * 6.0f);
      u8g2.drawBox(5 + b * 5, 35 - barH, 3, barH);
    }
  } else {
    // Ikon not musik statis saat pause
    u8g2.drawDisc(10, 33, 2);
    u8g2.drawDisc(19, 31, 2);
    u8g2.drawVLine(12, 22, 11);
    u8g2.drawVLine(21, 20, 11);
    u8g2.drawLine(12, 22, 21, 20);
    u8g2.drawLine(12, 23, 21, 21);
  }

  // Judul & Artis (scrolling marquee jika panjang, zona biru)
  drawScrollText(30, 26, 96, tr.title,  u8g2_font_6x10_tr);
  drawScrollText(30, 36, 96, tr.artist, u8g2_font_5x8_tr);

  // Progress bar & waktu
  char tCur[8], tTot[8];
  formatTime(tCur, sizeof(tCur), elapsedSec);
  formatTime(tTot, sizeof(tTot), tr.durationSec);
  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(2, 47, tCur);
  u8g2.drawStr(101, 47, tTot);

  const int barX = 30, barY = 41, barW = 68, barH = 6;
  u8g2.drawFrame(barX, barY, barW, barH);
  int fillW = (tr.durationSec > 0)
                ? ((int32_t)(barW - 2) * elapsedSec) / tr.durationSec
                : 0;
  if (fillW > barW - 2) fillW = barW - 2;
  if (fillW > 0) u8g2.drawBox(barX + 1, barY + 1, fillW, barH - 2);

  // Transport hint bar (bawah): BTN1 |<, BTN2 >|, BTN3 PLAY/PAUSE, BTN4 MENU
  u8g2.drawHLine(0, 51, 128);
  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(4, 61, "|<");
  u8g2.drawStr(28, 61, ">|");

  // Tombol Play/Pause highlight
  u8g2.drawRBox(50, 53, 42, 10, 2);
  u8g2.setDrawColor(0);
  drawPlayIcon(54, 55, isPlaying);
  u8g2.drawStr(63, 61, isPlaying ? "PAUSE" : "PLAY");
  u8g2.setDrawColor(1);

  u8g2.drawStr(103, 61, "MENU");
}

void drawPlaylistScreen() {
  char countBuf[10];
  snprintf(countBuf, sizeof(countBuf), "%u/%u", playlistIndex + 1, TRACK_COUNT);
  drawHeader("PLAYLIST", countBuf);

  const uint8_t visible = 4;
  for (uint8_t i = 0; i < visible; i++) {
    uint8_t idx = playlistScroll + i;
    if (idx >= TRACK_COUNT) break;
    int y = 16 + i * 12;
    bool sel = (idx == playlistIndex);
    bool cur = (idx == currentTrack);

    if (sel) {
      u8g2.drawRBox(1, y, 121, 11, 2);
      u8g2.setDrawColor(0);
    }

    u8g2.setFont(u8g2_font_5x8_tr);
    if (cur) u8g2.drawStr(4, y + 8, isPlaying ? ">" : "*");

    if (sel) {
      drawScrollText(12, y + 8, 106, PLAYLIST[idx].title, u8g2_font_5x8_tr);
      u8g2.setDrawColor(1);
    } else {
      u8g2.setClipWindow(12, 0, 118, 63);
      u8g2.drawStr(12, y + 8, PLAYLIST[idx].title);
      u8g2.setMaxClipWindow();
    }
  }
  drawScrollbar(TRACK_COUNT, visible, playlistScroll);
}

void drawVolumeScreen() {
  drawHeader("VOLUME", isMuted ? "MUTED" : "OK:MUTE");

  // Ikon speaker (kiri)
  u8g2.drawBox(10, 25, 6, 10);
  u8g2.drawTriangle(16, 25, 16, 34, 24, 20);
  u8g2.drawTriangle(16, 34, 24, 39, 24, 20);
  if (isMuted || volumeLevel == 0) {
    u8g2.drawLine(28, 25, 36, 35);
    u8g2.drawLine(36, 25, 28, 35);
  } else {
    if (volumeLevel >= 20) u8g2.drawCircle(25, 30, 5, U8G2_DRAW_UPPER_RIGHT | U8G2_DRAW_LOWER_RIGHT);
    if (volumeLevel >= 60) u8g2.drawCircle(25, 30, 9, U8G2_DRAW_UPPER_RIGHT | U8G2_DRAW_LOWER_RIGHT);
  }

  // Persentase besar
  char vBuf[10];
  if (isMuted) snprintf(vBuf, sizeof(vBuf), "MUTE");
  else         snprintf(vBuf, sizeof(vBuf), "%d%%", volumeLevel);
  u8g2.setFont(u8g2_font_helvB10_tr);
  u8g2.drawStr(52, 34, vBuf);

  // Bar volume
  const int bx = 10, by = 45, bw = 108, bh = 8;
  u8g2.drawRFrame(bx, by, bw, bh, 2);
  int effectiveVol = isMuted ? 0 : volumeLevel;
  int fw = ((bw - 4) * effectiveVol) / 100;
  if (fw > 0) u8g2.drawBox(bx + 2, by + 2, fw, bh - 4);

  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(10, 62, "1:+VOL  2:-VOL  4:BACK");
}

void drawEqualizerScreen(unsigned long now) {
  drawHeader("EQUALIZER", EQ_NAMES[eqIndex]);

  const char *bandLabels[5] = { "60", "230", "910", "3.6k", "14k" };
  for (int b = 0; b < 5; b++) {
    int cx = 14 + b * 24;
    int lvl = EQ_PRESETS[eqIndex][b]; // 1..9
    int jitter = isPlaying ? (int)(sinf(now * 0.01f + b * 1.1f) * 1.5f) : 0;
    int barH = constrain(lvl * 3 + jitter, 3, 30);

    u8g2.drawFrame(cx, 18, 12, 32);
    u8g2.drawBox(cx + 2, 48 - barH, 8, barH);

    u8g2.setFont(u8g2_font_5x7_tr);
    int lw = u8g2.getStrWidth(bandLabels[b]);
    u8g2.drawStr(cx + 6 - lw / 2, 59, bandLabels[b]);
  }
}

void drawPlayModeScreen() {
  drawHeader("PLAYBACK MODE", "OK:UBAH");

  const char *labels[2] = { "Repeat", "Shuffle" };
  const char *values[2] = { REPEAT_NAMES[repeatMode], shuffleOn ? "On" : "Off" };

  u8g2.setFont(u8g2_font_6x10_tr);
  for (uint8_t i = 0; i < 2; i++) {
    int y = 18 + i * 16;
    bool sel = (i == playModeIndex);
    if (sel) {
      u8g2.drawRBox(2, y, 124, 13, 2);
      u8g2.setDrawColor(0);
    }
    u8g2.drawStr(7, y + 10, labels[i]);
    int vw = u8g2.getStrWidth(values[i]);
    u8g2.drawStr(121 - vw, y + 10, values[i]);
    if (sel) u8g2.setDrawColor(1);
  }

  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(6, 61, "1/2:PILIH  3:UBAH  4:BACK");
}

void drawSettingsScreen() {
  drawHeader("SETTINGS", "OK:UBAH");

  const char *labels[3] = { "SS Timeout", "SS Style", "Start Screensaver" };
  const char *values[3] = {
    SS_TIMEOUT_LABELS[ssTimeoutIdx],
    SS_STYLE_LABELS[ssStyle],
    ">"
  };

  u8g2.setFont(u8g2_font_6x10_tr);
  for (uint8_t i = 0; i < 3; i++) {
    int y = 17 + i * 13;
    bool sel = (i == settingsIndex);
    if (sel) {
      u8g2.drawRBox(2, y, 124, 12, 2);
      u8g2.setDrawColor(0);
    }
    u8g2.drawStr(6, y + 9, labels[i]);
    int vw = u8g2.getStrWidth(values[i]);
    u8g2.drawStr(122 - vw, y + 9, values[i]);
    if (sel) u8g2.setDrawColor(1);
  }

  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(6, 63, "1/2:PILIH  3:OK  4:BACK");
}

void drawScreensaver(unsigned long now) {
  // Saat standby (musik tidak diputar), selalu tampilkan emoji tidur
  if (!isPlaying) {
    updateFace(now);
    drawFace(now);
    return;
  }

  // Saat musik diputar: tampilkan emoji senang/musik (dan/atau GIF sesuai SS Style)
  bool showGif = (ssStyle == SS_GIF);
  if (ssStyle == SS_AUTO) {
    if (now >= ssMixSwitchMs) {
      ssMixShowGif = !ssMixShowGif;
      ssMixSwitchMs = now + (ssMixShowGif ? 5000 : 10000);
      if (ssMixShowGif) gifFrameIdx = 0;
    }
    showGif = ssMixShowGif;
  }

  if (showGif) {
    if (now - lastGifFrameMs >= GIF_FRAME_MS) {
      lastGifFrameMs = now;
      gifFrameIdx = (gifFrameIdx + 1) % epd_bitmap_allArray_LEN;
    }
    u8g2.drawXBMP(0, 0, 128, 64, epd_bitmap_allArray[gifFrameIdx]);
  } else {
    updateFace(now);
    drawFace(now);
  }
}

// ============================================================================
// NAVIGASI TOMBOL PER LAYAR
// ============================================================================
void handleInput(unsigned long now) {
  bool allowNavRepeat = (currentScreen == SCR_MENU ||
                         currentScreen == SCR_PLAYLIST ||
                         currentScreen == SCR_VOLUME ||
                         currentScreen == SCR_EQUALIZER);

  bool b1 = pollButton(BTN_1, now, allowNavRepeat);
  bool b2 = pollButton(BTN_2, now, allowNavRepeat);
  bool b3 = pollButton(BTN_3, now, false);
  bool b4 = pollButton(BTN_4, now, false);

  if (!b1 && !b2 && !b3 && !b4) return;

  lastActivityMs = now;

  // Jika sedang screensaver, tombol apa saja langsung membangunkan layar
  if (currentScreen == SCR_SCREENSAVER) {
    currentScreen = screenBeforeSS;
    ignoreAllButtonsUntilRelease();
    return;
  }

  switch (currentScreen) {
    case SCR_MENU:
      if (b1) {
        menuIndex = (menuIndex == 0) ? (MENU_COUNT - 1) : (menuIndex - 1);
        if (menuIndex < menuScroll) menuScroll = menuIndex;
        if (menuIndex >= menuScroll + 4) menuScroll = menuIndex - 3;
      }
      if (b2) {
        menuIndex = (menuIndex + 1) % MENU_COUNT;
        if (menuIndex < menuScroll) menuScroll = menuIndex;
        if (menuIndex >= menuScroll + 4) menuScroll = menuIndex - 3;
      }
      if (b3) {
        switch (menuIndex) {
          case 0: currentScreen = SCR_NOW_PLAYING; break;
          case 1:
            playlistIndex = currentTrack;
            playlistScroll = (playlistIndex >= 4) ? (playlistIndex - 3) : 0;
            currentScreen = SCR_PLAYLIST;
            break;
          case 2: currentScreen = SCR_VOLUME;    break;
          case 3: currentScreen = SCR_EQUALIZER; break;
          case 4: currentScreen = SCR_PLAYMODE;  break;
          case 5: enterScreensaver(now);         break;
          case 6: currentScreen = SCR_SETTINGS;  break;
        }
      }
      if (b4) {
        currentScreen = SCR_NOW_PLAYING;
      }
      break;

    case SCR_NOW_PLAYING:
      if (b1) prevTrack();
      if (b2) nextTrack(false);
      if (b3) isPlaying = !isPlaying;
      if (b4) currentScreen = SCR_MENU;
      break;

    case SCR_PLAYLIST:
      if (b1) {
        playlistIndex = (playlistIndex == 0) ? (TRACK_COUNT - 1) : (playlistIndex - 1);
        if (playlistIndex < playlistScroll) playlistScroll = playlistIndex;
        if (playlistIndex >= playlistScroll + 4) playlistScroll = playlistIndex - 3;
      }
      if (b2) {
        playlistIndex = (playlistIndex + 1) % TRACK_COUNT;
        if (playlistIndex < playlistScroll) playlistScroll = playlistIndex;
        if (playlistIndex >= playlistScroll + 4) playlistScroll = playlistIndex - 3;
      }
      if (b3) {
        currentTrack = playlistIndex;
        elapsedSec = 0;
        isPlaying = true;
        currentScreen = SCR_NOW_PLAYING;
      }
      if (b4) currentScreen = SCR_MENU;
      break;

    case SCR_VOLUME:
      if (b1) {
        isMuted = false;
        volumeLevel += 5;
        if (volumeLevel > 100) volumeLevel = 100;
      }
      if (b2) {
        isMuted = false;
        volumeLevel -= 5;
        if (volumeLevel < 0) volumeLevel = 0;
      }
      if (b3) isMuted = !isMuted;
      if (b4) currentScreen = SCR_MENU;
      break;

    case SCR_EQUALIZER:
      if (b1) eqIndex = (eqIndex == 0) ? (EQ_COUNT - 1) : (eqIndex - 1);
      if (b2) eqIndex = (eqIndex + 1) % EQ_COUNT;
      if (b3 || b4) currentScreen = SCR_MENU;
      break;

    case SCR_PLAYMODE:
      if (b1) playModeIndex = (playModeIndex == 0) ? 1 : 0;
      if (b2) playModeIndex = (playModeIndex + 1) % 2;
      if (b3) {
        if (playModeIndex == 0) repeatMode = (RepeatMode)((repeatMode + 1) % RPT_COUNT);
        else                    shuffleOn = !shuffleOn;
      }
      if (b4) currentScreen = SCR_MENU;
      break;

    case SCR_SETTINGS:
      if (b1) settingsIndex = (settingsIndex == 0) ? 2 : (settingsIndex - 1);
      if (b2) settingsIndex = (settingsIndex + 1) % 3;
      if (b3) {
        if (settingsIndex == 0) {
          ssTimeoutIdx = (ssTimeoutIdx + 1) % SS_TIMEOUT_COUNT;
        } else if (settingsIndex == 1) {
          ssStyle = (ScreensaverStyle)((ssStyle + 1) % SS_STYLE_COUNT);
        } else {
          enterScreensaver(now);
        }
      }
      if (b4) currentScreen = SCR_MENU;
      break;

    default:
      break;
  }
}

// ============================================================================
// SETUP & LOOP
// ============================================================================
void setup(void) {
#if DEBUG_BTN_SERIAL
  Serial.begin(115200);
#endif

  for (int i = 0; i < BTN_COUNT; i++) {
#if BTN_ACTIVE_LOW
    pinMode(buttons[i].pin, INPUT_PULLUP);
#else
    pinMode(buttons[i].pin, INPUT);
#endif
  }

#if BTN_ACTIVE_LOW
  const int irqMode = FALLING;
#else
  const int irqMode = RISING;
#endif
  attachInterrupt(digitalPinToInterrupt(BTN1_PIN), isrBtn0, irqMode);
  attachInterrupt(digitalPinToInterrupt(BTN2_PIN), isrBtn1, irqMode);
  attachInterrupt(digitalPinToInterrupt(BTN3_PIN), isrBtn2, irqMode);
  attachInterrupt(digitalPinToInterrupt(BTN4_PIN), isrBtn3, irqMode);

  u8g2.begin();
  u8g2.setBusClock(400000);

  unsigned long now = millis();
  lastActivityMs = now;
  lastSecTick    = now;
  moodUntil      = now + 6000;
  nextBlink      = now + 2000;
  nextLook       = now + 1500;
}

void loop(void) {
  unsigned long now = millis();

  // 1) Baca input 4 tombol (selalu responsif)
  handleInput(now);

  // 2) Simulasi timer progress lagu saat playing
  if (isPlaying && now - lastSecTick >= 1000) {
    lastSecTick += 1000;
    if (elapsedSec < PLAYLIST[currentTrack].durationSec) {
      elapsedSec++;
    } else {
      nextTrack(true);
    }
  } else if (!isPlaying) {
    lastSecTick = now;
  }

  // 3) Cek timeout screensaver otomatis
  unsigned long ssTimeout = SS_TIMEOUT_VALS[ssTimeoutIdx];
  if (currentScreen != SCR_SCREENSAVER && ssTimeout > 0 &&
      now - lastActivityMs >= ssTimeout) {
    enterScreensaver(now);
  }

  // 4) Render frame OLED
  if (now - lastFrameMs < FRAME_MS) return;
  lastFrameMs = now;

  u8g2.clearBuffer();
  switch (currentScreen) {
    case SCR_MENU:        drawMenuScreen();            break;
    case SCR_NOW_PLAYING: drawNowPlayingScreen(now);   break;
    case SCR_PLAYLIST:    drawPlaylistScreen();        break;
    case SCR_VOLUME:      drawVolumeScreen();          break;
    case SCR_EQUALIZER:   drawEqualizerScreen(now);    break;
    case SCR_PLAYMODE:    drawPlayModeScreen();        break;
    case SCR_SETTINGS:    drawSettingsScreen();        break;
    case SCR_SCREENSAVER: drawScreensaver(now);        break;
  }
  u8g2.sendBuffer();
}

// ============================================================================
// MiniMu - OLED Music Player + On-Demand Bluetooth Receiver (Mono GPIO 25)
// Display : SSD1306 128x64 I2C Dual-Color (SDA=23, SCL=19)
// Audio   : Internal DAC Mono Output on GPIO 25
// Buttons : BTN1=16 (UP/PREV), BTN2=4 (DOWN/NEXT),
//           BTN3=17 (OK/PLAY-PAUSE), BTN4=32 (BACK/MENU)
// Library : U8g2, ESP32-A2DP (pschatzmann)
// ============================================================================

#include <Arduino.h>
#include <U8g2lib.h>
#include <Wire.h>
#include <math.h>
#include "BluetoothA2DPSink.h"

#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  #define USE_CORE3_DAC 1
  #include <driver/dac_continuous.h>
#else
  #define USE_CORE3_DAC 0
  #include <driver/i2s.h>
#endif

#include "bitmaps.h"  // 90 frame GIF emoji (epd_bitmap_00 .. epd_bitmap_89)

// ------------------------- PIN MAPPING -------------------------
#define I2C_SDA        23
#define I2C_SCL        19

#define AUDIO_OUT_PIN  25  // Output audio analog Mono (Internal DAC1)

#define BTN1_PIN       16  // UP / PREV / VOL+
#define BTN2_PIN       4   // DOWN / NEXT / VOL-
#define BTN3_PIN       17  // OK / PLAY-PAUSE / TOGGLE
#define BTN4_PIN       32  // BACK / MENU

// Set 1 jika tombol terhubung ke GND (INPUT_PULLUP, aktif LOW)
// Set 0 jika tombol aktif HIGH dengan pull-down eksternal
#define BTN_ACTIVE_LOW 1

// ------------------------- PENGATURAN -------------------------
#define BT_DEVICE_NAME       "MiniMu"
#define FRAME_MS             33     // ~30 fps saat BT nonaktif
#define FRAME_MS_BT          66     // ~15 fps saat BT aktif (kurangi noise I2C OLED ke DAC)
#define GIF_FRAME_MS         33     // kecepatan frame GIF screensaver (~30 fps)
#define BTN_LOCKOUT_MS       120    // jeda minimum antar klik baru (anti-bounce)
#define BTN_RELEASE_MS       20     // durasi stabil lepas tombol (ms)
#define BTN_REPEAT_DELAY     450    // tahan tombol sebelum auto-repeat di menu (ms)
#define BTN_REPEAT_RATE      130    // interval auto-repeat di menu (ms)
#define BTN_HOLD_VOL_DELAY   320    // tahan BTN1/BTN2 di Now Playing untuk atur volume (ms)
#define BTN_HOLD_VOL_RATE    100    // kecepatan naik/turun volume saat ditahan (ms)
#define VOL_OSD_MS           1500   // durasi pop-up bar volume di Now Playing (ms)
#define DAC_OVERSAMPLE       2      // 2x oversampling (88.2kHz/96kHz) -> noise pindah ke ultrasonik (>22kHz)
#define TDA1308_HEADROOM_PCT 55     // ~1.8Vpp optimal untuk input langsung TDA1308 tanpa resistor/clipping
#define SILENCE_GATE_THRESH  64     // ambang senyap otomatis (hilangkan desis saat pause)
#define SILENCE_GATE_SAMPLES 1100   // ~25ms senyap sebelum noise gate aktif
#define DEBUG_BTN_SERIAL     0      // set 1 untuk cek status di Serial Monitor (115200)

U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(
  U8G2_R0,
  /* reset=*/ U8X8_PIN_NONE,
  /* clock=*/ I2C_SCL,
  /* data=*/  I2C_SDA
);

BluetoothA2DPSink a2dp_sink;
A2DPNoVolumeControl noVolCtrl;  // Biarkan DSP internal kita mengatur volume & kurva logaritmik halus

// ============================================================================
// TIPE DATA & ENUM (DI ATAS AGAR AMAN DARI AUTO-PROTOTYPE ARDUINO IDE)
// ============================================================================
struct Track {
  const char *title;
  const char *artist;
  uint16_t durationSec;
};

enum RepeatMode : uint8_t { RPT_OFF = 0, RPT_ONE, RPT_ALL, RPT_COUNT };
enum ScreensaverStyle : uint8_t { SS_AUTO = 0, SS_EMOJI, SS_GIF, SS_STYLE_COUNT };

enum Screen : uint8_t {
  SCR_MENU = 0,
  SCR_NOW_PLAYING,
  SCR_BLUETOOTH,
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

enum BtnId : uint8_t { BTN_1 = 0, BTN_2, BTN_3, BTN_4, BTN_COUNT };

enum BtnEvent : uint8_t {
  EV_NONE = 0,
  EV_PRESS,
  EV_HOLD_REPEAT,
  EV_SHORT_CLICK
};

struct ButtonState {
  uint8_t pin;
  bool pressed;
  bool holdFired;
  unsigned long pressStartMs;
  unsigned long lastPressMs;
  unsigned long lastSeenPressedMs;
  unsigned long lastReleaseMs;
  unsigned long lastRepeatMs;
  bool waitRelease;
};

// ============================================================================
// DATA PLAYLIST SIMULASI (SAAT BLUETOOTH NONAKTIF) & PRESET
// ============================================================================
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

const unsigned long SS_TIMEOUT_VALS[] = { 10000, 15000, 30000, 60000, 0 };
const char *SS_TIMEOUT_LABELS[]       = { "10s", "15s", "30s", "60s", "Off" };
const uint8_t SS_TIMEOUT_COUNT = sizeof(SS_TIMEOUT_VALS) / sizeof(SS_TIMEOUT_VALS[0]);

const char *SS_STYLE_LABELS[] = { "Auto", "Emoji", "GIF" };

const char *MENU_ITEMS[] = {
  "Now Playing",
  "Bluetooth RX",
  "Playlist",
  "Volume",
  "Equalizer",
  "Playback Mode",
  "Screensaver",
  "Settings"
};
const uint8_t MENU_COUNT = sizeof(MENU_ITEMS) / sizeof(MENU_ITEMS[0]);

// ============================================================================
// STATE PLAYER, BLUETOOTH & DAC MONO GPIO 25
// ============================================================================
Screen currentScreen  = SCR_MENU;
Screen screenBeforeSS = SCR_MENU;

uint8_t menuIndex      = 0;
uint8_t menuScroll     = 0;
uint8_t playlistIndex  = 0;
uint8_t playlistScroll = 0;
uint8_t playModeIndex  = 0;
uint8_t settingsIndex  = 0;

// State UI Player lokal (ketika BT OFF)
uint8_t  currentTrack = 0;
bool     isPlaying    = false;
uint16_t elapsedSec   = 0;
unsigned long lastSecTick = 0;

// State Audio & Pengaturan umum
int8_t  volumeLevel   = 75;
bool    isMuted       = false;
uint8_t eqIndex       = 0;
RepeatMode repeatMode = RPT_ALL;
bool    shuffleOn     = false;

// State Bluetooth Receiver (hanya aktif saat diaktifkan user)
bool btEnabled        = false;
bool btCallbacksReady = false;
bool btConnected      = false;
bool btStreaming      = false;

char btTitle[64]      = "Siap Pairing...";
char btArtist[64]     = "BT: MiniMu";
uint16_t btElapsedSec = 0;
uint16_t btDurationSec = 0;
volatile unsigned long lastBtAudioMs = 0;
volatile uint8_t btAudioPeak = 0;  // 0..14 untuk animasi visualizer real-time

// State DAC Mono (GPIO 25 -> TDA1308 langsung, 2x oversampling)
SemaphoreHandle_t dacMutex = NULL;
volatile bool dacReady     = false;
uint32_t currentInputRate  = 44100;
int32_t dcBlockLp          = 0;
int32_t antiHissLp         = 0;
int32_t eqLowPass          = 0;
int32_t prevMonoSample     = 0;
int32_t nsErr              = 0;
int32_t curGainQ12         = 0;
uint32_t silenceSamples    = 0;
unsigned long volOsdUntil  = 0;

#if USE_CORE3_DAC
dac_continuous_handle_t dacHandle = NULL;
#endif

// State Screensaver
uint8_t ssTimeoutIdx     = 1;        // default 15s
ScreensaverStyle ssStyle = SS_AUTO;  // default Auto
unsigned long lastActivityMs = 0;
unsigned long lastFrameMs    = 0;

int gifFrameIdx = 0;
unsigned long lastGifFrameMs = 0;
bool ssMixShowGif = false;
unsigned long ssMixSwitchMs = 0;

// Helper status apakah musik sedang berbunyi (BT maupun simulasi UI)
bool isMusicActive() {
  return btEnabled ? btStreaming : isPlaying;
}

// ============================================================================
// DRIVER AUDIO MONO INTERNAL DAC (GPIO 25)
// ============================================================================
bool startMonoDacLocked(uint32_t sampleRate) {
  if (sampleRate < 8000 || sampleRate > 48000) sampleRate = 44100;
  currentInputRate = sampleRate;
  uint32_t hwRate  = sampleRate * DAC_OVERSAMPLE;  // 88200 Hz atau 96000 Hz
  dcBlockLp        = 0;
  antiHissLp       = 0;
  eqLowPass        = 0;
  prevMonoSample   = 0;
  nsErr            = 0;
  curGainQ12       = 0;
  silenceSamples   = SILENCE_GATE_SAMPLES;

#if USE_CORE3_DAC
  if (dacHandle != NULL) {
    dac_continuous_disable(dacHandle);
    dac_continuous_del_channels(dacHandle);
    dacHandle = NULL;
  }

  dac_continuous_config_t cfg = {};
  cfg.chan_mask = DAC_CHANNEL_MASK_CH0;  // DAC Channel 0 = GPIO 25
  cfg.desc_num  = 8;
  cfg.buf_size  = 2048;                  // Buffer DMA lega untuk 88.2kHz/96kHz
  cfg.freq_hz   = hwRate;
  cfg.offset    = 0;
  cfg.clk_src   = DAC_DIGI_CLK_SRC_APLL;
  cfg.chan_mode = DAC_CHANNEL_MODE_SIMUL;

  esp_err_t err = dac_continuous_new_channels(&cfg, &dacHandle);
  if (err != ESP_OK) {
    cfg.clk_src = DAC_DIGI_CLK_SRC_DEFAULT;
    err = dac_continuous_new_channels(&cfg, &dacHandle);
  }
  if (err != ESP_OK || dacHandle == NULL) {
    dacHandle = NULL;
    return false;
  }
  if (dac_continuous_enable(dacHandle) != ESP_OK) {
    dac_continuous_del_channels(dacHandle);
    dacHandle = NULL;
    return false;
  }
  return true;
#else
  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_DAC_BUILT_IN);
  cfg.sample_rate = (int)hwRate;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  cfg.communication_format = I2S_COMM_FORMAT_STAND_MSB;
  cfg.intr_alloc_flags = 0;
  cfg.dma_buf_count = 8;
  cfg.dma_buf_len = 512;
  cfg.use_apll = true;
  cfg.tx_desc_auto_clear = true;

  if (i2s_driver_install(I2S_NUM_0, &cfg, 0, NULL) != ESP_OK) {
    cfg.use_apll = false;
    if (i2s_driver_install(I2S_NUM_0, &cfg, 0, NULL) != ESP_OK) {
      return false;
    }
  }
  // RIGHT_EN pada ESP32 Internal DAC terhubung ke DAC1 = GPIO 25
  i2s_set_dac_mode(I2S_DAC_CHANNEL_RIGHT_EN);
  i2s_zero_dma_buffer(I2S_NUM_0);
  return true;
#endif
}

void stopMonoDacLocked() {
#if USE_CORE3_DAC
  if (dacHandle != NULL) {
    dac_continuous_disable(dacHandle);
    dac_continuous_del_channels(dacHandle);
    dacHandle = NULL;
  }
#else
  i2s_zero_dma_buffer(I2S_NUM_0);
  i2s_set_dac_mode(I2S_DAC_CHANNEL_DISABLE);
  i2s_driver_uninstall(I2S_NUM_0);
#endif
  // Matikan output GPIO 25 sepenuhnya saat BT tidak aktif agar bebas noise
  pinMode(AUDIO_OUT_PIN, INPUT);
}

bool initMonoDac(uint32_t sampleRate) {
  bool ok = false;
  if (xSemaphoreTake(dacMutex, pdMS_TO_TICKS(300)) == pdTRUE) {
    ok = startMonoDacLocked(sampleRate);
    dacReady = ok;
    xSemaphoreGive(dacMutex);
  }
  return ok;
}

void shutdownMonoDac() {
  dacReady = false;
  if (xSemaphoreTake(dacMutex, pdMS_TO_TICKS(300)) == pdTRUE) {
    stopMonoDacLocked();
    xSemaphoreGive(dacMutex);
  }
}

void updateMonoDacSampleRate(uint32_t newRate) {
  if (newRate < 8000 || newRate > 48000 || newRate == currentInputRate) return;
  if (xSemaphoreTake(dacMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
    dacReady = false;
    stopMonoDacLocked();
    dacReady = startMonoDacLocked(newRate);
    xSemaphoreGive(dacMutex);
  }
}

// ============================================================================
// CALLBACK BLUETOOTH A2DP -> DSP TDA1308 MONO (2x OVERSAMPLING) -> GPIO 25
// ============================================================================
// Kurva volume perseptual (halus di volume rendah untuk TDA1308) + headroom aman
int32_t computeTargetGainQ12() {
  if (isMuted || volumeLevel <= 0) return 0;
  int32_t v = volumeLevel;
  if (v > 100) v = 100;
  int32_t curve = (v * 25 + (v * v * 75) / 100) / 100;  // 0..100
  return (curve * 4096 * TDA1308_HEADROOM_PCT) / 10000;
}

// Kuantisasi 16-bit -> 8-bit dengan 1st-order noise shaping pada 88.2/96 kHz
// (mendorong noise kuantisasi ke 22-44 kHz / ultrasonik tanpa perlu filter RC eksternal)
inline uint8_t quantizeDac8(int32_t sample) {
  int32_t shaped = sample + ((nsErr * 7) >> 3);
  int32_t u16 = shaped + 32768;
  if (u16 < 0) u16 = 0;
  else if (u16 > 65535) u16 = 65535;
  uint8_t dac8 = (uint8_t)(u16 >> 8);
  int32_t quantized = ((int32_t)dac8 << 8) + 128;
  nsErr = (shaped + 32768) - quantized;
  if (nsErr > 256) nsErr = 256;
  else if (nsErr < -256) nsErr = -256;
  return dac8;
}

void btAudioStreamCallback(const uint8_t *data, uint32_t length) {
  if (!dacReady || !data || length < 4) return;

  lastBtAudioMs = millis();

  const int16_t *samples = (const int16_t *)data;
  uint32_t totalFrames = length / 4;  // 16-bit stereo = 4 byte per frame (L + R)

  int32_t bassDelta   = (int32_t)EQ_PRESETS[eqIndex][0] - 5;
  int32_t trebDelta   = (int32_t)EQ_PRESETS[eqIndex][4] - 5;
  int32_t baseGainQ12 = computeTargetGainQ12();
  bool useEq          = (baseGainQ12 > 0 && (bassDelta != 0 || trebDelta != 0));

#if USE_CORE3_DAC
  uint8_t outBuf[256];   // 128 input frames * 2x oversampling = 256 DAC samples
#else
  uint16_t outBuf[512];  // 256 DAC samples * 2 slot I2S [Right=GPIO25, Left=unused]
#endif

  int32_t peakAbs = 0;
  uint32_t offset = 0;

  if (xSemaphoreTake(dacMutex, pdMS_TO_TICKS(40)) != pdTRUE) return;
  if (!dacReady) {
    xSemaphoreGive(dacMutex);
    return;
  }

  while (offset < totalFrames && dacReady) {
    uint32_t chunk = totalFrames - offset;
    if (chunk > 128) chunk = 128;

    for (uint32_t i = 0; i < chunk; i++) {
      uint32_t idx = (offset + i) * 2;
      // 1) Downmix Stereo -> Mono murni
      int32_t rawMono = ((int32_t)samples[idx] + (int32_t)samples[idx + 1]) >> 1;

      // 2) Auto-silence noise gate (hilangkan desis saat jeda/pause)
      int32_t rawAbs = (rawMono < 0) ? -rawMono : rawMono;
      if (rawAbs < SILENCE_GATE_THRESH) {
        if (silenceSamples < SILENCE_GATE_SAMPLES) silenceSamples++;
      } else {
        silenceSamples = 0;
      }
      int32_t targetGain = (silenceSamples >= SILENCE_GATE_SAMPLES) ? 0 : baseGainQ12;

      // 3) Smooth gain ramp bebas klik/pop
      if (curGainQ12 < targetGain) {
        curGainQ12 += 8;
        if (curGainQ12 > targetGain) curGainQ12 = targetGain;
      } else if (curGainQ12 > targetGain) {
        curGainQ12 -= 8;
        if (curGainQ12 < targetGain) curGainQ12 = targetGain;
      }

      uint8_t d0 = 128, d1 = 128;  // Mid-rail senyap murni (1.65V DC)
      if (curGainQ12 == 0) {
        nsErr = 0;
        antiHissLp = 0;
        prevMonoSample = 0;
      } else {
        // 4) DC Blocker (~14 Hz HPF)
        dcBlockLp += (rawMono - dcBlockLp) >> 9;
        int32_t mono = rawMono - dcBlockLp;

        // 5) Anti-hiss smoothing LPF (~11 kHz) untuk redam desis tanpa RC eksternal
        antiHissLp += ((mono - antiHissLp) * 5) >> 3;
        mono = antiHissLp;

        // 6) Equalizer shelving ringan (jika bukan Normal)
        if (useEq) {
          eqLowPass += (mono - eqLowPass) >> 4;
          int32_t highComp = mono - eqLowPass;
          mono += ((eqLowPass * bassDelta) >> 3) + ((highComp * trebDelta) >> 3);
        }

        // 7) Terapkan volume perseptual + headroom optimal TDA1308 (~1.8Vpp max)
        mono = (mono * curGainQ12) >> 12;

        // 8) Soft limiter halus agar puncak bass tidak clipping di TDA1308
        if (mono > 26000)       mono = 26000 + ((mono - 26000) >> 2);
        else if (mono < -26000) mono = -26000 + ((mono + 26000) >> 2);
        if (mono > 32700)       mono = 32700;
        else if (mono < -32700) mono = -32700;

        int32_t a = (mono < 0) ? -mono : mono;
        if (a > peakAbs) peakAbs = a;

        // 9) 2x Oversampling (interpolasi linear -> 88.2kHz/96kHz) + noise shaping ultrasonik
        int32_t midSample = (prevMonoSample + mono) >> 1;
        prevMonoSample = mono;
        d0 = quantizeDac8(midSample);
        d1 = quantizeDac8(mono);
      }

      uint32_t outIdx = i * 2;
#if USE_CORE3_DAC
      outBuf[outIdx]     = d0;
      outBuf[outIdx + 1] = d1;
#else
      uint16_t w0 = ((uint16_t)d0) << 8;
      uint16_t w1 = ((uint16_t)d1) << 8;
      outBuf[outIdx * 2]         = w0;  // Kanal kanan -> DAC1 (GPIO 25)
      outBuf[outIdx * 2 + 1]     = w0;
      outBuf[(outIdx + 1) * 2]     = w1;
      outBuf[(outIdx + 1) * 2 + 1] = w1;
#endif
    }

    size_t bytesWritten = 0;
    uint32_t outSamples = chunk * 2;
#if USE_CORE3_DAC
    if (dacHandle != NULL) {
      dac_continuous_write(dacHandle, outBuf, outSamples, &bytesWritten, 50);
    }
#else
    i2s_write(I2S_NUM_0, outBuf, outSamples * 4, &bytesWritten, pdMS_TO_TICKS(50));
#endif

    offset += chunk;
  }

  xSemaphoreGive(dacMutex);

  uint8_t scaledPeak = (uint8_t)((peakAbs * 14) / 20000);
  if (scaledPeak > 14) scaledPeak = 14;
  btAudioPeak = scaledPeak;
}

void btMetadataCallback(uint8_t id, const uint8_t *text) {
  if (!text) return;
  const char *str = (const char *)text;

  if (id == ESP_AVRC_MD_ATTR_TITLE) {
    if (str[0] != '\0') {
      if (strncmp(btTitle, str, sizeof(btTitle) - 1) != 0) {
        btElapsedSec = 0;
      }
      strncpy(btTitle, str, sizeof(btTitle) - 1);
      btTitle[sizeof(btTitle) - 1] = '\0';
    }
  } else if (id == ESP_AVRC_MD_ATTR_ARTIST) {
    if (str[0] != '\0') {
      strncpy(btArtist, str, sizeof(btArtist) - 1);
      btArtist[sizeof(btArtist) - 1] = '\0';
    }
  } else if (id == ESP_AVRC_MD_ATTR_PLAYING_TIME) {
    uint32_t ms = strtoul(str, NULL, 10);
    btDurationSec = (uint16_t)(ms / 1000);
  }
}

void btVolumeChangeCallback(int vol) {
  if (vol < 0) vol = 0;
  if (vol > 127) vol = 127;
  volumeLevel = (int8_t)((vol * 100 + 63) / 127);
  isMuted = (vol == 0);
  volOsdUntil = millis() + VOL_OSD_MS;
}

void syncBtVolume() {
  if (!btEnabled) return;
  uint8_t rawVol = isMuted ? 0 : (uint8_t)((volumeLevel * 127) / 100);
  a2dp_sink.set_volume(rawVol);
}

void drawStatusPopup(const char *header, const char *msg) {
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x10_tr);
  u8g2.drawStr(2, 11, header);
  u8g2.drawHLine(0, 15, 128);

  int w = u8g2.getStrWidth(msg);
  int x = (w < 124) ? (128 - w) / 2 : 2;
  u8g2.drawRFrame(4, 24, 120, 26, 3);
  u8g2.drawStr(x, 41, msg);
  u8g2.sendBuffer();
}

void setBluetoothReceiver(bool enable) {
  if (enable == btEnabled) return;

  if (enable) {
    drawStatusPopup("BLUETOOTH RX", "Mengaktifkan BT...");

    if (!initMonoDac(44100)) {
      drawStatusPopup("BLUETOOTH RX", "Gagal Init GPIO25!");
      delay(900);
      return;
    }

    if (!btCallbacksReady) {
      a2dp_sink.set_volume_control(&noVolCtrl);
      a2dp_sink.set_stream_reader(btAudioStreamCallback, false);
      a2dp_sink.set_avrc_metadata_callback(btMetadataCallback);
      a2dp_sink.set_on_volumechange(btVolumeChangeCallback);
      btCallbacksReady = true;
    }

    a2dp_sink.set_auto_reconnect(true);
    a2dp_sink.start(BT_DEVICE_NAME);

    btEnabled     = true;
    btConnected   = false;
    btStreaming   = false;
    btAudioPeak   = 0;
    btElapsedSec  = 0;
    btDurationSec = 0;
    strncpy(btTitle, "Siap Pairing...", sizeof(btTitle));
    strncpy(btArtist, "BT: " BT_DEVICE_NAME, sizeof(btArtist));

    syncBtVolume();
  } else {
    drawStatusPopup("BLUETOOTH RX", "Mematikan BT...");

    // Hentikan penulisan ke DAC terlebih dahulu agar bebas race condition
    dacReady = false;
    a2dp_sink.set_auto_reconnect(false);
    if (a2dp_sink.is_connected()) {
      a2dp_sink.disconnect();
    }
    a2dp_sink.end(false);
    shutdownMonoDac();

    btEnabled     = false;
    btConnected   = false;
    btStreaming   = false;
    btAudioPeak   = 0;
    btElapsedSec  = 0;
    btDurationSec = 0;
  }
}

// ============================================================================
// SISTEM TOMBOL (4 BUTTON + INTERRUPT LATCH + TAP/HOLD + AUTO-REPEAT)
// ============================================================================
ButtonState buttons[BTN_COUNT] = {
  { BTN1_PIN, false, false, 0, 0, 0, 0, 0, false },
  { BTN2_PIN, false, false, 0, 0, 0, 0, 0, false },
  { BTN3_PIN, false, false, 0, 0, 0, 0, 0, false },
  { BTN4_PIN, false, false, 0, 0, 0, 0, 0, false }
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

BtnEvent pollButtonEvent(BtnId id, unsigned long now,
                         unsigned long holdDelayMs, unsigned long repeatRateMs) {
  ButtonState &b = buttons[id];

  bool wasLatched = btnLatched[id];
  if (wasLatched) btnLatched[id] = false;

  bool raw = readButtonRaw(b.pin);

  if (!b.pressed) {
    if ((wasLatched || raw) &&
        (now - b.lastPressMs >= BTN_LOCKOUT_MS) &&
        (now - b.lastReleaseMs >= BTN_RELEASE_MS)) {
      b.pressed = true;
      b.holdFired = false;
      b.pressStartMs = now;
      b.lastPressMs = now;
      b.lastSeenPressedMs = now;
      b.lastRepeatMs = now;
      if (!b.waitRelease) {
#if DEBUG_BTN_SERIAL
        Serial.printf("BTN%d PRESS (GPIO %d)\n", id + 1, b.pin);
#endif
        return EV_PRESS;
      }
    }
  } else {
    if (raw) {
      b.lastSeenPressedMs = now;
      if (!b.waitRelease && holdDelayMs > 0 &&
          (now - b.pressStartMs >= holdDelayMs)) {
        if (!b.holdFired) {
          b.holdFired = true;
          b.lastRepeatMs = now;
          return EV_HOLD_REPEAT;
        } else if (repeatRateMs > 0 && (now - b.lastRepeatMs >= repeatRateMs)) {
          b.lastRepeatMs = now;
          return EV_HOLD_REPEAT;
        }
      }
    } else if (now - b.lastSeenPressedMs >= BTN_RELEASE_MS) {
      bool wasShort = (!b.holdFired && !b.waitRelease);
      b.pressed = false;
      b.holdFired = false;
      b.waitRelease = false;
      b.lastReleaseMs = now;
      if (wasShort) return EV_SHORT_CLICK;
    }
  }
  return EV_NONE;
}

void ignoreAllButtonsUntilRelease() {
  for (int i = 0; i < BTN_COUNT; i++) {
    btnLatched[i] = false;
    if (buttons[i].pressed) buttons[i].waitRelease = true;
  }
}

void adjustVolumeStep(int8_t delta, unsigned long now) {
  isMuted = false;
  int16_t nv = (int16_t)volumeLevel + delta;
  if (nv > 100) nv = 100;
  if (nv < 0) nv = 0;
  volumeLevel = (int8_t)nv;
  volOsdUntil = now + VOL_OSD_MS;
  syncBtVolume();
}

void toggleMuteQuick(unsigned long now) {
  isMuted = !isMuted;
  volOsdUntil = now + VOL_OSD_MS;
  syncBtVolume();
}

// ============================================================================
// SCREENSAVER: PROCEDURAL EMOJI FACE & GIF
// ============================================================================
#define ARC_UP   (U8G2_DRAW_UPPER_LEFT  | U8G2_DRAW_UPPER_RIGHT)
#define ARC_DOWN (U8G2_DRAW_LOWER_LEFT  | U8G2_DRAW_LOWER_RIGHT)

const int EYE_L_X = 15, EYE_R_X = 112, EYE_Y = 21;
const int EYE_W = 12, EYE_H = 28;

Mood mood = M_SLEEP;
int8_t pendingMood = -1;
unsigned long pendingAt = 0, pendingDur = 0, moodUntil = 0;
unsigned long nextBlink = 0, blinkEnd = 0;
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
  if (!isMusicActive()) {
    mood = M_SLEEP;
    pendingMood = -1;
    openCur = 1.0f;
    lookX = 0;
    lookY = 0;
    return;
  }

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
      int ny = 24 - (int)((now / 90) % 14);
      drawMusicNote(60 + (int)(sinf(now * 0.008f) * 6.0f), ny);
    } break;
    case M_MUSIC: {
      int bob = (int)roundf(sinf(now * 0.011f) * 2.5f);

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

      thickArc(25 + ox / 2, 28 + bob, 8, ARC_UP, 3);
      thickArc(103 + ox / 2, 28 + bob, 8, ARC_UP, 3);
      blush(28, 42 + bob);
      blush(88, 42 + bob);

      if (((now / 320) % 2) == 0) mouthOpen(64, 42 + bob, 7);
      else                        mouthSmile(64, 40 + bob, 9);

      int n1y = 26 - (int)((now / 85) % 14);
      int n2y = 26 - (int)(((now / 85) + 7) % 14);
      drawMusicNote(46 + (int)(sinf(now * 0.009f) * 3.0f), n1y);
      drawMusicNote(78 - (int)(sinf(now * 0.009f) * 3.0f), n2y);
    } break;
    case M_SLEEP: {
      thickArc(lx, cy - 2, 8, ARC_DOWN, 3);
      thickArc(rx, cy - 2, 8, ARC_DOWN, 3);
      int r = 2 + (int)((sinf(now * 0.003f) + 1.0f) * 1.5f);
      u8g2.drawCircle(64, 50, r);
      zzz(now);
    } break;
    default:
      break;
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
    u8g2.drawBox(x, y, 2, 6);
    u8g2.drawBox(x + 4, y, 2, 6);
  } else {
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
  if (!isMusicActive()) {
    mood = M_SLEEP;
    pendingMood = -1;
  } else {
    mood = M_MUSIC;
    pendingMood = -1;
    moodUntil = now + 7000;
  }
}

// ============================================================================
// RENDER SETIAP LAYAR UI (KUNING: y=0..15, BIRU: y=16..63)
// ============================================================================
void drawMenuScreen() {
  char statusBuf[14];
  if (btEnabled) {
    snprintf(statusBuf, sizeof(statusBuf), "%s",
             btStreaming ? "BT:PLAY" : (btConnected ? "BT:CONN" : "BT:WAIT"));
  } else {
    snprintf(statusBuf, sizeof(statusBuf), "%s %u/%u",
             isPlaying ? ">" : "||", currentTrack + 1, TRACK_COUNT);
  }
  drawHeader("MUSIC PLAYER", statusBuf);

  const uint8_t visible = 4;
  for (uint8_t i = 0; i < visible; i++) {
    uint8_t idx = menuScroll + i;
    if (idx >= MENU_COUNT) break;
    int y = 16 + i * 12;
    bool sel = (idx == menuIndex);

    if (sel) {
      u8g2.drawRBox(1, y, 121, 11, 2);
      u8g2.setDrawColor(0);
    }

    u8g2.setFont(u8g2_font_6x10_tr);
    u8g2.drawStr(6, y + 9, MENU_ITEMS[idx]);

    // Indikator status langsung pada baris Bluetooth RX
    if (idx == 1) {
      u8g2.setFont(u8g2_font_5x7_tr);
      const char *btTag = btEnabled ? "ON" : "OFF";
      int tw = u8g2.getStrWidth(btTag);
      u8g2.drawStr(118 - tw, y + 8, btTag);
    } else if (sel) {
      u8g2.drawStr(114, y + 9, ">");
    }

    if (sel) u8g2.setDrawColor(1);
  }
  drawScrollbar(MENU_COUNT, visible, menuScroll);
}

void drawBluetoothScreen() {
  const char *hdrRight = btEnabled ? (btConnected ? "CONN" : "ON") : "OFF";
  drawHeader("BLUETOOTH RX", hdrRight);

  u8g2.setFont(u8g2_font_5x8_tr);
  u8g2.drawStr(4, 24, "Nama: " BT_DEVICE_NAME " | GPIO25 Mono");

  const char *stText = "Status: Nonaktif";
  if (btEnabled) {
    if (btStreaming)      stText = "Status: Memutar Musik";
    else if (btConnected) stText = "Status: Terhubung";
    else                  stText = "Status: Siap Pairing...";
  }
  u8g2.drawStr(4, 34, stText);

  // Tombol utama Aktifkan / Matikan di zona biru
  u8g2.drawRBox(14, 39, 100, 13, 3);
  u8g2.setDrawColor(0);
  u8g2.setFont(u8g2_font_6x10_tr);
  const char *btnLabel = btEnabled ? "MATIKAN BT" : "AKTIFKAN BT";
  int lw = u8g2.getStrWidth(btnLabel);
  u8g2.drawStr((128 - lw) / 2, 49, btnLabel);
  u8g2.setDrawColor(1);

  u8g2.setFont(u8g2_font_5x7_tr);
  if (btEnabled && btConnected) {
    u8g2.drawStr(2, 62, "1:PLAYER 2:PUTUS 3:OFF 4:BK");
  } else if (btEnabled) {
    u8g2.drawStr(4, 62, "1:PLAYER  3:OFF  4:BACK");
  } else {
    u8g2.drawStr(8, 62, "3:AKTIFKAN      4:BACK");
  }
}

void drawNowPlayingScreen(unsigned long now) {
  bool playingNow = isMusicActive();

  const char *titleTxt  = btEnabled ? btTitle  : PLAYLIST[currentTrack].title;
  const char *artistTxt = btEnabled ? btArtist : PLAYLIST[currentTrack].artist;
  uint16_t curSec       = btEnabled ? btElapsedSec  : elapsedSec;
  uint16_t totSec       = btEnabled ? btDurationSec : PLAYLIST[currentTrack].durationSec;

  // Top bar (zona kuning: y = 0..15)
  char leftBuf[12], rightBuf[16];
  if (btEnabled) {
    snprintf(leftBuf, sizeof(leftBuf), "BT RX");
  } else {
    snprintf(leftBuf, sizeof(leftBuf), "%02u/%02u", currentTrack + 1, TRACK_COUNT);
  }
  if (isMuted) snprintf(rightBuf, sizeof(rightBuf), "MUTE");
  else         snprintf(rightBuf, sizeof(rightBuf), "V:%d%%", volumeLevel);

  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(2, 11, leftBuf);

  const char *badge = "";
  if (btEnabled) {
    badge = btConnected ? "MONO 25" : "PAIRING";
  } else {
    if (shuffleOn && repeatMode != RPT_OFF) badge = "SHF+RPT";
    else if (shuffleOn)                     badge = "SHF";
    else if (repeatMode == RPT_ONE)         badge = "RPT1";
    else if (repeatMode == RPT_ALL)         badge = "RPTA";
  }
  if (badge[0] != '\0') {
    int bw = u8g2.getStrWidth(badge);
    u8g2.drawStr((128 - bw) / 2, 11, badge);
  }

  int rw = u8g2.getStrWidth(rightBuf);
  u8g2.drawStr(126 - rw, 11, rightBuf);
  u8g2.drawHLine(0, 15, 128);

  // Kotak album art / mini visualizer (kiri, zona biru: y = 17..37)
  u8g2.drawRFrame(2, 17, 24, 21, 3);
  if (playingNow) {
    int liveBoost = btEnabled ? (int)btAudioPeak : 8;
    for (int b = 0; b < 4; b++) {
      int wave = (int)((sinf(now * 0.015f + b * 1.5f) + 1.0f) * 3.0f);
      int barH = 2 + ((liveBoost * (wave + 2)) / 8);
      if (barH > 15) barH = 15;
      u8g2.drawBox(5 + b * 5, 35 - barH, 3, barH);
    }
  } else {
    u8g2.drawDisc(10, 33, 2);
    u8g2.drawDisc(19, 31, 2);
    u8g2.drawVLine(12, 22, 11);
    u8g2.drawVLine(21, 20, 11);
    u8g2.drawLine(12, 22, 21, 20);
    u8g2.drawLine(12, 23, 21, 21);
  }

  // Judul & Artis (scrolling marquee jika panjang, zona biru)
  drawScrollText(30, 26, 96, titleTxt,  u8g2_font_6x10_tr);
  drawScrollText(30, 36, 96, artistTxt, u8g2_font_5x8_tr);

  // Progress bar & waktu
  char tCur[8], tTot[8];
  formatTime(tCur, sizeof(tCur), curSec);
  if (btEnabled && totSec == 0) {
    snprintf(tTot, sizeof(tTot), "--:--");
  } else {
    formatTime(tTot, sizeof(tTot), totSec);
  }

  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(2, 47, tCur);
  u8g2.drawStr(101, 47, tTot);

  const int barX = 30, barY = 41, barW = 68, barH = 6;
  u8g2.drawFrame(barX, barY, barW, barH);
  if (totSec > 0) {
    int fillW = ((int32_t)(barW - 2) * curSec) / totSec;
    if (fillW > barW - 2) fillW = barW - 2;
    if (fillW > 0) u8g2.drawBox(barX + 1, barY + 1, fillW, barH - 2);
  } else if (btEnabled && playingNow) {
    // Animasi bar bergerak saat streaming BT tanpa info durasi total
    int pulseX = (now / 25) % (barW - 14);
    u8g2.drawBox(barX + 1 + pulseX, barY + 1, 12, barH - 2);
  }

  // Transport hint bar (bawah): BTN1 |<, BTN2 >|, BTN3 PLAY/PAUSE, BTN4 MENU
  u8g2.drawHLine(0, 51, 128);
  u8g2.setFont(u8g2_font_5x7_tr);
  u8g2.drawStr(4, 61, "|<");
  u8g2.drawStr(28, 61, ">|");

  u8g2.drawRBox(50, 53, 42, 10, 2);
  u8g2.setDrawColor(0);
  drawPlayIcon(54, 55, playingNow);
  u8g2.drawStr(63, 61, playingNow ? "PAUSE" : "PLAY");
  u8g2.setDrawColor(1);

  u8g2.drawStr(103, 61, "MENU");

  // Pop-up bar Volume cepat di zona biru (y = 18..48) saat tombol tahan dipakai
  if (now < volOsdUntil) {
    u8g2.setDrawColor(0);
    u8g2.drawRBox(10, 18, 108, 30, 3);
    u8g2.setDrawColor(1);
    u8g2.drawRFrame(10, 18, 108, 30, 3);

    char osdTxt[18];
    if (isMuted) snprintf(osdTxt, sizeof(osdTxt), "VOLUME: MUTE");
    else         snprintf(osdTxt, sizeof(osdTxt), "VOLUME: %d%%", volumeLevel);
    u8g2.setFont(u8g2_font_6x10_tr);
    int ow = u8g2.getStrWidth(osdTxt);
    u8g2.drawStr((128 - ow) / 2, 30, osdTxt);

    const int obx = 18, oby = 35, obw = 92, obh = 8;
    u8g2.drawRFrame(obx, oby, obw, obh, 2);
    int effVol = isMuted ? 0 : volumeLevel;
    int ofw = ((obw - 4) * effVol) / 100;
    if (ofw > 0) u8g2.drawBox(obx + 2, oby + 2, ofw, obh - 4);
  }
}

void drawPlaylistScreen() {
  char countBuf[10];
  snprintf(countBuf, sizeof(countBuf), "%u/%u", playlistIndex + 1, TRACK_COUNT);
  drawHeader("PLAYLIST", btEnabled ? "BT MODE" : countBuf);

  const uint8_t visible = 4;
  for (uint8_t i = 0; i < visible; i++) {
    uint8_t idx = playlistScroll + i;
    if (idx >= TRACK_COUNT) break;
    int y = 16 + i * 12;
    bool sel = (idx == playlistIndex);
    bool cur = (!btEnabled && idx == currentTrack);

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

  char vBuf[10];
  if (isMuted) snprintf(vBuf, sizeof(vBuf), "MUTE");
  else         snprintf(vBuf, sizeof(vBuf), "%d%%", volumeLevel);
  u8g2.setFont(u8g2_font_helvB10_tr);
  u8g2.drawStr(52, 34, vBuf);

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

  bool activeNow = isMusicActive();
  const char *bandLabels[5] = { "60", "230", "910", "3.6k", "14k" };
  for (int b = 0; b < 5; b++) {
    int cx = 14 + b * 24;
    int lvl = EQ_PRESETS[eqIndex][b];
    int jitter = activeNow ? (int)(sinf(now * 0.01f + b * 1.1f) * 1.5f) : 0;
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
  if (!isMusicActive()) {
    updateFace(now);
    drawFace(now);
    return;
  }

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
  bool inPlayer = (currentScreen == SCR_NOW_PLAYING);
  bool allowNavRepeat = (currentScreen == SCR_MENU ||
                         currentScreen == SCR_PLAYLIST ||
                         currentScreen == SCR_VOLUME ||
                         currentScreen == SCR_EQUALIZER);

  unsigned long hold12 = inPlayer ? BTN_HOLD_VOL_DELAY : (allowNavRepeat ? BTN_REPEAT_DELAY : 0);
  unsigned long rate12 = inPlayer ? BTN_HOLD_VOL_RATE  : (allowNavRepeat ? BTN_REPEAT_RATE  : 0);
  unsigned long hold3  = inPlayer ? 500 : 0;  // tahan BTN3 di Now Playing -> Mute cepat

  BtnEvent e1 = pollButtonEvent(BTN_1, now, hold12, rate12);
  BtnEvent e2 = pollButtonEvent(BTN_2, now, hold12, rate12);
  BtnEvent e3 = pollButtonEvent(BTN_3, now, hold3, 0);
  BtnEvent e4 = pollButtonEvent(BTN_4, now, 0, 0);

  if (e1 == EV_NONE && e2 == EV_NONE && e3 == EV_NONE && e4 == EV_NONE) return;

  lastActivityMs = now;

  if (currentScreen == SCR_SCREENSAVER) {
    if (e1 == EV_PRESS || e2 == EV_PRESS || e3 == EV_PRESS || e4 == EV_PRESS) {
      currentScreen = screenBeforeSS;
      ignoreAllButtonsUntilRelease();
    }
    return;
  }

  bool b1 = (e1 == EV_PRESS || e1 == EV_HOLD_REPEAT);
  bool b2 = (e2 == EV_PRESS || e2 == EV_HOLD_REPEAT);
  bool b3 = (e3 == EV_PRESS);
  bool b4 = (e4 == EV_PRESS);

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
          case 0:
            currentScreen = SCR_NOW_PLAYING;
            ignoreAllButtonsUntilRelease();
            break;
          case 1: currentScreen = SCR_BLUETOOTH;   break;
          case 2:
            playlistIndex = currentTrack;
            playlistScroll = (playlistIndex >= 4) ? (playlistIndex - 3) : 0;
            currentScreen = SCR_PLAYLIST;
            break;
          case 3: currentScreen = SCR_VOLUME;      break;
          case 4: currentScreen = SCR_EQUALIZER;   break;
          case 5: currentScreen = SCR_PLAYMODE;    break;
          case 6: enterScreensaver(now);           break;
          case 7: currentScreen = SCR_SETTINGS;    break;
        }
      }
      if (b4) {
        currentScreen = SCR_NOW_PLAYING;
        ignoreAllButtonsUntilRelease();
      }
      break;

    case SCR_BLUETOOTH:
      if (b3) {
        setBluetoothReceiver(!btEnabled);
        lastActivityMs = millis();
      } else if (b1 && btEnabled) {
        currentScreen = SCR_NOW_PLAYING;
        ignoreAllButtonsUntilRelease();
      } else if (b2 && btEnabled && btConnected) {
        a2dp_sink.disconnect();
      } else if (b4) {
        currentScreen = SCR_MENU;
      }
      break;

    case SCR_NOW_PLAYING:
      // Tahan BTN1 = Vol+, Tahan BTN2 = Vol-, Tahan BTN3 = Mute cepat
      if (e1 == EV_HOLD_REPEAT) {
        adjustVolumeStep(5, now);
      } else if (e2 == EV_HOLD_REPEAT) {
        adjustVolumeStep(-5, now);
      } else if (e3 == EV_HOLD_REPEAT) {
        toggleMuteQuick(now);
      }

      // Tap singkat BTN1/BTN2/BTN3 = Prev / Next / Play-Pause
      if (btEnabled) {
        if (e1 == EV_SHORT_CLICK && btConnected) a2dp_sink.previous();
        if (e2 == EV_SHORT_CLICK && btConnected) a2dp_sink.next();
        if (e3 == EV_SHORT_CLICK) {
          if (btConnected) {
            if (btStreaming) a2dp_sink.pause();
            else             a2dp_sink.play();
          } else {
            currentScreen = SCR_BLUETOOTH;
          }
        }
      } else {
        if (e1 == EV_SHORT_CLICK) prevTrack();
        if (e2 == EV_SHORT_CLICK) nextTrack(false);
        if (e3 == EV_SHORT_CLICK) isPlaying = !isPlaying;
      }
      if (b4) {
        volOsdUntil = 0;
        currentScreen = SCR_MENU;
      }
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
        if (btEnabled) {
          // Matikan BT jika user memilih memutar lagu dari playlist simulasi
          setBluetoothReceiver(false);
        }
        currentTrack = playlistIndex;
        elapsedSec = 0;
        isPlaying = true;
        currentScreen = SCR_NOW_PLAYING;
        ignoreAllButtonsUntilRelease();
      }
      if (b4) currentScreen = SCR_MENU;
      break;

    case SCR_VOLUME:
      if (b1) adjustVolumeStep(5, now);
      if (b2) adjustVolumeStep(-5, now);
      if (b3) toggleMuteQuick(now);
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
// UPDATE STATUS BLUETOOTH & TIMER DI LOOP
// ============================================================================
void updateBluetoothState(unsigned long now) {
  if (!btEnabled) return;

  bool conn = a2dp_sink.is_connected();
  if (conn != btConnected) {
    btConnected = conn;
    btElapsedSec = 0;
    btDurationSec = 0;
    if (conn) {
      strncpy(btTitle, "Bluetooth Audio", sizeof(btTitle));
      strncpy(btArtist, "Terhubung", sizeof(btArtist));
      syncBtVolume();
    } else {
      btStreaming = false;
      btAudioPeak = 0;
      strncpy(btTitle, "Siap Pairing...", sizeof(btTitle));
      strncpy(btArtist, "BT: " BT_DEVICE_NAME, sizeof(btArtist));
    }
  }

  if (conn) {
    uint16_t sr = a2dp_sink.sample_rate();
    if (sr >= 16000 && sr <= 48000 && sr != currentInputRate) {
      updateMonoDacSampleRate(sr);
    }
    bool streamNow = (a2dp_sink.get_audio_state() == ESP_A2D_AUDIO_STATE_STARTED) ||
                     (now - lastBtAudioMs < 450);
    btStreaming = streamNow;
    if (!streamNow) btAudioPeak = 0;
  }
}

// ============================================================================
// SETUP & LOOP
// ============================================================================
void setup(void) {
#if DEBUG_BTN_SERIAL
  Serial.begin(115200);
#endif

  dacMutex = xSemaphoreCreateMutex();
  pinMode(AUDIO_OUT_PIN, INPUT);  // Pastikan GPIO 25 nonaktif saat boot (BT OFF)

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
  u8g2.setBusClock(200000);  // 200kHz I2C untuk menekan interferensi noise ke DAC GPIO 25

  unsigned long now = millis();
  lastActivityMs = now;
  lastSecTick    = now;
  moodUntil      = now + 6000;
  nextBlink      = now + 2000;
}

void loop(void) {
  unsigned long now = millis();

  // 1) Baca input 4 tombol
  handleInput(now);

  // 2) Update status Bluetooth A2DP (jika diaktifkan)
  updateBluetoothState(now);

  // 3) Update timer detik lagu (baik mode BT maupun simulasi UI)
  if (isMusicActive()) {
    if (now - lastSecTick >= 1000) {
      lastSecTick += 1000;
      if (btEnabled) {
        if (btDurationSec == 0 || btElapsedSec < btDurationSec) {
          btElapsedSec++;
        }
      } else {
        if (elapsedSec < PLAYLIST[currentTrack].durationSec) {
          elapsedSec++;
        } else {
          nextTrack(true);
        }
      }
    }
  } else {
    lastSecTick = now;
  }

  // 4) Cek timeout screensaver otomatis
  unsigned long ssTimeout = SS_TIMEOUT_VALS[ssTimeoutIdx];
  if (currentScreen != SCR_SCREENSAVER && ssTimeout > 0 &&
      now - lastActivityMs >= ssTimeout) {
    enterScreensaver(now);
  }

  // 5) Render frame OLED (perlambat refresh saat BT aktif agar interferensi I2C ke DAC minimal)
  unsigned long targetFrameMs = (btEnabled && currentScreen != SCR_SCREENSAVER) ? FRAME_MS_BT : FRAME_MS;
  if (now - lastFrameMs < targetFrameMs) return;
  lastFrameMs = now;

  u8g2.clearBuffer();
  switch (currentScreen) {
    case SCR_MENU:        drawMenuScreen();            break;
    case SCR_BLUETOOTH:   drawBluetoothScreen();       break;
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

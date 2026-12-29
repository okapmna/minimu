# MiniMu

UI Music Player untuk ESP32 dengan layar OLED SSD1306 128x64 (dual-color kuning/biru), navigasi 4 tombol, dan screensaver animasi emoji/GIF.

## Fitur

- Menu utama: Now Playing, Playlist, Volume, Equalizer, Playback Mode, Screensaver, dan Settings
- Tampilan dan navigasi UI (data lagu simulasi)
- Layout menyesuaikan batas zona OLED kuning (0..15) dan biru (16..63)
- Screensaver otomatis saat idle: emoji tidur saat standby, emoji senang/mendengarkan musik dan GIF saat musik diputar

## Pinout

OLED SSD1306 (I2C):
- SDA: GPIO 23
- SCL: GPIO 19

Tombol (INPUT_PULLUP, aktif LOW ke GND):
- Button 1 (UP / PREV / Vol+): GPIO 16
- Button 2 (DOWN / NEXT / Vol-): GPIO 18
- Button 3 (OK / PLAY-PAUSE / MUTE): GPIO 17
- Button 4 (BACK / MENU): GPIO 32

## Library

- U8g2

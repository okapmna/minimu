# MiniMu

Music Player dan Bluetooth Audio Receiver (A2DP) untuk ESP32 dengan layar OLED SSD1306 128x64 (dual-color kuning/biru), output audio mono pada GPIO 25, navigasi 4 tombol, dan screensaver animasi emoji/GIF.

## Fitur

- Bluetooth Receiver (nama perangkat: MiniMu) hanya aktif saat dinyalakan dari menu Bluetooth RX
- Output suara analog Mono melalui Internal DAC pada GPIO 25 (otomatis mati saat Bluetooth dinonaktifkan)
- Kontrol AVRCP langsung dari tombol (Play/Pause, Next, Prev, Volume, serta metadata judul dan artis)
- Menu utama: Now Playing, Bluetooth RX, Playlist, Volume, Equalizer, Playback Mode, Screensaver, dan Settings
- Layout menyesuaikan batas zona OLED kuning (0..15) dan biru (16..63)
- Screensaver otomatis saat idle: emoji tidur saat standby, emoji senang/mendengarkan musik dan GIF saat musik diputar

## Pinout

OLED SSD1306 (I2C):
- SDA: GPIO 23
- SCL: GPIO 19

Audio Output:
- Mono DAC Out: GPIO 25

Tombol (INPUT_PULLUP, aktif LOW ke GND):
- Button 1 (UP / PREV / Vol+): GPIO 16
- Button 2 (DOWN / NEXT / Vol-): GPIO 4
- Button 3 (OK / PLAY-PAUSE / Toggle BT): GPIO 17
- Button 4 (BACK / MENU): GPIO 32

## Library dan Pengaturan Arduino IDE

- U8g2
- ESP32-A2DP (oleh Phil Schatzmann / pschatzmann)
- Partition Scheme di Arduino IDE: Huge APP (3MB No OTA/1MB SPIFFS)

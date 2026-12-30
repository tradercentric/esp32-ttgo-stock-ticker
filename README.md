# TTGO T-Display market ticker

This project targets the classic LilyGO TTGO T-Display (ESP32, ST7789 135 x
240 panel), not the T-Display-S3 or another board revision. The LilyGO pinout
for this model is MOSI 19, SCLK 18, CS 5, DC 16, reset 23, and backlight 4.
The firmware uses TFT rotation 1 to render in landscape at 240 x 135.

## Features

- Shows NVDA, ANT (Anthropic), SPCX (SpaceX), and VOO.
- Rotates the displayed instrument every 15 seconds.
- Refreshes all quote data approximately once per minute.
- Displays the current price, percent change, total daily volume, and an
  intraday price line chart based on Yahoo Finance's five-minute chart data.
- Press the onboard GPIO 0 button to flip the landscape display 180 degrees.
- Uses two FreeRTOS tasks: one for Wi-Fi/HTTPS market data and one for the LCD.

Yahoo Finance's chart endpoint is an unofficial interface, not a guaranteed
free market-data API. Availability, rate limits, delay, response shape, and
terms can change. If a request fails, the last successful quote remains visible
with a `STALE` indicator. The line chart plots the returned five-minute closing
prices; the `VOL` figure is Yahoo's reported daily volume.

The classic T-Display has no onboard tilt or motion sensor. Its GPIO 0 button
can switch between the two landscape orientations if the board is mounted
upside down.

## Demo

[Watch the ticker running](docs/media/ticker-demo.mp4).

| NVDA display | ANT display |
| --- | --- |
| [<img src="docs/media/ticker-nvda.jpg" alt="TTGO T-Display showing the NVDA quote and intraday price chart" width="360">](docs/media/ticker-nvda.jpg) | [<img src="docs/media/ticker-ant.jpg" alt="TTGO T-Display showing the ANT quote and intraday price chart" width="360">](docs/media/ticker-ant.jpg) |

## Configure and upload

1. Install PlatformIO Core or the PlatformIO IDE extension.
2. Copy `include/wifi_config.example.h` to `include/wifi_config.h` and enter
   your Wi-Fi SSID and password. `wifi_config.h` is ignored by Git.
3. Connect the board over USB and run `pio run -t upload` from this folder.
   If needed, specify the serial port with PlatformIO's `upload_port` option.
4. Open the serial monitor at 115200 baud with `pio device monitor`.

The board setup follows the [LilyGO TTGO T-Display reference](https://github.com/Xinyuan-LilyGO/TTGO-T-Display),
which specifies ESP32 Dev Module, disabled PSRAM, 4 MB flash, and the pinout
above. Verify the PCB marking before uploading; T-Display-S3 uses different
hardware and is not supported by this configuration.

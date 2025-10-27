# ESP32-S3 + 4" ILI9488 SPI LCD + XPT2046 Touch (ESP-IDF + FreeRTOS)

This project initializes a 4-inch ILI9488 TFT display (SPI 4-wire) and a resistive touch controller (XPT2046) on an ESP32‑S3 devkit using ESP‑IDF and FreeRTOS. It draws simple test patterns on the LCD and logs raw touch coordinates when the panel is pressed.

## Features
- ILI9488 over SPI using `esp_lcd` panel driver
- Backlight control (active-high)
- Chunked DMA drawing for good throughput
- XPT2046 touch reading (raw values, averaged)
- Two FreeRTOS tasks: display update + touch polling

## Pin mapping (adjust in `main/main.c`)
Update the GPIO defines at the top of `main/main.c` to match your wiring. Defaults are set to commonly free pins on ESP32‑S3 devkits:

- LCD (SPI2):
	- CS: `GPIO10`
	- SCK: `GPIO12`
	- MOSI: `GPIO11`
	- MISO: `GPIO13` (optional, set to -1 if not used)
	- DC: `GPIO9`
	- RST: `GPIO8`
	- BL (backlight): `GPIO7`

- Touch (SPI3):
	- CS: `GPIO3`
	- SCK: `GPIO6`
	- MOSI: `GPIO4`
	- MISO: `GPIO5`
	- IRQ: `GPIO2` (active-low)

Notes:
- Many 40-pin ILI9488 modules expose separate touch SPI signals (t_clk, t_cs, t_din, t_do, t_irq). You can connect them to a second SPI host (SPI3) as shown, or share the LCD SPI bus (set `TOUCH_SPI_HOST = LCD_SPI_HOST` and reuse SCK/MOSI/MISO pins) if your wiring ties them together.
- The default orientation is landscape 480x320. If your image is rotated/mirrored, uncomment and adjust the `esp_lcd_panel_mirror` call in `lcd_init()`.

## Build and flash (Windows PowerShell)
Prerequisites: ESP‑IDF installed and environment set up for your shell.

```
# Set up ESP-IDF environment in your PowerShell (run this first in each new shell)
# Example path; adapt to your installation:
# & "C:/esp/esp-idf/export.ps1"

# Configure, build, and flash
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

Replace `COMx` with your board’s serial port. Use `idf.py -p COMx monitor` to view logs after flashing.

## What you should see
- LCD shows six color bars, then a gradient, alternating every ~1.5s.
- Touch logs like `Touch raw: X=... Y=...` when you press the screen.

Raw touch values are not calibrated to pixel coordinates yet. Add a calibration step or linear mapping based on your panel to convert raw X/Y to screen pixels.

## Files
```
├── CMakeLists.txt
├── main
│   ├── CMakeLists.txt      # Declares dependencies on driver + esp_lcd
│   └── main.c              # FreeRTOS app: LCD init/drawing + touch task
└── README.md               # This file
```

## Troubleshooting
- Build error about `esp_lcd_new_panel_ili9488` implicit declaration
	- Enable the ILI9488 panel driver in menuconfig: Component config -> LCD and touch panel -> Panel vendor drivers -> Enable ILI9488.
	- This repo includes `sdkconfig.defaults` with `CONFIG_LCD_PANEL_ILI9488=y`. If you created your `sdkconfig` before pulling that file, run `idf.py menuconfig` once and ensure the option is enabled, then rebuild.
- If you see include errors in VS Code, ensure you opened the folder as an ESP‑IDF project and imported the ESP‑IDF extension, or that your compile_commands are configured. The project itself should build via `idf.py`.
- If the display stays white/black, double‑check CS/DC/RESET pins and backlight power.
- If touch never triggers, confirm the IRQ line is wired and pulled up (panel usually has pull‑ups). Logs only print when IRQ is low (pressed).


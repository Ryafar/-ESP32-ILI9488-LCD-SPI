// ESP-IDF FreeRTOS app for ESP32-S3 + 4" ILI9488 SPI LCD + XPT2046 touch (basic demo)
// Adjust the GPIO mappings below to match your wiring.

#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_err.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"

#include "esp_heap_caps.h"

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_ili9488.h"  // atanisoft ILI9488 driver

// ----------------------
// Adjustable parameters
// ----------------------
// Display resolution (landscape)
#define LCD_H_RES              480
#define LCD_V_RES              320

// SPI host selection
#define LCD_SPI_HOST           SPI2_HOST    // Use SPI2 for LCD
#define TOUCH_SPI_HOST         SPI3_HOST    // Use SPI3 for touch (can share SPI2 if wired accordingly)

// LCD SPI pins (4-wire SPI: CS, SCL, MOSI, D/C)
// Note: MISO/SDO is optional for display; set to -1 if not connected.
#define LCD_PIN_CS             10
#define LCD_PIN_SCK            12
#define LCD_PIN_MOSI           11
#define LCD_PIN_MISO           -1   // set to -1 if not wired (most setups don't need display MISO)
#define LCD_PIN_DC             9
#define LCD_PIN_RST            8
#define LCD_PIN_BL             7    // Backlight enable (active-high)

// Touch controller (likely XPT2046) SPI pins
// If your panel shares SPI lines with LCD, set TOUCH_* pins to the same SCK/MOSI/MISO and keep TOUCH_SPI_HOST = LCD_SPI_HOST
#define TOUCH_PIN_CS           3
#define TOUCH_PIN_SCK          6
#define TOUCH_PIN_MOSI         4
#define TOUCH_PIN_MISO         5
#define TOUCH_PIN_IRQ          2    // Active-low IRQ from touch controller

// SPI clock speeds
#define LCD_SPI_CLK_HZ         (2 * 1000 * 1000)   // Reduced to 2 MHz for maximum compatibility
#define TOUCH_SPI_CLK_HZ       (2 * 1000 * 1000)   // 2 MHz for XPT2046

// DMA transfer chunking (lines per transfer)
#define DRAW_LINES             40

static const char *TAG = "lcd_touch_demo";

// Handles
static esp_lcd_panel_handle_t s_panel = NULL;
static spi_device_handle_t s_touch_dev = NULL;
// Color space selection for atanisoft driver: 0 = RGB, 1 = BGR
#ifndef ILI9488_COLOR_SPACE_RGB
#define ILI9488_COLOR_SPACE_RGB 0
#endif

// ----------------------
// Utility: Backlight
// ----------------------
static void backlight_init_and_on(void)
{
	gpio_config_t io = {
		.pin_bit_mask = 1ULL << LCD_PIN_BL,
		.mode = GPIO_MODE_OUTPUT,
		.pull_down_en = GPIO_PULLDOWN_DISABLE,
		.pull_up_en = GPIO_PULLUP_DISABLE,
		.intr_type = GPIO_INTR_DISABLE
	};
	ESP_ERROR_CHECK(gpio_config(&io));
	ESP_ERROR_CHECK(gpio_set_level(LCD_PIN_BL, 1));
}

// ----------------------
// LCD init (ILI9488 via esp_lcd)
// ----------------------
static void lcd_init(void)
{
	ESP_LOGI(TAG, "LCD init: starting (SPI %d Hz)", LCD_SPI_CLK_HZ);
	// Turn on backlight first so you can see it's powered
	backlight_init_and_on();

	// SPI bus for LCD
	spi_bus_config_t buscfg = {
		.mosi_io_num = LCD_PIN_MOSI,
		.miso_io_num = LCD_PIN_MISO,
		.sclk_io_num = LCD_PIN_SCK,
		.quadwp_io_num = -1,
		.quadhd_io_num = -1,
		.max_transfer_sz = LCD_H_RES * DRAW_LINES * 3 + 16, // 18bpp = 3 bytes/pixel
		.flags = SPICOMMON_BUSFLAG_MASTER
	};
	ESP_ERROR_CHECK(spi_bus_initialize(LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO));

	// Create panel IO handle (SPI 4-wire)
	esp_lcd_panel_io_handle_t io_handle = NULL;
	const esp_lcd_panel_io_spi_config_t io_config = {
		.cs_gpio_num = LCD_PIN_CS,
		.dc_gpio_num = LCD_PIN_DC,
		.spi_mode = 0,
		.pclk_hz = LCD_SPI_CLK_HZ,
		.trans_queue_depth = 1, // keep synchronous during bring-up
		.lcd_cmd_bits = 8,
		.lcd_param_bits = 8,
		.flags = {
			.dc_low_on_data = 0,
			.octal_mode = 0,
		},
	};
	ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(LCD_SPI_HOST, &io_config, &io_handle));

	// Create the ILI9488 panel using atanisoft driver
	const esp_lcd_panel_dev_config_t panel_config = {
		.reset_gpio_num = LCD_PIN_RST,
		.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
		.bits_per_pixel = 18, // Required by atanisoft ILI9488 SPI driver
	};
	
	// atanisoft driver signature: (io, panel_config, buffer_size_bytes, ret_panel)
	size_t conv_buf_size = LCD_H_RES * DRAW_LINES * 3; // one chunk of 18bpp pixels
	ESP_ERROR_CHECK(esp_lcd_new_panel_ili9488(io_handle, &panel_config, conv_buf_size, &s_panel));

	ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
	ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));

	// Start with no rotation/mirror to test baseline
	ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(s_panel, false));
	ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, false, false));

	// Orientation: landscape, adjust mirroring as needed
	// Some panels need mirroring to align X/Y with your physical orientation.
	// Uncomment/tune if your image looks rotated/mirrored.
	// ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, true, false));

	// Turn on display
	ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));
	ESP_LOGI(TAG, "LCD init: done");
}

// ----------------------
// Simple helpers
// ----------------------
static inline void rgb565_to_rgb888(uint16_t c565, uint8_t *r8, uint8_t *g8, uint8_t *b8)
{
    uint8_t r5 = (c565 >> 11) & 0x1F;
    uint8_t g6 = (c565 >> 5) & 0x3F;
    uint8_t b5 = (c565 >> 0) & 0x1F;
    *r8 = (uint8_t)((r5 * 255 + 15) / 31);
    *g8 = (uint8_t)((g6 * 255 + 31) / 63);
    *b8 = (uint8_t)((b5 * 255 + 15) / 31);
}

// ----------------------
// Simple drawing helper
// ----------------------
static void draw_color_bars(void)
{
	// DMA-capable buffer for 18bpp (3 bytes/pixel)
	uint8_t *line_buf = (uint8_t *)heap_caps_malloc(LCD_H_RES * DRAW_LINES * 3, MALLOC_CAP_DMA);
	if (!line_buf) {
		ESP_LOGE(TAG, "Failed to allocate line buffer");
		return;
	}

	// Create 6 horizontal color bars across the screen height
	const uint16_t colors[6] = {
		0xF800, // Red
		0x07E0, // Green
		0x001F, // Blue
		0xFFE0, // Yellow
		0xF81F, // Magenta
		0x07FF  // Cyan
	};

	for (int y = 0; y < LCD_V_RES; y += DRAW_LINES) {
		int lines = (y + DRAW_LINES <= LCD_V_RES) ? DRAW_LINES : (LCD_V_RES - y);

		// Choose color based on vertical region
		int region = (y * 6) / LCD_V_RES;
		uint16_t color = colors[region];
		uint8_t r8, g8, b8;
		rgb565_to_rgb888(color, &r8, &g8, &b8);
		for (int i = 0; i < LCD_H_RES * lines; ++i) {
			int idx = i * 3;
			line_buf[idx + 0] = r8;
			line_buf[idx + 1] = g8;
			line_buf[idx + 2] = b8;
		}

		// Draw chunk
		ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_H_RES, y + lines, line_buf));
	}

	heap_caps_free(line_buf);
}

// ----------------------
// Display task
// ----------------------
static void display_task(void *arg)
{
	lcd_init();

	// Fill screen with solid white first as a simple test
	ESP_LOGI(TAG, "Drawing solid WHITE test pattern...");
	uint8_t *white_buf = (uint8_t *)heap_caps_malloc(LCD_H_RES * 10 * 3, MALLOC_CAP_DMA);
	if (white_buf) {
		memset(white_buf, 0xFF, LCD_H_RES * 10 * 3); // All white (RGB 255,255,255)
		for (int y = 0; y < LCD_V_RES; y += 10) {
			int lines = (y + 10 <= LCD_V_RES) ? 10 : (LCD_V_RES - y);
			ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_H_RES, y + lines, white_buf));
		}
		heap_caps_free(white_buf);
		ESP_LOGI(TAG, "White fill complete - screen should be bright white");
	}
	vTaskDelay(pdMS_TO_TICKS(3000)); // Wait 3 seconds

	while (1) {
		draw_color_bars();
		vTaskDelay(pdMS_TO_TICKS(1500));

		// Simple gradient demo (convert to 24-bit RGB for 18bpp panel)
		uint8_t *buf = (uint8_t *)heap_caps_malloc(LCD_H_RES * DRAW_LINES * 3, MALLOC_CAP_DMA);
		if (!buf) {
			vTaskDelay(pdMS_TO_TICKS(2000));
			continue;
		}
		for (int y = 0; y < LCD_V_RES; y += DRAW_LINES) {
			int lines = (y + DRAW_LINES <= LCD_V_RES) ? DRAW_LINES : (LCD_V_RES - y);
			for (int row = 0; row < lines; ++row) {
				int yy = y + row;
				for (int x = 0; x < LCD_H_RES; ++x) {
					uint8_t r5 = (x * 31) / (LCD_H_RES - 1);  // 5-bit red
					uint8_t g6 = (yy * 63) / (LCD_V_RES - 1);  // 6-bit green
					uint8_t b5 = ((x + yy) * 31) / (LCD_H_RES + LCD_V_RES - 2); // 5-bit blue
					uint8_t r8 = (uint8_t)((r5 * 255 + 15) / 31);
					uint8_t g8 = (uint8_t)((g6 * 255 + 31) / 63);
					uint8_t b8 = (uint8_t)((b5 * 255 + 15) / 31);
					int idx = (row * LCD_H_RES + x) * 3;
					buf[idx + 0] = r8;
					buf[idx + 1] = g8;
					buf[idx + 2] = b8;
				}
			}
			ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_H_RES, y + lines, buf));
		}
		heap_caps_free(buf);
		vTaskDelay(pdMS_TO_TICKS(1500));
	}
}

// ----------------------
// Touch: XPT2046 basic reader
// ----------------------
static esp_err_t touch_init(void)
{
	// IRQ pin as input pull-up
	gpio_config_t irq_io = {
		.pin_bit_mask = 1ULL << TOUCH_PIN_IRQ,
		.mode = GPIO_MODE_INPUT,
		.pull_up_en = GPIO_PULLUP_ENABLE,
		.pull_down_en = GPIO_PULLDOWN_DISABLE,
		.intr_type = GPIO_INTR_DISABLE,
	};
	ESP_ERROR_CHECK(gpio_config(&irq_io));

	// SPI bus for touch (can be same as LCD if wired so)
	spi_bus_config_t buscfg = {
		.mosi_io_num = TOUCH_PIN_MOSI,
		.miso_io_num = TOUCH_PIN_MISO,
		.sclk_io_num = TOUCH_PIN_SCK,
		.quadwp_io_num = -1,
		.quadhd_io_num = -1,
		.max_transfer_sz = 3, // 3 bytes per transaction
		.flags = SPICOMMON_BUSFLAG_MASTER
	};

	esp_err_t err = spi_bus_initialize(TOUCH_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
	if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) { // INVALID_STATE if already initialized (e.g., sharing bus)
		return err;
	}

	spi_device_interface_config_t devcfg = {
		.mode = 0,
		.clock_speed_hz = TOUCH_SPI_CLK_HZ,
		.spics_io_num = TOUCH_PIN_CS,
		.queue_size = 1,
		.flags = 0,
	};
	return spi_bus_add_device(TOUCH_SPI_HOST, &devcfg, &s_touch_dev);
}

static uint16_t xpt2046_read_channel(uint8_t cmd)
{
	// Transaction: send cmd, read 12-bit result across next 2 bytes
	uint8_t tx[3] = {cmd, 0x00, 0x00};
	uint8_t rx[3] = {0};
	spi_transaction_t t = {
		.length = 8 * sizeof(tx),
		.tx_buffer = tx,
		.rxlength = 8 * sizeof(rx),
		.rx_buffer = rx,
	};
	esp_err_t err = spi_device_transmit(s_touch_dev, &t);
	if (err != ESP_OK) return 0;
	// 12-bit data is left-aligned in rx[1:2]; shift to 12-bit right-aligned
	uint16_t val = ((uint16_t)rx[1] << 8) | rx[2];
	val >>= 3;
	return val & 0x0FFF;
}

static void touch_task(void *arg)
{
	if (touch_init() != ESP_OK) {
		ESP_LOGE(TAG, "Touch init failed");
		vTaskDelete(NULL);
		return;
	}

	// XPT2046 command bytes (12-bit, differential mode)
	const uint8_t CMD_X = 0xD0; // 1101 0000: Start(1) + A2..A0(101=X) + 12-bit + differential
	const uint8_t CMD_Y = 0x90; // 1001 0000: A2..A0(001=Y)

	while (1) {
		int irq = gpio_get_level(TOUCH_PIN_IRQ);
		if (irq == 0) { // touched
			// Read several samples and average
			const int samples = 5;
			uint32_t sum_x = 0, sum_y = 0;
			for (int i = 0; i < samples; ++i) {
				uint16_t x = xpt2046_read_channel(CMD_X);
				uint16_t y = xpt2046_read_channel(CMD_Y);
				sum_x += x;
				sum_y += y;
			}
			uint16_t avg_x = sum_x / samples;
			uint16_t avg_y = sum_y / samples;
			ESP_LOGI(TAG, "Touch raw: X=%u Y=%u (IRQ=0)", avg_x, avg_y);
		}
		vTaskDelay(pdMS_TO_TICKS(20));
	}
}

void app_main(void)
{
	// Create tasks
	xTaskCreate(display_task, "display_task", 4096, NULL, 5, NULL);
	xTaskCreate(touch_task, "touch_task", 4096, NULL, 4, NULL);
}

#include "jarvis_board.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "jarvis_board";

#define JARVIS_LCD_H_RES 466
#define JARVIS_LCD_V_RES 466
#define JARVIS_LCD_BITS_PER_PIXEL 16
#define JARVIS_LCD_SPI_HOST SPI2_HOST
#define JARVIS_LCD_CS GPIO_NUM_12
#define JARVIS_LCD_PCLK GPIO_NUM_38
#define JARVIS_LCD_DATA0 GPIO_NUM_4
#define JARVIS_LCD_DATA1 GPIO_NUM_5
#define JARVIS_LCD_DATA2 GPIO_NUM_6
#define JARVIS_LCD_DATA3 GPIO_NUM_7
#define JARVIS_LCD_TE    GPIO_NUM_13
/* Panel reset differs by board revision: the 1.75C freed GPIO1 by dropping the
 * SD slot and moved LCD RST there (original 1.75: GPIO39). Selected board comes
 * from the esp_board_manager-generated CONFIG_ESP_BOARD_* symbol. */
#if defined(CONFIG_ESP_BOARD_ESP32S3_TOUCH_AMOLED_1_75C)
#define JARVIS_LCD_RST GPIO_NUM_1
#else
#define JARVIS_LCD_RST GPIO_NUM_39
#endif
#define JARVIS_LCD_TRANS_QUEUE_DEPTH 10

static const co5300_lcd_init_cmd_t s_lcd_init_cmds[] = {
    {0xFE, (uint8_t[]){0x20}, 1, 0},
    {0x19, (uint8_t[]){0x10}, 1, 0},
    {0x1C, (uint8_t[]){0xA0}, 1, 0},

    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0x00}, 1, 0}, /* dark before init's DISPON */
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x06, 0x01, 0xD7}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xD1}, 4, 0},
    /* CO5300 sleep-out booster settling; reset timing remains vendor-owned. */
    {0x11, NULL, 0, 120},
    {0x29, NULL, 0, 0},
};

static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock;
static bool s_display_ready;
static jarvis_board_display_t s_display;

esp_err_t jarvis_board_display_set_sleep(bool sleep)
{
    if (!s_display_ready || !s_display.io) {
        return ESP_ERR_INVALID_STATE;
    }
    const unsigned opcode = sleep ? 0x10u : 0x11u;
    return esp_lcd_panel_io_tx_param(s_display.io,
                                    (0x02u << 24) | (opcode << 8), NULL, 0);
}

static SemaphoreHandle_t jarvis_board_lock(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    }
    return s_lock;
}

esp_err_t jarvis_board_set_brightness(uint8_t percent)
{
    if (!s_display_ready || s_display.panel == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (percent > 100) {
        percent = 100;
    }
    return esp_lcd_panel_co5300_set_brightness(s_display.panel, percent);
}

/* Gfx-owner only: CO5300 High-Brightness Mode (datasheet 7.5.46/7.5.49).
 * 0x63 WRHBMDISBV sets peak HBM DBV (0xFF); 0x66 HBMCTL bit 1 (0x02) enables
 * HBM, 0x00 disables it (caller restores normal 0x51 brightness after off). */
esp_err_t jarvis_board_set_hbm(bool on)
{
    if (!s_display_ready || s_display.io == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (on) {
        const uint8_t dbv = 0xFFu;
        esp_err_t err = esp_lcd_panel_io_tx_param(
            s_display.io, (0x02u << 24) | (0x63u << 8), &dbv, 1);
        if (err != ESP_OK) {
            return err;
        }
        const uint8_t ctl = 0x02u;
        return esp_lcd_panel_io_tx_param(
            s_display.io, (0x02u << 24) | (0x66u << 8), &ctl, 1);
    }
    const uint8_t ctl = 0x00u;
    return esp_lcd_panel_io_tx_param(
        s_display.io, (0x02u << 24) | (0x66u << 8), &ctl, 1);
}

static StaticSemaphore_t s_te_sem_buf;
static SemaphoreHandle_t s_te_sem;
static volatile bool     s_te_ready;

/* The display always owns GPIO13. The probe never drains the display's
 * semaphore, replaces its ISR or holds a caller's pointer in IRQ context. */
static portMUX_TYPE s_te_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_te_sampling;
static jarvis_board_te_sample_t s_te_sample;
static uint32_t s_te_last_us;

static void IRAM_ATTR lcd_te_isr(void *arg)
{
    (void)arg;
    BaseType_t woken = pdFALSE;
    if (s_te_sem != NULL) {
        (void)xSemaphoreGiveFromISR(s_te_sem, &woken);
    }
    portENTER_CRITICAL_ISR(&s_te_lock);
    if (s_te_sampling) {
        const uint32_t now = (uint32_t)esp_timer_get_time();
        if (s_te_sample.edges != 0) {
            const uint32_t period = now - s_te_last_us;
            s_te_sample.span_us += period;
            if (!s_te_sample.period_us_min || period < s_te_sample.period_us_min) {
                s_te_sample.period_us_min = period;
            }
            if (period > s_te_sample.period_us_max) {
                s_te_sample.period_us_max = period;
            }
        }
        s_te_last_us = now;
        ++s_te_sample.edges;
    }
    portEXIT_CRITICAL_ISR(&s_te_lock);
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

bool jarvis_board_te_measure(uint32_t window_ms, jarvis_board_te_sample_t *out)
{
    if (!s_te_ready || !out || !window_ms || window_ms > 1000U) {
        return false;
    }
    portENTER_CRITICAL(&s_te_lock);
    if (s_te_sampling) {
        portEXIT_CRITICAL(&s_te_lock);
        return false;
    }
    s_te_sample = (jarvis_board_te_sample_t){0};
    s_te_sampling = true;
    portEXIT_CRITICAL(&s_te_lock);
    vTaskDelay((window_ms * configTICK_RATE_HZ + 999U) / 1000U);
    portENTER_CRITICAL(&s_te_lock);
    s_te_sampling = false;
    *out = s_te_sample;
    portEXIT_CRITICAL(&s_te_lock);
    return true;
}

static void jarvis_board_te_init(void)
{
    if (s_te_ready) {
        return;
    }
    if (s_te_sem == NULL) {
        s_te_sem = xSemaphoreCreateBinaryStatic(&s_te_sem_buf);
    }
    if (s_te_sem == NULL) {
        return;
    }
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << JARVIS_LCD_TE,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    if (gpio_config(&cfg) != ESP_OK) {
        ESP_LOGW(TAG, "LCD_TE GPIO%d config failed; tear-free sync disabled",
                 (int)JARVIS_LCD_TE);
        return;
    }
    esp_err_t isr_err = gpio_isr_handler_add(JARVIS_LCD_TE, lcd_te_isr, NULL);
    if (isr_err == ESP_ERR_INVALID_STATE) {
        const esp_err_t svc = gpio_install_isr_service(0);
        if (svc != ESP_OK && svc != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "LCD_TE ISR service unavailable (%s); sync disabled",
                     esp_err_to_name(svc));
            return;
        }
        isr_err = gpio_isr_handler_add(JARVIS_LCD_TE, lcd_te_isr, NULL);
    }
    if (isr_err != ESP_OK) {
        ESP_LOGW(TAG, "LCD_TE ISR add failed (%s); sync disabled",
                 esp_err_to_name(isr_err));
        return;
    }
    s_te_ready = true;
    ESP_LOGI(TAG, "LCD_TE V-blank sync armed on GPIO%d (rising edge)",
             (int)JARVIS_LCD_TE);
}

bool jarvis_board_te_enabled(void)
{
    return s_te_ready;
}

bool jarvis_board_te_wait(uint32_t timeout_ms)
{
    if (!s_te_ready || s_te_sem == NULL) {
        return false;
    }
    /* Drain any stale edge that arrived while compositing the previous frame,
     * then wait (bounded) for the next fresh rising V-blank edge. */
    (void)xSemaphoreTake(s_te_sem, 0);
    /* A tick can end immediately. At 100 Hz, truncating the 18 ms budget
     * to one tick gives 0..10 ms to catch a 16.7 ms pulse. Round up and
     * reserve the partial tick. A fresh edge still wakes us immediately. */
    const uint64_t ticks = ((uint64_t)timeout_ms * configTICK_RATE_HZ + 999U) / 1000U + 1U;
    const TickType_t bounded = ticks < portMAX_DELAY ? (TickType_t)ticks : portMAX_DELAY - 1U;
    return xSemaphoreTake(s_te_sem, bounded) == pdTRUE;
}

esp_err_t jarvis_board_display_get(jarvis_board_display_t *out_display)
{
    ESP_RETURN_ON_FALSE(out_display, ESP_ERR_INVALID_ARG, TAG, "out_display is NULL");

    if (s_display_ready) {
        *out_display = s_display;
        return ESP_OK;
    }

    SemaphoreHandle_t lock = jarvis_board_lock();
    ESP_RETURN_ON_FALSE(lock, ESP_ERR_NO_MEM, TAG, "display lock alloc failed");
    xSemaphoreTake(lock, portMAX_DELAY);

    esp_err_t ret = ESP_OK;
    if (!s_display_ready) {
        esp_lcd_panel_handle_t panel = NULL;
        esp_lcd_panel_io_handle_t io = NULL;
        bool bus_initialized = false;

        const spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
            JARVIS_LCD_PCLK,
            JARVIS_LCD_DATA0,
            JARVIS_LCD_DATA1,
            JARVIS_LCD_DATA2,
            JARVIS_LCD_DATA3,
            JARVIS_LCD_H_RES * JARVIS_LCD_V_RES * JARVIS_LCD_BITS_PER_PIXEL / 8);
        ESP_LOGI(TAG, "Initialize SPI bus for CO5300 QSPI display");
        ESP_GOTO_ON_ERROR(spi_bus_initialize(JARVIS_LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO),
                          fail_display, TAG, "spi_bus_initialize failed");
        bus_initialized = true;

        esp_lcd_panel_io_spi_config_t io_config = CO5300_PANEL_IO_QSPI_CONFIG(JARVIS_LCD_CS, NULL, NULL);
        io_config.trans_queue_depth = JARVIS_LCD_TRANS_QUEUE_DEPTH;
        ESP_GOTO_ON_ERROR(
            esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)JARVIS_LCD_SPI_HOST,
                                     &io_config, &io),
            fail_display, TAG, "esp_lcd_new_panel_io_spi failed");

        co5300_vendor_config_t vendor_config = {
            .init_cmds = s_lcd_init_cmds,
            .init_cmds_size = sizeof(s_lcd_init_cmds) / sizeof(s_lcd_init_cmds[0]),
            .flags = {
                .use_qspi_interface = 1,
            },
        };
        const esp_lcd_panel_dev_config_t panel_config = {
            .reset_gpio_num = JARVIS_LCD_RST,
            .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
            .bits_per_pixel = JARVIS_LCD_BITS_PER_PIXEL,
            .vendor_config = &vendor_config,
        };
        ESP_GOTO_ON_ERROR(esp_lcd_new_panel_co5300(io, &panel_config, &panel),
                          fail_display, TAG, "esp_lcd_new_panel_co5300 failed");
        ESP_GOTO_ON_FALSE(panel && io, ESP_ERR_INVALID_STATE, fail_display, TAG,
                          "CO5300 display returned NULL handles");
        ESP_GOTO_ON_ERROR(esp_lcd_panel_set_gap(panel, 0x06, 0), fail_display, TAG,
                          "esp_lcd_panel_set_gap failed");
        ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(panel), fail_display, TAG,
                          "esp_lcd_panel_reset failed");
        ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), fail_display, TAG,
                          "esp_lcd_panel_init failed");
        ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), fail_display, TAG,
                          "esp_lcd_panel_disp_on failed");
        /* The display owner applies its seeded app cap before the first DMA.
         * Keep retained/undefined bootstrap pixels dark until that handoff. */
        ESP_GOTO_ON_ERROR(esp_lcd_panel_co5300_set_brightness(panel, 0), fail_display, TAG,
                          "esp_lcd_panel_co5300_set_brightness failed");

        jarvis_board_display_t display = {
            .panel = panel,
            .io = io,
            .width = JARVIS_LCD_H_RES,
            .height = JARVIS_LCD_V_RES,
            .swap_color_bytes = true,
        };
        memcpy(&s_display, &display, sizeof(s_display));
        s_display_ready = true;
        jarvis_board_te_init();
        ESP_LOGI(TAG, "CO5300 QSPI display ready: %ux%u panel=%p io=%p",
                 (unsigned)s_display.width, (unsigned)s_display.height,
                 (void *)s_display.panel, (void *)s_display.io);

fail_display:
        if (ret != ESP_OK && !s_display_ready) {
            if (panel) {
                (void)esp_lcd_panel_del(panel);
            }
            if (io) {
                (void)esp_lcd_panel_io_del(io);
            }
            if (bus_initialized) {
                (void)spi_bus_free(JARVIS_LCD_SPI_HOST);
            }
        }
    }

    if (ret == ESP_OK) {
        *out_display = s_display;
    }

    xSemaphoreGive(lock);
    return ret;
}

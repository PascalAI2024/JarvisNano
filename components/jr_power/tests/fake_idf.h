/* SPDX-License-Identifier: Apache-2.0
 * The few ESP-IDF names jr_power.c uses, for the host bring-up test.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_TIMEOUT 0x107
const char *esp_err_to_name(esp_err_t err);

void fake_log(char level, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
#define ESP_LOGE(tag, ...) ((void)(tag), fake_log('E', __VA_ARGS__))
#define ESP_LOGW(tag, ...) ((void)(tag), fake_log('W', __VA_ARGS__))
#define ESP_LOGI(tag, ...) ((void)(tag), fake_log('I', __VA_ARGS__))

typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
#define I2C_ADDR_BIT_LEN_7 0
typedef struct {
    int dev_addr_length;
    uint16_t device_address;
    uint32_t scl_speed_hz;
} i2c_device_config_t;
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus,
                                    const i2c_device_config_t *cfg,
                                    i2c_master_dev_handle_t *out);
esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address,
                           int timeout_ms);
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *tx,
                              size_t tx_len, int timeout_ms);
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev,
                                      const uint8_t *tx, size_t tx_len,
                                      uint8_t *rx, size_t rx_len,
                                      int timeout_ms);
esp_err_t esp_board_manager_get_periph_handle(const char *name, void **out);

int64_t esp_timer_get_time(void);

#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
void *heap_caps_malloc(size_t size, int caps);

typedef int BaseType_t;
typedef void *TaskHandle_t;
typedef void *SemaphoreHandle_t;
typedef int StaticSemaphore_t;
#define pdPASS 1
#define pdFAIL 0
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buffer);
int xSemaphoreTake(SemaphoreHandle_t lock, int ticks);
int xSemaphoreGive(SemaphoreHandle_t lock);
BaseType_t xTaskCreate(void (*fn)(void *), const char *name, int stack,
                       void *arg, int priority, TaskHandle_t *out);
void vTaskDelay(int ticks);
void vTaskDelete(TaskHandle_t task);
void vTaskDeleteWithCaps(TaskHandle_t task);

#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compile the whole production jr_power.c against a fake AXP2101.

--source runs another copy of the driver (an older one builds too).
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

# Just enough ESP-IDF for jr_power.c. Every stub header pulls in one file.
PORTS = r"""
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_TIMEOUT 0x107
const char *esp_err_to_name(esp_err_t e);
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
#define I2C_ADDR_BIT_LEN_7 0
typedef struct { int dev_addr_length; uint16_t device_address; uint32_t scl_speed_hz; } i2c_device_config_t;
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t, const uint8_t *, size_t, uint8_t *, size_t, int);
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t, const uint8_t *, size_t, int);
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t, const i2c_device_config_t *, i2c_master_dev_handle_t *);
esp_err_t esp_board_manager_get_periph_handle(const char *, void **);
void fake_log(char, const char *, const char *, ...) __attribute__((format(printf, 3, 4)));
#define ESP_LOGE(tag, ...) fake_log('E', tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) fake_log('W', tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) fake_log('I', tag, __VA_ARGS__)
int64_t esp_timer_get_time(void);
#define MALLOC_CAP_SPIRAM 1u
#define MALLOC_CAP_8BIT 2u
void *heap_caps_malloc(size_t, unsigned);
typedef int BaseType_t;
typedef uint32_t TickType_t;
typedef void *TaskHandle_t;
typedef void *SemaphoreHandle_t;
typedef int StaticSemaphore_t;
#define pdTRUE 1
#define pdPASS 1
#define pdFAIL 0
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *);
int xSemaphoreTake(SemaphoreHandle_t, TickType_t);
int xSemaphoreGive(SemaphoreHandle_t);
BaseType_t xTaskCreate(void (*)(void *), const char *, unsigned, void *, unsigned, TaskHandle_t *);
void vTaskDelay(TickType_t);
void vTaskDelete(TaskHandle_t);
void vTaskDeleteWithCaps(TaskHandle_t);
"""
HEADERS = ("esp_err.h", "driver/i2c_master.h", "esp_board_manager.h", "esp_log.h",
           "esp_timer.h", "esp_heap_caps.h", "freertos/FreeRTOS.h",
           "freertos/idf_additions.h", "freertos/semphr.h", "freertos/task.h")
LENGTHS = {"a": 13, "b": 9, "c": 14}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    component = root / "components/jr_power"
    source = (args.source or component / "src/jr_power.c").resolve()
    compiler = shutil.which("cc") or shutil.which("gcc")
    if not compiler:
        raise RuntimeError("no C compiler; use scripts/host-tests.sh Docker fallback")
    runs = [("present", w, 0) for w in "abc"] + [("missing", "a", 0), ("later", "a", 0)]
    runs += [(kind, w, n) for kind in ("halfway", "glitch") for w in "abc"
             for n in range(1, LENGTHS[w] + 1)]
    with tempfile.TemporaryDirectory(prefix="jr-power-") as scratch:
        path = Path(scratch)
        (path / "ports.h").write_text(PORTS)
        for header in HEADERS:
            (path / header).parent.mkdir(parents=True, exist_ok=True)
            (path / header).write_text('#include "ports.h"\n')
        template = Path(__file__).with_suffix(".c.in").read_text()
        (path / "test.c").write_text(
            template.replace("__PRODUCTION_SOURCE__", source.as_posix()))
        binary = path / "test"
        command = [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", str(path / "test.c"),
                   str(component / "src/charge.c"), "-I", str(path),
                   "-I", str(component / "include"),
                   "-I", str(root / "components/jr_probe/include"), "-o", str(binary)]
        if "jr_power_unavailable" not in source.read_text():
            command.append("-DNO_UNAVAILABLE")
        subprocess.run(command, check=True)
        checks = failures = 0
        for kind, which, n in runs:
            done = subprocess.run([str(binary), kind, which, str(n)],
                                  capture_output=True, text=True, timeout=30)
            total = re.search(r"^checks=(\d+) failures=(\d+)$", done.stdout, re.M)
            if not total:
                print(f"FAIL {kind} {which} {n}: crashed rc={done.returncode}\n{done.stderr}")
                failures += 1
                continue
            checks += int(total[1])
            failures += int(total[2])
            for line in done.stdout.splitlines():
                if line.startswith("FAIL "):
                    print(line)
    if failures:
        print(f"{failures} failure(s) of {checks} checks")
        return 1
    print(f"power bring up passed ({checks} checks)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

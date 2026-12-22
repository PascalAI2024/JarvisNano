# SPDX-License-Identifier: Apache-2.0
idf_component_register(
    SRCS "src/jr_ble.c"
    INCLUDE_DIRS "include"
    REQUIRES jr_core
    PRIV_REQUIRES bt esp_hw_support esp_timer
)

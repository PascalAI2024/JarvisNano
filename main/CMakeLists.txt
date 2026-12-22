# main — L6 App Orchestration / Composition Root.
#
# The ONLY component that "new"s concretes and injects them into the pure core.
# It depends on the core (jr_core), the port vocabulary (jr_ports), the pure math
# (jr_dsp), the L0 HAL (jr_hal), the network/config adapter (jr_net), the L1
# audio pipeline (jr_audio), and the L2 Gemini transport (jr_transport). It owns
# NVS, esp_timer, and the diag esp_http_server. This is the composition root —
# it sits at the top of the dependency graph; nothing depends on it.
idf_component_register(
    SRCS "main.c" "http_routes.c" "power.c" "device_tools.c" "voice_navigation.c" "phone.c"
         "security_demo.c" "security_demo_wifi.c"
    INCLUDE_DIRS "."
    REQUIRES
        jr_ble
        jr_ports
        jr_core
        jr_dsp
        jr_hal
        jr_net
        jr_audio
        jr_tools
        jr_transport
        jr_display
        jr_imu
        jr_power
        jr_probe
        jr_rtc
        jr_wake
        nvs_flash
        app_update
        espcoredump
        esp_system
        esp_partition
        esp_timer
        esp_http_server
        json
        esp_driver_gpio
        esp_driver_tsens
    PRIV_REQUIRES
        bootloader_support
        esp_event
        esp_netif
        esp_wifi
        lwip
    EMBED_TXTFILES
        "diagnostics.html"
)

# IDF's stock DHCP server calls the hook without changing its decision.
idf_component_get_property(jr_lwip lwip COMPONENT_LIB)
target_compile_definitions(${jr_lwip} PRIVATE
    ESP_IDF_LWIP_HOOK_FILENAME="${CMAKE_CURRENT_SOURCE_DIR}/security_demo_lwip_hooks.h")

if(CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_core_dump_write")
endif()

idf_component_register(SRCS "uplink.c" "uplink_esp_at.c"
                    INCLUDE_DIRS "include"
                    REQUIRES esp_common
                    PRIV_REQUIRES app_diagnostics esp_driver_gpio esp_driver_uart esp_timer)

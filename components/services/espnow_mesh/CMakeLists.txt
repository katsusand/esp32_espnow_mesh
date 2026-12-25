# Reached only when APP_ESPNOW_MESH=1: MINIMAL_BUILD leaves out components
# nobody requires, and the composition requires this one only in that build.
idf_component_register(SRCS "espnow_mesh.c" "espnow_mesh_core.c"
                    INCLUDE_DIRS "include"
                    REQUIRES esp_common
                    PRIV_REQUIRES app_diagnostics esp_event esp_hw_support esp_timer esp_wifi mbedtls nvs_flash nvs_schema)

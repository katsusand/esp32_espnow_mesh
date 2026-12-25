idf_component_register(SRCS "mesh_time.c" "mesh_time_core.c"
                    INCLUDE_DIRS "include"
                    REQUIRES esp_common espnow_mesh
                    PRIV_REQUIRES error_log_store esp_timer time_sync)

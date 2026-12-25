idf_component_register(SRCS "cyd_mesh_app.c" "cyd_mesh_view.c"
                    INCLUDE_DIRS "include"
                    REQUIRES app_shell
                    PRIV_REQUIRES app_registry cyd_display cyd_input cyd_ui esp_timer espnow_mesh uplink)

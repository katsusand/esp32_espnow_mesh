#ifndef CYD_MESH_APP_H
#define CYD_MESH_APP_H

#include "app_shell.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The mesh screen: which units are reachable and how well, a test message to
 * one or all of them, and the gateway role of this unit.
 */
const app_shell_app_t *cyd_mesh_app_get_app(void);

/* Registers the app and its test port. Call from the composition. */
esp_err_t cyd_mesh_app_register(void);

#ifdef __cplusplus
}
#endif

#endif

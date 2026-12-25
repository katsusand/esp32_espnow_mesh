#ifndef MESH_TIME_H
#define MESH_TIME_H

/*
 * One clock for the whole site. See docs/mesh_time.md.
 *
 * English contract: a time source (NTP, GPS, RTC, ...) on any unit calls
 * mesh_time_report() and never settimeofday(). This component sets the system
 * clock of this unit and of every other unit, and picks one source when there
 * are several. It knows nothing about how a source works.
 */

#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "esp_err.h"
#include "espnow_mesh.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Higher wins. The values go over the air: do not renumber. */
typedef enum {
    MESH_TIME_QUALITY_NONE = 0,
    MESH_TIME_QUALITY_KEPT = 1,      /* a clock that only runs on and may have drifted: RTC */
    MESH_TIME_QUALITY_REFERENCE = 2, /* just compared with the true time: NTP, GPS */
} mesh_time_quality_t;

typedef struct {
    bool synced;                 /* set at least once since boot */
    bool from_mesh;              /* the last setting came from `source`, not from this unit */
    espnow_mesh_addr_t source;   /* valid when from_mesh */
    mesh_time_quality_t quality; /* of the last setting */
    time_t last_sync_at;
} mesh_time_status_t;

/* Call after espnow_mesh_start(). Without a running mesh it still serves this unit's own clock. */
esp_err_t mesh_time_start(void);

/*
 * The time now, UTC in microseconds since 1970, right to within +-tolerance_ms.
 * The clock is left alone while it agrees within that, so a source that only
 * knows whole seconds does not make it jump at every report.
 *
 * Report at least every 12 hours: a REFERENCE not repeated for 24 hours counts
 * as KEPT. Any task, not an ISR.
 *
 * ESP_ERR_INVALID_ARG: before 2024 or after 2099, so a source that has not
 * found the time yet is refused. ESP_OK although a better source on another
 * unit is in charge and the clock was not touched: see the status.
 */
esp_err_t mesh_time_report(mesh_time_quality_t quality, int64_t unix_us, uint32_t tolerance_ms);

void mesh_time_get_status(mesh_time_status_t *status);

#ifdef __cplusplus
}
#endif

#endif

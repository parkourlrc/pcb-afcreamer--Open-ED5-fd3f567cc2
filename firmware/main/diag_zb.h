/*
 * Diagnostics over Zigbee.
 *
 * The flight recorder in diag.[ch] is only readable over USB, which means only
 * readable when the board is out of the handset -- exactly when you no longer
 * need it. This publishes the handful of fields that actually matter for
 * knowing the board is healthy *before* it lets you down.
 *
 * Each value is a standard Analog Input cluster (0x000c) on its own endpoint,
 * because the 2.x API has no diagnostics cluster and no way to add arbitrary
 * attributes to an existing one. zigbee2mqtt maps them to numeric sensors, and
 * the converter marks them `diagnostic` so Home Assistant files them under the
 * device's Diagnostic section rather than beside the door controls.
 */

#pragma once

#include "esp_err.h"

#include "ezbee/zcl/zcl_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Build the five diagnostics endpoints. Call while assembling the device
 * descriptor, before registering it; each returned descriptor must be added.
 */
esp_err_t diag_zb_add_endpoints(ezb_af_device_desc_t dev_desc);

/*
 * Start publishing. Safe to call on every join -- it arms once.
 * Reports immediately, then every DIAG_REPORT_INTERVAL_MS.
 */
void diag_zb_start_reporting(void);

#ifdef __cplusplus
}
#endif

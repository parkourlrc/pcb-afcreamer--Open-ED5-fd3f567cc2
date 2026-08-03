/*
 * Wall-clock time, learned from the Zigbee network.
 *
 * The board has no RTC and no internet. Everything it records is therefore
 * relative to boot: "brownout 3 boots ago", "joined at 1 s uptime". That is
 * enough to see *what* happened and useless for seeing *when* -- which matters
 * on a device whose whole diagnostic story is a flight recorder, and which was
 * debugged for a whole night by correlating its counters against timestamps
 * that only existed in the coordinator's log.
 *
 * The ZCL Time cluster fixes that without adding hardware. The coordinator is a
 * Time server -- zigbee-herdsman answers Read Attributes on genTime out of a
 * real time service, advertising timeStatus 0b1101 (Master, Superseding) -- so
 * the device simply reads Time and LocalTime from it and sets its clock. Once
 * that lands the rest of the firmware can just use time().
 *
 * It reads rather than using the SDK's rank-based
 * ezb_zcl_time_server_synchronize_time(), which was tried first and put no
 * request on the air at all: zero genTime frames from this device, while
 * another node on the same network was successfully reading the coordinator's
 * clock every six hours. An explicit read is also what Espressif's own
 * documentation shows.
 *
 * Note the epoch: ZCL counts seconds from 2000-01-01, POSIX from 1970-01-01.
 * Mixing them silently puts every timestamp thirty years out.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Seconds between the POSIX epoch and the ZCL one (2000-01-01T00:00:00Z). */
#define ZBTIME_ZCL_EPOCH_OFFSET (946684800UL)

/*
 * Register the Time interface on an endpoint that carries a Time server
 * cluster. Call once, after the device descriptor is registered.
 */
void zbtime_register(uint8_t ep_id);

/*
 * Ask the coordinator for the time. Safe to call on every join: a failure
 * leaves the clock exactly as it was, and an unsynchronised clock is a normal
 * state rather than an error.
 */
void zbtime_sync(void);

/*
 * Feed a ZCL Read Attributes response in. Returns true if it was the Time
 * cluster and has been consumed, so the caller can fall through to its own
 * handling otherwise.
 */
bool zbtime_handle_read_rsp(const void *message);

/* True once the clock has been set from the network at least once. */
bool zbtime_is_synced(void);

/*
 * Format the current local time into buf, or "unsynced" if the network has
 * never told us. Always leaves buf a valid string.
 */
void zbtime_format_now(char *buf, size_t len);

/*
 * Format an absolute POSIX timestamp, or "unknown" for 0. Used for the stored
 * boot/join times in the flight recorder.
 */
void zbtime_format(time_t t, char *buf, size_t len);

#ifdef __cplusplus
}
#endif

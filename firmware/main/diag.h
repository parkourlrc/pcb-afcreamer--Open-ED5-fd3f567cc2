/*
 * Persistent diagnostics ("flight recorder") for the door entry controller.
 *
 * The board lives inside the ED5 handset. Opening it is easy, but no USB
 * console is attached while it is in service, so every log line is lost on
 * power-down. This module keeps a small record in the default `nvs` partition
 * so a board that misbehaves in situ can be brought back to a laptop and asked
 * what happened, rather than being watched live and never misbehaving.
 *
 * It deliberately uses the default `nvs` partition (24K at 0x9000), which the
 * application otherwise does not touch, so nothing here requires a partition
 * table change or a full reflash.
 *
 * Writes are rate limited (see DIAG_COMMIT_MIN_MS) and coalesced into a single
 * blob, so a normal session costs a handful of NVS writes.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* How many past reset reasons to keep. Newest lives at (boots - 1) % N. */
#define DIAG_RESET_HISTORY 8

/* Minimum gap between NVS commits unless a commit is forced. */
#define DIAG_COMMIT_MIN_MS (10 * 1000)

/*
 * Heartbeat: periodically refresh the stored uptime even when nothing else has
 * changed, so "how long did the previous session last" is answerable. Without
 * this an idle joined board never marks the record dirty, never commits, and
 * reports a session length of zero however long it actually ran.
 *
 * Two tiers, to keep flash wear sane. A board that dies does so early, so
 * resolution matters most in the first few minutes; after that a coarse tick is
 * enough. Roughly 300 writes/day at steady state.
 */
#define DIAG_HEARTBEAT_FAST_S       30
#define DIAG_HEARTBEAT_FAST_UNTIL_S (10 * 60)
#define DIAG_HEARTBEAT_SLOW_S       (5 * 60)

/*
 * Heartbeat interval while "quiet" (see diag_set_quiet). Deliberately coarse:
 * an NVS commit is a flash erase/write, and on this single-core part that
 * disables the instruction cache and stalls everything for tens of
 * milliseconds. Zigbee commissioning is timing sensitive, so during it the
 * flash is kept as still as possible — one write every few minutes, purely so a
 * board that never joins still records how long it ran.
 */
#define DIAG_HEARTBEAT_QUIET_S (5 * 60)

/* Sentinel for "no successful join has ever been recorded". */
#define DIAG_TX_NONE INT8_MIN

typedef struct {
    uint32_t magic;                              /* DIAG_MAGIC, guards stale layouts */
    uint32_t boots;                              /* resets of any kind, ever */
    uint32_t joins_ok;                           /* successful network steerings */
    uint32_t rejoins;                            /* successful rejoins of a known network */
    uint32_t joins_failed;                       /* failed steering attempts */
    uint32_t brownouts;                          /* resets attributed to brownout */
    uint32_t ladder_steps;                       /* TX power step-downs taken */
    uint32_t ladder_cycles;                      /* full passes down the TX ladder */
    uint32_t unjoined_restarts;                  /* consecutive self-restarts with no join */
    uint8_t  reset_reasons[DIAG_RESET_HISTORY];  /* esp_reset_reason_t ring */

    int8_t   tx_dbm_current;                     /* power in use right now */
    int8_t   tx_dbm_last_good;                   /* power that last achieved a join */
    uint8_t  tx_index;                           /* ladder index for the next attempt */
    uint8_t  last_bdb_status;                    /* last BDB commissioning status */

    uint16_t last_panid;                         /* network last joined */
    uint16_t last_short_addr;
    uint8_t  last_channel;

    uint8_t  gpio_door;                          /* last observed output/input levels */
    uint8_t  gpio_handset;
    uint8_t  gpio_call;
    uint32_t door_pulses;                        /* door release activations */
    uint32_t handset_ops;                        /* off-hook activations */
    uint32_t call_events;                        /* reported rings (after the hold) */

    /* Raw buzz waveform, measured at the pin. The entryphone buzz is pulsed,
     * and CALL_HOLD_MS has to span the OFF gap or every pulse becomes its own
     * ring. These let the board report the cadence directly instead of it
     * having to be inferred from Home Assistant's state history. */
    uint32_t call_pulses;                        /* individual pulses seen */
    uint16_t call_on_ms_last, call_on_ms_min, call_on_ms_max;
    uint16_t call_gap_ms_last, call_gap_ms_min, call_gap_ms_max;

    uint32_t last_uptime_s;                      /* uptime at the last commit */
    uint32_t joined_uptime_s;                    /* uptime when the join landed, 0 = never */

    /* Lowest ladder index (= highest TX power) the recovery climb is allowed to
     * reach. Learned: a brownout at index i sets this to i+1, so the rung that
     * actually failed is never retried. Without it the 24 h climb would raise
     * power, brown out, drop back, and repeat forever -- a daily reboot on any
     * marginal supply. Cleared by a genuine power-on, since that implies
     * someone changed something. 0 = no ceiling learned yet.
     *
     * NOTE: new fields go at the END. diag_init() accepts a stored record
     * shorter than the current struct and leaves the remainder at its
     * defaults, so adding one does not wipe the counters on an OTA. */
    uint8_t tx_ceiling_index;
} diag_record_t;

/*
 * Load the record, increment the boot counter and file this boot's reset
 * reason. Safe to call before the Zigbee stack starts; requires nvs_flash_init()
 * to have run already.
 */
esp_err_t diag_init(void);

/* Read-only view of the live record. Never NULL after diag_init(). */
const diag_record_t *diag_get(void);

/* Log the whole record. `why` labels the dump in the log line. */
void diag_dump(const char *why);

/*
 * Persist the record. Rate limited to DIAG_COMMIT_MIN_MS unless `force` is set;
 * always force before a deliberate restart.
 */
esp_err_t diag_commit(bool force);

/*
 * Quiet mode: suppress automatic (non-forced) commits, so no flash writes land
 * while the Zigbee stack is commissioning. Forced commits still go through.
 * On from boot; turned off once the device is actually on the network.
 */
void diag_set_quiet(bool quiet);
bool diag_is_quiet(void);

/*
 * Refresh the stored uptime if a heartbeat interval has elapsed. Call
 * periodically; it is a no-op between intervals.
 */
void diag_heartbeat(void);

/* Reset reason of the current boot, and a printable name for any reason. */
int         diag_boot_reset_reason(void);
const char *diag_reset_reason_name(int reason);

/* ---- mutators; all cheap, none of them touch flash on their own ---- */

void diag_note_join_ok(uint16_t panid, uint8_t channel, uint16_t short_addr, int8_t tx_dbm);
void diag_note_join_fail(uint8_t bdb_status);
void diag_note_rejoin(void);

/*
 * Count a self-restart taken because the device could not get onto the network.
 * Cleared by any successful join or rejoin. Drives the TX step-down escalation:
 * restarting at full power is tried first, and only repeated failure trades away
 * range.
 */
void diag_note_unjoined_restart(void);
void diag_clear_unjoined_restarts(void);
void diag_note_tx(int8_t dbm, uint8_t ladder_index);
void diag_note_gpio(int door, int handset, int call);
void diag_note_door_pulse(void);
void diag_note_handset(bool on);
void diag_note_call(bool active);

/*
 * One edge of the raw buzz waveform: `was_active` is true if the line was low
 * (buzzing) for `ms` before the edge, false if it was idle for `ms`.
 */
void diag_note_call_pulse(bool was_active, uint32_t ms);

/* TX power ladder position, persisted across the deliberate restarts. */
uint8_t diag_tx_index(void);

/* Lowest ladder index the recovery climb may reach; see tx_ceiling_index. */
uint8_t diag_tx_ceiling(void);
void    diag_set_tx_ceiling(uint8_t index);
void    diag_set_tx_index(uint8_t index);
void    diag_note_ladder_step(void);
void    diag_note_ladder_cycle(void);
void    diag_reset_ladder(void);

#ifdef __cplusplus
}
#endif

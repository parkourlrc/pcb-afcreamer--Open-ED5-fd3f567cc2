/*
 * Zigbee door entry controller (sleepy end device).
 *
 * Based on the esp-zigbee-sdk home_automation_devices and
 * sleepy_devices/light_sleep_end_device examples (esp-zigbee-lib 2.x).
 *
 * CONFIG_DOOR_ENTRY_SIM builds the same application logic without the Zigbee
 * stack so it can run in the prototype/ Wokwi project (no 802.15.4 radio
 * there); network reports become log lines.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "esp_idf_version.h"
#include "esp_mac.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "diag.h"
#if !CONFIG_DOOR_ENTRY_SIM
#include "diag_zb.h"
#include "ota.h"
#include "zbtime.h"
#endif

#ifdef CONFIG_PM_ENABLE
#include "esp_pm.h"
#include "esp_sleep.h"
#endif

#if !CONFIG_DOOR_ENTRY_SIM
#include "alarm_timer.h"
#include "esp_zigbee.h"
#include "ezbee/zha.h"
#include "ezbee/zcl/cluster/binary_input_desc.h"
#endif

#include "door_entry.h"

static const char *TAG = "DOOR_ENTRY";

static esp_timer_handle_t s_door_pulse_timer;
static esp_timer_handle_t s_fast_poll_restore_timer;
static esp_timer_handle_t s_diag_snapshot_timer;
static esp_timer_handle_t s_diag_heartbeat_timer;
static esp_timer_handle_t s_handset_guard_timer;
static TaskHandle_t       s_call_task;
static TaskHandle_t       s_button_task;
static TaskHandle_t       s_open_task;

/* Set while the open sequence is mid-flight, so a second "open" arriving during
 * it is ignored rather than interleaving two sets of contact changes. */
static volatile bool s_open_running;

/* Defined further down with the other Zigbee touchpoints, but needed above them
 * by the off-hook guard, which has to sync EP2 back to off after forcing it. */
static void zb_sync_onoff_attr(uint8_t ep_id, bool on);
static void zb_report_lock_state(bool unlocked);

/* Likewise: call_task triggers the open sequence on the SIM profile, and is
 * defined before open_task. */
static void open_sequence_request(void);

#if !CONFIG_DOOR_ENTRY_SIM
static esp_timer_handle_t s_tx_power_timer;
static bool               s_tx_power_set;
static int8_t             s_tx_power_applied;

/* TX power ladder. Only ever stepped down by a brownout; see the note above
 * tx_power_update() and apply_boot_ladder_policy(). */
static const int8_t s_tx_ladder[] = ZB_TX_POWER_LADDER;
static bool         s_joined;
static esp_timer_handle_t s_unjoined_restart_timer;

/* Consecutive failed joins at the current rung. See ZB_JOIN_FAILS_BEFORE_TX_STEP. */
static uint32_t s_join_fails_at_rung;

/* Defined with the rest of the ladder handling further down; needed by the
 * join-failure path above it. */
static uint8_t tx_ladder_len(void);

/* Last time anything at all arrived FROM the coordinator, as evidence the
 * return path still exists. See ZB_DOWNLINK_SILENCE_MS. */
static int64_t            s_last_downlink_us;
static esp_timer_handle_t s_downlink_watch_timer;

/* Periodic re-selection of the parent router. See ZB_PARENT_REVIEW_MS. */
static esp_timer_handle_t s_parent_review_timer;
static void parent_review_arm(uint32_t delay_ms);
#endif

#ifdef CONFIG_PM_ENABLE
static esp_pm_lock_handle_t s_door_pulse_pm_lock;
static bool                 s_door_pulse_pm_lock_taken;
static esp_pm_lock_handle_t s_handset_pm_lock;
static bool                 s_handset_pm_lock_taken;
#endif

/* ---------------------------------------------------------------- outputs */

static void door_pulse_pm_acquire(void)
{
#ifdef CONFIG_PM_ENABLE
    if (s_door_pulse_pm_lock && !s_door_pulse_pm_lock_taken) {
        esp_err_t err = esp_pm_lock_acquire(s_door_pulse_pm_lock);
        if (err == ESP_OK) {
            s_door_pulse_pm_lock_taken = true;
        } else {
            ESP_LOGW(TAG, "Failed to acquire door pulse PM lock: %s", esp_err_to_name(err));
        }
    }
#endif
}

static void door_pulse_pm_release(void)
{
#ifdef CONFIG_PM_ENABLE
    if (s_door_pulse_pm_lock && s_door_pulse_pm_lock_taken) {
        esp_err_t err = esp_pm_lock_release(s_door_pulse_pm_lock);
        if (err == ESP_OK) {
            s_door_pulse_pm_lock_taken = false;
        } else {
            ESP_LOGW(TAG, "Failed to release door pulse PM lock: %s", esp_err_to_name(err));
        }
    }
#endif
}

static void handset_pm_acquire(void)
{
#ifdef CONFIG_PM_ENABLE
    if (s_handset_pm_lock && !s_handset_pm_lock_taken) {
        esp_err_t err = esp_pm_lock_acquire(s_handset_pm_lock);
        if (err == ESP_OK) {
            s_handset_pm_lock_taken = true;
        } else {
            ESP_LOGW(TAG, "Failed to acquire handset PM lock: %s", esp_err_to_name(err));
        }
    }
#endif
}

static void handset_pm_release(void)
{
#ifdef CONFIG_PM_ENABLE
    if (s_handset_pm_lock && s_handset_pm_lock_taken) {
        esp_err_t err = esp_pm_lock_release(s_handset_pm_lock);
        if (err == ESP_OK) {
            s_handset_pm_lock_taken = false;
        } else {
            ESP_LOGW(TAG, "Failed to release handset PM lock: %s", esp_err_to_name(err));
        }
    }
#endif
}

/* Record the live level of all three signal GPIOs. Reads the pins back rather
 * than trusting the last value written, so a driver or wiring fault shows up. */
static void diag_snapshot_gpio(void)
{
    diag_note_gpio(gpio_get_level(DOOR_GPIO), gpio_get_level(HANDSET_GPIO), gpio_get_level(CALL_DETECT_GPIO));
}

/* Runs regardless of whether the Zigbee stack ever came up, so the recorded
 * uptime keeps advancing on a board that cannot join. Deliberately does not
 * touch the signal GPIOs — they are only configured by deferred_driver_init. */
static void diag_heartbeat_tick(void *arg)
{
    diag_heartbeat();
}

static void diag_snapshot_tick(void *arg)
{
    diag_snapshot_gpio();
    diag_commit(false);  /* rate limited internally */
    diag_heartbeat();    /* keeps the stored uptime advancing when idle */
}

/*
 * Re-dump the record a few seconds after boot when a USB host is attached.
 *
 * The boot-time dump lands around 450 ms, but the USB-Serial/JTAG port
 * re-enumerates on reset and a host takes longer than that to reattach, so the
 * dump is reliably missed by anything capturing the port. Since reading this
 * off a freshly plugged-in board is the entire point, repeat it once the
 * console is actually listening.
 */
static void diag_boot_dump(void *arg)
{
    if (usb_serial_jtag_is_connected()) {
        diag_dump("boot, USB attached");
    }
}

static void door_set(bool on)
{
    gpio_set_level(DOOR_GPIO, on);
    ESP_LOGI(TAG, "DOOR contact %s", on ? "closed" : "open");
    if (on) {
        diag_note_door_pulse();
    }
    diag_snapshot_gpio();
}

/*
 * Close or open the handset (off-hook) contact.
 *
 * Every route to the contact goes through here -- the open sequence, a direct
 * EP2 command, the guard itself -- which is exactly why the off-hook guard is
 * armed and cleared here rather than inside the sequence. Leaving the entryphone
 * off-hook makes it report busy to callers and is the one failure mode of this
 * board that degrades the flat's door entry for everyone, so it must be
 * impossible to reach by any path, including a wedged task.
 */
static void handset_set(bool on)
{
    if (on) {
        handset_pm_acquire();
    }

    gpio_set_level(HANDSET_GPIO, on);
    ESP_LOGI(TAG, "HANDSET contact %s", on ? "closed" : "open");
    diag_note_handset(on);
    diag_snapshot_gpio();

    /* s_handset_guard_timer is created during driver init, which runs after the
     * initial handset_set(false); tolerate it not existing yet. */
    if (s_handset_guard_timer) {
        esp_timer_stop(s_handset_guard_timer);
        if (on) {
            ESP_ERROR_CHECK(esp_timer_start_once(s_handset_guard_timer, (uint64_t)HANDSET_GUARD_MS * 1000));
        }
    }

    if (!on) {
        handset_pm_release();
    }
}

/* Runs in the esp_timer task. Reached only if something failed to hang up:
 * a half-completed sequence, a stuck task, or an EP2 "on" nobody turned off. */
static void handset_guard_expired(void *arg)
{
    ESP_LOGW(TAG, "Off-hook guard fired after %d ms -- forcing on-hook", HANDSET_GUARD_MS);

    handset_set(false);
    zb_sync_onoff_attr(HANDSET_EP_ID, false);
}

/* ------------------------------------------------- zigbee touchpoints
 * The application logic below talks to the network only through these three
 * functions; the SIM build replaces them with logs. */

#if CONFIG_DOOR_ENTRY_SIM

static void zb_sync_onoff_attr(uint8_t ep_id, bool on)
{
    ESP_LOGI(TAG, "[SIM] would sync EP%u OnOff: %s", ep_id, on ? "ON" : "OFF");
}

static void zb_report_call(bool active)
{
    ESP_LOGI(TAG, "[SIM] would report CALL OnOff: %s", active ? "ON" : "OFF");
}

static void zb_report_lock_state(bool unlocked)
{
    ESP_LOGI(TAG, "[SIM] would report LockState: %s", unlocked ? "UNLOCKED" : "LOCKED");
}

static void zb_set_poll_interval(uint32_t interval_ms)
{
    ESP_LOGI(TAG, "[SIM] would set parent poll interval to %lu ms", (unsigned long)interval_ms);
}

#else /* !CONFIG_DOOR_ENTRY_SIM */

/*
 * Publish an On/Off state the firmware changed by itself -- the open sequence
 * driving the handset, or the off-hook guard forcing it back open.
 *
 * ezb_zcl_set_attr_value() alone is NOT enough: its last argument is
 * check_access, not "report", so it only updates this device's own copy of the
 * attribute and transmits nothing. Doing just that left zigbee2mqtt blind to
 * the handset moving during an unlock -- the door opened but the switch never
 * budged in the UI, and the Home Assistant off-hook failsafe could never have
 * triggered because it never saw the handset go on.
 *
 * Addressed straight at the coordinator rather than through the binding table:
 * EP2 is not bound by the converter, and state reporting that silently depends
 * on binding setup is exactly what went wrong here in the first place.
 */
static void zb_sync_onoff_attr(uint8_t ep_id, bool on)
{
    bool value = on;

    ezb_zcl_report_attr_cmd_t report = {
        .cmd_ctrl =
            {
                .dst_addr     = {.addr_mode = EZB_ADDR_MODE_SHORT, .u = {.short_addr = 0x0000}},
                .dst_ep       = 1,
                .src_ep       = ep_id,
                .cluster_id   = EZB_ZCL_CLUSTER_ID_ON_OFF,
                .manuf_code   = EZB_ZCL_STD_MANUF_CODE,
                .fc.direction = EZB_ZCL_CMD_DIRECTION_TO_CLI,
            },
        .payload = {.attr_id = EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID},
    };

    esp_zigbee_lock_acquire(portMAX_DELAY);
    ezb_zcl_set_attr_value(ep_id, EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_CLUSTER_SERVER,
                           EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, EZB_ZCL_STD_MANUF_CODE, &value, false);
    ezb_zcl_report_attr_cmd_req(&report);
    esp_zigbee_lock_release();
}

/*
 * Publish DoorLock LockState. The strike is momentary, so this goes UNLOCKED
 * for the few seconds the sequence is running and back to LOCKED afterwards --
 * a hub then shows a brief unlock rather than a door stuck permanently open.
 */
static void zb_report_lock_state(bool unlocked)
{
    uint8_t state = unlocked ? EZB_ZCL_DOOR_LOCK_LOCK_STATE_UNLOCKED : EZB_ZCL_DOOR_LOCK_LOCK_STATE_LOCKED;

    ezb_zcl_report_attr_cmd_t report = {
        .cmd_ctrl =
            {
                .dst_addr     = {.addr_mode = EZB_ADDR_MODE_SHORT, .u = {.short_addr = 0x0000}},
                .dst_ep       = 1,
                .src_ep       = OPEN_EP_ID,
                .cluster_id   = EZB_ZCL_CLUSTER_ID_DOOR_LOCK,
                .manuf_code   = EZB_ZCL_STD_MANUF_CODE,
                .fc.direction = EZB_ZCL_CMD_DIRECTION_TO_CLI,
            },
        .payload = {.attr_id = EZB_ZCL_ATTR_DOOR_LOCK_LOCK_STATE_ID},
    };

    esp_zigbee_lock_acquire(portMAX_DELAY);
    ezb_zcl_set_attr_value(OPEN_EP_ID, EZB_ZCL_CLUSTER_ID_DOOR_LOCK, EZB_ZCL_CLUSTER_SERVER,
                           EZB_ZCL_ATTR_DOOR_LOCK_LOCK_STATE_ID, EZB_ZCL_STD_MANUF_CODE, &state, false);
    ezb_zcl_report_attr_cmd_req(&report);
    esp_zigbee_lock_release();
}

/*
 * Publish call state as a Binary Input on EP3.
 *
 * It used to be an On/Off *server*, which advertised a read-only input as a
 * writable switch: any hub without this project's converter offered "turn on
 * ringing", which is meaningless. Binary Input says what this actually is --
 * a sensor -- and hubs render it as a binary sensor rather than a light.
 * IAS Zone would be the other candidate but drags in enrollment for no gain.
 */
static void zb_report_call(bool active)
{
    bool on = active;

    /*
     * Addressed straight at the coordinator, NOT via the binding table.
     *
     * EZB_ADDR_MODE_NONE routes through bindings, and the binding z2m created
     * was for genOnOff (cluster 6) back when this endpoint was an On/Off
     * server. After the move to Binary Input the reports go out on cluster 15,
     * which that binding does not cover -- so a real buzz was detected by the
     * firmware and then went nowhere, with no notification and no way to tell
     * from this side that anything was wrong. Direct addressing removes the
     * dependency on binding state surviving a cluster change.
     */
    ezb_zcl_report_attr_cmd_t report_attr_cmd = {
        .cmd_ctrl =
            {
                .fc.direction = EZB_ZCL_CMD_DIRECTION_TO_CLI,
                .dst_addr     = {.addr_mode = EZB_ADDR_MODE_SHORT, .u = {.short_addr = 0x0000}},
                .dst_ep       = 1,
                .src_ep       = CALL_EP_ID,
                .cluster_id   = EZB_ZCL_CLUSTER_ID_BINARY_INPUT,
                .manuf_code   = EZB_ZCL_STD_MANUF_CODE,
            },
        .payload =
            {
                .attr_id = EZB_ZCL_ATTR_BINARY_INPUT_PRESENT_VALUE_ID,
            },
    };

    esp_zigbee_lock_acquire(portMAX_DELAY);
    ezb_zcl_set_attr_value(CALL_EP_ID, EZB_ZCL_CLUSTER_ID_BINARY_INPUT, EZB_ZCL_CLUSTER_SERVER,
                           EZB_ZCL_ATTR_BINARY_INPUT_PRESENT_VALUE_ID, EZB_ZCL_STD_MANUF_CODE, &on, false);
    ezb_err_t err = ezb_zcl_report_attr_cmd_req(&report_attr_cmd);
    esp_zigbee_lock_release();

    if (err == EZB_ERR_NONE) {
        ESP_LOGI(TAG, "Reported CALL OnOff: %s", active ? "ON" : "OFF");
    } else {
        ESP_LOGW(TAG, "Failed to report CALL OnOff %s: 0x%04x", active ? "ON" : "OFF", err);
    }
}

static void zb_set_poll_interval(uint32_t interval_ms)
{
    esp_zigbee_lock_acquire(portMAX_DELAY);
    ezb_nwk_set_keepalive_interval(interval_ms);
    esp_zigbee_lock_release();
    ESP_LOGI(TAG, "Parent poll interval set to %lu ms", (unsigned long)interval_ms);
}

#endif /* CONFIG_DOOR_ENTRY_SIM */

/* ------------------------------------------------------------- app logic */

/* Runs in the esp_timer task: end the door pulse. */
static void door_pulse_timeout(void *arg)
{
    door_set(false);
    door_pulse_pm_release();
}

static void fast_poll_restore(void *arg)
{
    zb_set_poll_interval(IDLE_POLL_MS);
}

/* Poll fast for a while: a buzz is usually followed by a door-open command,
 * and the poll interval is the latency for receiving it. */
static void fast_poll_window_start(void)
{
    zb_set_poll_interval(FAST_POLL_MS);
    esp_timer_stop(s_fast_poll_restore_timer);
    ESP_ERROR_CHECK(esp_timer_start_once(s_fast_poll_restore_timer, (uint64_t)FAST_POLL_WINDOW_MS * 1000));
}

static void call_report(bool active)
{
    ESP_LOGI(TAG, "CALL %s", active ? "buzzing" : "idle");
    diag_note_call(active);
    diag_snapshot_gpio();
    /* A buzz is the event most worth surviving a power cut, so force it out. */
    diag_commit(active);
    zb_report_call(active);
}

/* The level interrupt doubles as the light-sleep wake source; it is disabled
 * here and re-armed by the call task once the line has gone quiet, so no
 * timer runs while the entryphone is idle and the chip can sleep. */
static void IRAM_ATTR call_isr(void *arg)
{
    BaseType_t task_woken = pdFALSE;

    gpio_intr_disable(CALL_DETECT_GPIO);
    vTaskNotifyGiveFromISR(s_call_task, &task_woken);
    portYIELD_FROM_ISR(task_woken);
}

/* Waits for the ISR, reports the buzz, then samples until the opto output has
 * been continuously high for CALL_HOLD_MS (it chatters at line rate while the
 * AC call signal is present). */
static void call_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        fast_poll_window_start();
        call_report(true);

#if CONFIG_DOOR_ENTRY_SIM
        /* Stand-in for the tap on the phone, so the prototype LEDs react. This
         * drives the real EP4 sequence rather than a hand-rolled copy of it, so
         * the simulation actually exercises the code that runs on the board. */
        open_sequence_request();
#endif

        /* Sample the raw line while the ring is in progress and time each edge,
         * so the recorder can report the actual buzz cadence. The ISR fired on
         * a low, so the line starts active. */
        int     hold_ms    = CALL_HOLD_MS;
        int     prev_level = 0;
        int64_t edge_us    = esp_timer_get_time();

        while (hold_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(CALL_SAMPLE_PERIOD_MS));

            int level = gpio_get_level(CALL_DETECT_GPIO);
            if (level != prev_level) {
                int64_t now = esp_timer_get_time();
                diag_note_call_pulse(prev_level == 0, (uint32_t)((now - edge_us) / 1000));
                edge_us    = now;
                prev_level = level;
            }

            hold_ms = level == 0 ? CALL_HOLD_MS : hold_ms - CALL_SAMPLE_PERIOD_MS;
        }

        call_report(false);
        /* No SIM hang-up here any more: open_task owns the whole sequence,
         * including going back on-hook, on both build profiles. */
        gpio_intr_enable(CALL_DETECT_GPIO);
    }
}

#if !CONFIG_DOOR_ENTRY_SIM
/*
 * Poll cadence control for OTA, declared in ota.h and implemented here because
 * door_entry.c owns zb_set_poll_interval(). See OTA_POLL_MS for why a download
 * needs it: one block arrives per parent poll, so the poll interval is the
 * transfer rate.
 */
void ota_set_download_poll(bool downloading)
{
    zb_set_poll_interval(downloading ? OTA_POLL_MS : IDLE_POLL_MS);
    ESP_LOGW(TAG, "OTA download poll %s (%d ms)", downloading ? "engaged" : "released",
             downloading ? OTA_POLL_MS : IDLE_POLL_MS);
}
#endif

/* ----------------------------------------------------- atomic open sequence */

/*
 * Runs the whole door-open choreography from one Zigbee command.
 *
 * The ordering here is not a preference, it is the Entrotec interlock: the
 * release contact does nothing unless the handset is already off-hook. That
 * requirement is a property of the entryphone, so it belongs in firmware next to
 * the contacts rather than in a Home Assistant script that can be edited without
 * knowing why the delays exist.
 *
 * Deliberately NOT reachable without the handset step -- there is no path here
 * that pulses the release on its own.
 */
static void open_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        if (s_open_running) {
            ESP_LOGW(TAG, "Open sequence already running, ignoring request");
            continue;
        }
        s_open_running = true;

        ESP_LOGI(TAG, "Open sequence: off-hook, %d ms, release, %d ms, on-hook", OPEN_ANSWER_DELAY_MS,
                 OPEN_HOLD_MS);

        /* 1. Answer: close the hook-switch contact so the entryphone believes
         *    the handset is lifted. Arms the off-hook guard (see handset_set). */
        handset_set(true);
        zb_sync_onoff_attr(HANDSET_EP_ID, true);
        zb_report_lock_state(true);
        vTaskDelay(pdMS_TO_TICKS(OPEN_ANSWER_DELAY_MS));

        /* 2. Release: pulse the door contact. The existing one-shot timer ends
         *    the pulse and syncs EP1 back to off, exactly as an EP1 command would. */
        door_set(true);
        door_pulse_pm_acquire();
        esp_timer_stop(s_door_pulse_timer);
        ESP_ERROR_CHECK(esp_timer_start_once(s_door_pulse_timer, (uint64_t)DOOR_PULSE_MS * 1000));

        /* 3. Hold the line while the lock latches, then hang up. */
        vTaskDelay(pdMS_TO_TICKS(OPEN_HOLD_MS));
        handset_set(false);
        zb_sync_onoff_attr(HANDSET_EP_ID, false);

        /* Back to LOCKED: the strike is momentary and never rests unlocked. */
        zb_report_lock_state(false);

        ESP_LOGI(TAG, "Open sequence complete");
        s_open_running = false;
    }
}

/* Called from the ZCL handler; returns immediately so the Zigbee task is not
 * blocked for the ~5 s the sequence takes. */
static void open_sequence_request(void)
{
    if (s_open_task) {
        xTaskNotifyGive(s_open_task);
    }
}

/* ------------------------------------------------- restart / factory reset */

/* Commit diagnostics, let the log drain, then restart. Every deliberate restart
 * in this firmware goes through here so nothing is lost across the reset. */
static void restart_now(const char *why)
{
    ESP_LOGW(TAG, "Restarting: %s", why);
    diag_snapshot_gpio();
    diag_commit(true);
    vTaskDelay(pdMS_TO_TICKS(ZB_RESTART_DELAY_MS));
    esp_restart();
}

/*
 * Wipe the Zigbee network state and restart, so the device comes back
 * factory-new and steers for a new network.
 *
 * This is the recovery path for the case that stranded this board once already:
 * the coordinator force-removes the device (because it cannot reach it), the
 * device keeps its credentials, and the two are then permanently out of step —
 * the device never steers again and permit-join can never reach it.
 */
static void factory_reset_and_restart(const char *why)
{
    ESP_LOGW(TAG, "FACTORY RESET (%s)", why);
    diag_dump("before factory reset");
    diag_reset_ladder();
    diag_commit(true);

#if !CONFIG_DOOR_ENTRY_SIM
    esp_zigbee_lock_acquire(portMAX_DELAY);
    ezb_bdb_reset_via_local_action();
    esp_zigbee_lock_release();
    /* The stack clears its NVRAM asynchronously and raises a LEAVE signal when
     * it is done; give it a moment before pulling the rug out. */
    vTaskDelay(pdMS_TO_TICKS(1000));
#endif

    restart_now("factory reset complete");
}

/*
 * Factory reset requests raised from the Zigbee stack task are deferred to the
 * button task: factory_reset_and_restart() takes the stack lock, and taking it
 * from inside a stack callback would deadlock.
 */
static volatile bool s_factory_reset_pending;
static const char   *s_factory_reset_reason = "";

/*
 * "Check for update now" requests are deferred for the same reason:
 * ota_query_server() takes the stack lock, and the ZCL callback that raises
 * this already holds it.
 */
static volatile bool s_ota_check_pending;

#if !CONFIG_DOOR_ENTRY_SIM
/* Only the Zigbee callbacks raise these; the SIM build has no stack to leave. */
static void request_factory_reset(const char *why)
{
    s_factory_reset_reason  = why;
    s_factory_reset_pending = true;
    ESP_LOGW(TAG, "Factory reset requested: %s", why);
}
#endif

/* ---------------------------------------------------------------- button */

/*
 * BOOT button on IO9. Short press dumps the diagnostics record to the console;
 * holding it for BUTTON_LONG_PRESS_MS factory resets the device.
 *
 * The hardware RST button needs nothing here — it is wired to CHIP_EN and
 * resets the chip directly whether or not any firmware is running.
 */
static void button_task(void *arg)
{
    int held_ms = 0;
    bool long_fired = false;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_MS));

        if (s_factory_reset_pending) {
            s_factory_reset_pending = false;
            factory_reset_and_restart(s_factory_reset_reason);
        }

        if (s_ota_check_pending) {
            s_ota_check_pending = false;
#if !CONFIG_DOOR_ENTRY_SIM
            ESP_LOGW(TAG, "OTA check requested over Zigbee");
            ota_query_server();
#endif
        }

        if (gpio_get_level(BUTTON_GPIO) == 0) { /* active low */
            held_ms += BUTTON_POLL_MS;
            if (!long_fired && held_ms >= BUTTON_LONG_PRESS_MS) {
                long_fired = true; /* fire once, on the way down */
                factory_reset_and_restart("button long press");
            }
        } else {
            if (held_ms >= BUTTON_POLL_MS * 2 && !long_fired) {
                diag_snapshot_gpio();
                diag_dump("button short press");
                diag_commit(true);
            }
            held_ms    = 0;
            long_fired = false;
        }
    }
}

static esp_err_t deferred_driver_init(void)
{
    static bool is_inited = false;

    ESP_RETURN_ON_FALSE(!is_inited, ESP_OK, TAG, "Deferred driver already initialized");

    gpio_set_level(DOOR_GPIO, 0);
    gpio_set_level(HANDSET_GPIO, 0);

    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << DOOR_GPIO) | (1ULL << HANDSET_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&out_cfg), TAG, "Failed to configure output GPIOs");
    door_set(false);
    handset_set(false);

    const esp_timer_create_args_t pulse_args = {
        .callback = door_pulse_timeout,
        .name = "door_pulse",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&pulse_args, &s_door_pulse_timer), TAG, "Failed to create pulse timer");

#ifdef CONFIG_PM_ENABLE
    ESP_RETURN_ON_ERROR(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "door_pulse", &s_door_pulse_pm_lock), TAG,
                        "Failed to create door pulse PM lock");
    ESP_RETURN_ON_ERROR(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "handset", &s_handset_pm_lock), TAG,
                        "Failed to create handset PM lock");
#endif

    const esp_timer_create_args_t restore_args = {
        .callback = fast_poll_restore,
        .name = "fast_poll_restore",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&restore_args, &s_fast_poll_restore_timer), TAG, "Failed to create restore timer");

    ESP_RETURN_ON_FALSE(xTaskCreate(call_task, "call_task", 3072, NULL, 6, &s_call_task) == pdPASS, ESP_FAIL, TAG,
                        "Failed to create call task");

    /* Off-hook guard. Created before anything can close the handset contact over
     * the network, so no off-hook window is ever left unguarded. */
    const esp_timer_create_args_t handset_guard_args = {
        .callback = handset_guard_expired,
        .name = "handset_guard",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&handset_guard_args, &s_handset_guard_timer), TAG,
                        "Failed to create handset guard timer");

    ESP_RETURN_ON_FALSE(xTaskCreate(open_task, "open_task", 3072, NULL, 6, &s_open_task) == pdPASS, ESP_FAIL, TAG,
                        "Failed to create open task");

    gpio_config_t in_cfg = {
        .pin_bit_mask = (1ULL << CALL_DETECT_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, /* external 10k R12 on the carrier board */
        .intr_type = GPIO_INTR_LOW_LEVEL,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&in_cfg), TAG, "Failed to configure call input GPIO");
    ESP_RETURN_ON_ERROR(gpio_install_isr_service(0), TAG, "Failed to install GPIO ISR service");
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(CALL_DETECT_GPIO, call_isr, NULL), TAG, "Failed to add call ISR");

#ifdef CONFIG_PM_ENABLE
    ESP_RETURN_ON_ERROR(gpio_wakeup_enable(CALL_DETECT_GPIO, GPIO_INTR_LOW_LEVEL), TAG, "Failed to enable GPIO wakeup");
    ESP_RETURN_ON_ERROR(esp_sleep_enable_gpio_wakeup(), TAG, "Failed to enable GPIO wakeup source");
#endif

    const esp_timer_create_args_t snapshot_args = {
        .callback = diag_snapshot_tick,
        .name = "diag_snapshot",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&snapshot_args, &s_diag_snapshot_timer), TAG, "Failed to create snapshot timer");
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(s_diag_snapshot_timer, (uint64_t)DIAG_GPIO_SNAPSHOT_MS * 1000), TAG,
                        "Failed to start snapshot timer");

    diag_snapshot_gpio();

    is_inited = true;
    return ESP_OK;
}

/*
 * Diagnostics that must NOT depend on the Zigbee stack.
 *
 * deferred_driver_init() only runs once BDB commissioning reports success, so
 * everything in it is unavailable on a board that cannot join — which is
 * exactly when you need the button and the flight recorder. Observed for real:
 * a board stuck in "BDB Device Reboot failed" retried for 29 s with no button
 * and no diagnostics dump. So the button, the boot dump and the uptime
 * heartbeat are set up here instead, straight from app_main.
 */
static esp_err_t early_diag_init(void)
{
    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << BUTTON_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&btn_cfg), TAG, "Failed to configure button GPIO");
    ESP_RETURN_ON_FALSE(xTaskCreate(button_task, "button_task", 4096, NULL, 4, &s_button_task) == pdPASS, ESP_FAIL, TAG,
                        "Failed to create button task");

    const esp_timer_create_args_t boot_dump_args = {
        .callback = diag_boot_dump,
        .name = "diag_boot_dump",
    };
    esp_timer_handle_t boot_dump_timer;
    ESP_RETURN_ON_ERROR(esp_timer_create(&boot_dump_args, &boot_dump_timer), TAG, "Failed to create boot dump timer");
    ESP_RETURN_ON_ERROR(esp_timer_start_once(boot_dump_timer, (uint64_t)DIAG_BOOT_DUMP_MS * 1000), TAG,
                        "Failed to start boot dump timer");

    const esp_timer_create_args_t heartbeat_args = {
        .callback = diag_heartbeat_tick,
        .name = "diag_heartbeat",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&heartbeat_args, &s_diag_heartbeat_timer), TAG,
                        "Failed to create heartbeat timer");
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(s_diag_heartbeat_timer, (uint64_t)DIAG_GPIO_SNAPSHOT_MS * 1000), TAG,
                        "Failed to start heartbeat timer");

    return ESP_OK;
}

/* ------------------------------------------------------------ zigbee glue */

#if !CONFIG_DOOR_ENTRY_SIM

static void    tx_power_update(void);
static uint8_t tx_ladder_index_for(int8_t dbm);
static void    ladder_recovery_arm(void);

/* Set when this boot reset the ladder because it was a genuine power-on, so the
 * rejoin path knows not to drag it back down to the previous value. */
static bool s_ladder_fresh_from_poweron;

/* Fires after ZB_LADDER_RECOVERY_MS of continuous, healthy operation. */
static esp_timer_handle_t s_ladder_recovery_timer;

/*
 * The link has been up and quiet for a full recovery interval, so try one rung
 * higher. If the supply cannot hold it the next brownout steps back down and we
 * are no worse off than before; if it can, the device has just recovered range
 * it lost to a transient, with nobody having to notice.
 */
static void ladder_recovery_tick(void *arg)
{
    uint8_t idx = diag_tx_index();

    if (idx == 0) {
        return; /* already at the top; nothing to recover */
    }

    if (idx - 1 < diag_tx_ceiling()) {
        /* The rung above is one this supply has already failed at. Stop
         * probing: the device has found the highest power it can actually
         * hold, and retrying would just schedule a reboot every 24 h. */
        ESP_LOGI(TAG, "Holding at %d dBm; %d dBm previously browned out here", s_tx_ladder[idx],
                 s_tx_ladder[idx - 1]);
        return;
    }

    diag_set_tx_index(idx - 1);
    s_ladder_fresh_from_poweron = false;
    tx_power_update();
    ESP_LOGW(TAG, "Stable for %d h at rung %u; climbing to %d dBm", ZB_LADDER_RECOVERY_MS / 3600000, idx,
             s_tx_ladder[idx - 1]);

    /* Keep climbing on subsequent intervals until back at the top. */
    ladder_recovery_arm();
}

/* (Re)start the recovery clock. Called on every join, so any drop-out restarts
 * the stability window rather than letting it accumulate across failures. */
static void ladder_recovery_arm(void)
{
    if (!s_ladder_recovery_timer) {
        const esp_timer_create_args_t args = {.callback = ladder_recovery_tick, .name = "ladder_recovery"};
        if (esp_timer_create(&args, &s_ladder_recovery_timer) != ESP_OK) {
            s_ladder_recovery_timer = NULL;
            return;
        }
    }

    esp_timer_stop(s_ladder_recovery_timer);
    /* Nothing to probe for if we are at the top, or already sitting on the
     * highest rung this installation has proven it can hold. */
    if (diag_tx_index() > 0 && diag_tx_index() > diag_tx_ceiling()) {
        ESP_ERROR_CHECK(esp_timer_start_once(s_ladder_recovery_timer, (uint64_t)ZB_LADDER_RECOVERY_MS * 1000));
    }
}


static void esp_zigbee_alarm_bdb_commissioning(alarm_timer_arg_t arg)
{
    esp_zigbee_lock_acquire(portMAX_DELAY);
    (void)ezb_bdb_start_top_level_commissioning(arg);
    esp_zigbee_lock_release();
}

/*
 * The TX power ladder deliberately does NOT step down on join failures.
 *
 * It was built for a sagging supply, but the flight recorder has never once
 * recorded a brownout across any session — so that premise is unsupported here.
 * Meanwhile the realistic cause of a failed join is range, and cutting transmit
 * power when you cannot reach the coordinator makes that strictly worse.
 *
 * So stepping down is now driven only by hard evidence of a supply problem: a
 * brownout reset, handled in apply_boot_ladder_policy(). Repeated join failures
 * are handled by restarting at full power (see unjoined_restart), which does not
 * trade away range.
 */

/* Note that the coordinator reached us. Any downlink counts -- a command, or
 * the Default Response that comes back for every attribute report. */
static void note_downlink(void)
{
    s_last_downlink_us = esp_timer_get_time();
}

/*
 * Joined, but has anything actually reached us lately?
 *
 * A sleepy end device cannot tell that commands sent to it are being dropped:
 * its own reports still go out and still get acknowledged by its parent, so
 * every liveness signal it owns says "fine". This watches the one thing that
 * only appears when the return path works. See ZB_DOWNLINK_SILENCE_MS.
 */
static void downlink_watch_tick(void *arg)
{
    if (!s_joined) {
        return; /* not joined is the other watchdog's problem */
    }

    int64_t silent_us = esp_timer_get_time() - s_last_downlink_us;
    if (silent_us < (int64_t)ZB_DOWNLINK_SILENCE_MS * 1000) {
        return;
    }

    ESP_LOGE(TAG, "Joined but nothing received for %lld min -- the return path is gone. Restarting to re-parent.",
             silent_us / 60000000);
    diag_dump("downlink silent");
    restart_now("joined but unreachable");
}

/*
 * Re-run parent selection.
 *
 * The stack offers no way to re-evaluate a parent in place, so this restarts:
 * the device rejoins with credentials it already holds and the stack chooses
 * again from what is in range now. Needs no permit-join window -- it is a
 * secured rejoin, not an association.
 *
 * Bails out of anything it would spoil. A restart during a download discards
 * every block received so far, and a restart mid-unlock would drop the emulated
 * off-hook and leave somebody standing at the door.
 */
static void parent_review_tick(void *arg)
{
    if (!s_joined) {
        /* Not attached at all: that is the unjoined watchdog's business, and it
         * is already trying harder than this would. */
        parent_review_arm(ZB_PARENT_REVIEW_RETRY_MS);
        return;
    }

    if (ota_is_busy()) {
        ESP_LOGI(TAG, "Parent review deferred: firmware download in progress");
        parent_review_arm(ZB_PARENT_REVIEW_RETRY_MS);
        return;
    }

    if (s_open_running || gpio_get_level(HANDSET_GPIO)) {
        ESP_LOGI(TAG, "Parent review deferred: the door is in use");
        parent_review_arm(ZB_PARENT_REVIEW_RETRY_MS);
        return;
    }

    ESP_LOGW(TAG, "Parent review: rejoining to re-pick a parent (routine, every %d h)",
             ZB_PARENT_REVIEW_MS / 3600000);
    diag_dump("parent review");
    restart_now("parent review");
}

static void parent_review_arm(uint32_t delay_ms)
{
    if (!s_parent_review_timer) {
        return;
    }
    esp_timer_stop(s_parent_review_timer); /* no-op if idle */
    esp_timer_start_once(s_parent_review_timer, (uint64_t)delay_ms * 1000);
}

/* Nothing has joined in ZB_UNJOINED_RESTART_MS. Start over from the top of the
 * ladder rather than sitting in whatever state we are stuck in. */
static void unjoined_restart(void *arg)
{
    if (s_joined) {
        return;
    }
    /* Restart at the SAME power. The escalation to a lower rung is decided at
     * boot, once enough of these have piled up (see apply_boot_ladder_policy). */
    diag_note_unjoined_restart();
    diag_dump("unjoined timeout");
    restart_now("could not get on the network");
}

/*
 * Everything that must happen once the device is on the network, whichever
 * signal announced it.
 *
 * A device that already holds credentials comes back through DEVICE_REBOOT and
 * never through STEERING, so anything hooked to only one branch runs on only
 * some boots -- and silently, because the device is otherwise perfectly
 * healthy. This file has now been bitten by that three times: first the OTA
 * hooks, then the downlink watchdog and the parent review, then the clock. The
 * last two shipped and were inert on every boot.
 *
 * So the hooks live here and both branches call this rather than keeping their
 * own lists. Anything added below runs on every join by construction.
 */
static void on_network_joined(void)
{
    s_joined             = true;
    s_join_fails_at_rung = 0;

    esp_timer_stop(s_unjoined_restart_timer);
    diag_set_quiet(false);

    /* Start the return-path clock from the join and watch it from here on --
     * this is what notices a parent that has stopped forwarding to us. */
    note_downlink();
    if (s_downlink_watch_timer && !esp_timer_is_active(s_downlink_watch_timer)) {
        esp_timer_start_periodic(s_downlink_watch_timer, (uint64_t)60 * 1000 * 1000);
    }

    /* Getting on the network is this device's liveness test, so it is also what
     * confirms a freshly OTA'd image. Anything that boots but cannot join never
     * reaches here and gets rolled back. */
    ota_mark_valid_on_join();

    ladder_recovery_arm();
    parent_review_arm(ZB_PARENT_REVIEW_MS);

    /* Ask the network what time it is: the only chance this device has of
     * putting a date on anything it records. */
    zbtime_sync();

    /* Pull rather than wait to be pushed: this device rejects the
     * server-initiated Image Notify, so asking is what surfaces an available
     * image. Then arm the recurring query. */
    ota_query_server();
    ota_start_periodic_query();

    diag_zb_start_reporting();
    diag_commit(true);
}

static bool esp_zigbee_app_signal_handler(const ezb_app_signal_t *app_signal)
{
    ezb_app_signal_type_t signal_type = ezb_app_signal_get_type(app_signal);

    switch (signal_type) {
    case EZB_ZDO_SIGNAL_SKIP_STARTUP:
        ESP_LOGI(TAG, "Initialize Zigbee stack");
        ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_INITIALIZATION);
        break;
    case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case EZB_BDB_SIGNAL_DEVICE_REBOOT: {
        ezb_bdb_comm_status_t status = *((ezb_bdb_comm_status_t *)ezb_app_signal_get_params(app_signal));
        if (status == EZB_BDB_STATUS_SUCCESS) {
            ESP_LOGI(TAG, "Deferred driver initialization %s", deferred_driver_init() ? "failed" : "successful");
            ESP_LOGI(TAG, "Device started up in%s factory-reset mode", ezb_bdb_is_factory_new() ? "" : " non");
            if (ezb_bdb_is_factory_new()) {
                s_joined = false;
                /* Arm the self-heal timer: if nothing joins within the window,
                 * restart from the top of the ladder rather than steering
                 * forever at whatever rung we happen to be on. */
                esp_timer_stop(s_unjoined_restart_timer);
                esp_timer_start_once(s_unjoined_restart_timer, (uint64_t)ZB_UNJOINED_RESTART_MS * 1000);
                ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_STEERING);
            } else {
                ezb_nwk_set_keepalive_interval(IDLE_POLL_MS);
                ESP_LOGI(TAG, "Device reboot");
                /* Commissioning reported success, so we really are back on the
                 * network — cancel any restart armed by earlier failures and
                 * let diagnostics write to flash again. */
                s_joined = true;
                esp_timer_stop(s_unjoined_restart_timer);
                diag_note_rejoin();
                diag_set_quiet(false);

                /* Shared with the steering path -- see on_network_joined(). */
                on_network_joined();
                /*
                 * Start from the power that last worked -- but only as a hint,
                 * never as a ceiling.
                 *
                 * This used to unconditionally set the ladder to last_good,
                 * which quietly undid the power-on reset a few seconds after it
                 * happened: plugging the board into the entryphone reset the
                 * ladder to the top, then the first rejoin dragged it back to
                 * the bench value. So a deliberate power-cycle could not
                 * recover the radio, and the observed symptom was a board
                 * transmitting at 8 dBm in a location that had never needed it.
                 *
                 * Now: a fresh power-on keeps the top rung, and otherwise
                 * last_good is only applied if it is *higher* than where the
                 * ladder already sits. Combined with the recovery timer below,
                 * the ladder can climb as well as fall.
                 */
                int8_t good = diag_get()->tx_dbm_last_good;
                if (good != DIAG_TX_NONE && !s_ladder_fresh_from_poweron) {
                    uint8_t good_idx = tx_ladder_index_for(good);
                    if (good_idx < diag_tx_index()) {
                        diag_set_tx_index(good_idx);
                        tx_power_update();
                    }
                }
            }
        } else {
            ESP_LOGW(TAG, "%s failed with status(0x%02x), please retry", ezb_app_signal_to_string(signal_type), status);
            /* Commissioning failed, so the device is NOT on the network however
             * many credentials it holds. Retrying alone is not enough: a
             * non-factory-new device never steers, so this can loop forever
             * while the coordinator sees nothing. Arm a restart as the escape
             * hatch — a clean stack recovers where retrying does not. */
            s_joined = false;
            diag_note_join_fail((uint8_t)status);
            if (!esp_timer_is_active(s_unjoined_restart_timer)) {
                esp_timer_start_once(s_unjoined_restart_timer, (uint64_t)ZB_REJOIN_RESTART_MS * 1000);
            }
            alarm_timer_schedule(esp_zigbee_alarm_bdb_commissioning, EZB_BDB_MODE_INITIALIZATION, 1000);
        }
    } break;
    case EZB_BDB_SIGNAL_STEERING: {
        ezb_bdb_comm_status_t status = *((ezb_bdb_comm_status_t *)ezb_app_signal_get_params(app_signal));
        if (status == EZB_BDB_STATUS_SUCCESS) {
            ezb_extpanid_t extended_pan_id;
            ezb_nwk_get_extended_panid(&extended_pan_id);
            ESP_LOGI(TAG, "Joined network successfully: PAN ID(0x%04hx, EXT: 0x%llx), Channel(%d), Short Address(0x%04hx)",
                     ezb_nwk_get_panid(), extended_pan_id.u64, ezb_nwk_get_current_channel(), ezb_nwk_get_short_address());
            ezb_nwk_set_keepalive_interval(IDLE_POLL_MS);

            /* A join achieved while USB-derated says nothing about what this
             * site can sustain, so it is not recorded as "known good". */
            diag_note_join_ok(ezb_nwk_get_panid(), ezb_nwk_get_current_channel(), ezb_nwk_get_short_address(),
                              usb_serial_jtag_is_connected() ? DIAG_TX_NONE : s_tx_power_applied);

            /* Shared with the reboot path -- see on_network_joined(). */
            on_network_joined();

            diag_dump("joined");
        } else {
            ESP_LOGW(TAG, "Failed to join network with status(0x%02x) at %d dBm", status, s_tx_power_applied);
            diag_note_join_fail((uint8_t)status);
            /* No commit here: counters accumulate in RAM and land on the next
             * forced write. Flash must stay quiet while commissioning. */
            alarm_timer_schedule(esp_zigbee_alarm_bdb_commissioning, EZB_BDB_MODE_NETWORK_STEERING, 1000);

            /*
             * Step down within this session rather than retrying the same rung
             * forever. Waiting for the restart watchdog and then for three of
             * those to accumulate meant ninety minutes before a lower power was
             * ever attempted, and on 2026-07-30 the board simply thrashed at
             * one rung for half an hour instead.
             *
             * No ceiling is recorded: "nobody answered" is not evidence the
             * supply cannot hold this power, so the 24 h recovery climb is left
             * free to try it again later.
             */
            if (++s_join_fails_at_rung >= ZB_JOIN_FAILS_BEFORE_TX_STEP) {
                uint8_t idx = diag_tx_index();
                if (idx + 1 < tx_ladder_len()) {
                    diag_set_tx_index(idx + 1);
                    diag_note_ladder_step();
                    s_ladder_fresh_from_poweron = false;
                    tx_power_update();
                    ESP_LOGW(TAG, "%lu failed joins at %d dBm; trying %d dBm",
                             (unsigned long)s_join_fails_at_rung, s_tx_ladder[idx], s_tx_ladder[idx + 1]);
                } else {
                    ESP_LOGW(TAG, "%lu failed joins and already at the bottom rung (%d dBm)",
                             (unsigned long)s_join_fails_at_rung, s_tx_ladder[idx]);
                }
                s_join_fails_at_rung = 0;
            }
            if (!esp_timer_is_active(s_unjoined_restart_timer)) {
                esp_timer_start_once(s_unjoined_restart_timer, (uint64_t)ZB_UNJOINED_RESTART_MS * 1000);
            }
        }
    } break;
    case EZB_ZDO_SIGNAL_LEAVE: {
        const ezb_zdo_signal_leave_params_t *leave_params = ezb_app_signal_get_params(app_signal);
        ESP_LOGW(TAG, "Left network with type(0x%02x)", leave_params->leave_type);
        s_joined = false;
        diag_set_quiet(true);
        /* A RESET leave means the network state has been cleared. Restart so we
         * come back up factory-new and start steering for a new network,
         * instead of sitting idle until someone power-cycles the board. */
        if (leave_params->leave_type == EZB_ZDO_LEAVE_TYPE_RESET) {
            diag_reset_ladder();
            restart_now("left the network (reset)");
        }
    } break;
    case EZB_ZDO_SIGNAL_LEAVE_INDICATION: {
        /* The coordinator has asked us to leave. Honour it locally: clear our
         * own network state so we do not end up out of step with it. */
        const ezb_zdo_signal_leave_indication_params_t *ind = ezb_app_signal_get_params(app_signal);
        ESP_LOGW(TAG, "Leave requested by 0x%04hx (type 0x%02x)", ind->short_addr, ind->leave_type);
        request_factory_reset("leave indication from coordinator");
    } break;
    case EZB_NWK_SIGNAL_NO_ACTIVE_LINKS_LEFT:
        /* Parent lost. A non-factory-new device never steers on its own, so
         * without this the board would sit silent indefinitely — exactly the
         * failure that stranded it before. Give the stack a grace period to
         * find its parent again, then restart and go looking properly. */
        ESP_LOGW(TAG, "No active links left — parent lost");
        s_joined = false;
        diag_commit(true);      /* capture the event before going quiet */
        diag_set_quiet(true);   /* we are about to be commissioning again */
        esp_timer_stop(s_unjoined_restart_timer);
        esp_timer_start_once(s_unjoined_restart_timer, (uint64_t)ZB_PARENT_LOST_RESTART_MS * 1000);
        break;
    case EZB_NWK_SIGNAL_PERMIT_JOIN_STATUS: {
        uint8_t duration = *(uint8_t *)ezb_app_signal_get_params(app_signal);
        if (duration) {
            ESP_LOGI(TAG, "Network(0x%04hx) is open for %d seconds", ezb_nwk_get_panid(), duration);
        } else {
            ESP_LOGW(TAG, "Network(0x%04hx) closed, devices joining not allowed.", ezb_nwk_get_panid());
        }
    } break;
    default:
        ESP_LOGI(TAG, "Zigbee APP Signal: %s(type: 0x%02x)", ezb_app_signal_to_string(signal_type), signal_type);
        break;
    }
    return true;
}

static void zcl_core_set_attr_value_handler(ezb_zcl_set_attr_value_message_t *message)
{
    ESP_RETURN_ON_FALSE(message, , TAG, "message is empty");
    note_downlink(); /* a command arrived, so the return path is alive */
    ESP_RETURN_ON_FALSE(message->info.status == EZB_ZCL_STATUS_SUCCESS, , TAG,
                        "Received message with error status(0x%02x)", message->info.status);

    if (message->info.cluster_id == EZB_ZCL_CLUSTER_ID_ON_OFF &&
        message->in.attribute.id == EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID) {
        bool on = *(uint8_t *)message->in.attribute.data.value;

        /* No DOOR endpoint case: the release contact has no Zigbee endpoint at
         * all, so the open sequence is the only way to reach it. */
        if (message->info.dst_ep == HANDSET_EP_ID) {
            handset_set(on);
        } else if (message->info.dst_ep == OTA_CHECK_EP_ID) {
            /*
             * Momentary: "on" means ask the server now. Spring back to off so
             * the control reads as a button and a second press works without
             * having to turn it off first. Deferred -- see s_ota_check_pending.
             */
            if (on) {
                s_ota_check_pending = true;
                zb_sync_onoff_attr(OTA_CHECK_EP_ID, false);
            }
        }
    }
}

static void esp_zigbee_zcl_core_action_handler(ezb_zcl_core_action_callback_id_t callback_id, void *message)
{
    switch (callback_id) {
    case EZB_ZCL_CORE_SET_ATTR_VALUE_CB_ID:
        zcl_core_set_attr_value_handler(message);
        break;
    /* Read Attributes response. The Time cluster one carries the clock; anything
     * else falls through to the log below. See zbtime.[ch]. */
    case EZB_ZCL_CORE_READ_ATTR_RSP_CB_ID:
        note_downlink();
        if (!zbtime_handle_read_rsp(message)) {
            ESP_LOGI(TAG, "Read attribute response for another cluster");
        }
        break;

    case EZB_ZCL_CORE_DEFAULT_RSP_CB_ID: {
        ezb_zcl_cmd_default_rsp_message_t *default_rsp = (ezb_zcl_cmd_default_rsp_message_t *)message;
        /* Proof the return path works -- this only exists because something we
         * sent was received and answered. See ZB_DOWNLINK_SILENCE_MS. */
        note_downlink();
        ESP_LOGI(TAG, "Received ZCL Default Response with status(0x%02x)", default_rsp->in.status_code);
    } break;
    /*
     * Basic cluster ResetToFactoryDefaults. Strictly this command means "reset
     * attributes to their defaults", and we deliberately treat it as a full
     * unjoin instead: this device refuses Mgmt_Leave_req, so without this there
     * is no remote way at all to take it off the network, and recovering it
     * means opening the handset and going in over USB.
     * Zigbee2MQTT will only ever send this if explicitly asked to.
     */
    /* A hub asking the lock to open. This is the only route to the release
     * contact, so it runs exactly the same sequence the old On/Off "on" did. */
    case EZB_ZCL_CORE_DOOR_LOCK_UNLOCK_DOOR_CB_ID:
        ESP_LOGI(TAG, "DoorLock UnlockDoor received");
        open_sequence_request();
        break;

    /* Locking is a no-op: the strike is momentary and idles locked, so there is
     * nothing to do. Accepted rather than refused so hubs that lock after
     * unlocking do not report an error. */
    case EZB_ZCL_CORE_DOOR_LOCK_LOCK_DOOR_CB_ID:
        ESP_LOGI(TAG, "DoorLock LockDoor received (no-op; strike is momentary)");
        break;

    case EZB_ZCL_CORE_BASIC_RESET_TO_FACTORY_DEFAULT_CB_ID:
        request_factory_reset("ZCL Basic ResetToFactoryDefaults");
        break;
    default:
        /* OTA owns its own callbacks; ota_handle_zcl_action returns false for
         * anything it does not recognise so this stays the catch-all. */
        if (!ota_handle_zcl_action(callback_id, message)) {
            ESP_LOGI(TAG, "ZCL Core Action: ID(0x%04lx)", (uint32_t)callback_id);
        }
        break;
    }
}

/* Build the ZCL DateCode string (length-prefixed "YYYYMMDD") from __DATE__,
 * which the compiler hands us as "Mmm DD YYYY". Static storage: the ZCL layer
 * keeps the pointer we register, so this must outlive the call. */
const char *basic_date_code(void)
{
    static char        buf[1 + ESP_DATE_CODE_LEN + 1];
    static const char *months = "JanFebMarAprMayJunJulAugSepOctNovDec";

    if (buf[0] == 0) {
        char month[4] = {__DATE__[0], __DATE__[1], __DATE__[2], 0};
        int  mon      = 0;
        for (int i = 0; i < 12; i++) {
            if (strncmp(months + i * 3, month, 3) == 0) {
                mon = i + 1;
                break;
            }
        }

        /* __DATE__ pads a single-digit day with a space, so read it as a number. */
        int day  = atoi(&__DATE__[4]);
        int year = atoi(&__DATE__[7]);

        buf[0] = ESP_DATE_CODE_LEN;
        snprintf(&buf[1], ESP_DATE_CODE_LEN + 1, "%04d%02d%02d", year, mon, day);
    }

    return buf;
}

/* Length-prefixed ZCL character string for SWBuildID, built from
 * FW_VERSION_STR so the prefix can never disagree with the string. */
const char *basic_sw_build_id(void)
{
    static char buf[1 + sizeof(FW_VERSION_STR)];

    if (buf[0] == 0) {
        buf[0] = (char)(sizeof(FW_VERSION_STR) - 1);
        memcpy(&buf[1], FW_VERSION_STR, sizeof(FW_VERSION_STR) - 1);
    }

    return buf;
}

/*
 * Door Lock endpoint for the open sequence. See OPEN_EP_ID.
 *
 * LockState starts LOCKED and returns to LOCKED after every sequence: the
 * release is a momentary strike, so "unlocked" is never a resting state and
 * reporting it as one would leave hubs showing a permanently open front door.
 */
static ezb_af_ep_desc_t create_door_lock_endpoint(uint8_t ep_id)
{
    ezb_zha_door_lock_config_t cfg = EZB_ZHA_DOOR_LOCK_CONFIG();
    cfg.basic_cfg.power_source     = EZB_ZCL_BASIC_POWER_SOURCE_SINGLE_PHASE_MAINS;
    cfg.door_lock_cfg.lock_state   = EZB_ZCL_DOOR_LOCK_LOCK_STATE_LOCKED;
    cfg.door_lock_cfg.lock_type    = EZB_ZCL_DOOR_LOCK_LOCK_TYPE_MAGNETIC;
    cfg.door_lock_cfg.actuator_enabled = true;

    ezb_af_ep_desc_t ep_desc = ezb_zha_create_door_lock(ep_id, &cfg);

    ezb_zcl_cluster_desc_t basic_desc =
        ezb_af_endpoint_get_cluster_desc(ep_desc, EZB_ZCL_CLUSTER_ID_BASIC, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, (void *)ESP_MANUFACTURER_NAME);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, (void *)ESP_MODEL_IDENTIFIER);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_SW_BUILD_ID_ID, (void *)basic_sw_build_id());

    /*
     * Time server, so the board can learn the wall clock from the network.
     *
     * It has no clock of its own -- no RTC, no internet -- and declares itself
     * neither Master nor Synchronized until the coordinator's higher-ranked
     * Time server tells it otherwise. It sits on this endpoint because this is
     * the device's primary function, not because time has anything to do with
     * door locks. See zbtime.[ch].
     */
    ezb_zcl_time_cluster_server_config_t time_cfg = {
        .time        = 0,
        .time_status = 0,
    };
    /*
     * Strip Groups and Scenes, which ezb_zha_create_door_lock() adds as part of
     * the standard ZHA door lock.
     *
     * They are correct for a lock in general and wrong for this one. Groups
     * would let a hub add the front door to "Downstairs" and unlock it as a
     * side effect of a group command; Scenes would let it be recorded into
     * "Movie night" and replayed. Neither is a thing anybody should be able to
     * do by accident to a communal entrance, and neither is implemented here in
     * any case -- the firmware has no group or scene handling at all, so
     * advertising them is claiming a capability that does not exist.
     *
     * This is the same reasoning that makes the release a Door Lock rather than
     * an On/Off light: a front door should be awkward to sweep up in a bulk
     * command, not convenient.
     */
    ezb_af_endpoint_remove_cluster_desc(ep_desc, EZB_ZCL_CLUSTER_ID_GROUPS, EZB_ZCL_CLUSTER_SERVER,
                                        EZB_ZCL_STD_MANUF_CODE);
    ezb_af_endpoint_remove_cluster_desc(ep_desc, EZB_ZCL_CLUSTER_ID_SCENES, EZB_ZCL_CLUSTER_SERVER,
                                        EZB_ZCL_STD_MANUF_CODE);

    /*
     * Two separate cluster descriptors, one per role -- NOT one descriptor with
     * the roles OR-ed together, which is what 0.3.30 did and why that image
     * would not commission at all and had to roll itself back.
     *
     * Reading the time *from* the coordinator is a client->server command, so
     * the client role is what actually asks. The server role is kept so the
     * board can answer if something else on the network asks it, and is what
     * zbtime_register() attaches its interface to.
     *
     * The client half takes NULL: it holds no attributes of its own, it only
     * sends. Handing it the server's populated config -- the other half of the
     * 0.3.30 mistake -- describes a client advertising server attributes, which
     * is malformed. This mirrors arduino-esp32's ZigbeeEP::addTimeCluster(),
     * which adds a populated attribute list for the server role and a
     * deliberately empty one for the client.
     */
    ezb_af_endpoint_add_cluster_desc(ep_desc, ezb_zcl_time_create_cluster_desc(&time_cfg, EZB_ZCL_CLUSTER_SERVER));
    ezb_af_endpoint_add_cluster_desc(ep_desc, ezb_zcl_time_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_CLIENT));

    return ep_desc;
}

/*
 * Handset (off-hook emulation) endpoint.
 *
 * Built by hand rather than with ezb_zha_create_on_off_light() so it can
 * declare ON_OFF_OUTPUT: it drives a dry contact, it is not a lamp, and a hub
 * without this project's converter should show it as an output/relay rather
 * than adding a bulb called "Door Opener Mini" to the living room.
 */
static ezb_af_ep_desc_t create_handset_endpoint(uint8_t ep_id)
{
    static const uint8_t app_version = FW_VERSION_APP_U8;
    static const uint8_t hw_version  = HW_VERSION_U8;

    ezb_af_ep_config_t ep_config = {
        .ep_id              = ep_id,
        .app_profile_id     = EZB_AF_HA_PROFILE_ID,
        .app_device_id      = EZB_ZHA_ON_OFF_OUTPUT_DEVICE_ID,
        .app_device_version = 0,
    };

    ezb_zcl_on_off_cluster_server_config_t on_off_cfg = {.on_off = false};

    ezb_af_ep_desc_t ep_desc = ezb_af_create_endpoint_desc(&ep_config);

    /*
     * PowerSource must be set explicitly. Creating the cluster with a NULL
     * config leaves it at EZB_ZCL_BASIC_POWER_SOURCE_DEFAULT_VALUE (0x00,
     * Unknown), and zigbee2mqtt's getter treats 0 as falsy and returns
     * undefined -- which is why the device showed "?" for power where mains
     * devices show "Mains". z2m reads Basic from the FIRST endpoint that has
     * the cluster, so getting it right only on the door-lock endpoint was not
     * enough.
     */
    ezb_zcl_basic_cluster_server_config_t basic_cfg = {
        .zcl_version  = EZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE,
        .power_source = EZB_ZCL_BASIC_POWER_SOURCE_SINGLE_PHASE_MAINS,
    };

    ezb_zcl_cluster_desc_t basic_desc = ezb_zcl_basic_create_cluster_desc(&basic_cfg, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, (void *)ESP_MANUFACTURER_NAME);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, (void *)ESP_MODEL_IDENTIFIER);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_SW_BUILD_ID_ID, (void *)basic_sw_build_id());
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_DATE_CODE_ID, (void *)basic_date_code());
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_APPLICATION_VERSION_ID, (void *)&app_version);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_HW_VERSION_ID, (void *)&hw_version);
    ezb_af_endpoint_add_cluster_desc(ep_desc, basic_desc);

    ezb_af_endpoint_add_cluster_desc(ep_desc, ezb_zcl_identify_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_SERVER));
    ezb_af_endpoint_add_cluster_desc(ep_desc,
                                     ezb_zcl_on_off_create_cluster_desc(&on_off_cfg, EZB_ZCL_CLUSTER_SERVER));

    return ep_desc;
}

/*
 * Call-detect endpoint: a Binary Input, i.e. a sensor.
 *
 * Deliberately no Basic cluster -- Basic is mandatory per device, not per
 * endpoint, and EP2/EP4/EP5 carry it. Adding a partial Basic here is what broke
 * the zigbee2mqtt interview on the diagnostics endpoints (see diag_zb.c).
 */
static ezb_af_ep_desc_t create_call_endpoint(uint8_t ep_id)
{
    ezb_af_ep_config_t ep_config = {
        .ep_id              = ep_id,
        .app_profile_id     = EZB_AF_HA_PROFILE_ID,
        .app_device_id      = EZB_ZHA_SIMPLE_SENSOR_DEVICE_ID,
        .app_device_version = 0,
    };

    ezb_zcl_binary_input_cluster_server_config_t bi_cfg = {
        .out_of_service = false,
        .present_value  = false,
        .status_flags   = 0,
    };

    ezb_af_ep_desc_t ep_desc = ezb_af_create_endpoint_desc(&ep_config);

    ezb_zcl_cluster_desc_t bi_desc = ezb_zcl_binary_input_create_cluster_desc(&bi_cfg, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_binary_input_cluster_desc_add_attr(bi_desc, EZB_ZCL_ATTR_BINARY_INPUT_DESCRIPTION_ID,
                                               (void *)"\x07""ringing");
    ezb_af_endpoint_add_cluster_desc(ep_desc, bi_desc);

    return ep_desc;
}

int8_t tx_power_current_dbm(void)
{
#if CONFIG_DOOR_ENTRY_SIM
    /* No radio in the simulator. Report the top rung so OTA block sizing is not
     * throttled in tests that have no link to be weak. */
    return 20;
#else
    /* Before the first apply, the boot policy has decided the rung but not yet
     * pushed it, so the top of the ladder is the honest answer. */
    return s_tx_power_set ? s_tx_power_applied : s_tx_ladder[0];
#endif
}

/*
 * On-demand OTA check. See OTA_CHECK_EP_ID.
 *
 * A plain On/Off output so it needs no custom converter to be usable: any hub
 * can turn it on, and the firmware treats that as "ask the server for a newer
 * image now" and immediately reports itself back off.
 */
static ezb_af_ep_desc_t create_ota_check_endpoint(uint8_t ep_id)
{
    static const uint8_t app_version = FW_VERSION_APP_U8;
    static const uint8_t hw_version  = HW_VERSION_U8;

    ezb_af_ep_config_t ep_config = {
        .ep_id              = ep_id,
        .app_profile_id     = EZB_AF_HA_PROFILE_ID,
        .app_device_id      = EZB_ZHA_ON_OFF_OUTPUT_DEVICE_ID,
        .app_device_version = 0,
    };

    ezb_zcl_on_off_cluster_server_config_t on_off_cfg = {.on_off = false};

    ezb_af_ep_desc_t ep_desc = ezb_af_create_endpoint_desc(&ep_config);

    /* Mains, explicitly -- a NULL config leaves PowerSource at Unknown, which
     * z2m renders as "?". See the note in create_handset_endpoint(). */
    ezb_zcl_basic_cluster_server_config_t basic_cfg = {
        .zcl_version  = EZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE,
        .power_source = EZB_ZCL_BASIC_POWER_SOURCE_SINGLE_PHASE_MAINS,
    };

    ezb_zcl_cluster_desc_t basic_desc = ezb_zcl_basic_create_cluster_desc(&basic_cfg, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, (void *)ESP_MANUFACTURER_NAME);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, (void *)ESP_MODEL_IDENTIFIER);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_SW_BUILD_ID_ID, (void *)basic_sw_build_id());
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_DATE_CODE_ID, (void *)basic_date_code());
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_APPLICATION_VERSION_ID, (void *)&app_version);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_HW_VERSION_ID, (void *)&hw_version);
    ezb_af_endpoint_add_cluster_desc(ep_desc, basic_desc);

    ezb_af_endpoint_add_cluster_desc(ep_desc, ezb_zcl_identify_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_SERVER));
    ezb_af_endpoint_add_cluster_desc(ep_desc,
                                     ezb_zcl_on_off_create_cluster_desc(&on_off_cfg, EZB_ZCL_CLUSTER_SERVER));

    return ep_desc;
}

static esp_err_t esp_zigbee_create_door_entry_device(void)
{
    ezb_af_device_desc_t dev_desc = ezb_af_create_device_desc();

    ESP_ERROR_CHECK(ezb_af_device_add_endpoint_desc(dev_desc, create_handset_endpoint(HANDSET_EP_ID)));
    ESP_ERROR_CHECK(ezb_af_device_add_endpoint_desc(dev_desc, create_call_endpoint(CALL_EP_ID)));
    ESP_ERROR_CHECK(ezb_af_device_add_endpoint_desc(dev_desc, create_door_lock_endpoint(OPEN_EP_ID)));

    /* Dedicated OTA endpoint, built like the SDK example. See OTA_EP_ID. */
    ESP_ERROR_CHECK(ezb_af_device_add_endpoint_desc(dev_desc, ota_create_endpoint()));

    /* On-demand "check for update now". See OTA_CHECK_EP_ID. */
    ESP_ERROR_CHECK(ezb_af_device_add_endpoint_desc(dev_desc, create_ota_check_endpoint(OTA_CHECK_EP_ID)));

    /* Diagnostics: one Analog Input endpoint per value. See diag_zb.[ch]. */
    ESP_ERROR_CHECK(diag_zb_add_endpoints(dev_desc));
    ESP_ERROR_CHECK(ezb_af_device_desc_register(dev_desc));

    /* Must follow registration: the block size is set on the live endpoint. */
    ESP_ERROR_CHECK(ota_configure(OTA_EP_ID));

    /* Likewise: the Time interface attaches to the live cluster. */
    zbtime_register(OPEN_EP_ID);

    ezb_zcl_core_action_handler_register(esp_zigbee_zcl_core_action_handler);

    return ESP_OK;
}

static esp_err_t esp_zigbee_setup_commissioning(void)
{
    ESP_ERROR_CHECK(ezb_bdb_set_primary_channel_set(ESP_ZIGBEE_PRIMARY_CHANNEL_MASK));
    ESP_ERROR_CHECK(ezb_bdb_set_secondary_channel_set(ESP_ZIGBEE_SECONDARY_CHANNEL_MASK));
    ESP_ERROR_CHECK(ezb_app_signal_add_handler(esp_zigbee_app_signal_handler));
    /* Sleepy end device: radio off between parent polls */
    ezb_nwk_set_rx_on_when_idle(false);
    ezb_nwk_set_fast_poll_interval(FAST_POLL_MS);

    return ESP_OK;
}

/* USB bench power browns the rail out on transmit (see ZB_TX_POWER_* in the
 * header), so derate the radio whenever a USB host is attached and run at full
 * power on field power. Re-checked periodically so plugging or unplugging USB
 * takes effect without a reboot. */
static uint8_t tx_ladder_len(void)
{
    return (uint8_t)(sizeof(s_tx_ladder) / sizeof(s_tx_ladder[0]));
}

/* Nearest ladder rung at or below `dbm`, so a remembered good power maps back
 * onto the ladder even if the rungs are later retuned. */
static uint8_t tx_ladder_index_for(int8_t dbm)
{
    for (uint8_t i = 0; i < tx_ladder_len(); i++) {
        if (s_tx_ladder[i] <= dbm) {
            return i;
        }
    }
    return (uint8_t)(tx_ladder_len() - 1);
}

static void tx_power_update(void)
{
    bool usb = usb_serial_jtag_is_connected();
    int8_t desired;

    if (usb) {
        /* Forced derate: USB power back-drives the buck, so full power browns
         * out the rail regardless of what the ladder thinks. */
        desired = ZB_TX_POWER_USB_DBM;
    } else {
        uint8_t idx = diag_tx_index();
        if (idx >= tx_ladder_len()) {
            idx = 0;
            diag_set_tx_index(0);
        }
        desired = s_tx_ladder[idx];
    }

    if (s_tx_power_set && desired == s_tx_power_applied) {
        return;
    }

    ezb_set_tx_power(desired);
    s_tx_power_applied = desired;
    s_tx_power_set = true;

    int8_t actual = 0;
    ezb_get_tx_power(&actual);
    diag_note_tx(actual, diag_tx_index());
    ESP_LOGW(TAG, "TX power %d dBm (%s)", actual,
             usb ? "USB host attached, derated"
                 : "field power, ladder rung");
}

static void tx_power_recheck(void *arg)
{
    tx_power_update();
}

static void esp_zigbee_stack_main_task(void *pvParameters)
{
    esp_zigbee_config_t config = ESP_ZIGBEE_DEFAULT_CONFIG();

    ESP_ERROR_CHECK(esp_zigbee_init(&config));

    tx_power_update();

    const esp_timer_create_args_t tx_power_args = {
        .callback = tx_power_recheck,
        .name = "tx_power_recheck",
    };
    ESP_ERROR_CHECK(esp_timer_create(&tx_power_args, &s_tx_power_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_tx_power_timer, (uint64_t)ZB_TX_POWER_RECHECK_MS * 1000));

    const esp_timer_create_args_t parent_review_args = {
        .callback = parent_review_tick,
        .name     = "parent_review",
    };
    ESP_ERROR_CHECK(esp_timer_create(&parent_review_args, &s_parent_review_timer));

    const esp_timer_create_args_t downlink_args = {
        .callback = downlink_watch_tick,
        .name     = "downlink_watch",
    };
    ESP_ERROR_CHECK(esp_timer_create(&downlink_args, &s_downlink_watch_timer));

    const esp_timer_create_args_t unjoined_args = {
        .callback = unjoined_restart,
        .name = "unjoined_restart",
    };
    ESP_ERROR_CHECK(esp_timer_create(&unjoined_args, &s_unjoined_restart_timer));

    ESP_ERROR_CHECK(esp_zigbee_setup_commissioning());

    ESP_ERROR_CHECK(esp_zigbee_create_door_entry_device());

    ESP_ERROR_CHECK(esp_zigbee_start(false));

    esp_zigbee_launch_mainloop();

    esp_zigbee_deinit();

    vTaskDelete(NULL);
}

#endif /* !CONFIG_DOOR_ENTRY_SIM */

#ifdef CONFIG_PM_ENABLE
static esp_err_t esp_pm_light_sleep_config(void)
{
    esp_pm_config_t pm_config = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
        .light_sleep_enable = true,
#endif
    };
    return esp_pm_configure(&pm_config);
}
#endif

/* One line per fact, so a serial capture taken months from now still says what
 * was running and how it got here. */
static void boot_banner(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    uint8_t mac[8] = {0};
    esp_read_mac(mac, ESP_MAC_IEEE802154);

    ESP_LOGW(TAG, "==== door entry boot ====");
    ESP_LOGW(TAG, "firmware %s, built %s %s, IDF %s", app->version, app->date, app->time, app->idf_ver);
    ESP_LOGW(TAG, "IEEE 0x%02x%02x%02x%02x%02x%02x%02x%02x",
             mac[7], mac[6], mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]);
    ESP_LOGW(TAG, "reset reason: %s", diag_reset_reason_name(diag_boot_reset_reason()));
}

#if !CONFIG_DOOR_ENTRY_SIM
/*
 * Decide where on the TX ladder this boot starts, from how the chip got here.
 *
 * A brownout is the single most useful signal this board can give us: it means
 * the 3V3 rail actually collapsed, which is exactly what a supply that cannot
 * source the peak transmit current looks like. Step straight down a rung rather
 * than waiting for six more failed joins to work it out.
 */
static void apply_boot_ladder_policy(void)
{
    int reason = diag_boot_reset_reason();

    switch (reason) {
    case ESP_RST_POWERON:
    case ESP_RST_EXT:
    case ESP_RST_UNKNOWN:
        /* Someone intervened — give full power a clean run. If the install is
         * genuinely marginal the escalation below rebuilds within minutes. */
        diag_reset_ladder();
        s_ladder_fresh_from_poweron = true;
        ESP_LOGI(TAG, "Power-on: starting at the top of the TX ladder");
        break;
    case ESP_RST_BROWNOUT: {
        uint8_t idx = diag_tx_index();
        if (idx + 1 < tx_ladder_len()) {
            diag_set_tx_index(idx + 1);
            diag_note_ladder_step();
            /* Remember that this rung actually failed here, so the recovery
             * climb never retries it. Otherwise a supply that cannot hold the
             * higher power would brown out, drop back, wait 24 h, and brown out
             * again -- forever. */
            if (idx + 1 > diag_tx_ceiling()) {
                diag_set_tx_ceiling(idx + 1);
            }
            ESP_LOGE(TAG, "BROWNOUT on the last boot — the 3V3 rail collapsed. "
                          "Dropping TX power to %d dBm and capping recovery there.", s_tx_ladder[idx + 1]);
        } else {
            ESP_LOGE(TAG, "BROWNOUT on the last boot and already at the bottom rung (%d dBm). "
                          "The supply cannot run this board.", s_tx_ladder[idx]);
        }
    } break;
    default: {
        /* A software restart from one of the watchdogs. Full power has now
         * failed repeatedly, so trade a rung for the chance that the supply
         * simply cannot sustain it — the USB failure mode, which never trips a
         * brownout and so is invisible to the check above. */
        uint32_t restarts = diag_get()->unjoined_restarts;
        uint8_t  idx      = diag_tx_index();

        if (restarts >= ZB_RESTARTS_BEFORE_TX_STEP && idx + 1 < tx_ladder_len()) {
            diag_set_tx_index(idx + 1);
            diag_note_ladder_step();
            diag_clear_unjoined_restarts();
            /* Cap recovery here too. This is the supply-sag failure that never
             * trips the brownout detector, so without a ceiling the 24 h climb
             * would walk straight back into the same nine-minute cycle of
             * restarts it just escaped. */
            if (idx + 1 > diag_tx_ceiling()) {
                diag_set_tx_ceiling(idx + 1);
            }
            ESP_LOGW(TAG, "%lu restarts at %d dBm without joining; stepping down to %d dBm and capping recovery",
                     (unsigned long)restarts, s_tx_ladder[idx], s_tx_ladder[idx + 1]);
        } else {
            ESP_LOGI(TAG, "Keeping TX ladder rung %u across the restart (%lu unjoined restarts)",
                     idx, (unsigned long)restarts);
        }
    } break;
    }
    diag_commit(true);
}
#endif

void app_main(void)
{
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* Diagnostics live in this partition, so recover it rather than aborting. */
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);

    diag_init();
    boot_banner();
    diag_dump("previous session");

    /* Before anything Zigbee, so diagnostics survive a stack that never joins. */
    ESP_ERROR_CHECK(early_diag_init());

#ifdef CONFIG_PM_ENABLE
    ESP_ERROR_CHECK(esp_pm_light_sleep_config());
#endif

#if CONFIG_DOOR_ENTRY_SIM
    ESP_LOGI(TAG, "SIM build: Zigbee stack stubbed, GPIO logic live (press the CALL button)");
    ESP_ERROR_CHECK(deferred_driver_init());
#else
    ESP_ERROR_CHECK(nvs_flash_init_partition(ESP_ZIGBEE_STORAGE_PARTITION_NAME));
    apply_boot_ladder_policy();

    /*
     * Let the rail settle before the radio is switched on. This board is wired
     * into the entryphone through screw terminals, and pushing those home by
     * hand bounces the supply; bringing a 20 dBm transmitter up into that is a
     * good way to brown out a boot that would otherwise have been fine. The
     * door logic is already running by this point -- only the radio waits.
     */
    ESP_LOGI(TAG, "Settling for %d ms before starting the radio", ZB_BOOT_SETTLE_MS);
    vTaskDelay(pdMS_TO_TICKS(ZB_BOOT_SETTLE_MS));

    ESP_LOGI(TAG, "Start ESP Zigbee Stack");
    xTaskCreate(esp_zigbee_stack_main_task, "Zigbee_main", 4096, NULL, 5, NULL);
#endif
}

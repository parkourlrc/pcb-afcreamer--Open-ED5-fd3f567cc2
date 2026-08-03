/*
 * Door entry controller — ESP32-H2 carrier board / DevKitM-1 prototype.
 *
 * Zigbee end device:
 *   EP2     On/Off       -> U4 AQY212GS "HANDSET" dry contact (J4), latched
 *                            declared ON_OFF_OUTPUT, not a light
 *   EP3     Binary Input <- U5 LTV-814 "CALL_DETECT" opto (J5), active-low ringing
 *                            an input, so not writable as a switch
 *   EP4     On/Off       -> atomic open sequence (off-hook, release pulse, on-hook)
 *                            the ONLY route to the door-release contact
 *   EP5     OTA Upgrade  -> firmware updates over the air
 *   EP6-10  Analog Input -> diagnostics (uptime, brownouts, boots, join fails, tx)
 */

#pragma once

/* GPIO mapping — ESP32-H2 SuperMini outer-row GPIOs, shared unchanged by the
 * Door-Opener-Mini board and its breadboard prototype, so the same binary flashes
 * to both. (The original machined carrier board used IO4/IO5/IO22.) */
#define DOOR_GPIO        11 /* IO11 -> R7 -> U3 LED, 100k pulldown */
#define HANDSET_GPIO     12 /* IO12 -> R8 -> U4 LED, 100k pulldown */
#define CALL_DETECT_GPIO 10 /* IO10 <- U5 output, R12 10k pull-up, low = buzzing */

/* How long the DOOR contact stays closed per "on" command */
#define DOOR_PULSE_MS 1500

/* Call input sampling: the ED5 call tone is a pulsed tone (per its datasheet),
 * so the BZ signal pulses the opto rather than sitting steady --
 * so treat "any low sample in the last CALL_HOLD_MS" as active. Sampling only
 * runs while a call is in progress; when idle the input is a wake interrupt. */
#define CALL_SAMPLE_PERIOD_MS 10

/* The real Entrotec buzz is PULSED, not the steady DC level first assumed: it
 * measured ON 1.05 s / OFF 0.55 s on a ~1.6 s period (timed from Home
 * Assistant's recorder on the installed board, 2026-07-28). The earlier
 * "0.88 V DC, AC = 0" bench reading was a true-RMS meter averaging a ~0.6 Hz
 * square wave - its AC range is AC-coupled and rolls off below a few Hz.
 *
 * The hold must therefore span the OFF gap, or every pulse becomes a separate
 * ringing event: one buzz produced ~11 of them at 300 ms, which also defeats
 * the `for: 00:00:01` debounce on the Home Assistant notify automation.
 * 2000 ms gives 3.6x margin over the measured 550 ms gap. */
#define CALL_HOLD_MS          2000

/* Poll cadence (= incoming command latency, sets the idle power floor).
 * After a buzz the device polls fast for a while so the door command that
 * usually follows lands quickly. */
#define IDLE_POLL_MS         2000
#define FAST_POLL_MS         400
#define FAST_POLL_WINDOW_MS  (120 * 1000)

/* Parent poll interval while an OTA image is downloading.
 *
 * This device is a sleepy end device, so it receives exactly one OTA block per
 * poll -- the poll interval, not the radio, is the transfer rate. Measured at
 * the 2000 ms idle cadence: ~50 bytes per 2.4 s, i.e. ~20 B/s, which works out
 * at over seven hours for a ~540 KB image.
 *
 * 100 ms brings that to a few minutes. It is only in force during a transfer,
 * and the board is mains powered off the entryphone's VT rail, so the extra
 * poll traffic costs nothing that matters. */
#define OTA_POLL_MS          50

/* How often to ask the coordinator whether a newer image exists.
 *
 * Needed because this device cannot be *told* about an update: the
 * esp-zigbee-lib 2.x OTA client rejects z2m's Image Notify (payloadType 0)
 * with UNSUP_COMMAND, so the "check for update" button never reaches us. See
 * ota.h. Asking on a timer is the only way an update lands without a reboot.
 *
 * esp-zigbee-lib 1.5.0 did this itself via the OTA client's timer_query
 * attribute, default 24 h; 2.x dropped it, so it is reimplemented here.
 *
 * ~6 h is a compromise: a scheduled update is picked up the same day without
 * making the device chatty. The query is two small frames and costs nothing on
 * a mains-powered board.
 *
 * 367 minutes, NOT 360. Both this timer and DIAG_REPORT_INTERVAL_MS start at
 * boot, and 360 is an exact multiple of 15 -- so every single OTA query landed
 * in the same instant as a diagnostics burst (five Analog Input reports plus
 * five default responses), and the download never started. Observed on the
 * installed board 2026-07-30: the server offered the image, delivery was
 * acked, and the device then asked for no blocks at all.
 *
 * 367 is prime, so successive queries walk through every offset modulo the
 * 15-minute diagnostics tick instead of resonating with it. */
#define OTA_QUERY_INTERVAL_MS (367 * 60 * 1000)

/* Automatic recovery after a transfer dies part-way.
 *
 * A 550 KB image over a mesh takes ~25 min, and one route collapse anywhere in
 * that window ends it -- observed at 92% on 2026-07-30. The ZCL client cannot
 * resume: it always reopens at fileOffset 0, and esp-zigbee-lib exposes no way
 * to seed a starting offset, so the only recovery available is to try the whole
 * thing again. Doing that automatically is the difference between "eventually
 * updates itself" and "waits six hours, fails again, forever".
 *
 * Backoff doubles to a ceiling, so a link that is briefly bad recovers quickly
 * and a link that is properly broken is not hammered: 2, 4, 8, 16, 16 min. The
 * budget resets on any query the device did not schedule itself -- the button,
 * a join, or the periodic timer. */
#define OTA_RETRY_BASE_MS (2 * 60 * 1000)
#define OTA_RETRY_MAX     (5)

/* There is deliberately NO Zigbee endpoint for the door-release contact.
 *
 * It used to be EP1, exposed as "Release door (advanced)". On its own it does
 * nothing -- the entryphone ignores the release unless the handset is already
 * off-hook -- so it was a footgun on the dashboard rather than a control. More
 * importantly, removing it means there is now no route to the release contact
 * that bypasses the open sequence, which is the interlock the whole design
 * rests on. The contact is driven only by open_task, via DOOR_GPIO. */
#define HANDSET_EP_ID 2
#define CALL_EP_ID    3
/* EP4 is a ZHA Door Lock, not an On/Off switch.
 *
 * It used to be On/Off, which meant any hub that does not have this project's
 * zigbee2mqtt converter saw the front-door release as a light bulb. "Turn on
 * all the lights" would then unlock the building's front door -- the obvious
 * first thing anyone does after pairing. Presenting it as a lock fixes both
 * halves: hubs show it as a lock, and lock semantics get the special handling
 * they deserve (Alexa and Google require a voice PIN to unlock, and never
 * include locks in "turn on the lights").
 *
 * The ZCL UnlockDoor command runs the same open sequence On/Off "on" used to.
 * LockState is reported back as LOCKED once the sequence finishes, because the
 * strike is momentary -- it is never actually held unlocked. */
#define OPEN_EP_ID    4

/* OTA Upgrade client, on its own endpoint built the way the esp-zigbee-sdk
 * ota_client example builds it (bare endpoint + basic + identify + OTA client)
 * rather than bolted onto a ZHA device endpoint.
 *
 * Attached to EP1 everything the device *initiates* worked -- the whole 540 KB
 * transfer -- but the unsolicited Image Notify came back UNSUP_COMMAND, which
 * is what makes z2m's "check for update" button fail. The suspicion is that
 * ezb_zha_create_on_off_light() finalises its endpoint's command dispatch, so a
 * cluster added afterwards lands in the descriptor (z2m does see out-cluster
 * 25) but not in the runtime handler table. */
#define OTA_EP_ID     5

/* Diagnostics endpoints, one Analog Input each. The 2.x API has no diagnostics
 * cluster and no way to add arbitrary attributes to an existing one, so a
 * standard cluster per value is the idiomatic route. The converter marks them
 * `diagnostic`, which files them under Home Assistant's Diagnostic section
 * rather than beside the door controls. See diag_zb.[ch]. */
#define DIAG_EP_UPTIME     6
#define DIAG_EP_BROWNOUTS  7
#define DIAG_EP_BOOTS      8
#define DIAG_EP_JOIN_FAILS 9
#define DIAG_EP_TX_POWER   10

/* Radio transmit power actually in force, in dBm.
 *
 * The OTA client sizes its download blocks from this -- see
 * ota_block_size_for_tx(). Returns the top ladder rung on builds with no radio.
 */
int8_t tx_power_current_dbm(void);

/* On-demand "check for update now", as an On/Off endpoint so any hub can use it.
 *
 * The server-initiated push (Image Notify, which is what z2m's own OTA button
 * sends) is answered by this device with UNSUP_COMMAND and cannot be fixed from
 * here -- see ota.h. That leaves the client-initiated query as the only way an
 * update ever starts, and until now the only way to trigger one was to wait for
 * the timer or reboot the board.
 *
 * Turning this endpoint on fires a Query Next Image immediately and then
 * springs back to off, so it behaves like a button rather than a switch. */
#define OTA_CHECK_EP_ID 11

/* How often the diagnostics values are pushed.
 *
 * This doubles as the liveness signal: uptime climbing every 15 min is how you
 * know the board is alive without opening the handset, and a sensor going
 * stale in Home Assistant is the earliest warning that it is not. Frequent
 * enough to notice within a quarter hour, rare enough to be invisible traffic. */
#define DIAG_REPORT_INTERVAL_MS (15 * 60 * 1000)

/* ------------------------------------------------ atomic open sequence (EP4)
 *
 * The Entrotec interlock means the door release only works while the handset is
 * off-hook, so opening the door is a *sequence*, not a single contact closure.
 * Home Assistant used to drive that sequence itself over three separate Zigbee
 * round trips; if HA, MQTT or the network died between the first and last step
 * the handset was left closed and the entryphone stuck off-hook. The failsafe
 * automation meant to catch that ran inside the same HA instance that had died.
 *
 * EP4 makes it one command: on receiving On/Off "on", the firmware runs
 * off-hook -> wait -> release pulse -> wait -> on-hook, atomically and with no
 * further network traffic required.
 *
 * Timings are ED5-bounded (see README "ED5 system timings"): the handset must be
 * off-hook within ~30 s of the ring, after which there is a ~2 min conversation
 * window, and a release press unlocks the door for ~10 s. */
#define OPEN_ANSWER_DELAY_MS 2000 /* off-hook -> release; let the line establish */
#define OPEN_HOLD_MS         3000 /* release -> on-hook; hold while the lock latches */

/* Independent off-hook guard.
 *
 * Armed inside handset_set(true) and cleared inside handset_set(false), so it
 * covers EVERY path that closes the contact -- the open sequence, a direct EP2
 * command from z2m, or a stuck sequence task -- not just the happy path. It is
 * an esp_timer, deliberately: it runs in the timer task and therefore cannot be
 * starved by the open or call task wedging.
 *
 * 30 s is comfortably inside the ED5's ~2 min conversation window, so this never
 * cuts a legitimate sequence (which completes in ~5 s) short. */
#define HANDSET_GUARD_MS (30 * 1000)

/* Scan every 2.4 GHz channel so the device finds whatever channel
 * the zigbee2mqtt coordinator runs on. */
#define ESP_ZIGBEE_PRIMARY_CHANNEL_MASK   (0x07FFF800U)
#define ESP_ZIGBEE_SECONDARY_CHANNEL_MASK (0x07FFF800U)

/* Radio TX power in dBm (max 20), selected from how the board is being powered.
 * The v0.1 Mini board leaves the module's 5V pin unconnected, so USB bench power
 * reaches the rail through the module's own LDO and back-drives the MPM3610
 * output (VIN12 measured 2.7 V). At full power the transmit current sags that
 * rail badly enough that a join never completes, so the radio is derated while a
 * USB host is attached. In the entryphone there is no USB and the buck drives the
 * rail properly, so full power (and full range) is used.
 *
 * CAVEAT: detection is usb_serial_jtag_is_connected(), which needs SOF packets
 * from a real USB host. A plain charger or power bank reads as DISCONNECTED and
 * the radio will stay at full power - so bench-power this board from a PC, not a
 * charger, or it will fail to join exactly as it did before this workaround. */
#define ZB_TX_POWER_FIELD_DBM  20
#define ZB_TX_POWER_USB_DBM     8
#define ZB_TX_POWER_RECHECK_MS (5 * 1000)

/* TX power ladder, highest first.
 *
 * NOTE: this is now stepped down ONLY by a brownout reset — hard evidence that
 * the 3V3 rail actually collapsed. It is deliberately NOT stepped on join
 * failures: the flight recorder has never recorded a brownout on this board, so
 * the supply-sag premise the ladder was originally built for is unsupported,
 * and cutting transmit power when the coordinator is unreachable makes a range
 * problem worse rather than better. Repeated join failures are handled by
 * restarting at full power instead (ZB_UNJOINED_RESTART_MS).
 *
 * A genuine power-on always returns to the top rung.
 *
 * Note the top rung is aspirational: requesting 20 dBm reads back as 14 dBm
 * from ezb_get_tx_power(), so 14 is this radio's real ceiling. */
#define ZB_TX_POWER_LADDER { 20, 14, 8, 4, 0 }

/*
 * Self-restarts at full power to tolerate before trading away range.
 *
 * Restarting is tried first because it costs nothing and fixes the common case
 * (a stack that cannot rejoin). Only once that has repeatedly failed does the
 * radio step down a rung — which covers a supply too weak for full power but not
 * weak enough to trip the brownout detector. That combination is real: the
 * documented USB-power failure (20 dBm would not join, 8 dBm would) happened
 * with a brownout count of zero, so the detector cannot see it.
 *
 * At ~3 min per rejoin restart this is roughly 9 minutes at full power first.
 */
#define ZB_RESTARTS_BEFORE_TX_STEP 3

/*
 * How long the link must stay up before the ladder tries a rung higher.
 *
 * Without this the ladder is a one-way ratchet: a single transient -- inrush
 * when the board is first plugged in, a brownout during a storm -- permanently
 * costs range, and nothing ever gives it back short of someone pressing RST.
 * For a board expected to sit in a handset for years that is the wrong
 * default.
 *
 * Climbing is cheap to get wrong and cheap to undo: if the supply genuinely
 * cannot sustain the higher rung, the next brownout steps straight back down
 * and the 24 h clock restarts. So the device converges on the highest power its
 * particular installation can actually hold, rather than the lowest it ever
 * needed. Whoever builds one of these gets it tuned to their entryphone
 * without knowing the ladder exists.
 */
#define ZB_LADDER_RECOVERY_MS (24 * 60 * 60 * 1000)

/* Settle time between deciding to restart and actually restarting, so the
 * diagnostics commit and the log line make it out first. */
#define ZB_RESTART_DELAY_MS 500

/* If the device has still not joined after this long, restart and start over
 * from the top of the ladder. Self-heal, so an unattended board recovers on its
 * own instead of waiting to be noticed.
 *
 * Was 30 min, which was far too slow to be useful. With ZB_RESTARTS_BEFORE_TX_STEP
 * on top of it, adapting the transmit power took three restarts -- ninety
 * minutes -- and on 2026-07-30 the board sat unreachable for half an hour
 * racking up 471 failed joins without ever trying a lower rung. Five minutes
 * still filters out a brief outage while getting a front door back in a time a
 * person would tolerate. */
#define ZB_UNJOINED_RESTART_MS (5 * 60 * 1000)

/* Consecutive failed joins at one rung before stepping the transmit power down
 * *without* waiting for a restart.
 *
 * Joins are retried about once a second, so this is roughly half a minute at
 * each power level. Deliberately does NOT set the recovery ceiling: a failed
 * join means "nobody answered", which is just as likely to be no router in
 * range as a supply that cannot hold the power. Only an actual brownout is
 * evidence strong enough to cap the ladder permanently. */
#define ZB_JOIN_FAILS_BEFORE_TX_STEP (30)

/* Let the supply settle before the radio is switched on.
 *
 * The board is powered from the entryphone through screw terminals, and pushing
 * those home by hand makes the rail bounce. Bringing a 20 dBm transmitter up
 * into that is how you get a brownout in the first few seconds of a boot that
 * would otherwise have been fine. Costs three seconds of a boot that already
 * takes two, and the door logic is live throughout -- only the radio waits. */
#define ZB_BOOT_SETTLE_MS (3000)

/* How often to re-run parent selection.
 *
 * A Zigbee end device chooses a parent when it joins and then keeps it for as
 * long as it appears to work -- it never asks whether something better has
 * appeared since. Whatever router answered during installation is therefore
 * permanent, which is how this board ended up living behind a smart plug in a
 * bedroom, two hops from a coordinator it had never once reached directly.
 *
 * There is no API to re-select a parent in place, so the review is a restart:
 * the device rejoins with the credentials it already holds and the stack picks
 * afresh from whatever is actually in range now. That is a SECURED REJOIN, so
 * it needs no permit-join window and no human -- verified on this board, which
 * rejoined at 23:29:37 on 2026-07-30 with the join window four minutes shut.
 *
 * 25 hours, not 24, and deliberately so: ZB_LADDER_RECOVERY_MS is 24 h and both
 * are armed on join. Equal periods would fire together every time, exactly the
 * resonance that stopped OTA working when the query interval was a multiple of
 * the diagnostics tick. An hour of offset lets the power climb happen first and
 * be judged on its own. */
#define ZB_PARENT_REVIEW_MS (25 * 60 * 60 * 1000)

/* If the review lands while the device is busy, look again after this long
 * rather than waiting another day. */
#define ZB_PARENT_REVIEW_RETRY_MS (30 * 60 * 1000)

/* Joined, but nothing has been received from the coordinator for this long.
 *
 * The failure that stranded the board on 2026-07-30 was one-directional: its
 * reports were arriving, so it believed it was fine, while every command sent
 * to it was silently dropped by a parent that had stopped forwarding. Nothing
 * in Zigbee tells an end device that, so it sat there for half an hour.
 *
 * Every attribute report draws a ZCL Default Response back, so downlink traffic
 * is both regular and predictable: silence for longer than two diagnostics
 * intervals means the return path is gone, whatever the network layer thinks.
 * The cure is a restart, which forces a fresh parent selection. */
#define ZB_DOWNLINK_SILENCE_MS (35 * 60 * 1000)

/* How long to let a rejoin keep failing before restarting the chip.
 *
 * A device that holds credentials never steers, so when BDB reboot commissioning
 * fails it retries the same failing call forever and stays invisible to the
 * coordinator - observed on the real install, 5 power cycles in a row all stuck
 * in "BDB Device Reboot failed with status(0x03)". A clean restart recovers
 * where retrying does not, so bound the retrying and take that escape hatch. */
#define ZB_REJOIN_RESTART_MS (3 * 60 * 1000)

/* Grace period after losing the parent before restarting to look for it again.
 *
 * This closes the failure that stranded the board for ten days: it was joined,
 * lost contact, and — because a non-factory-new device never steers — sat
 * silent forever while the coordinator's queued messages expired. A restart
 * costs nothing and gets it hunting again. Long enough not to react to a
 * momentary blip. */
#define ZB_PARENT_LOST_RESTART_MS (5 * 60 * 1000)

/* User button: the SuperMini's BOOT button on IO9. J1 pin 9 is not connected on
 * the carrier board, so the module's own button is free for this. (The RST
 * button is wired to CHIP_EN in hardware and always works - it needs no
 * firmware support at all.) Short press dumps diagnostics to the console; a
 * long press factory resets and restarts, which is the only local recovery
 * path when the coordinator has force-removed the device. */
#define BUTTON_GPIO           9
#define BUTTON_POLL_MS        50
#define BUTTON_LONG_PRESS_MS  5000

/* Periodic snapshot of the three signal GPIOs into the diagnostics record. */
#define DIAG_GPIO_SNAPSHOT_MS (5 * 1000)

/* Repeat the diagnostics dump this long after boot when a USB host is present.
 * The boot-time dump at ~450 ms is missed by any capture, because the
 * USB-Serial/JTAG port re-enumerates on reset and the host reattaches later. */
#define DIAG_BOOT_DUMP_MS (3 * 1000)

#define ESP_ZIGBEE_STORAGE_PARTITION_NAME "zb_storage"

/* ZCL character strings: 1-byte length prefix. z2m matches its converter
 * on the model identifier, so keep these in sync with zigbee2mqtt/door-entry.js */
#define ESP_MANUFACTURER_NAME "\x07""Creamer"
#define ESP_MODEL_IDENTIFIER  "\x0a""door-entry"

/* ------------------------------------------------------------- versioning */

/* Firmware version. 0.3.0 is the first explicitly versioned build; earlier
 * unversioned images reported only a git hash and had no OTA support.
 *
 * FW_VERSION_U32 is what the Zigbee OTA Upgrade cluster compares to decide
 * whether an offered image is newer, so it MUST increase monotonically with
 * every released build. Bump it before generating an .ota file, or the device
 * will refuse the upgrade as not-newer.
 *
 * Keep FW_VERSION_STR, the three components, and PROJECT_VER in CMakeLists.txt
 * consistent; a build-time assert in ota.c checks the string against the parts. */
#define FW_VERSION_MAJOR 0
#define FW_VERSION_MINOR 3
#define FW_VERSION_PATCH 32
#define FW_VERSION_STR   "0.3.32"

#define FW_VERSION_U32                                                      \
    (((uint32_t)(FW_VERSION_MAJOR) << 16) | ((uint32_t)(FW_VERSION_MINOR) << 8) \
     | (uint32_t)(FW_VERSION_PATCH))

/* ZCL ApplicationVersion is only a uint8, so it cannot hold the full version.
 * Pack major and minor into a nibble each -- truncating FW_VERSION_U32 instead
 * reported 0 for 0.3.0, since the low byte is the patch level. SWBuildID
 * carries the exact version; this is a coarse secondary indicator. */
#define FW_VERSION_APP_U8 \
    ((uint8_t)((((FW_VERSION_MAJOR) & 0x0F) << 4) | ((FW_VERSION_MINOR) & 0x0F)))

/* Board revision reported as the ZCL HWVersion attribute. The installed board
 * is electrically v0.2 (R11 4k7 -> 22k for call detect). */
#define HW_VERSION_U8 2

/* ZCL SWBuildID (0x4000) and DateCode (0x0006). z2m surfaces these as the
 * device's "Firmware version" and "Firmware build date" -- without them the
 * fields are simply blank, which is why no version showed before 0.3.0.
 *
 * Both are length-prefixed ZCL character strings. The prefix is built at
 * runtime rather than hand-written: it used to be a literal "\x05", and bumping
 * 0.3.9 -> 0.3.10 made the string a character longer than the prefix claimed,
 * which truncates the reported version instead of failing loudly. */
const char *basic_sw_build_id(void);
const char *basic_date_code(void);

/* Compile date as YYYYMMDD. __DATE__ is "Mmm DD YYYY", so it is reformatted at
 * startup rather than here; this is the buffer size (8 chars + length byte). */
#define ESP_DATE_CODE_LEN 8

/* Sleepy end device: light sleep between parent polls. The keepalive value
 * here only covers the window before the first join; the real poll cadence
 * is set from IDLE_POLL_MS/FAST_POLL_MS once on the network. */
#define ESP_ZIGBEE_ZED_CONFIG()                        \
    {                                                  \
        .device_type = EZB_NWK_DEVICE_TYPE_END_DEVICE, \
        .install_code_policy = false,                  \
        .zed_config = {                                \
            .ed_timeout = EZB_NWK_ED_TIMEOUT_64MIN,    \
            .keep_alive = 4000,                        \
        },                                             \
    }

#define ESP_ZIGBEE_PLATFORM_CONFIG()                                 \
    {                                                                \
        .storage_partition_name = ESP_ZIGBEE_STORAGE_PARTITION_NAME, \
        .radio_config = {                                            \
            .radio_mode = ESP_ZIGBEE_RADIO_MODE_NATIVE,              \
        },                                                           \
    }

#define ESP_ZIGBEE_DEFAULT_CONFIG()                      \
    {                                                    \
        .device_config = ESP_ZIGBEE_ZED_CONFIG(),        \
        .platform_config = ESP_ZIGBEE_PLATFORM_CONFIG(), \
    }

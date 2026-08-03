/*
 * Zigbee OTA Upgrade client for the door entry controller.
 *
 * The board sits inside the ED5 handset, which is easy enough to open, so this
 * is a convenience rather than a rescue: before it existed every firmware
 * change meant unclipping the handset, unplugging the harness and finding a USB
 * cable. Annoying, not dangerous. The image arrives over the 802.15.4 radio via
 * the ZCL OTA Upgrade cluster (0x0019) -- there is no Wi-Fi on the ESP32-H2, so
 * esp_https_ota does not exist as an option and this is the only remote path.
 *
 * Safety model: partitions.csv provides ota_0/ota_1 and
 * CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE makes a freshly written image
 * PENDING_VERIFY. ota_mark_valid_on_join() is the only thing that confirms it,
 * and it is deliberately called from the "joined the network" path rather than
 * from app_main: an image that boots but cannot get on the network is the one
 * failure OTA cannot talk its way out of, so it must NOT self-approve.
 */

#pragma once

#include <stdint.h>

#include "esp_err.h"

#include "ezbee/zcl/zcl_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Manufacturer code and image type in the OTA file header. The device only
 * accepts an offered image whose codes match these, so they must equal the
 * values passed to the image builder and listed in the zigbee2mqtt OTA index.
 *
 * 0x131B is Espressif's Zigbee manufacturer code, reused here because this is
 * not a certified product with an allocation of its own. Matching happens
 * against a local z2m index file rather than the public OTA index, so the
 * distinctive image type is what keeps this from colliding with any real
 * Espressif device.
 */
#define OTA_MANUF_CODE (0x131B)
#define OTA_IMAGE_TYPE (0xDE01) /* "DE" for door entry */

/* Largest block we will ever ask for.
 *
 * Was 223 -- the most that fits a single APS frame in the abstract -- which was
 * never achievable and never actually used: zigbee2mqtt silently clamped every
 * request to its own configured maximum, and that clamp is the only reason
 * transfers worked at all. Once security and, on a routed path, source-route
 * overhead are subtracted, roughly 64 bytes of payload survive on a direct link
 * and fewer through a relay. Asking for more than can be carried does not fail
 * loudly; the coordinator simply refuses to send with MESSAGE_TOO_LONG and the
 * transfer stalls with no explanation reaching the device. */
#define OTA_BLOCK_SIZE_MAX (64)

/*
 * Download block size: an opening guess from transmit power, then tuned by
 * failure.
 *
 * The binding constraint is frame size, not airtime, and what determines it is
 * how many hops the image has to cross -- which the device cannot see. Transmit
 * power correlates with it (a derated radio is more likely to be relayed) so it
 * makes a reasonable first guess, but it is only a guess, and on somebody
 * else's mesh it may be a bad one: a board at full power can still be three
 * hops from the coordinator.
 *
 * So the guess is not trusted. Every aborted transfer steps the size down one
 * notch before the retry, and a fresh attempt starts over from the power-based
 * guess. A build on unknown topology therefore finds a size that works by
 * trying, rather than by assuming anything about the network it landed in.
 *
 * Block size is the transfer's speed control -- fewer, larger frames finish
 * sooner -- but it is also a robustness control, and on a weak link those pull
 * opposite ways. Two things go wrong as the link degrades. A larger frame is
 * longer on air and has more chance of being corrupted or colliding. And a
 * derated radio ends up routed through a relay, where source-route overhead
 * eats into the usable APS payload: on 2026-07-30 at 8 dBm over one relay the
 * coordinator could not even send 64-byte blocks and returned
 * MESSAGE_TOO_LONG, while 48 went through.
 *
 * Transmit power is the proxy for link margin the device already tracks, so it
 * drives the choice: run fast when the radio is at full power and a direct
 * route is likely, and back off to small frames when it is not. The ladder is
 * ZB_TX_POWER_LADDER = {20, 14, 8, 4, 0} dBm.
 */
uint16_t ota_block_size_for_tx(int8_t tx_dbm);

/*
 * Build the dedicated OTA endpoint (bare endpoint + basic + identify + OTA
 * client), mirroring the esp-zigbee-sdk ota_client example. Add the returned
 * descriptor to the device descriptor before registering it.
 */
ezb_af_ep_desc_t ota_create_endpoint(void);

/* Apply post-registration settings (download block size). Call after
 * ezb_af_device_desc_register(). */
esp_err_t ota_configure(uint8_t ep_id);

/*
 * Dispatch an OTA-related ZCL core action. Returns true if the callback was an
 * OTA one and has been handled, so the caller can fall through to its own
 * handling otherwise.
 */
bool ota_handle_zcl_action(ezb_zcl_core_action_callback_id_t callback_id, void *message);

/*
 * Confirm the running image after it has proven it can join the network.
 *
 * Safe and cheap to call on every join: it does nothing unless the image is
 * actually PENDING_VERIFY. If it is never called -- because a bad image never
 * joins -- the bootloader reverts to the previous slot on the next reset.
 */
void ota_mark_valid_on_join(void);

/*
 * Ask the coordinator whether a newer image exists (Query Next Image Request).
 *
 * This is the client-initiated half of OTA, and the one that matters here: the
 * server-initiated push (z2m's "check for update", which sends Image Notify)
 * is answered by this device with UNSUP_COMMAND, so the pull path is what makes
 * updates reachable. Called after joining.
 */
void ota_query_server(void);

/*
 * Start the recurring "is there a newer image?" timer (OTA_QUERY_INTERVAL_MS).
 *
 * Safe to call on every join -- it arms once and stays armed. Without this the
 * device only ever asks at join time, so an update scheduled in zigbee2mqtt
 * would sit there until the board happened to reboot.
 */
void ota_start_periodic_query(void);

/*
 * Implemented in door_entry.c, which owns the poll cadence.
 *
 * A sleepy end device gets one OTA block per parent poll, so the poll interval
 * IS the transfer rate. ota.c calls this to drop to OTA_POLL_MS for the
 * duration of a download and restore IDLE_POLL_MS afterwards -- including on
 * the abort and failure paths, so a broken transfer cannot leave the device
 * polling hard forever.
 */
void ota_set_download_poll(bool downloading);

/* True while an image is being received. Callers that might restart the device
 * use this to keep out of the way -- a restart mid-transfer throws away
 * everything downloaded so far. */
bool ota_is_busy(void);

/* Log the running partition and whether it is still pending verification.
 * Used by the boot diagnostics dump. */
void ota_log_boot_state(void);

#ifdef __cplusplus
}
#endif

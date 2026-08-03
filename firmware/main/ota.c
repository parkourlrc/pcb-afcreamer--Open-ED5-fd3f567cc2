/*
 * Zigbee OTA Upgrade client. See ota.h for the safety model.
 *
 * The progress-handler shape follows the esp-zigbee-sdk ota_client example
 * (examples/ota_upgrade/ota_client), as does main/ota_file_parser.[ch], which is
 * vendored from it verbatim: the OTA file is a header plus tagged sub-elements,
 * not a bare app image, and re-deriving that parser by hand to save vendoring
 * two files is not a good trade.
 */

#include <string.h>

#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_system.h"

#include "diag.h"
#include "ota.h"
#include "door_entry.h"
#include "ota_file_parser.h"

#include "esp_zigbee.h"

#include "ezbee/zha.h"

#include "ezbee/zcl/cluster/ota_upgrade.h"
#include "ezbee/zcl/cluster/ota_upgrade_desc.h"

static const char *TAG = "OTA";

static const esp_partition_t   *s_ota_partition;
static esp_ota_handle_t         s_ota_handle;
static esp_zb_ota_file_parser_t *s_ota_file_parser;

/* Guards against esp_ota_abort() on a handle that was never opened, which
 * happens if the server aborts before the first block arrives. */
static bool s_ota_in_progress;

/* Recurring "is there a newer image?" timer; armed once on the first join. */
static esp_timer_handle_t s_query_timer;

/* Automatic retry after an aborted transfer. See OTA_RETRY_BASE_MS. */
static esp_timer_handle_t s_retry_timer;
static uint8_t            s_retry_count;

/* Block size last negotiated, so the progress log can stay at one line per
 * 32 KB whatever size we settled on. */
static uint16_t s_block_size = OTA_BLOCK_SIZE_MAX;

static void ota_send_query(void);

/* Sizes to fall back through, largest first. 64 is about what survives a direct
 * link; 48 is what a single relay hop was measured to carry; below that is for
 * meshes deeper or noisier than the one this was built on. */
static const uint16_t s_block_sizes[] = {64, 48, 32, 24};
#define BLOCK_SIZE_COUNT (sizeof(s_block_sizes) / sizeof(s_block_sizes[0]))

/* Which fallback the next attempt uses. Stepped by aborts, reset by a fresh
 * attempt. */
static uint8_t s_block_idx;

static uint8_t block_idx_for_tx(int8_t tx_dbm)
{
    if (tx_dbm >= 14) return 0; /* strong: assume direct, try the largest */
    if (tx_dbm >= 8)  return 1; /* derated: a relay hop is likely */
    return 2;                   /* bottom rungs: get it through at any cost */
}

uint16_t ota_block_size_for_tx(int8_t tx_dbm)
{
    return s_block_sizes[block_idx_for_tx(tx_dbm)];
}

/* One notch smaller for the next try, stopping at the floor. Called on abort:
 * the device never learns *why* a transfer died -- MESSAGE_TOO_LONG happens at
 * the coordinator and is never reported to it -- so shrinking the block is the
 * only correction available, and it is the one that fixes the commonest cause. */
static void ota_block_size_step_down(void)
{
    if (s_block_idx + 1 < BLOCK_SIZE_COUNT) {
        s_block_idx++;
        ESP_LOGW(TAG, "Backing off to %u B blocks after the abort", (unsigned)s_block_sizes[s_block_idx]);
    } else {
        ESP_LOGW(TAG, "Already at the smallest block (%u B)", (unsigned)s_block_sizes[s_block_idx]);
    }
}

/* ------------------------------------------------------------- rollback */

void ota_mark_valid_on_join(void)
{
    const esp_partition_t     *running = esp_ota_get_running_partition();
    esp_ota_img_states_t       state;

    if (esp_ota_get_state_partition(running, &state) != ESP_OK) {
        return;
    }

    if (state != ESP_OTA_IMG_PENDING_VERIFY) {
        return;
    }

    /* Joining the network is the liveness test this device is judged on: a
     * board that boots but never joins is functionally bricked in the wall. */
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGW(TAG, "Image on '%s' confirmed after joining -- rollback cancelled", running->label);
    } else {
        ESP_LOGE(TAG, "Failed to confirm image: %s", esp_err_to_name(err));
    }
}

void ota_log_boot_state(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t   state;

    if (!running) {
        return;
    }

    if (esp_ota_get_state_partition(running, &state) == ESP_OK) {
        ESP_LOGW(TAG, "Running from '%s' at 0x%08" PRIx32 ", state %s", running->label, (uint32_t)running->address,
                 state == ESP_OTA_IMG_PENDING_VERIFY ? "PENDING_VERIFY (awaiting join)" : "valid");
    } else {
        ESP_LOGW(TAG, "Running from '%s' at 0x%08" PRIx32, running->label, (uint32_t)running->address);
    }
}

bool ota_is_busy(void)
{
    return s_ota_in_progress;
}

void ota_query_server(void)
{
    /* Anything the device did not schedule itself -- a join, the periodic
     * timer, or somebody pressing the button -- is a fresh attempt and gets a
     * full retry budget. */
    s_retry_count = 0;
    ota_send_query();
}

static void ota_send_query(void)
{
    /*
     * A fresh attempt (join, timer, or the button) starts from the power-based
     * guess. A retry keeps whatever the aborts have narrowed it down to, which
     * is the entire point of stepping it.
     */
    int8_t dbm = tx_power_current_dbm();
    if (s_retry_count == 0) {
        s_block_idx = block_idx_for_tx(dbm);
    }
    uint16_t blk = s_block_sizes[s_block_idx];
    ezb_zcl_ota_upgrade_set_download_block_size(OTA_EP_ID, blk);
    s_block_size = blk;
    ESP_LOGI(TAG, "OTA block size %u B (%d dBm, fallback %u of %u)", (unsigned)blk, (int)dbm,
             (unsigned)(s_block_idx + 1), (unsigned)BLOCK_SIZE_COUNT);

    /* Cluster ID comes from the command context, and the direction is implied
     * by this being a client->server request, so cmd_ctrl only carries
     * addressing. Short address 0x0000 with endpoint 1 is the coordinator,
     * which is where zigbee2mqtt serves OTA from. */
    ezb_zcl_ota_upgrade_query_next_image_req_cmd_t cmd = {
        .cmd_ctrl =
            {
                .dst_addr =
                    {
                        .addr_mode = EZB_ADDR_MODE_SHORT,
                        .u         = {.short_addr = 0x0000},
                    },
                .dst_ep          = 1,
                .src_ep          = OTA_EP_ID,
                .dis_default_rsp = false,
            },
        .payload =
            {
                /* fc bit 0 set = the hardware version field is present, which
                 * lets the server refuse images built for a different board
                 * revision (min/max hw version in the OTA header). */
                .fc           = 0x01,
                .manuf_code   = OTA_MANUF_CODE,
                .image_type   = OTA_IMAGE_TYPE,
                .file_version = FW_VERSION_U32,
                .hw_version   = HW_VERSION_U8,
            },
    };

    esp_zigbee_lock_acquire(portMAX_DELAY);
    ezb_err_t err = ezb_zcl_ota_upgrade_query_next_image_cmd_req(&cmd);
    esp_zigbee_lock_release();

    ESP_LOGW(TAG, "Query Next Image sent (current version 0x%08" PRIx32 ") -> %d", (uint32_t)FW_VERSION_U32, (int)err);
}

/* Runs in the esp_timer task. Skipped while a download is in flight so a
 * transfer spanning the interval is not disturbed by a fresh query. */
static void ota_retry_tick(void *arg)
{
    ESP_LOGW(TAG, "Retrying aborted OTA (attempt %u of %u)", s_retry_count, OTA_RETRY_MAX);
    ota_send_query();
}

/*
 * Arm the next retry after an abort. Deliberately does NOT reset the counter:
 * that is what makes the backoff climb and the cap mean anything.
 */
static void ota_schedule_retry(void)
{
    if (s_retry_count >= OTA_RETRY_MAX) {
        ESP_LOGW(TAG, "%u consecutive aborts -- giving up until the next scheduled query",
                 s_retry_count);
        return;
    }

    if (!s_retry_timer) {
        const esp_timer_create_args_t args = {.callback = ota_retry_tick, .name = "ota_retry"};
        if (esp_timer_create(&args, &s_retry_timer) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create OTA retry timer");
            s_retry_timer = NULL;
            return;
        }
    }

    /* Doubling, capped at 8x the base so the wait tops out at 16 min. */
    uint32_t shift    = (s_retry_count < 3) ? s_retry_count : 3;
    uint32_t delay_ms = (uint32_t)OTA_RETRY_BASE_MS << shift;

    s_retry_count++;
    esp_timer_stop(s_retry_timer); /* no-op if it is not running */
    if (esp_timer_start_once(s_retry_timer, (uint64_t)delay_ms * 1000) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to arm OTA retry timer");
        return;
    }

    ESP_LOGW(TAG, "OTA aborted; retrying in %" PRIu32 " s (attempt %u of %u)",
             delay_ms / 1000, s_retry_count, OTA_RETRY_MAX);
}

static void ota_query_tick(void *arg)
{
    if (s_ota_in_progress) {
        ESP_LOGI(TAG, "Periodic query skipped -- download in progress");
        return;
    }

    ota_query_server();
}

void ota_start_periodic_query(void)
{
    if (s_query_timer) {
        return; /* already armed; the join path can fire more than once */
    }

    const esp_timer_create_args_t args = {
        .callback = ota_query_tick,
        .name     = "ota_query",
    };

    if (esp_timer_create(&args, &s_query_timer) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create OTA query timer");
        s_query_timer = NULL;
        return;
    }

    ESP_ERROR_CHECK(esp_timer_start_periodic(s_query_timer, (uint64_t)OTA_QUERY_INTERVAL_MS * 1000));
    ESP_LOGW(TAG, "Periodic OTA query armed, every %d s", OTA_QUERY_INTERVAL_MS / 1000);
}

/* -------------------------------------------------------------- transfer */

static void ota_cleanup(void)
{
    /* Restore the idle poll cadence on every exit path -- success, abort and
     * failure alike -- so a broken transfer cannot leave the device polling
     * its parent ten times a second indefinitely. */
    ota_set_download_poll(false);

    if (s_ota_file_parser) {
        free(s_ota_file_parser);
        s_ota_file_parser = NULL;
    }
    s_ota_partition   = NULL;
    s_ota_in_progress = false;
}

static void ota_progress_handler(ezb_zcl_ota_upgrade_client_progress_message_t *message)
{
    esp_err_t ret = ESP_OK;

    switch (message->in.progress) {
    case EZB_ZCL_OTA_UPGRADE_PROGRESS_START:
        ESP_LOGW(TAG, "Start: manuf=0x%04x type=0x%04x version=0x%08" PRIx32 " size=%" PRIu32, message->in.start.manuf_code,
                 message->in.start.image_type, message->in.start.file_version, message->in.start.image_size);

        s_ota_partition = esp_ota_get_next_update_partition(NULL);
        ESP_GOTO_ON_FALSE(s_ota_partition, ESP_ERR_NOT_FOUND, exit, TAG, "No OTA partition available");
        ESP_GOTO_ON_FALSE(message->in.start.image_size <= s_ota_partition->size, ESP_ERR_INVALID_SIZE, exit, TAG,
                          "Offered image (%" PRIu32 " B) exceeds partition '%s' (%" PRIu32 " B)",
                          message->in.start.image_size, s_ota_partition->label, (uint32_t)s_ota_partition->size);

        s_ota_file_parser = esp_zb_create_ota_file_parser(message->in.start.image_size);
        ESP_GOTO_ON_FALSE(s_ota_file_parser, ESP_ERR_NO_MEM, exit, TAG, "Failed to create OTA file parser");

        ret = esp_ota_begin(s_ota_partition, 0, &s_ota_handle);
        ESP_GOTO_ON_ERROR(ret, exit, TAG, "esp_ota_begin failed: %s", esp_err_to_name(ret));

        s_ota_in_progress = true;
        ota_set_download_poll(true);
        ESP_LOGW(TAG, "Writing to '%s'; the device stays usable until it reboots", s_ota_partition->label);
        break;

    case EZB_ZCL_OTA_UPGRADE_PROGRESS_RECEIVING:
        ESP_GOTO_ON_FALSE(s_ota_in_progress, ESP_ERR_INVALID_STATE, exit, TAG, "Block received before start");

        esp_zb_ota_file_parser_setup(s_ota_file_parser, message->in.receiving.block_size, message->in.receiving.block);
        do {
            ret = esp_zb_ota_file_parser_process(s_ota_file_parser);
            if (esp_zb_ota_file_parser_is_element_value(s_ota_file_parser)) {
                switch (s_ota_file_parser->element.type) {
                case UPGRADE_IMAGE:
                    ESP_GOTO_ON_FALSE(s_ota_file_parser->element.total <= s_ota_partition->size, ESP_ERR_INVALID_SIZE,
                                      exit, TAG, "OTA image exceeds partition size");
                    ESP_GOTO_ON_ERROR(esp_ota_write(s_ota_handle, s_ota_file_parser->element.val,
                                                    s_ota_file_parser->element.length),
                                      exit, TAG, "esp_ota_write failed");
                    break;
                default:
                    /* Sub-elements other than the image (signatures, etc.) are
                     * not used here; skip rather than fail the transfer. */
                    break;
                }
            }
            /*
             * ESP_ERR_NOT_FINISHED, not EZB_ERR_NOT_FINISHED.
             *
             * esp_zb_ota_file_parser_process() ends with
             *     return parser->in_length ? ESP_ERR_NOT_FINISHED : ESP_OK;
             * i.e. the ESP-IDF code 0x10C, while EZB_ERR_NOT_FINISHED is
             * EZB_MAKE_ERROR(EZB_ERR_CATEGORY_GENERIC, 0x0C) -- a different
             * value. Comparing against the EZB one (as the esp-zigbee-sdk
             * ota_client example does) means this loop never repeats, so any
             * bytes left in a block after a single parse call are silently
             * discarded.
             *
             * That only bites where a parse phase ends mid-block, which is the
             * first three blocks: 8 bytes lost after the 56-byte mandatory
             * header, 60 after the 4-byte optional header, 58 after the 6-byte
             * element header. Exactly the 126-byte shortfall that made
             * esp_zb_ota_file_parser_check() reject a fully transferred image.
             */
        } while (ret == ESP_ERR_NOT_FINISHED);

        /* Progress at a readable cadence: a full image is thousands of blocks,
         * and this link is slow enough that the log is the only sign it is
         * still alive. Compared against the size actually in use so the line
         * appears once per 32 KB at any block size. */
        if ((message->in.receiving.file_offset % (32 * 1024)) < s_block_size) {
            ESP_LOGI(TAG, "Received %" PRIu32 " / %" PRIu32 " bytes", message->in.receiving.file_offset,
                     s_ota_file_parser->total_image_size);
        }
        ret = ESP_OK;
        break;

    case EZB_ZCL_OTA_UPGRADE_PROGRESS_CHECK:
        /* The check is only total_offset == total_image_size, so on failure the
         * delta is the whole diagnosis: short means blocks were dropped, over
         * means a retransmit was counted twice. Log both numbers, because
         * "OTA failed: ESP_FAIL" on its own says nothing useful. */
        ESP_LOGW(TAG, "Check: version=0x%08" PRIx32 ", parsed %" PRIu32 " / %" PRIu32 " (delta %" PRId32 ")",
                 message->in.check.file_version, (uint32_t)s_ota_file_parser->total_offset,
                 (uint32_t)s_ota_file_parser->total_image_size,
                 (int32_t)((int64_t)s_ota_file_parser->total_offset - (int64_t)s_ota_file_parser->total_image_size));

        ret = esp_zb_ota_file_parser_check(s_ota_file_parser);
        break;

    case EZB_ZCL_OTA_UPGRADE_PROGRESS_APPLY:
        ESP_LOGW(TAG, "Apply: version=0x%08" PRIx32, message->in.apply.file_version);
        ret = esp_ota_end(s_ota_handle);
        ESP_GOTO_ON_ERROR(ret, exit, TAG, "esp_ota_end failed: %s", esp_err_to_name(ret));

        ret = esp_ota_set_boot_partition(s_ota_partition);
        ESP_GOTO_ON_ERROR(ret, exit, TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(ret));
        break;

    case EZB_ZCL_OTA_UPGRADE_PROGRESS_FINISH:
        ESP_LOGW(TAG, "Finish: restarting into the new image in %" PRIu32 " s",
                 message->in.finish.count_down_delay);

        /* Commit the flight recorder first: this restart is deliberate, and the
         * next boot needs to be attributable to an OTA rather than a fault. */
        diag_commit(true);
        ota_cleanup();
        esp_restart();
        break;

    case EZB_ZCL_OTA_UPGRADE_PROGRESS_ABORT:
        ESP_LOGW(TAG, "Abort");
        if (s_ota_in_progress) {
            esp_ota_abort(s_ota_handle);
        }
        ota_cleanup();
        /* The inactive slot is the only thing that was touched, so trying again
         * costs nothing but airtime -- but try smaller, since an oversized
         * block is the most likely reason it died. */
        ota_block_size_step_down();
        ota_schedule_retry();
        break;

    default:
        ESP_LOGW(TAG, "Unhandled OTA progress: %d", message->in.progress);
        break;
    }

exit:
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "OTA failed: %s", esp_err_to_name(ret));
        if (s_ota_in_progress) {
            esp_ota_abort(s_ota_handle);
        }
        ota_cleanup();
    }

    /* The running image is untouched either way -- a failed transfer only
     * wastes the inactive slot, so the board keeps working. */
    message->out.result = (ret == ESP_OK) ? EZB_ZCL_STATUS_SUCCESS : EZB_ZCL_STATUS_ABORT;
}

static void ota_query_next_image_rsp_handler(ezb_zcl_ota_upgrade_query_next_image_rsp_message_t *message)
{
    if (message->in.image.status == EZB_ZCL_OTA_UPGRADE_STATUS_CODE_SUCCESS) {
        ESP_LOGW(TAG, "Image offered: type=0x%04x version=0x%08" PRIx32 " size=%" PRIu32, message->in.image.image_type,
                 message->in.image.file_version, message->in.image.size);
    } else {
        ESP_LOGI(TAG, "No new image (status 0x%02x)", message->in.image.status);
    }

    message->out.result = EZB_ZCL_STATUS_SUCCESS;
}

bool ota_handle_zcl_action(ezb_zcl_core_action_callback_id_t callback_id, void *message)
{
    switch (callback_id) {
    case EZB_ZCL_CORE_OTA_UPGRADE_CLIENT_PROGRESS_CB_ID:
        ota_progress_handler((ezb_zcl_ota_upgrade_client_progress_message_t *)message);
        return true;
    case EZB_ZCL_CORE_OTA_UPGRADE_QUERY_NEXT_IMAGE_RSP_CB_ID:
        ota_query_next_image_rsp_handler((ezb_zcl_ota_upgrade_query_next_image_rsp_message_t *)message);
        return true;
    default:
        return false;
    }
}

/* ---------------------------------------------------------------- setup */

ezb_af_ep_desc_t ota_create_endpoint(void)
{
    /* Deliberately a bare endpoint rather than a ZHA device helper, matching
     * esp-zigbee-sdk examples/ota_upgrade/ota_client. See OTA_EP_ID. */
    ezb_af_ep_config_t ep_config = {
        .ep_id              = OTA_EP_ID,
        .app_profile_id     = EZB_AF_HA_PROFILE_ID,
        .app_device_id      = EZB_ZHA_ON_OFF_LIGHT_DEVICE_ID,
        .app_device_version = 0,
    };

    ezb_zcl_ota_upgrade_cluster_client_config_t cfg = {
        .upgrade_server_id    = EZB_ZCL_OTA_UPGRADE_UPGRADE_SERVER_ID_DEFAULT_VALUE,
        .file_offset          = 0,
        .image_upgrade_status = EZB_ZCL_OTA_UPGRADE_IMAGE_UPGRADE_STATUS_DEFAULT_VALUE,
        .manufacturer_id      = OTA_MANUF_CODE,
        .image_type_id        = OTA_IMAGE_TYPE,
    };

    ezb_af_ep_desc_t ep_desc = ezb_af_create_endpoint_desc(&ep_config);

    /* The version attributes belong on this endpoint's Basic cluster too, not
     * only the ZHA ones. z2m reads Basic during the interview and may pick this
     * endpoint; with just manufacturer/model here it found no SWBuildID and
     * silently kept a stale cached value -- reporting 0.3.7 while 0.3.9 ran. */
    static const uint8_t app_version = FW_VERSION_APP_U8;
    static const uint8_t hw_version  = HW_VERSION_U8;

    /* Mains, explicitly -- see the note in create_handset_endpoint(). */
    ezb_zcl_basic_cluster_server_config_t basic_cfg = {
        .zcl_version  = EZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE,
        .power_source = EZB_ZCL_BASIC_POWER_SOURCE_SINGLE_PHASE_MAINS,
    };

    ezb_zcl_cluster_desc_t basic_desc = ezb_zcl_basic_create_cluster_desc(&basic_cfg, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, (void *)ESP_MANUFACTURER_NAME);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, (void *)ESP_MODEL_IDENTIFIER);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_SW_BUILD_ID_ID, (void *)basic_sw_build_id());
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_APPLICATION_VERSION_ID, (void *)&app_version);
    ezb_zcl_basic_cluster_desc_add_attr(basic_desc, EZB_ZCL_ATTR_BASIC_HW_VERSION_ID, (void *)&hw_version);
    ezb_af_endpoint_add_cluster_desc(ep_desc, basic_desc);
    ezb_af_endpoint_add_cluster_desc(ep_desc, ezb_zcl_identify_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_SERVER));

    ezb_zcl_cluster_desc_t ota_desc = ezb_zcl_ota_upgrade_create_cluster_desc(&cfg, EZB_ZCL_CLUSTER_CLIENT);
    ezb_err_t              err      = ezb_af_endpoint_add_cluster_desc(ep_desc, ota_desc);
    ESP_LOGI(TAG, "OTA endpoint EP%d built -> %d (manuf 0x%04x, type 0x%04x)", OTA_EP_ID, (int)err, OTA_MANUF_CODE,
             OTA_IMAGE_TYPE);

    return ep_desc;
}

esp_err_t ota_configure(uint8_t ep_id)
{
    /*
     * Bring up the client role explicitly.
     *
     * Advertising the cluster in the endpoint descriptor is not enough: without
     * this, the descriptor showed OTA correctly (z2m saw EP1 out-cluster 25 and
     * set supports_ota) but the device answered Image Notify with a ZCL Default
     * Response of UNSUP_COMMAND -- the command handler was never installed.
     *
     * The esp-zigbee-sdk ota_client example gets away with omitting it because
     * it builds its endpoint with ezb_af_create_endpoint_desc() and adds every
     * cluster by hand. This endpoint comes from ezb_zha_create_on_off_light(),
     * which has already assembled its own cluster set, so the OTA cluster added
     * afterwards does not get its role initialised along the way.
     */
    ezb_zcl_ota_upgrade_cluster_client_init(ep_id);
    ESP_LOGI(TAG, "OTA client role initialised on EP%u", ep_id);

    uint16_t  blk = ota_block_size_for_tx(tx_power_current_dbm());
    s_block_size  = blk;
    ezb_err_t err = ezb_zcl_ota_upgrade_set_download_block_size(ep_id, blk);
    ESP_LOGI(TAG, "OTA block size %u -> %d", (unsigned)blk, (int)err);

    ezb_err_t hw = ezb_zcl_ota_upgrade_set_hw_version(ep_id, HW_VERSION_U8);
    ESP_LOGI(TAG, "OTA hw version %d -> %d", HW_VERSION_U8, (int)hw);

    return ESP_OK;
}

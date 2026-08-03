/* Diagnostics over Zigbee. See diag_zb.h for why it is shaped this way. */

#include <string.h>

#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "diag.h"
#include "diag_zb.h"
#include "door_entry.h"

#include "esp_zigbee.h"

#include "ezbee/zha.h"
#include "ezbee/zcl/cluster/analog_input.h"
#include "ezbee/zcl/cluster/analog_input_desc.h"
#include "ezbee/zcl/cluster/basic_desc.h"

static const char *TAG = "DIAG_ZB";

static esp_timer_handle_t s_report_timer;

/*
 * One table drives everything: endpoint creation, the ZCL Description string
 * and the periodic report. Adding a metric means adding a row here and an
 * expose in zigbee2mqtt/door-entry.js -- nothing else.
 *
 * `read` returns the current value as a float, because Analog Input carries a
 * single-precision PresentValue. That is exact for integers up to ~16.7 M,
 * which is far beyond anything these counters reach.
 */
typedef struct {
    uint8_t     ep_id;
    const char *description; /* length-prefixed ZCL character string */
    float (*read)(const diag_record_t *rec);
} diag_zb_metric_t;

/*
 * Live uptime, not the value the flight recorder last committed to NVS.
 *
 * diag's last_uptime_s only advances when the heartbeat writes it (every 30 s
 * for the first 10 min, then every 5 min), so reporting that would lag reality
 * by up to five minutes and look like a stalled device. esp_timer_get_time()
 * is the real thing.
 *
 * Reported in MINUTES, and that is about precision rather than taste. ZCL
 * Analog Input PresentValue is a single-precision float, and a 24-bit mantissa
 * represents integers exactly only up to 2^24 = 16,777,216. In seconds that
 * ceiling is 194 days, past which the reported uptime silently starts
 * quantising -- first to 2 s, then 4 s, then 8 -- on a board whose whole job is
 * to sit untouched for years. In minutes the same ceiling is 31.9 years, which
 * outlives the hardware.
 *
 * esp_timer_get_time() is int64 microseconds and does not wrap for ~292,000
 * years, so the divide happens in 64-bit and only the small result is narrowed
 * to float.
 */
static float metric_uptime(const diag_record_t *rec)
{
    return (float)(esp_timer_get_time() / 60000000LL);
}

static float metric_brownouts(const diag_record_t *rec)
{
    return (float)rec->brownouts;
}

static float metric_boots(const diag_record_t *rec)
{
    return (float)rec->boots;
}

static float metric_joins_failed(const diag_record_t *rec)
{
    return (float)rec->joins_failed;
}

static float metric_tx_power(const diag_record_t *rec)
{
    return (float)rec->tx_dbm_current;
}

/* ZCL character strings carry a 1-byte length prefix. */
static const diag_zb_metric_t s_metrics[] = {
    {DIAG_EP_UPTIME,       "\x06""uptime",   metric_uptime},
    {DIAG_EP_BROWNOUTS,    "\x09""brownouts", metric_brownouts},
    {DIAG_EP_BOOTS,        "\x05""boots",    metric_boots},
    {DIAG_EP_JOIN_FAILS,   "\x0c""joins_failed", metric_joins_failed},
    {DIAG_EP_TX_POWER,     "\x08""tx_power", metric_tx_power},
};

#define DIAG_ZB_METRIC_COUNT (sizeof(s_metrics) / sizeof(s_metrics[0]))

/* ------------------------------------------------------------- endpoints */

esp_err_t diag_zb_add_endpoints(ezb_af_device_desc_t dev_desc)
{
    for (size_t i = 0; i < DIAG_ZB_METRIC_COUNT; i++) {
        const diag_zb_metric_t *m = &s_metrics[i];

        ezb_af_ep_config_t ep_config = {
            .ep_id              = m->ep_id,
            .app_profile_id     = EZB_AF_HA_PROFILE_ID,
            .app_device_id      = EZB_ZHA_SIMPLE_SENSOR_DEVICE_ID,
            .app_device_version = 0,
        };

        ezb_zcl_analog_input_cluster_server_config_t ai_cfg = {
            .out_of_service = false,
            .present_value  = 0.0f,
            .status_flags   = 0,
        };

        /*
         * Deliberately no Basic cluster here.
         *
         * Basic is mandatory per *device*, not per endpoint, and EP2-EP5 already
         * carry it. Adding a cut-down Basic to these five broke the zigbee2mqtt
         * interview: z2m reads Basic attributes from every endpoint that
         * advertises the cluster, so it asked all five for swBuildId and
         * appVersion, which they did not have, and the interview failed --
         * leaving the device "unsupported" and unusable from Home Assistant.
         * Omitting it also removes five endpoints' worth of attribute reads
         * from an interview that is already slow on a sleepy end device.
         */
        ezb_af_ep_desc_t ep_desc = ezb_af_create_endpoint_desc(&ep_config);

        ezb_zcl_cluster_desc_t ai_desc = ezb_zcl_analog_input_create_cluster_desc(&ai_cfg, EZB_ZCL_CLUSTER_SERVER);
        ESP_RETURN_ON_FALSE(ai_desc != EZB_INVALID_ZCL_CLUSTER_DESC, ESP_FAIL, TAG,
                            "Failed to create analog input cluster for EP%u", m->ep_id);

        /* The Description attribute makes the endpoint self-identifying on the
         * wire, so anyone sniffing or reading attributes sees "brownouts"
         * rather than having to map endpoint numbers by hand. */
        ezb_zcl_analog_input_cluster_desc_add_attr(ai_desc, EZB_ZCL_ATTR_ANALOG_INPUT_DESCRIPTION_ID,
                                                   (void *)m->description);

        ezb_af_endpoint_add_cluster_desc(ep_desc, ai_desc);
        ESP_RETURN_ON_FALSE(ezb_af_device_add_endpoint_desc(dev_desc, ep_desc) == EZB_ERR_NONE, ESP_FAIL, TAG,
                            "Failed to add diagnostics EP%u", m->ep_id);
    }

    ESP_LOGI(TAG, "%d diagnostics endpoints built (EP%d-EP%d)", (int)DIAG_ZB_METRIC_COUNT, DIAG_EP_UPTIME,
             DIAG_EP_TX_POWER);
    return ESP_OK;
}

/* -------------------------------------------------------------- reporting */

static void diag_zb_report_all(void)
{
    const diag_record_t *rec = diag_get();
    if (!rec) {
        return;
    }

    for (size_t i = 0; i < DIAG_ZB_METRIC_COUNT; i++) {
        const diag_zb_metric_t *m     = &s_metrics[i];
        float                   value = m->read(rec);

        /* Addressed straight at the coordinator rather than relying on the
         * binding table: these endpoints are never bound by the converter, and
         * a diagnostics channel that silently depends on binding setup is
         * exactly the thing that goes quiet without anyone noticing. */
        ezb_zcl_report_attr_cmd_t report = {
            .cmd_ctrl =
                {
                    .dst_addr =
                        {
                            .addr_mode = EZB_ADDR_MODE_SHORT,
                            .u         = {.short_addr = 0x0000},
                        },
                    .dst_ep       = 1,
                    .src_ep       = m->ep_id,
                    .cluster_id   = EZB_ZCL_CLUSTER_ID_ANALOG_INPUT,
                    .manuf_code   = EZB_ZCL_STD_MANUF_CODE,
                    .fc.direction = EZB_ZCL_CMD_DIRECTION_TO_CLI,
                },
            .payload =
                {
                    .attr_id = EZB_ZCL_ATTR_ANALOG_INPUT_PRESENT_VALUE_ID,
                },
        };

        esp_zigbee_lock_acquire(portMAX_DELAY);
        ezb_zcl_set_attr_value(m->ep_id, EZB_ZCL_CLUSTER_ID_ANALOG_INPUT, EZB_ZCL_CLUSTER_SERVER,
                               EZB_ZCL_ATTR_ANALOG_INPUT_PRESENT_VALUE_ID, EZB_ZCL_STD_MANUF_CODE, &value, false);
        ezb_zcl_report_attr_cmd_req(&report);
        esp_zigbee_lock_release();
    }

    ESP_LOGI(TAG, "Diagnostics reported: uptime %.0f min, brownouts %lu, boots %lu, join fails %lu, tx %d dBm",
             (double)metric_uptime(rec), (unsigned long)rec->brownouts, (unsigned long)rec->boots,
             (unsigned long)rec->joins_failed, rec->tx_dbm_current);
}

static void diag_zb_report_tick(void *arg)
{
    diag_zb_report_all();
}

void diag_zb_start_reporting(void)
{
    if (s_report_timer) {
        return; /* already armed; the join path can fire more than once */
    }

    const esp_timer_create_args_t args = {
        .callback = diag_zb_report_tick,
        .name     = "diag_report",
    };

    if (esp_timer_create(&args, &s_report_timer) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create diagnostics report timer");
        s_report_timer = NULL;
        return;
    }

    ESP_ERROR_CHECK(esp_timer_start_periodic(s_report_timer, (uint64_t)DIAG_REPORT_INTERVAL_MS * 1000));
    ESP_LOGW(TAG, "Diagnostics reporting armed, every %d s", DIAG_REPORT_INTERVAL_MS / 1000);

    /* Publish once straight away so the sensors are populated on join rather
     * than blank until the first interval elapses. */
    diag_zb_report_all();
}

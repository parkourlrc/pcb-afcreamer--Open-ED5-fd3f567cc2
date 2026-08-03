#include "zbtime.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "esp_zigbee.h"

#include "ezbee/zcl/cluster/time.h"
#include "ezbee/zcl/cluster/time_desc.h"
#include "ezbee/zcl/zcl_general_cmd.h"

static const char *TAG = "ZBTIME";

static uint8_t s_ep_id;
static bool    s_synced;

/* LocalTime minus Time, as the coordinator reports them. The board has no
 * timezone database, so this single offset is the whole of its understanding of
 * local time -- and it already includes DST, because the coordinator works that
 * out and folds it in. */
static int32_t s_local_offset_s;

/* ------------------------------------------------------- ZCL interface */

/*
 * What the cluster reports when something on the network reads our Time
 * attribute. Zero is the defined "I do not know" answer, and returning it while
 * unsynchronised is what stops this device from confidently handing out 1970 to
 * anything that asks.
 */
static uint32_t zbtime_get_utc(void)
{
    if (!s_synced) {
        return 0;
    }

    time_t now = time(NULL);
    if (now < (time_t)ZBTIME_ZCL_EPOCH_OFFSET) {
        return 0;
    }

    return (uint32_t)(now - ZBTIME_ZCL_EPOCH_OFFSET);
}

/*
 * The network telling us the time. Sets the system clock, so everything else in
 * the firmware can just use time() and localtime() rather than knowing this
 * module exists.
 */
static void zbtime_set_utc(uint32_t zcl_utc)
{
    if (zcl_utc == 0) {
        ESP_LOGW(TAG, "Ignoring a zero time -- that means the sender does not know either");
        return;
    }

    struct timeval tv = {
        .tv_sec  = (time_t)zcl_utc + (time_t)ZBTIME_ZCL_EPOCH_OFFSET,
        .tv_usec = 0,
    };

    if (settimeofday(&tv, NULL) != 0) {
        ESP_LOGE(TAG, "settimeofday failed");
        return;
    }

    bool first = !s_synced;
    s_synced   = true;

    char buf[32];
    zbtime_format_now(buf, sizeof(buf));
    ESP_LOGW(TAG, "Clock %s from the network: %s", first ? "set" : "re-synced", buf);

    if (first) {
        /*
         * Now that there is a wall clock, the flight recorder's relative
         * numbers can be anchored to it. This is the whole point of the
         * cluster: "boot #116" is a fact, "boot #116, 11:36 today" is a
         * diagnosis.
         */
        int64_t uptime_s = esp_timer_get_time() / 1000000;
        char    boot_buf[32];
        zbtime_format(tv.tv_sec - (time_t)uptime_s, boot_buf, sizeof(boot_buf));
        ESP_LOGW(TAG, "This session started at %s (%lld s ago)", boot_buf, (long long)uptime_s);
    }
}

/* ------------------------------------------------------------- public */

void zbtime_register(uint8_t ep_id)
{
    s_ep_id = ep_id;

    ezb_zcl_time_interface_t iface = {
        .get_utc_time = zbtime_get_utc,
        .set_utc_time = zbtime_set_utc,
    };

    ezb_err_t err = ezb_zcl_time_server_interface_register(ep_id, iface);
    ESP_LOGI(TAG, "Time interface registered on EP%u -> %d", ep_id, (int)err);
}

/*
 * Read Time and LocalTime from the coordinator.
 *
 * Both, in one request: Time is the UTC the system clock is set from, and
 * LocalTime carries the coordinator's timezone and DST folded in, which is the
 * only way this device can render a timestamp a person would recognise.
 */
void zbtime_sync(void)
{
    if (!s_ep_id) {
        return;
    }

    static uint16_t attrs[] = {
        EZB_ZCL_ATTR_TIME_TIME_ID,
        EZB_ZCL_ATTR_TIME_LOCAL_TIME_ID,
    };

    ezb_zcl_read_attr_cmd_t cmd = {
        .cmd_ctrl =
            {
                .dst_addr =
                    {
                        .addr_mode = EZB_ADDR_MODE_SHORT,
                        .u         = {.short_addr = 0x0000},
                    },
                .dst_ep     = 1, /* the coordinator serves genTime on endpoint 1 */
                .src_ep     = s_ep_id,
                .cluster_id = EZB_ZCL_CLUSTER_ID_TIME,
                .manuf_code = EZB_ZCL_STD_MANUF_CODE,
                .fc         = {.direction = 0, .dis_default_rsp = 0}, /* to server */
            },
        .payload =
            {
                .attr_number = sizeof(attrs) / sizeof(attrs[0]),
                .attr_field  = attrs,
            },
    };

    esp_zigbee_lock_acquire(portMAX_DELAY);
    ezb_err_t err = ezb_zcl_read_attr_cmd_req(&cmd);
    esp_zigbee_lock_release();

    ESP_LOGI(TAG, "Asked the coordinator for the time -> %d", (int)err);
}

bool zbtime_handle_read_rsp(const void *message)
{
    const ezb_zcl_cmd_read_attr_rsp_message_t *msg = message;

    if (!msg || msg->info.cluster_id != EZB_ZCL_CLUSTER_ID_TIME) {
        return false; /* somebody else's response */
    }

    bool     have_utc = false;
    uint32_t utc = 0, local = 0;

    for (const ezb_zcl_read_attr_rsp_variable_t *v = msg->in.variables; v; v = v->next) {
        if (v->status != EZB_ZCL_STATUS_SUCCESS || !v->attr_value) {
            continue;
        }
        switch (v->attr_id) {
        case EZB_ZCL_ATTR_TIME_TIME_ID:
            utc      = *(const uint32_t *)v->attr_value;
            have_utc = true;
            break;
        case EZB_ZCL_ATTR_TIME_LOCAL_TIME_ID:
            local = *(const uint32_t *)v->attr_value;
            break;
        default:
            break;
        }
    }

    if (!have_utc || utc == 0) {
        ESP_LOGI(TAG, "Time response carried no usable clock; staying unsynced");
        return true;
    }

    if (local != 0) {
        s_local_offset_s = (int32_t)(local - utc);
    }

    zbtime_set_utc(utc);
    return true;
}

bool zbtime_is_synced(void)
{
    return s_synced;
}

void zbtime_format(time_t t, char *buf, size_t len)
{
    if (len == 0) {
        return;
    }

    if (t == 0) {
        snprintf(buf, len, "unknown");
        return;
    }

    /* The system clock is UTC; the offset is what makes it readable. gmtime on
     * an already-offset value rather than localtime, because there is no TZ
     * database here to hand localtime and nothing to populate it from. */
    time_t    shown = t + (time_t)s_local_offset_s;
    struct tm tm_buf;
    gmtime_r(&shown, &tm_buf);
    strftime(buf, len, "%Y-%m-%d %H:%M:%S", &tm_buf);
}

void zbtime_format_now(char *buf, size_t len)
{
    if (len == 0) {
        return;
    }

    if (!s_synced) {
        snprintf(buf, len, "unsynced");
        return;
    }

    zbtime_format(time(NULL), buf, len);
}

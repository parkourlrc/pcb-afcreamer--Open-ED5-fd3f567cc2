/*
 * Persistent diagnostics. See diag.h for why this exists.
 */

#include <stddef.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "diag.h"
#include "door_entry.h" /* CALL_HOLD_MS, so the dump can flag a hold that is too short */

static const char *TAG = "DIAG";

#define DIAG_NAMESPACE "doordiag"
#define DIAG_BLOB_KEY  "rec"
/* Bump the low byte whenever diag_record_t changes shape; a mismatched blob is
 * discarded rather than misread. */
#define DIAG_MAGIC 0x44494147u /* "DIAG" */

/* Oldest layout still readable: everything up to and including joined_uptime_s.
 * A blob shorter than this is from a genuinely different schema, not just an
 * earlier version of this one, so it is discarded. */
#define DIAG_RECORD_MIN_LEN (offsetof(diag_record_t, tx_ceiling_index))

static diag_record_t s_rec;
static bool          s_loaded;
static bool          s_dirty;
static int64_t       s_last_commit_us;
static int           s_boot_reason;

/* Snapshot of the previous session, taken before this boot overwrites it.
 * "How long did it survive, and did it ever join?" is the whole question when a
 * board comes back from the entryphone, so these must not be clobbered. */
static uint32_t s_prev_uptime_s;
static uint32_t s_prev_joined_uptime_s;
static uint32_t s_last_heartbeat_s;
static bool     s_quiet = true; /* commissioning starts as soon as we boot */
/* The GPIO fields persist across boots, so until this session has actually read
 * the pins they hold the PREVIOUS session's values — or zeros on a fresh record,
 * which would read as "CALL active" when nothing has been sampled at all. Label
 * them honestly rather than presenting stale data as live. */
static bool     s_gpio_sampled;

static uint32_t uptime_s(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000);
}

const char *diag_reset_reason_name(int reason)
{
    switch (reason) {
    case ESP_RST_UNKNOWN:   return "unknown";
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_EXT:       return "external-pin";
    case ESP_RST_SW:        return "software";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "int-wdt";
    case ESP_RST_TASK_WDT:  return "task-wdt";
    case ESP_RST_WDT:       return "other-wdt";
    case ESP_RST_DEEPSLEEP: return "deep-sleep";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_SDIO:      return "sdio";
    default:                return "?";
    }
}

int diag_boot_reset_reason(void)
{
    return s_boot_reason;
}

esp_err_t diag_init(void)
{
    if (s_loaded) {
        return ESP_OK;
    }

    memset(&s_rec, 0, sizeof(s_rec));
    s_rec.magic           = DIAG_MAGIC;
    s_rec.tx_dbm_last_good = DIAG_TX_NONE;
    s_rec.tx_dbm_current   = DIAG_TX_NONE;

    nvs_handle_t h;
    esp_err_t err = nvs_open(DIAG_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open failed (%s); diagnostics will not persist", esp_err_to_name(err));
        s_loaded = true;
        s_boot_reason = esp_reset_reason();
        return err;
    }

    diag_record_t stored;
    size_t len = sizeof(stored);
    err = nvs_get_blob(h, DIAG_BLOB_KEY, &stored, &len);
    /*
     * Accept a record SHORTER than the current struct: fields appended since it
     * was written keep the defaults set above. Without this, adding a field
     * silently discarded every counter on the first boot after an update --
     * which for a board that is now updated over the air would mean losing the
     * brownout and boot history exactly when it is most worth having.
     */
    if (err == ESP_OK && len <= sizeof(stored) && len >= DIAG_RECORD_MIN_LEN && stored.magic == DIAG_MAGIC) {
        if (len < sizeof(stored)) {
            ESP_LOGW(TAG, "Stored record is %u B, current layout is %u B -- upgrading, new fields defaulted",
                     (unsigned)len, (unsigned)sizeof(stored));
        }
        /* Copy only what was actually stored; anything beyond `len` in `stored`
         * is uninitialised stack, and s_rec already holds the defaults. */
        memcpy(&s_rec, &stored, len);
    } else if (err == ESP_OK) {
        ESP_LOGW(TAG, "stored record incompatible (len %u, magic 0x%08lx); starting fresh",
                 (unsigned)len, (unsigned long)stored.magic);
    }
    nvs_close(h);

    /* Capture the outgoing session before this boot's bookkeeping overwrites it. */
    s_prev_uptime_s        = s_rec.last_uptime_s;
    s_prev_joined_uptime_s = s_rec.joined_uptime_s;

    s_boot_reason = esp_reset_reason();
    s_rec.boots++;
    s_rec.reset_reasons[(s_rec.boots - 1) % DIAG_RESET_HISTORY] = (uint8_t)s_boot_reason;
    if (s_boot_reason == ESP_RST_BROWNOUT) {
        s_rec.brownouts++;
    }
    /* A new session: nothing joined yet. */
    s_rec.joined_uptime_s = 0;

    s_loaded = true;
    s_dirty  = true;
    /* Force this one through so a board that dies seconds later still records
     * that it booted at all. */
    diag_commit(true);
    return ESP_OK;
}

const diag_record_t *diag_get(void)
{
    return &s_rec;
}

esp_err_t diag_commit(bool force)
{
    if (!s_loaded || !s_dirty) {
        return ESP_OK;
    }

    int64_t now = esp_timer_get_time();
    if (!force && s_quiet) {
        /* Commissioning in flight: keep the flash still. */
        return ESP_ERR_NOT_FINISHED;
    }
    if (!force && s_last_commit_us && (now - s_last_commit_us) < ((int64_t)DIAG_COMMIT_MIN_MS * 1000)) {
        return ESP_ERR_NOT_FINISHED;
    }

    s_rec.last_uptime_s = uptime_s();

    nvs_handle_t h;
    esp_err_t err = nvs_open(DIAG_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(h, DIAG_BLOB_KEY, &s_rec, sizeof(s_rec));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err == ESP_OK) {
        s_dirty          = false;
        s_last_commit_us = now;
    } else {
        ESP_LOGW(TAG, "commit failed: %s", esp_err_to_name(err));
    }
    return err;
}

void diag_heartbeat(void)
{
    if (!s_loaded) {
        return;
    }

    uint32_t up = uptime_s();
    uint32_t interval;
    if (s_quiet) {
        interval = DIAG_HEARTBEAT_QUIET_S;
    } else {
        interval = (up < DIAG_HEARTBEAT_FAST_UNTIL_S) ? DIAG_HEARTBEAT_FAST_S : DIAG_HEARTBEAT_SLOW_S;
    }

    if (up - s_last_heartbeat_s < interval) {
        return;
    }

    s_last_heartbeat_s = up;
    s_dirty            = true; /* so the commit is not skipped as a no-op */
    diag_commit(true);
}

void diag_dump(const char *why)
{
    const diag_record_t *r = &s_rec;

    ESP_LOGW(TAG, "==== diagnostics (%s) ====", why ? why : "dump");
    ESP_LOGW(TAG, "boot #%lu, this boot: %s, uptime %lus",
             (unsigned long)r->boots, diag_reset_reason_name(s_boot_reason), (unsigned long)uptime_s());

    /* Oldest first, so the line reads left-to-right in time order. */
    char hist[DIAG_RESET_HISTORY * 14 + 1];
    size_t off   = 0;
    uint32_t seen = r->boots < DIAG_RESET_HISTORY ? r->boots : DIAG_RESET_HISTORY;
    for (uint32_t i = 0; i < seen; i++) {
        uint32_t idx = (r->boots - seen + i) % DIAG_RESET_HISTORY;
        int n = snprintf(hist + off, sizeof(hist) - off, "%s%s",
                         i ? "," : "", diag_reset_reason_name(r->reset_reasons[idx]));
        if (n < 0 || (size_t)n >= sizeof(hist) - off) {
            break;
        }
        off += (size_t)n;
    }
    hist[off] = '\0';
    ESP_LOGW(TAG, "reset history (oldest first): %s", seen ? hist : "(none)");
    ESP_LOGW(TAG, "BROWNOUTS: %lu  <- non-zero means the 3V3 rail collapsed",
             (unsigned long)r->brownouts);

    ESP_LOGW(TAG, "joins ok %lu, rejoins %lu, failed %lu, last BDB status 0x%02x",
             (unsigned long)r->joins_ok, (unsigned long)r->rejoins,
             (unsigned long)r->joins_failed, r->last_bdb_status);
    if (r->joins_ok) {
        ESP_LOGW(TAG, "last network: PAN 0x%04x, channel %u, short addr 0x%04x, joined at %lus uptime",
                 r->last_panid, r->last_channel, r->last_short_addr, (unsigned long)r->joined_uptime_s);
    }

    if (r->tx_dbm_last_good == DIAG_TX_NONE) {
        ESP_LOGW(TAG, "TX power: now %d dBm (ladder idx %u), no level has ever joined",
                 r->tx_dbm_current, r->tx_index);
    } else {
        ESP_LOGW(TAG, "TX power: now %d dBm (ladder idx %u), last good %d dBm",
                 r->tx_dbm_current, r->tx_index, r->tx_dbm_last_good);
    }
    ESP_LOGW(TAG, "TX ladder: %lu step-downs, %lu full cycles, %lu unjoined restarts",
             (unsigned long)r->ladder_steps, (unsigned long)r->ladder_cycles,
             (unsigned long)r->unjoined_restarts);

    if (s_gpio_sampled) {
        ESP_LOGW(TAG, "GPIO now: DOOR=%u HANDSET=%u CALL=%u (call active low)",
                 r->gpio_door, r->gpio_handset, r->gpio_call);
    } else {
        /* deferred_driver_init() has not run, so the pins have never been read
         * this session; these are last session's values (or zeros). */
        ESP_LOGW(TAG, "GPIO: NOT SAMPLED yet this session — stale values DOOR=%u HANDSET=%u CALL=%u",
                 r->gpio_door, r->gpio_handset, r->gpio_call);
    }
    ESP_LOGW(TAG, "counters: door pulses %lu, handset ops %lu, call events %lu",
             (unsigned long)r->door_pulses, (unsigned long)r->handset_ops, (unsigned long)r->call_events);
    if (r->call_pulses) {
        ESP_LOGW(TAG, "buzz waveform: %lu pulses, ON last/min/max %u/%u/%u ms, GAP last/min/max %u/%u/%u ms",
                 (unsigned long)r->call_pulses,
                 r->call_on_ms_last, r->call_on_ms_min, r->call_on_ms_max,
                 r->call_gap_ms_last, r->call_gap_ms_min, r->call_gap_ms_max);
        ESP_LOGW(TAG, "  -> CALL_HOLD_MS is %d ms; it must exceed the max GAP (%u ms)",
                 CALL_HOLD_MS, r->call_gap_ms_max);
    }
    /* The line that matters when a board comes back from the entryphone: how
     * long the previous session lasted, and whether it ever got on the network. */
    if (s_prev_joined_uptime_s) {
        ESP_LOGW(TAG, "PREVIOUS SESSION: ran %lus, joined at %lus",
                 (unsigned long)s_prev_uptime_s, (unsigned long)s_prev_joined_uptime_s);
    } else {
        ESP_LOGW(TAG, "PREVIOUS SESSION: ran %lus, NEVER JOINED", (unsigned long)s_prev_uptime_s);
    }
    ESP_LOGW(TAG, "this session last committed at %lus uptime", (unsigned long)r->last_uptime_s);
    ESP_LOGW(TAG, "==== end diagnostics ====");
}

/* ------------------------------------------------------------- mutators */

void diag_note_join_ok(uint16_t panid, uint8_t channel, uint16_t short_addr, int8_t tx_dbm)
{
    s_rec.joins_ok++;
    s_rec.last_panid       = panid;
    s_rec.last_channel     = channel;
    s_rec.last_short_addr  = short_addr;
    /* DIAG_TX_NONE means "this join proves nothing about field power" -- used
     * when the radio was force-derated for USB. Recording it would teach the
     * ladder that the derate is the right power for this site, which is how a
     * board ends up permanently capped at its bench value. */
    if (tx_dbm != DIAG_TX_NONE) {
        s_rec.tx_dbm_last_good = tx_dbm;
    }
    s_rec.joined_uptime_s   = uptime_s();
    s_rec.unjoined_restarts = 0; /* we are on the network; escalation resets */
    s_dirty = true;
}

void diag_set_quiet(bool quiet)
{
    if (s_quiet != quiet) {
        ESP_LOGI(TAG, "commits %s", quiet ? "quiet (commissioning)" : "enabled (on network)");
    }
    s_quiet = quiet;
}

bool diag_is_quiet(void)
{
    return s_quiet;
}

void diag_note_rejoin(void)
{
    s_rec.rejoins++;
    s_rec.joined_uptime_s    = uptime_s();
    s_rec.unjoined_restarts  = 0; /* we are on the network; escalation resets */
    s_dirty = true;
}

void diag_note_unjoined_restart(void)
{
    s_rec.unjoined_restarts++;
    s_dirty = true;
}

void diag_clear_unjoined_restarts(void)
{
    s_rec.unjoined_restarts = 0;
    s_dirty = true;
}

void diag_note_join_fail(uint8_t bdb_status)
{
    s_rec.joins_failed++;
    s_rec.last_bdb_status = bdb_status;
    s_dirty = true;
}

void diag_note_tx(int8_t dbm, uint8_t ladder_index)
{
    s_rec.tx_dbm_current = dbm;
    s_rec.tx_index       = ladder_index;
    s_dirty = true;
}

void diag_note_gpio(int door, int handset, int call)
{
    uint8_t d = door ? 1 : 0, h = handset ? 1 : 0, c = call ? 1 : 0;

    s_gpio_sampled = true;
    if (d != s_rec.gpio_door || h != s_rec.gpio_handset || c != s_rec.gpio_call) {
        s_rec.gpio_door    = d;
        s_rec.gpio_handset = h;
        s_rec.gpio_call    = c;
        s_dirty = true;
    }
}

void diag_note_door_pulse(void)
{
    s_rec.door_pulses++;
    s_dirty = true;
}

void diag_note_handset(bool on)
{
    if (on) {
        s_rec.handset_ops++;
    }
    s_dirty = true;
}

void diag_note_call(bool active)
{
    if (active) {
        s_rec.call_events++;
    }
    s_dirty = true;
}

void diag_note_call_pulse(bool was_active, uint32_t ms)
{
    if (ms > UINT16_MAX) {
        ms = UINT16_MAX;
    }
    uint16_t v = (uint16_t)ms;

    if (was_active) {
        s_rec.call_pulses++;
        s_rec.call_on_ms_last = v;
        /* min starts at 0 on a fresh record, so seed it on first use */
        if (s_rec.call_on_ms_min == 0 || v < s_rec.call_on_ms_min) {
            s_rec.call_on_ms_min = v;
        }
        if (v > s_rec.call_on_ms_max) {
            s_rec.call_on_ms_max = v;
        }
    } else {
        s_rec.call_gap_ms_last = v;
        if (s_rec.call_gap_ms_min == 0 || v < s_rec.call_gap_ms_min) {
            s_rec.call_gap_ms_min = v;
        }
        if (v > s_rec.call_gap_ms_max) {
            s_rec.call_gap_ms_max = v;
        }
    }
    s_dirty = true;
}

uint8_t diag_tx_index(void)
{
    return s_rec.tx_index;
}

uint8_t diag_tx_ceiling(void)
{
    return s_rec.tx_ceiling_index;
}

void diag_set_tx_ceiling(uint8_t index)
{
    s_rec.tx_ceiling_index = index;
    s_dirty = true;
}

void diag_set_tx_index(uint8_t index)
{
    s_rec.tx_index = index;
    s_dirty = true;
}

void diag_note_ladder_step(void)
{
    s_rec.ladder_steps++;
    s_dirty = true;
}

void diag_note_ladder_cycle(void)
{
    s_rec.ladder_cycles++;
    s_dirty = true;
}

void diag_reset_ladder(void)
{
    s_rec.tx_index      = 0;
    s_rec.ladder_cycles = 0;
    /* A power-on means someone intervened -- different supply, different site,
     * or simply a replug. Whatever the ladder learned before may no longer
     * apply, so let it probe upwards again from scratch. */
    s_rec.tx_ceiling_index = 0;
    s_dirty = true;
}

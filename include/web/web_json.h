#ifndef WEB_JSON_H
#define WEB_JSON_H

#include <stddef.h>
#include "ipc.h"
#include "web_status.h"

/* The dashboard's JSON: what /api/status and /api/history send the page.
 *
 * Purpose: write a snapshot or the event history as JSON text into a
 * caller's fixed buffer: no malloc, nothing printed. Times are sent as ms
 * since the epoch ("..._ms"), because JavaScript numbers hold whole
 * numbers exactly only up to 2^53 and ms is what its Date takes. Every
 * object carries "api": GT_WEB_JSON_API, so later versions can add fields
 * without breaking an older page.
 *
 * /api/status:
 *   {"api":1,"now_ms":..,"plant":"ok",
 *    "soil":{"state":"online","raw":800,"last_ms":..,"age_s":30,
 *            "dry_raw":400,"wet_raw":1200},
 *    "light":{"state":"online","raw":1200,"lux":1000.0,"last_ms":..,"age_s":1},
 *    "sunlight":{"today_lux_hours":12.5,"today_covered_pct":98,
 *                "target_lux_hours":6000,
 *                "days":[{"date_ms":..,"lux_hours":..,"covered_pct":..}, ...]},
 *    "active":[{"kind":"soil_dry","sensor":"soil","time_ms":..,"text":".."}, ...],
 *    "watered_ms":..}           (0 if no watering seen)
 *   A sensor with no data has "raw":null,"last_ms":null,"age_s":null
 *   (and "lux":null).
 * /api/history:
 *   {"api":1,"total":70,"events":[{...as in active...}, ...]}  newest first
 * /api/plant (the plant profile and the 7-day report):
 *   {"api":1,
 *    "profile":{"name":"Fern","water_days":7,"light":"indirect","set_ms":..},
 *              (null until a plant is set up)
 *    "target_lux_hours":6000,"dry_raw":400,"wet_raw":1200,
 *    "report":[{"date":"2024-09-28","verdict":"low",
 *               "light":{"lux_hours":2400.0,"covered_pct":100},
 *               "soil":{"count":1440,"min":300,"max":1300,"dry_pct":20,"wet_pct":30}},
 *              ...]}   7 local days, oldest first, the last is today;
 *   "light" / "soil" are null for a day without those readings. verdict
 *   is "in_progress", "enough", "low", "not_enough_readings" or "no_data".
 *
 * Every function returns
 *   GT_OK         out holds the whole text and its NUL; *len_out = its length
 *   GT_ERR_FULL   it doesn't fit out_size; out holds "" (never half a document)
 *   GT_ERR_INVAL  a NULL argument or out_size 0 */

#define GT_WEB_JSON_API          1
#define GT_WEB_JSON_STATUS_MAX   8192u    /* fits a full status with room to spare */
#define GT_WEB_JSON_HISTORY_MAX  32768u   /* fits GT_WEB_EVENTS_MAX events */
#define GT_WEB_JSON_PLANT_MAX    4096u    /* fits the largest profile and report */

gt_status gt_web_json_status(const gt_web_snapshot *snapshot, char *out, size_t out_size,
                             size_t *len_out);

gt_status gt_web_json_plant(const gt_web_snapshot *snapshot, char *out, size_t out_size,
                            size_t *len_out);

gt_status gt_web_json_history(const gt_web_status *status, char *out, size_t out_size,
                              size_t *len_out);

/* `text` as a JSON string, quotes included: " and \ are escaped, control
 * characters become \u00XX. Exposed for its tests. */
gt_status gt_web_json_string(const char *text, char *out, size_t out_size, size_t *len_out);

#endif

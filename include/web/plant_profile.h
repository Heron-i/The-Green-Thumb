#ifndef PLANT_PROFILE_H
#define PLANT_PROFILE_H

#include <stddef.h>
#include <stdint.h>
#include "ipc.h"

/* The plant this Pi looks after, as the user described it on the page.
 *
 * Purpose: one Pi has one set of sensors, so it has one plant. The user
 * names it, says how often it needs water (every N days) and how much
 * light it wants (dark, indirect sunlight, full sunlight); the dashboard
 * then shows the name at the top, reminds them to water, and judges each
 * day's light against that plant's target. Saving a new plant replaces the
 * old one.
 *
 * This file checks and converts the profile's two text forms; it does no
 * I/O (plant_store.h reads and writes the file):
 *   - the page's form, sent as an HTML form body:
 *       name=Peace+Lily&water_days=7&light=indirect
 *     ("+" is a space, "%XX" a byte in hex; field order is free and
 *     unknown fields are ignored)
 *   - the file on the Pi, one key=value per line:
 *       # Green Thumb plant profile, written by web_server
 *       name=Peace Lily
 *       water_days=7
 *       light=indirect
 *       set_ms=1728000000000
 * A name is 1..GT_PLANT_NAME_MAX bytes with no control characters (so it
 * can never break a line of the file); UTF-8 letters are fine. */

#define GT_PLANT_NAME_MAX        32u
#define GT_PLANT_WATER_DAYS_MIN  1u
#define GT_PLANT_WATER_DAYS_MAX  60u
#define GT_PLANT_FORM_MAX        512u   /* a longer form body is refused */
#define GT_PLANT_FILE_MAX        256u   /* a profile file is always shorter */

/* The page's three light choices. */
typedef enum {
    GT_PLANT_LIGHT_DARK = 0,        /* "dark": low light, away from windows */
    GT_PLANT_LIGHT_INDIRECT,        /* "indirect": bright, no direct sun */
    GT_PLANT_LIGHT_FULL,            /* "full": direct sunlight */
    GT_PLANT_LIGHT_COUNT            /* not a choice: how many there are */
} gt_plant_light;

typedef struct {
    char           name[GT_PLANT_NAME_MAX + 1u];   /* NUL-terminated */
    uint32_t       water_days;      /* GT_PLANT_WATER_DAYS_MIN..MAX */
    gt_plant_light light;
    uint64_t       set_us;          /* wall time it was saved, µs since 1970 */
} gt_plant_profile;

/* 1 if `name` is a usable plant name (see above), 0 if not or NULL. */
int gt_plant_name_ok(const char *name);

/* "dark", "indirect" or "full"; NULL out of range. */
const char *gt_plant_light_name(gt_plant_light light);

/* Read one of those names (exact, lower case). 1 and *light_out set, or 0. */
int gt_plant_light_parse(const char *text, gt_plant_light *light_out);

/* The daily light target for a choice, in lux-hours: dark 1500, indirect
 * 6000 (the analysis default), full 15000. 6000 for out of range.
 * Reasons in notes/Calibration.md. */
double gt_plant_light_target(gt_plant_light light);

/* The soil alert lines for a plant watered every `water_days` days, in raw
 * counts (analysis.h's calibration; reasons in notes/Calibration.md):
 *   dry  where the watered pot has dried to after water_days days:
 *        GT_SOIL_CAL_WET_RAW - GT_SOIL_DRYING_RAW_PER_DAY x water_days,
 *        held between GT_SOIL_CAL_DRY_RAW + hysteresis (truly dry soil
 *        always alerts) and GT_SOIL_CAL_WET_RAW - hysteresis (a daily plant
 *        doesn't alert on the wet pot's noise)
 *   wet  GT_SOIL_CAL_WET_MIN_RAW, the bottom of the watered range; for a
 *        plant watered every 1..3 days, which is meant to stay that wet,
 *        GT_SOIL_CAL_WET_MAX_RAW + hysteresis instead
 * A 7-day plant gets the analysis defaults. GT_OK, or GT_ERR_INVAL with
 * the outputs untouched for a NULL or water_days outside 1..60. */
gt_status gt_plant_soil_lines(uint32_t water_days, uint32_t *dry_out, uint32_t *wet_out);

/* Read the page's form (form_len bytes, not NUL-terminated) into *out, with
 * set_us as its save time. GT_OK, or GT_ERR_INVAL with *out untouched for a
 * NULL argument, a form over GT_PLANT_FORM_MAX, a bad %XX, or a missing or
 * bad field. */
gt_status gt_plant_profile_from_form(const char *form, size_t form_len, uint64_t set_us,
                                     gt_plant_profile *out);

/* Write the file text into out.
 *   GT_OK         *len_out = its length (NUL not counted)
 *   GT_ERR_FULL   it doesn't fit out_size (out holds "", *len_out unchanged)
 *   GT_ERR_INVAL  a NULL argument, out_size 0, or a profile that isn't valid */
gt_status gt_plant_profile_format(const gt_plant_profile *profile, char *out, size_t out_size,
                                  size_t *len_out);

/* Read the file text (text_len bytes) into *out. Blank lines and lines
 * starting with '#' are skipped, a '\r' before a '\n' is ignored, unknown
 * keys are ignored (room for later fields).
 *   GT_OK           all four fields read and valid
 *   GT_ERR_CORRUPT  a field missing or bad, or a line with no '='
 *                   (*out untouched)
 *   GT_ERR_INVAL    a NULL argument */
gt_status gt_plant_profile_parse(const char *text, size_t text_len, gt_plant_profile *out);

#endif

/* The plant profile's checks and text forms (see plant_profile.h).
 *
 * Purpose: the one place that decides what a valid plant is, so the form
 * from the page and the file on the Pi are held to the same rules. Both
 * readers fill a scratch profile and copy it out only when every field
 * passed, so a refusal never leaves a half-filled profile behind. */
#include "plant_profile.h"

#include <stdio.h>
#include <string.h>

#include "analysis.h"
#include "parse_num.h"

#define FILE_HEADER "# Green Thumb plant profile, written by web_server\n"
#define KEY_MAX 16u   /* longer than any key we read */

/* A plant watered this often or more is meant to stay wet: its wet line
 * sits above the watered range instead of at its bottom. */
#define MOIST_PLANT_DAYS_MAX 3u

static const char *const light_names[GT_PLANT_LIGHT_COUNT] = { "dark", "indirect", "full" };
/* Lux-hours a day. University of Maryland Extension's light bands start at
 * about 270 lux (low), 1 080 lux (medium) and 5 400 lux (high): dark and
 * indirect are those floors for about 5.5 h; full is the high floor for
 * about 3 h, the direct sun a window gets in winter. See Calibration.md. */
static const double light_targets[GT_PLANT_LIGHT_COUNT] = { 1500.0, 6000.0, 15000.0 };

int gt_plant_name_ok(const char *name)
{
    if (name == NULL) {
        return 0;
    }
    size_t length = strlen(name);
    if (length == 0 || length > GT_PLANT_NAME_MAX) {
        return 0;
    }
    /* Invariant: name[0..index-1] has no control character. */
    for (size_t index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)name[index];
        if (byte < 0x20u || byte == 0x7Fu) {
            return 0;
        }
    }
    return 1;
}

const char *gt_plant_light_name(gt_plant_light light)
{
    return (unsigned)light < GT_PLANT_LIGHT_COUNT ? light_names[light] : NULL;
}

int gt_plant_light_parse(const char *text, gt_plant_light *light_out)
{
    if (text == NULL || light_out == NULL) {
        return 0;
    }
    /* Invariant: none of light_names[0..index-1] equals text. */
    for (unsigned index = 0; index < GT_PLANT_LIGHT_COUNT; index++) {
        if (strcmp(text, light_names[index]) == 0) {
            *light_out = (gt_plant_light)index;
            return 1;
        }
    }
    return 0;
}

double gt_plant_light_target(gt_plant_light light)
{
    return (unsigned)light < GT_PLANT_LIGHT_COUNT ? light_targets[light]
                                                  : light_targets[GT_PLANT_LIGHT_INDIRECT];
}

gt_status gt_plant_soil_lines(uint32_t water_days, uint32_t *dry_out, uint32_t *wet_out)
{
    if (dry_out == NULL || wet_out == NULL || water_days < GT_PLANT_WATER_DAYS_MIN
        || water_days > GT_PLANT_WATER_DAYS_MAX) {
        return GT_ERR_INVAL;
    }
    const uint32_t floor_raw = GT_SOIL_CAL_DRY_RAW + GT_ANALYSIS_HYSTERESIS_RAW;
    const uint32_t ceiling_raw = GT_SOIL_CAL_WET_RAW - GT_ANALYSIS_HYSTERESIS_RAW;
    uint32_t dried_by = GT_SOIL_DRYING_RAW_PER_DAY * water_days;
    /* Compared before subtracting: uint32_t can't go negative, it would wrap. */
    uint32_t dry = dried_by < GT_SOIL_CAL_WET_RAW - floor_raw ? GT_SOIL_CAL_WET_RAW - dried_by
                                                              : floor_raw;
    if (dry > ceiling_raw) {
        dry = ceiling_raw;
    }
    *dry_out = dry;
    *wet_out = water_days <= MOIST_PLANT_DAYS_MAX
                   ? GT_SOIL_CAL_WET_MAX_RAW + GT_ANALYSIS_HYSTERESIS_RAW
                   : GT_SOIL_CAL_WET_MIN_RAW;
    return GT_OK;
}

/* 1 if every field of `profile` is valid. */
static int profile_ok(const gt_plant_profile *profile)
{
    return gt_plant_name_ok(profile->name) && profile->water_days >= GT_PLANT_WATER_DAYS_MIN
           && profile->water_days <= GT_PLANT_WATER_DAYS_MAX
           && (unsigned)profile->light < GT_PLANT_LIGHT_COUNT;
}

/* Read a water_days value. 1 and *days_out set, or 0. */
static int parse_days(const char *text, uint32_t *days_out)
{
    unsigned long days = 0;
    if (!gt_parse_ulong(text, GT_PLANT_WATER_DAYS_MIN, GT_PLANT_WATER_DAYS_MAX, &days)) {
        return 0;
    }
    *days_out = (uint32_t)days;
    return 1;
}

/* Read a set_ms value: 1 to 15 decimal digits, nothing else (ms since 1970
 * reach 13 digits around the year 2286). Done by hand because
 * gt_parse_ulong's unsigned long is only 32 bits on a 32-bit Pi OS. 1 and
 * *ms_out set, or 0. */
#define MS_DIGITS_MAX 15u
static int parse_ms(const char *text, uint64_t *ms_out)
{
    size_t digits = strspn(text, "0123456789");
    if (digits == 0 || digits > MS_DIGITS_MAX || text[digits] != '\0') {
        return 0;
    }
    uint64_t value = 0;
    /* Invariant: value holds the number written in text[0..index). */
    for (size_t index = 0; index < digits; index++) {
        value = value * 10u + (uint64_t)(text[index] - '0');
    }
    *ms_out = value;
    return 1;
}

/* Which of the fields have been seen; bits, combined with |. */
#define SEEN_NAME   0x1u
#define SEEN_DAYS   0x2u
#define SEEN_LIGHT  0x4u
#define SEEN_SET    0x8u

/* Apply one key=value to *profile. Returns the SEEN_ bit it filled, 0 for
 * an unknown key (ignored), or -1 for a bad value. */
static int apply_field(gt_plant_profile *profile, const char *key, const char *value)
{
    if (strcmp(key, "name") == 0) {
        if (!gt_plant_name_ok(value)) {
            return -1;
        }
        strcpy(profile->name, value);   /* fits: name_ok checked its length */
        return SEEN_NAME;
    }
    if (strcmp(key, "water_days") == 0) {
        return parse_days(value, &profile->water_days) ? (int)SEEN_DAYS : -1;
    }
    if (strcmp(key, "light") == 0) {
        return gt_plant_light_parse(value, &profile->light) ? (int)SEEN_LIGHT : -1;
    }
    if (strcmp(key, "set_ms") == 0) {
        uint64_t set_ms = 0;
        if (!parse_ms(value, &set_ms)) {
            return -1;
        }
        profile->set_us = set_ms * 1000u;
        return SEEN_SET;
    }
    return 0;
}

/* ---- the page's form ---- */

/* The value of one hex digit, or -1. */
static int hex_value(char digit)
{
    if (digit >= '0' && digit <= '9') {
        return digit - '0';
    }
    if (digit >= 'a' && digit <= 'f') {
        return digit - 'a' + 10;
    }
    if (digit >= 'A' && digit <= 'F') {
        return digit - 'A' + 10;
    }
    return -1;
}

/* Decode a form-encoded piece ("+" -> space, "%XX" -> byte) into out,
 * NUL-terminated. 1 if it decoded and fit in out_size, 0 if not (a bad or
 * cut-off %XX, or a %00, which would hide the rest of the text). */
static int form_decode(const char *piece, size_t piece_len, char *out, size_t out_size)
{
    size_t out_len = 0;
    size_t index = 0;
    /* Invariant: piece[0..index) is decoded into out[0..out_len). */
    while (index < piece_len) {
        char decoded = piece[index];
        if (decoded == '+') {
            decoded = ' ';
            index++;
        } else if (decoded == '%') {
            if (index + 2u >= piece_len) {
                return 0;   /* fewer than two hex digits left */
            }
            int high = hex_value(piece[index + 1u]);
            int low = hex_value(piece[index + 2u]);
            if (high < 0 || low < 0 || (high == 0 && low == 0)) {
                return 0;
            }
            decoded = (char)(high * 16 + low);
            index += 3u;
        } else {
            index++;
        }
        if (out_len + 1u >= out_size) {
            return 0;
        }
        out[out_len++] = decoded;
    }
    out[out_len] = '\0';
    return 1;
}

gt_status gt_plant_profile_from_form(const char *form, size_t form_len, uint64_t set_us,
                                     gt_plant_profile *out)
{
    if (form == NULL || out == NULL || form_len > GT_PLANT_FORM_MAX) {
        return GT_ERR_INVAL;
    }
    gt_plant_profile scratch;
    memset(&scratch, 0, sizeof scratch);
    scratch.set_us = set_us;
    unsigned seen = SEEN_SET;   /* the save time comes from the caller */
    size_t start = 0;
    /* Invariant: every field ending before `start` has been applied. */
    while (start < form_len) {
        const char *field = form + start;
        const char *amp = memchr(field, '&', form_len - start);
        size_t field_len = amp != NULL ? (size_t)(amp - field) : form_len - start;
        start += field_len + 1u;
        const char *equals = memchr(field, '=', field_len);
        if (equals == NULL) {
            continue;   /* "flag" with no value: not one of ours */
        }
        char key[KEY_MAX];
        char value[GT_PLANT_FORM_MAX + 1u];
        size_t key_len = (size_t)(equals - field);
        if (!form_decode(field, key_len, key, sizeof key) || strcmp(key, "set_ms") == 0) {
            continue;   /* not one of ours (the page can't choose the save time) */
        }
        if (!form_decode(equals + 1, field_len - key_len - 1u, value, sizeof value)) {
            return GT_ERR_INVAL;
        }
        int filled = apply_field(&scratch, key, value);
        if (filled < 0) {
            return GT_ERR_INVAL;
        }
        seen |= (unsigned)filled;
    }
    if (seen != (SEEN_NAME | SEEN_DAYS | SEEN_LIGHT | SEEN_SET)) {
        return GT_ERR_INVAL;
    }
    *out = scratch;
    return GT_OK;
}

/* ---- the file ---- */

gt_status gt_plant_profile_format(const gt_plant_profile *profile, char *out, size_t out_size,
                                  size_t *len_out)
{
    if (profile == NULL || out == NULL || out_size == 0 || len_out == NULL
        || !profile_ok(profile)) {
        return GT_ERR_INVAL;
    }
    int written = snprintf(out, out_size, FILE_HEADER "name=%s\nwater_days=%lu\nlight=%s\n"
                           "set_ms=%llu\n", profile->name, (unsigned long)profile->water_days,
                           gt_plant_light_name(profile->light),
                           (unsigned long long)(profile->set_us / 1000u));
    if (written < 0 || (size_t)written >= out_size) {
        out[0] = '\0';
        return GT_ERR_FULL;
    }
    *len_out = (size_t)written;
    return GT_OK;
}

gt_status gt_plant_profile_parse(const char *text, size_t text_len, gt_plant_profile *out)
{
    if (text == NULL || out == NULL) {
        return GT_ERR_INVAL;
    }
    gt_plant_profile scratch;
    memset(&scratch, 0, sizeof scratch);
    unsigned seen = 0;
    size_t start = 0;
    /* Invariant: every line ending before `start` has been applied. */
    while (start < text_len) {
        const char *line = text + start;
        const char *newline = memchr(line, '\n', text_len - start);
        size_t line_len = newline != NULL ? (size_t)(newline - line) : text_len - start;
        start += line_len + 1u;
        if (line_len > 0 && line[line_len - 1u] == '\r') {
            line_len--;
        }
        if (line_len == 0 || line[0] == '#') {
            continue;
        }
        if (line_len > GT_PLANT_FILE_MAX) {
            return GT_ERR_CORRUPT;
        }
        char copy[GT_PLANT_FILE_MAX + 1u];
        memcpy(copy, line, line_len);
        copy[line_len] = '\0';
        char *equals = strchr(copy, '=');
        if (equals == NULL || strlen(copy) != line_len) {
            return GT_ERR_CORRUPT;   /* no '=', or a NUL byte inside the line */
        }
        *equals = '\0';
        int filled = apply_field(&scratch, copy, equals + 1);
        if (filled < 0) {
            return GT_ERR_CORRUPT;
        }
        seen |= (unsigned)filled;
    }
    if (seen != (SEEN_NAME | SEEN_DAYS | SEEN_LIGHT | SEEN_SET)) {
        return GT_ERR_CORRUPT;
    }
    *out = scratch;
    return GT_OK;
}

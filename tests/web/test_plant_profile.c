/* Unit tests for the plant profile (src/web/plant_profile.c): reading the
 * page's "set up your plant" form, checking each field, the light choice's
 * daily target, and the profile file's text format.
 *
 * Purpose: the form is text a phone sends, and the file is what the Pi
 * reads at every start, so prove both are checked field by field and that
 * a bad one is refused whole (nothing half filled in). Implements PPF-01
 * through PPF-08.
 *
 * What these tests cannot prove: what a real browser sends for the form.
 * The on-Pi check (saving a plant from a phone) covers that. */
#include <string.h>

#include "check.h"
#include "plant_profile.h"

#define SET_US 1728000000000000ull   /* 2024-10-04 00:00 UTC */

/* Read a NUL-terminated form into *profile (set_us SET_US). */
static gt_status from_form(const char *form, gt_plant_profile *profile)
{
    return gt_plant_profile_from_form(form, strlen(form), SET_US, profile);
}

/* 1 if `form` is refused and leaves *profile as it was. */
static int form_refused(const char *form)
{
    gt_plant_profile profile;
    memset(&profile, 0x5a, sizeof profile);
    gt_plant_profile before = profile;
    return from_form(form, &profile) == GT_ERR_INVAL
           && memcmp(&profile, &before, sizeof profile) == 0;
}

/* ---- PPF-01: a complete form fills in every field ---- */
static void test_ppf01_complete_form(void)
{
    gt_plant_profile profile;
    CHECK_EQ(from_form("name=Fern&water_days=7&light=indirect", &profile), GT_OK);
    CHECK(strcmp(profile.name, "Fern") == 0);
    CHECK_EQ(profile.water_days, 7);
    CHECK_EQ(profile.light, GT_PLANT_LIGHT_INDIRECT);
    CHECK_EQ(profile.set_us, SET_US);
}

/* ---- PPF-02: form decoding: + and %XX, any order, extra fields ignored ----
 * "%E2%9C%93" is a check mark in UTF-8: names are not limited to ASCII. */
static void test_ppf02_form_decoding(void)
{
    gt_plant_profile profile;
    CHECK_EQ(from_form("light=full&name=Peace+Lily%20%E2%9C%93&extra=1&water_days=14",
                       &profile), GT_OK);
    CHECK(strcmp(profile.name, "Peace Lily \xE2\x9C\x93") == 0);
    CHECK_EQ(profile.water_days, 14);
    CHECK_EQ(profile.light, GT_PLANT_LIGHT_FULL);
    /* Only `form_len` bytes are read: the rest of the buffer is not the form. */
    const char *longer = "name=Ivy&water_days=3&light=dark&name=Other";
    CHECK_EQ(gt_plant_profile_from_form(longer, 32, SET_US, &profile), GT_OK);
    CHECK(strcmp(profile.name, "Ivy") == 0);
}

/* ---- PPF-03: names must be 1 to 32 bytes of printable text ---- */
static void test_ppf03_bad_names_refused(void)
{
    CHECK(form_refused("name=&water_days=7&light=dark"));
    CHECK(form_refused("water_days=7&light=dark"));                      /* missing */
    CHECK(form_refused("name=abcdefghijklmnopqrstuvwxyz1234567&water_days=7&light=dark"));
    CHECK(form_refused("name=Fern%0AEvil&water_days=7&light=dark"));     /* a newline */
    CHECK(form_refused("name=Fern%7F&water_days=7&light=dark"));         /* DEL */
    CHECK(form_refused("name=Fern%ZZ&water_days=7&light=dark"));         /* bad escape */
    CHECK(form_refused("name=Fern%4&water_days=7&light=dark"));          /* cut-off escape */
    gt_plant_profile profile;
    CHECK_EQ(from_form("name=abcdefghijklmnopqrstuvwxyz123456&water_days=7&light=dark",
                       &profile), GT_OK);                                /* exactly 32 */
    CHECK_EQ(strlen(profile.name), GT_PLANT_NAME_MAX);
    CHECK(gt_plant_name_ok("Fern"));
    CHECK(!gt_plant_name_ok(""));
    CHECK(!gt_plant_name_ok(NULL));
}

/* ---- PPF-04: water every 1 to 60 days, a plain number ---- */
static void test_ppf04_water_days_range(void)
{
    CHECK(form_refused("name=Fern&water_days=0&light=dark"));
    CHECK(form_refused("name=Fern&water_days=61&light=dark"));
    CHECK(form_refused("name=Fern&water_days=7x&light=dark"));
    CHECK(form_refused("name=Fern&water_days=&light=dark"));
    CHECK(form_refused("name=Fern&water_days=-3&light=dark"));
    CHECK(form_refused("name=Fern&light=dark"));
    gt_plant_profile profile;
    CHECK_EQ(from_form("name=Fern&water_days=1&light=dark", &profile), GT_OK);
    CHECK_EQ(profile.water_days, GT_PLANT_WATER_DAYS_MIN);
    CHECK_EQ(from_form("name=Fern&water_days=60&light=dark", &profile), GT_OK);
    CHECK_EQ(profile.water_days, GT_PLANT_WATER_DAYS_MAX);
}

/* ---- PPF-05: the three light choices, their names and daily targets ---- */
static void test_ppf05_light_choices(void)
{
    CHECK(form_refused("name=Fern&water_days=7&light=Full"));
    CHECK(form_refused("name=Fern&water_days=7&light=sunny"));
    CHECK(form_refused("name=Fern&water_days=7"));
    gt_plant_light light = GT_PLANT_LIGHT_FULL;
    CHECK(gt_plant_light_parse("dark", &light));
    CHECK_EQ(light, GT_PLANT_LIGHT_DARK);
    CHECK(gt_plant_light_parse("indirect", &light));
    CHECK_EQ(light, GT_PLANT_LIGHT_INDIRECT);
    CHECK(gt_plant_light_parse("full", &light));
    CHECK_EQ(light, GT_PLANT_LIGHT_FULL);
    CHECK(strcmp(gt_plant_light_name(GT_PLANT_LIGHT_DARK), "dark") == 0);
    CHECK(gt_plant_light_name(GT_PLANT_LIGHT_COUNT) == NULL);
    CHECK(gt_plant_light_target(GT_PLANT_LIGHT_DARK) == 1500.0);
    CHECK(gt_plant_light_target(GT_PLANT_LIGHT_INDIRECT) == 6000.0);
    CHECK(gt_plant_light_target(GT_PLANT_LIGHT_FULL) == 15000.0);
}

/* ---- PPF-06: the file text is exact and reads back the same ---- */
static void test_ppf06_file_round_trip(void)
{
    gt_plant_profile profile = { .name = "Peace Lily", .water_days = 5,
                                 .light = GT_PLANT_LIGHT_FULL, .set_us = SET_US + 123000u };
    char text[GT_PLANT_FILE_MAX];
    size_t length = 0;
    CHECK_EQ(gt_plant_profile_format(&profile, text, sizeof text, &length), GT_OK);
    const char *expected = "# Green Thumb plant profile, written by web_server\n"
                           "name=Peace Lily\nwater_days=5\nlight=full\nset_ms=1728000000123\n";
    CHECK(strcmp(text, expected) == 0);
    CHECK_EQ(length, strlen(expected));
    gt_plant_profile back;
    CHECK_EQ(gt_plant_profile_parse(text, length, &back), GT_OK);
    CHECK(strcmp(back.name, "Peace Lily") == 0);
    CHECK_EQ(back.water_days, 5);
    CHECK_EQ(back.light, GT_PLANT_LIGHT_FULL);
    CHECK_EQ(back.set_us, SET_US + 123000u);
}

/* ---- PPF-07: a damaged file is refused; comments, blank lines and CRLF are fine ---- */
static void test_ppf07_damaged_file_refused(void)
{
    gt_plant_profile profile;
    const char *fine = "\r\n# comment\r\nset_ms=5\r\nlight=dark\r\nwater_days=2\r\nname=Ivy\r\n"
                       "future_field=ignored\r\n";
    CHECK_EQ(gt_plant_profile_parse(fine, strlen(fine), &profile), GT_OK);
    CHECK(strcmp(profile.name, "Ivy") == 0);
    CHECK_EQ(profile.set_us, 5000u);
    const char *missing = "name=Ivy\nwater_days=2\nlight=dark\n";
    CHECK_EQ(gt_plant_profile_parse(missing, strlen(missing), &profile), GT_ERR_CORRUPT);
    const char *bad_days = "name=Ivy\nwater_days=99\nlight=dark\nset_ms=5\n";
    CHECK_EQ(gt_plant_profile_parse(bad_days, strlen(bad_days), &profile), GT_ERR_CORRUPT);
    const char *bad_light = "name=Ivy\nwater_days=2\nlight=bright\nset_ms=5\n";
    CHECK_EQ(gt_plant_profile_parse(bad_light, strlen(bad_light), &profile), GT_ERR_CORRUPT);
    const char *no_equals = "name=Ivy\nwater_days=2\nlight=dark\nset_ms=5\ngarbage\n";
    CHECK_EQ(gt_plant_profile_parse(no_equals, strlen(no_equals), &profile), GT_ERR_CORRUPT);
    CHECK_EQ(gt_plant_profile_parse(NULL, 4, &profile), GT_ERR_INVAL);
}

/* ---- PPF-08: a buffer too small gives FULL and an empty string ---- */
static void test_ppf08_format_too_small(void)
{
    gt_plant_profile profile = { .name = "Fern", .water_days = 7,
                                 .light = GT_PLANT_LIGHT_INDIRECT, .set_us = SET_US };
    char text[40];
    size_t length = 99;
    CHECK_EQ(gt_plant_profile_format(&profile, text, sizeof text, &length), GT_ERR_FULL);
    CHECK_EQ(text[0], '\0');
    CHECK_EQ(length, 99);
    CHECK_EQ(gt_plant_profile_format(NULL, text, sizeof text, &length), GT_ERR_INVAL);
    CHECK_EQ(gt_plant_profile_from_form(NULL, 0, SET_US, &profile), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    {"PPF-01", "a complete form fills every field", test_ppf01_complete_form},
    {"PPF-02", "form decoding: + %XX order extras", test_ppf02_form_decoding},
    {"PPF-03", "names must be 1-32 printable bytes", test_ppf03_bad_names_refused},
    {"PPF-04", "water every 1 to 60 days", test_ppf04_water_days_range},
    {"PPF-05", "three light choices and targets", test_ppf05_light_choices},
    {"PPF-06", "file text is exact and reads back", test_ppf06_file_round_trip},
    {"PPF-07", "a damaged file is refused", test_ppf07_damaged_file_refused},
    {"PPF-08", "too small a buffer gives FULL", test_ppf08_format_too_small},
};

int main(void)
{
    return RUN_TESTS(tests);
}

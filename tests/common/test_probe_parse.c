/* Unit tests for the shared probe option parser (src/common/sensor_probe.c):
 * gt_probe_parse_opts.
 *
 * Purpose: light_probe and soil_probe take the same -d/-n/-p options and
 * differ only in their default sample count and shortest allowed period,
 * which come from each probe's gt_probe_sensor. This proves the defaults
 * come from that description, each option is read, and too few samples, a
 * too-short period or an unknown option are rejected. It also proves -r
 * (the reference meter reading, DESIGN.md "Sensor accuracy": only
 * light_probe takes one) is read when it is a finite number > 0, and is
 * rejected when it is <= 0, text that isn't wholly a number, nan / inf, missing
 * its value, or given to a sensor with no accuracy tolerance (soil).
 * Pure parsing: no bus, no clock. Run under make test / asan / memcheck.
 * Implements PPA-01 through PPA-10.
 *
 * Rejected cases print a usage line (and getopt its own message) to stderr;
 * that output is expected.
 *
 * What these tests cannot prove: that the probes run on the Pi with these
 * options (the on-Pi probe run does). */
#include <string.h>

#include "check.h"
#include "sensor_probe.h"

/* Only the fields the parser reads; the rest stay zero/NULL. A designated
 * initializer (`.field = value`) sets fields by name, in any order. */
static const gt_probe_sensor SAMPLE_SENSOR = {
    .default_samples = 30,
    .min_period_ms   = 100,
};

/* Like SAMPLE_SENSOR but with light_probe's +/-20% accuracy tolerance, so
 * it accepts -r. SAMPLE_SENSOR's tolerance of 0 stands in for soil. */
static const gt_probe_sensor LIGHT_SENSOR = {
    .default_samples = 30,
    .min_period_ms   = 100,
    .ref_tol_pct     = 20.0,
};

/* getopt may reorder argv, so each test builds its own writable copy:
 * argv is an array of pointers to the strings in `words`. */
#define MAX_ARGS 8
typedef struct {
    char  words[MAX_ARGS][32];
    char *argv[MAX_ARGS + 1];
    int   argc;
} sample_args;

/* Fill `args` from a NULL-terminated list of strings; word 0 is the
 * program name. */
static void build_args(sample_args *args, const char *const *words)
{
    args->argc = 0;
    /* Invariant: argv[0..argc-1] point at copies of words[0..argc-1]. */
    while (words[args->argc] != NULL && args->argc < MAX_ARGS) {
        strncpy(args->words[args->argc], words[args->argc], sizeof args->words[0] - 1);
        args->words[args->argc][sizeof args->words[0] - 1] = '\0';
        args->argv[args->argc] = args->words[args->argc];
        args->argc++;
    }
    args->argv[args->argc] = NULL;
}

/* Parse `words` against SAMPLE_SENSOR into *opts_out; returns the result.
 * `args` is the caller's: opts_out->dev may point into it (getopt's optarg
 * is a pointer into argv, not a copy), so it must outlive opts_out. */
static int parse_words(sample_args *args, const char *const *words, gt_probe_opts *opts_out)
{
    build_args(args, words);
    return gt_probe_parse_opts(args->argc, args->argv, &SAMPLE_SENSOR, opts_out);
}

/* parse_words against LIGHT_SENSOR, the sensor that accepts -r. */
static int parse_light_words(sample_args *args, const char *const *words, gt_probe_opts *opts_out)
{
    build_args(args, words);
    return gt_probe_parse_opts(args->argc, args->argv, &LIGHT_SENSOR, opts_out);
}

/* ---- PPA-01: no options gives the defaults ----
 * The device and period are shared; the sample count is the sensor's. */
static void test_ppa01_no_options_defaults(void)
{
    const char *const words[] = { "probe", NULL };
    sample_args args;
    gt_probe_opts opts;

    CHECK_EQ(parse_words(&args, words, &opts), 0);
    CHECK(opts.dev != NULL && strcmp(opts.dev, "/dev/i2c-1") == 0);
    CHECK_EQ(opts.samples, SAMPLE_SENSOR.default_samples);
    CHECK_EQ(opts.period_ms, GT_PROBE_DEFAULT_PERIOD_MS);
}

/* ---- PPA-02: -d, -n and -p are each read ---- */
static void test_ppa02_options_read(void)
{
    const char *const words[] = { "probe", "-d", "/dev/i2c-7", "-n", "5", "-p", "250", NULL };
    sample_args args;
    gt_probe_opts opts;

    CHECK_EQ(parse_words(&args, words, &opts), 0);
    CHECK(opts.dev != NULL && strcmp(opts.dev, "/dev/i2c-7") == 0);
    CHECK_EQ(opts.samples, 5);
    CHECK_EQ(opts.period_ms, 250);
}

/* ---- PPA-03: fewer than 2 samples is rejected ----
 * One sample has no interval to measure. 2 is the smallest accepted. */
static void test_ppa03_too_few_samples(void)
{
    const char *const one_sample[] = { "probe", "-n", "1", NULL };
    const char *const two_samples[] = { "probe", "-n", "2", NULL };
    sample_args args;
    gt_probe_opts opts;

    CHECK_EQ(parse_words(&args, one_sample, &opts), -1);
    CHECK_EQ(parse_words(&args, two_samples, &opts), 0);
}

/* ---- PPA-04: a period below the sensor minimum fails ----
 * Exactly the minimum is accepted. */
static void test_ppa04_period_below_minimum(void)
{
    const char *const too_short[] = { "probe", "-p", "99", NULL };
    const char *const at_minimum[] = { "probe", "-p", "100", NULL };
    sample_args args;
    gt_probe_opts opts;

    CHECK_EQ(parse_words(&args, too_short, &opts), -1);
    CHECK_EQ(parse_words(&args, at_minimum, &opts), 0);
    CHECK_EQ(opts.period_ms, 100);
}

/* ---- PPA-05: an unknown option is rejected ---- */
static void test_ppa05_unknown_option(void)
{
    const char *const words[] = { "probe", "-x", NULL };
    sample_args args;
    gt_probe_opts opts;

    CHECK_EQ(parse_words(&args, words, &opts), -1);
}

/* ---- PPA-06: a valid -r is read ----
 * Whole and decimal readings are both kept as given; with no -r there is
 * no reference. The values are exact in binary, so == is safe here. */
static void test_ppa06_valid_reference(void)
{
    const char *const whole[] = { "probe", "-r", "400", NULL };
    const char *const decimal[] = { "probe", "-r", "12.5", NULL };
    const char *const none[] = { "probe", NULL };
    sample_args args;
    gt_probe_opts opts;

    CHECK_EQ(parse_light_words(&args, whole, &opts), 0);
    CHECK_EQ(opts.has_ref, 1);
    CHECK(opts.ref == 400.0);

    CHECK_EQ(parse_light_words(&args, decimal, &opts), 0);
    CHECK_EQ(opts.has_ref, 1);
    CHECK(opts.ref == 12.5);

    CHECK_EQ(parse_light_words(&args, none, &opts), 0);
    CHECK_EQ(opts.has_ref, 0);
}

/* ---- PPA-07: a reference of 0 or less is rejected ----
 * A % error against 0 or a negative reading means nothing. */
static void test_ppa07_reference_not_positive(void)
{
    const char *const zero[] = { "probe", "-r", "0", NULL };
    const char *const negative[] = { "probe", "-r", "-5", NULL };
    sample_args args;
    gt_probe_opts opts;

    CHECK_EQ(parse_light_words(&args, zero, &opts), -1);
    CHECK_EQ(parse_light_words(&args, negative, &opts), -1);
}

/* ---- PPA-08: a non-numeric reference is rejected ----
 * "12abc" must not be read as 12: the whole text has to be the number. */
static void test_ppa08_reference_not_numeric(void)
{
    const char *const letters[] = { "probe", "-r", "abc", NULL };
    const char *const trailing[] = { "probe", "-r", "12abc", NULL };
    const char *const empty[] = { "probe", "-r", "", NULL };
    sample_args args;
    gt_probe_opts opts;

    CHECK_EQ(parse_light_words(&args, letters, &opts), -1);
    CHECK_EQ(parse_light_words(&args, trailing, &opts), -1);
    CHECK_EQ(parse_light_words(&args, empty, &opts), -1);
}

/* ---- PPA-09: a nan or inf reference is rejected ----
 * Neither is a meter reading; nan also slips past a "<= 0" test, since
 * every comparison with nan is false. */
static void test_ppa09_reference_not_finite(void)
{
    const char *const not_a_number[] = { "probe", "-r", "nan", NULL };
    const char *const infinite[] = { "probe", "-r", "inf", NULL };
    sample_args args;
    gt_probe_opts opts;

    CHECK_EQ(parse_light_words(&args, not_a_number, &opts), -1);
    CHECK_EQ(parse_light_words(&args, infinite, &opts), -1);
}

/* ---- PPA-10: -r missing or refused is rejected ----
 * A bare -r has no value (getopt reports it). A sensor with no accuracy
 * tolerance (soil) refuses -r even with a good value. */
static void test_ppa10_reference_missing_or_refused(void)
{
    const char *const missing[] = { "probe", "-r", NULL };
    const char *const good_value[] = { "probe", "-r", "400", NULL };
    sample_args args;
    gt_probe_opts opts;

    CHECK_EQ(parse_light_words(&args, missing, &opts), -1);
    CHECK_EQ(parse_words(&args, good_value, &opts), -1);
}

static const test_case_t tests[] = {
    {"PPA-01", "no options gives the defaults", test_ppa01_no_options_defaults},
    {"PPA-02", "-d, -n and -p are each read", test_ppa02_options_read},
    {"PPA-03", "fewer than 2 samples is rejected", test_ppa03_too_few_samples},
    {"PPA-04", "a period below the sensor minimum fails", test_ppa04_period_below_minimum},
    {"PPA-05", "an unknown option is rejected", test_ppa05_unknown_option},
    {"PPA-06", "a valid -r is read", test_ppa06_valid_reference},
    {"PPA-07", "a reference of 0 or less is rejected", test_ppa07_reference_not_positive},
    {"PPA-08", "a non-numeric reference is rejected", test_ppa08_reference_not_numeric},
    {"PPA-09", "a nan or inf reference is rejected", test_ppa09_reference_not_finite},
    {"PPA-10", "-r missing or refused is rejected", test_ppa10_reference_missing_or_refused},
};

int main(void)
{
    return RUN_TESTS(tests);
}

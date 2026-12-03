/* Unit tests for the shared probe option parser (src/common/sensor_probe.c):
 * gt_probe_parse_opts.
 *
 * Purpose: light_probe and soil_probe take the same -d/-n/-p options and
 * differ only in their default sample count and shortest allowed period,
 * which come from each probe's gt_probe_sensor. This proves the defaults
 * come from that description, each option is read, and too few samples, a
 * too-short period or an unknown option are rejected. Pure parsing: no bus,
 * no clock. Run under make test / asan / memcheck.
 * Implements PPA-01 through PPA-05.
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

static const test_case_t tests[] = {
    {"PPA-01", "no options gives the defaults", test_ppa01_no_options_defaults},
    {"PPA-02", "-d, -n and -p are each read", test_ppa02_options_read},
    {"PPA-03", "fewer than 2 samples is rejected", test_ppa03_too_few_samples},
    {"PPA-04", "a period below the sensor minimum fails", test_ppa04_period_below_minimum},
    {"PPA-05", "an unknown option is rejected", test_ppa05_unknown_option},
};

int main(void)
{
    return RUN_TESTS(tests);
}

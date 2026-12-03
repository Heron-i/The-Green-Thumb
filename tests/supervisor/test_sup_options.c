/* Unit tests for the supervisor's command line and paths
 * (src/supervisor/supervisor_options.c): gt_sup_parse_options and
 * gt_sup_build_paths.
 *
 * Purpose: prove the defaults, that -i and -x are each read, that a bad
 * -x value or the wrong number of directories is rejected, and that every
 * child path is built from the right directory, with a too-long directory
 * name refused rather than cut short. Pure strings: no sockets, no
 * processes. Run under make test / asan / memcheck.
 * Implements SOP-01 through SOP-07.
 *
 * Rejected cases may print getopt's own message to stderr; that output is
 * expected.
 *
 * What these tests cannot prove: that the children start with these paths
 * (the on-Pi supervisor run does). */
#include <string.h>

#include "check.h"
#include "supervisor_options.h"

/* getopt may reorder argv, so each test builds its own writable copy:
 * argv is an array of pointers to the strings in `words`. */
#define MAX_ARGS 10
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

/* Parse `words` into *options; returns the result. `args` is the caller's:
 * the option strings point into it, so it must outlive *options. */
static int parse_words(sample_args *args, const char *const *words, gt_sup_options *options)
{
    build_args(args, words);
    return gt_sup_parse_options(args->argc, args->argv, options);
}

/* 1 if `text` is non-NULL and equal to `expected`. */
static int text_is(const char *text, const char *expected)
{
    return text != NULL && strcmp(text, expected) == 0;
}

/* ---- SOP-01: three directories alone give the defaults ---- */
static void test_sop01_defaults(void)
{
    const char *const words[] = { "supervisor_main", "build", "/var/lib/plantpi",
                                  "/run/plantpi", NULL };
    sample_args args;
    gt_sup_options options;

    CHECK_EQ(parse_words(&args, words, &options), 1);
    CHECK(text_is(options.i2c_dev, "/dev/i2c-1"));
    CHECK_EQ(options.skip_light, 0);
    CHECK_EQ(options.skip_soil, 0);
    CHECK(text_is(options.bin_dir, "build"));
    CHECK(text_is(options.log_dir, "/var/lib/plantpi"));
    CHECK(text_is(options.run_dir, "/run/plantpi"));
}

/* ---- SOP-02: -i replaces the default I2C device ---- */
static void test_sop02_i2c_device(void)
{
    const char *const words[] = { "supervisor_main", "-i", "/dev/i2c-7", "build",
                                  "/var/lib/plantpi", "/run/plantpi", NULL };
    sample_args args;
    gt_sup_options options;

    CHECK_EQ(parse_words(&args, words, &options), 1);
    CHECK(text_is(options.i2c_dev, "/dev/i2c-7"));
    CHECK(text_is(options.bin_dir, "build"));
}

/* ---- SOP-03: -x light / -x soil each skip only their child ----
 * Parsed three times: each alone, then both together. */
static void test_sop03_skip_children(void)
{
    const char *const light_words[] = { "supervisor_main", "-x", "light", "build",
                                        "/var/lib/plantpi", "/run/plantpi", NULL };
    const char *const soil_words[] = { "supervisor_main", "-x", "soil", "build",
                                       "/var/lib/plantpi", "/run/plantpi", NULL };
    const char *const both_words[] = { "supervisor_main", "-x", "light", "-x", "soil", "build",
                                       "/var/lib/plantpi", "/run/plantpi", NULL };
    sample_args args;
    gt_sup_options options;

    CHECK_EQ(parse_words(&args, light_words, &options), 1);
    CHECK_EQ(options.skip_light, 1);
    CHECK_EQ(options.skip_soil, 0);

    CHECK_EQ(parse_words(&args, soil_words, &options), 1);
    CHECK_EQ(options.skip_light, 0);
    CHECK_EQ(options.skip_soil, 1);

    CHECK_EQ(parse_words(&args, both_words, &options), 1);
    CHECK_EQ(options.skip_light, 1);
    CHECK_EQ(options.skip_soil, 1);
}

/* ---- SOP-04: a bad -x value or unknown option is rejected ---- */
static void test_sop04_bad_option(void)
{
    const char *const bad_skip_words[] = { "supervisor_main", "-x", "hub", "build",
                                           "/var/lib/plantpi", "/run/plantpi", NULL };
    const char *const unknown_words[] = { "supervisor_main", "-q", "build",
                                          "/var/lib/plantpi", "/run/plantpi", NULL };
    sample_args args;
    gt_sup_options options;

    CHECK_EQ(parse_words(&args, bad_skip_words, &options), 0);
    CHECK_EQ(parse_words(&args, unknown_words, &options), 0);
}

/* ---- SOP-05: not exactly three directories is rejected ---- */
static void test_sop05_directory_count(void)
{
    const char *const two_words[] = { "supervisor_main", "build", "/var/lib/plantpi", NULL };
    const char *const four_words[] = { "supervisor_main", "build", "/var/lib/plantpi",
                                       "/run/plantpi", "extra", NULL };
    sample_args args;
    gt_sup_options options;

    CHECK_EQ(parse_words(&args, two_words, &options), 0);
    CHECK_EQ(parse_words(&args, four_words, &options), 0);
}

/* ---- SOP-06: each path is built from the right directory ----
 * Sockets go in RUN_DIR, programs in BIN_DIR; LOG_DIR is used by none. */
static void test_sop06_paths_built(void)
{
    const gt_sup_options options = { .i2c_dev = "/dev/i2c-1", .bin_dir = "build",
                                     .log_dir = "/var/lib/plantpi", .run_dir = "/run/plantpi" };
    gt_sup_paths paths;

    CHECK_EQ(gt_sup_build_paths(&options, &paths), 1);
    CHECK(text_is(paths.sup_sock, "/run/plantpi/sup.sock"));
    CHECK(text_is(paths.storage_sock, "/run/plantpi/storage.sock"));
    CHECK(text_is(paths.hub_sock, "/run/plantpi/hub.sock"));
    CHECK(text_is(paths.storage_program, "build/storage_main"));
    CHECK(text_is(paths.hub_program, "build/hub_main"));
    CHECK(text_is(paths.light_program, "build/light_sensor"));
    CHECK(text_is(paths.soil_program, "build/soil_sensor"));
}

/* ---- SOP-07: a too-long directory name is refused ----
 * A directory of GT_SUP_PATH_MAX 'a's can't fit with any name after it,
 * whether it is BIN_DIR or RUN_DIR. */
static void test_sop07_directory_too_long(void)
{
    static char long_dir[GT_SUP_PATH_MAX + 1];   /* static: not on the stack */
    memset(long_dir, 'a', GT_SUP_PATH_MAX);
    long_dir[GT_SUP_PATH_MAX] = '\0';
    gt_sup_options options = { .i2c_dev = "/dev/i2c-1", .bin_dir = long_dir,
                               .log_dir = "/var/lib/plantpi", .run_dir = "/run/plantpi" };
    gt_sup_paths paths;

    CHECK_EQ(gt_sup_build_paths(&options, &paths), 0);
    options.bin_dir = "build";
    options.run_dir = long_dir;
    CHECK_EQ(gt_sup_build_paths(&options, &paths), 0);
}

static const test_case_t tests[] = {
    { "SOP-01", "three directories alone give the defaults", test_sop01_defaults },
    { "SOP-02", "-i replaces the default I2C device", test_sop02_i2c_device },
    { "SOP-03", "-x light / -x soil each skip only their own", test_sop03_skip_children },
    { "SOP-04", "a bad -x value or unknown option is rejected", test_sop04_bad_option },
    { "SOP-05", "not exactly three directories is rejected", test_sop05_directory_count },
    { "SOP-06", "each path is built from the right directory", test_sop06_paths_built },
    { "SOP-07", "a too-long directory name is refused", test_sop07_directory_too_long },
};

int main(void) { return RUN_TESTS(tests); }

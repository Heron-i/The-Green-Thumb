/* Unit tests for the supervisor's command line and paths
 * (src/supervisor/supervisor_options.c): gt_sup_parse_options and
 * gt_sup_build_paths.
 *
 * Purpose: prove the defaults, that -i and -x are each read, that a bad
 * -x value or the wrong number of directories is rejected, and that every
 * child path is built from the right directory, with a too-long directory
 * name refused rather than cut short. Pure strings: no sockets, no
 * processes. Run under make test / asan / memcheck.
 * Implements SUO-01 through SUO-11.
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

/* ---- SUO-01: three directories alone give the defaults ---- */
static void test_suo01_defaults(void)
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

/* ---- SUO-02: -i replaces the default I2C device ---- */
static void test_suo02_i2c_device(void)
{
    const char *const words[] = { "supervisor_main", "-i", "/dev/i2c-7", "build",
                                  "/var/lib/plantpi", "/run/plantpi", NULL };
    sample_args args;
    gt_sup_options options;

    CHECK_EQ(parse_words(&args, words, &options), 1);
    CHECK(text_is(options.i2c_dev, "/dev/i2c-7"));
    CHECK(text_is(options.bin_dir, "build"));
}

/* ---- SUO-03: -x light / -x soil each skip only their child ----
 * Parsed three times: each alone, then both together. */
static void test_suo03_skip_children(void)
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

/* ---- SUO-04: a bad -x value or unknown option is rejected ---- */
static void test_suo04_bad_option(void)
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

/* ---- SUO-05: not exactly three directories is rejected ---- */
static void test_suo05_directory_count(void)
{
    const char *const two_words[] = { "supervisor_main", "build", "/var/lib/plantpi", NULL };
    const char *const four_words[] = { "supervisor_main", "build", "/var/lib/plantpi",
                                       "/run/plantpi", "extra", NULL };
    sample_args args;
    gt_sup_options options;

    CHECK_EQ(parse_words(&args, two_words, &options), 0);
    CHECK_EQ(parse_words(&args, four_words, &options), 0);
}

/* ---- SUO-06: each path is built from the right directory ----
 * Sockets go in RUN_DIR, programs in BIN_DIR; LOG_DIR is used by none. */
static void test_suo06_paths_built(void)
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

/* ---- SUO-07: a too-long directory name is refused ----
 * A directory of GT_SUP_PATH_MAX 'a's can't fit with any name after it,
 * whether it is BIN_DIR or RUN_DIR. */
static void test_suo07_directory_too_long(void)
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

/* ---- SUO-08: the hub's state file goes in RUN_DIR ----
 * <run>/hub.state, next to the sockets on the same tmpfs (step 2). */
static void test_suo08_hub_state_path(void)
{
    const gt_sup_options options = { .i2c_dev = "/dev/i2c-1", .bin_dir = "build",
                                     .log_dir = "/var/lib/plantpi", .run_dir = "/run/plantpi" };
    gt_sup_paths paths;

    CHECK_EQ(gt_sup_build_paths(&options, &paths), 1);
    CHECK(text_is(paths.hub_state, "/run/plantpi/hub.state"));
}

/* ---- SUO-09: -N turns the notifier on, with its state dir ----
 * Without -N there is no state directory (the notifier isn't started);
 * -N DIR keeps DIR, still with exactly three directories after it, and
 * the notifier's program is <bin>/plant_notify. */
static void test_suo09_notify_option(void)
{
    const char *const without_words[] = { "supervisor_main", "build", "/var/lib/plantpi",
                                           "/run/plantpi", NULL };
    const char *const with_words[] = { "supervisor_main", "-N", "/var/lib/plantpi-notify",
                                       "build", "/var/lib/plantpi", "/run/plantpi", NULL };
    sample_args args;
    gt_sup_options options;
    gt_sup_paths paths;

    CHECK_EQ(parse_words(&args, without_words, &options), 1);
    CHECK(options.notify_state_dir == NULL);

    CHECK_EQ(parse_words(&args, with_words, &options), 1);
    CHECK(text_is(options.notify_state_dir, "/var/lib/plantpi-notify"));
    CHECK(text_is(options.bin_dir, "build"));
    CHECK(text_is(options.run_dir, "/run/plantpi"));
    CHECK_EQ(gt_sup_build_paths(&options, &paths), 1);
    CHECK(text_is(paths.notify_program, "build/plant_notify"));
}

/* ---- SUO-10: -W turns the web dashboard on, with its port ----
 * Without -W there is no port (the dashboard isn't started). -W 8080
 * keeps "8080" for the child's argv, and the program and its page folder
 * are <bin>/web_server and <bin>/web. A port of 0, over 65535 or not a
 * number is rejected. */
static void test_suo10_web_option(void)
{
    const char *const without_words[] = { "supervisor_main", "build", "/var/lib/plantpi",
                                           "/run/plantpi", NULL };
    const char *const with_words[] = { "supervisor_main", "-W", "8080", "build",
                                       "/var/lib/plantpi", "/run/plantpi", NULL };
    const char *const zero_words[] = { "supervisor_main", "-W", "0", "build",
                                       "/var/lib/plantpi", "/run/plantpi", NULL };
    const char *const big_words[] = { "supervisor_main", "-W", "70000", "build",
                                      "/var/lib/plantpi", "/run/plantpi", NULL };
    const char *const text_words[] = { "supervisor_main", "-W", "http", "build",
                                       "/var/lib/plantpi", "/run/plantpi", NULL };
    sample_args args;
    gt_sup_options options;
    gt_sup_paths paths;

    CHECK_EQ(parse_words(&args, without_words, &options), 1);
    CHECK(options.web_port == NULL);

    CHECK_EQ(parse_words(&args, with_words, &options), 1);
    CHECK(text_is(options.web_port, "8080"));
    CHECK(text_is(options.bin_dir, "build"));
    CHECK_EQ(gt_sup_build_paths(&options, &paths), 1);
    CHECK(text_is(paths.web_program, "build/web_server"));
    CHECK(text_is(paths.web_dir, "build/web"));

    CHECK_EQ(parse_words(&args, zero_words, &options), 0);
    CHECK_EQ(parse_words(&args, big_words, &options), 0);
    CHECK_EQ(parse_words(&args, text_words, &options), 0);
}

/* ---- SUO-11: -P gives the dashboard its plant profile folder ----
 * Without -P there is none (the page shows readings but can't save a
 * plant). The folder is not one of the three directories. */
static void test_suo11_plant_dir_option(void)
{
    const char *const without_words[] = { "supervisor_main", "-W", "8080", "build",
                                          "/var/lib/plantpi", "/run/plantpi", NULL };
    const char *const with_words[] = { "supervisor_main", "-W", "8080", "-P",
                                       "/var/lib/plantpi-web", "build", "/var/lib/plantpi",
                                       "/run/plantpi", NULL };
    const char *const missing_words[] = { "supervisor_main", "build", "/var/lib/plantpi",
                                          "/run/plantpi", "-P", NULL };
    sample_args args;
    gt_sup_options options;

    CHECK_EQ(parse_words(&args, without_words, &options), 1);
    CHECK(options.plant_dir == NULL);

    CHECK_EQ(parse_words(&args, with_words, &options), 1);
    CHECK(text_is(options.plant_dir, "/var/lib/plantpi-web"));
    CHECK(text_is(options.web_port, "8080"));
    CHECK(text_is(options.bin_dir, "build"));
    CHECK(text_is(options.run_dir, "/run/plantpi"));

    CHECK_EQ(parse_words(&args, missing_words, &options), 0);   /* -P needs a folder */
}

static const test_case_t tests[] = {
    { "SUO-01", "three directories alone give the defaults", test_suo01_defaults },
    { "SUO-02", "-i replaces the default I2C device", test_suo02_i2c_device },
    { "SUO-03", "-x light / -x soil each skip only their own", test_suo03_skip_children },
    { "SUO-04", "a bad -x value or unknown option is rejected", test_suo04_bad_option },
    { "SUO-05", "not exactly three directories is rejected", test_suo05_directory_count },
    { "SUO-06", "each path is built from the right directory", test_suo06_paths_built },
    { "SUO-07", "a too-long directory name is refused", test_suo07_directory_too_long },
    { "SUO-08", "the hub's state file goes in RUN_DIR", test_suo08_hub_state_path },
    { "SUO-09", "-N turns the notifier on, with its state dir", test_suo09_notify_option },
    { "SUO-10", "-W turns the dashboard on, with its port", test_suo10_web_option },
    { "SUO-11", "-P gives the dashboard its plant folder", test_suo11_plant_dir_option },
};

int main(void) { return RUN_TESTS(tests); }

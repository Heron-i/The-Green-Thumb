/* Unit tests for storage_main's command line (src/storage/storage_args.c):
 * gt_storage_parse_args and gt_storage_print_usage.
 *
 * Purpose: prove the rules for "storage_main [-n N] [-t T_SECONDS] LOG_DIR
 * SOCK_PATH": the two paths are required; -n and -t are optional, in
 * either order, each at most once; N runs from 1 to the pending buffer's
 * size and T from 1 s to a day (the (N, T) experiment, PF-11); anything
 * else is refused so main prints the usage and exits 2. Also checks the
 * usage text states those ranges and defaults. Run under make test /
 * asan / memcheck. Implements SAR-01 through SAR-08. */
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "storage.h"
#include "storage_args.h"
#include "storage_pending.h"

#define LOG_DIR   "/var/lib/plantpi"
#define SOCK_PATH "/run/plantpi/storage.sock"

/* sizeof(array) / sizeof(array[0]) is how many elements an array holds;
 * it is argc for a test's argv. */
#define ARG_COUNT(argv) ((int)(sizeof(argv) / sizeof((argv)[0])))

/* ---- SAR-01: two paths alone take the default (N, T) ---- */
static void test_sar01_defaults(void)
{
    char *argv[] = { "storage_main", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(argv), argv, &args), 1);
    CHECK_EQ(args.batch_records, GT_BATCH_MAX_RECORDS);
    CHECK_EQ(args.batch_age_s, GT_BATCH_MAX_AGE_S);
    CHECK(strcmp(args.log_dir, LOG_DIR) == 0);
    CHECK(strcmp(args.sock_path, SOCK_PATH) == 0);
}

/* ---- SAR-02: -n and -t are read in either order ---- */
static void test_sar02_both_orders(void)
{
    char *n_first[] = { "storage_main", "-n", "8", "-t", "5", LOG_DIR, SOCK_PATH };
    char *t_first[] = { "storage_main", "-t", "5", "-n", "8", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(n_first), n_first, &args), 1);
    CHECK_EQ(args.batch_records, 8);
    CHECK_EQ(args.batch_age_s, 5);
    CHECK(strcmp(args.sock_path, SOCK_PATH) == 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(t_first), t_first, &args), 1);
    CHECK_EQ(args.batch_records, 8);
    CHECK_EQ(args.batch_age_s, 5);
}

/* ---- SAR-03: N runs from 1 to the pending buffer's size ---- */
static void test_sar03_n_range(void)
{
    char max_text[16];
    char over_text[16];
    snprintf(max_text, sizeof max_text, "%u", (unsigned)GT_PENDING_MAX_RECORDS);
    snprintf(over_text, sizeof over_text, "%u", (unsigned)GT_PENDING_MAX_RECORDS + 1u);
    char *one[] = { "storage_main", "-n", "1", LOG_DIR, SOCK_PATH };
    char *max[] = { "storage_main", "-n", max_text, LOG_DIR, SOCK_PATH };
    char *zero[] = { "storage_main", "-n", "0", LOG_DIR, SOCK_PATH };
    char *over[] = { "storage_main", "-n", over_text, LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(one), one, &args), 1);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(max), max, &args), 1);
    CHECK_EQ(args.batch_records, GT_PENDING_MAX_RECORDS);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(zero), zero, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(over), over, &args), 0);
}

/* ---- SAR-04: T runs from 1 s to a day ---- */
static void test_sar04_t_range(void)
{
    char *day[] = { "storage_main", "-t", "86400", LOG_DIR, SOCK_PATH };
    char *zero[] = { "storage_main", "-t", "0", LOG_DIR, SOCK_PATH };
    char *over[] = { "storage_main", "-t", "86401", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(day), day, &args), 1);
    CHECK_EQ(args.batch_age_s, GT_BATCH_AGE_MAX_S);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(zero), zero, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(over), over, &args), 0);
}

/* ---- SAR-05: a repeated option is refused ---- */
static void test_sar05_repeated(void)
{
    char *twice[] = { "storage_main", "-n", "8", "-n", "9", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(twice), twice, &args), 0);
}

/* ---- SAR-06: an unknown option is refused ---- */
static void test_sar06_unknown(void)
{
    char *unknown[] = { "storage_main", "-x", "8", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(unknown), unknown, &args), 0);
}

/* ---- SAR-07: anything but exactly two paths is refused ---- */
static void test_sar07_path_count(void)
{
    char *none[] = { "storage_main" };
    char *one[] = { "storage_main", LOG_DIR };
    char *three[] = { "storage_main", LOG_DIR, SOCK_PATH, "extra" };
    char *dangling[] = { "storage_main", LOG_DIR, SOCK_PATH, "-n" };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(none), none, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(one), one, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(three), three, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(dangling), dangling, &args), 0);
}

/* ---- SAR-08: usage names the program, ranges and defaults ---- */
static void test_sar08_usage_text(void)
{
    /* tmpfile() opens a scratch FILE that is deleted when closed. */
    FILE *scratch = tmpfile();
    CHECK(scratch != NULL);
    if (scratch == NULL) {
        return;
    }
    gt_storage_print_usage(scratch, "storage_main");
    rewind(scratch);
    char text[512] = { 0 };
    size_t text_len = fread(text, 1, sizeof text - 1, scratch);
    fclose(scratch);
    CHECK(text_len > 0);
    CHECK(strstr(text, "usage: storage_main [-n N] [-t T_SECONDS] ") != NULL);
    CHECK(strstr(text, "N: flush at N records, 1..43690 (default 64)") != NULL);
    CHECK(strstr(text, "T: flush once the oldest record is T s old, 1..86400 (default 60)") != NULL);
}

static const test_case_t tests[] = {
    { "SAR-01", "two paths alone take the default (N, T)", test_sar01_defaults },
    { "SAR-02", "-n and -t are read in either order", test_sar02_both_orders },
    { "SAR-03", "N runs from 1 to the buffer's size", test_sar03_n_range },
    { "SAR-04", "T runs from 1 s to a day", test_sar04_t_range },
    { "SAR-05", "a repeated option is refused", test_sar05_repeated },
    { "SAR-06", "an unknown option is refused", test_sar06_unknown },
    { "SAR-07", "anything but exactly two paths refused", test_sar07_path_count },
    { "SAR-08", "usage names program, ranges, defaults", test_sar08_usage_text },
};

int main(void) { return RUN_TESTS(tests); }

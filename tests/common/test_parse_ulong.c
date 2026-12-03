/* Tests for the shared number parser (src/common/parse_num.c):
 * gt_parse_ulong.
 *
 * Purpose: command-line numbers (storage_main's -n / -t, storage_feed's
 * COUNT and RATE_HZ) go through this one function, so the tests pin down
 * exactly what text it accepts: only whole decimal digits, inside an
 * inclusive [min, max] range, with nothing before or after them. On any
 * failure the output is left untouched. Implements PRS-01 through PRS-09. */
#include <limits.h>

#include "check.h"
#include "parse_num.h"

#define UNTOUCHED 12345ul   /* a value no case parses, to spot a write on failure */

/* ---- PRS-01: a plain number in range is parsed ---- */
static void test_prs01_plain_number(void)
{
    unsigned long value = UNTOUCHED;
    CHECK_EQ(gt_parse_ulong("64", 1, 100, &value), 1);
    CHECK_EQ(value, 64);
}

/* ---- PRS-02: min and max themselves are accepted ---- */
static void test_prs02_bounds_inclusive(void)
{
    unsigned long value = UNTOUCHED;
    CHECK_EQ(gt_parse_ulong("1", 1, 100, &value), 1);
    CHECK_EQ(value, 1);
    CHECK_EQ(gt_parse_ulong("100", 1, 100, &value), 1);
    CHECK_EQ(value, 100);
    CHECK_EQ(gt_parse_ulong("0", 0, ULONG_MAX, &value), 1);
    CHECK_EQ(value, 0);
}

/* ---- PRS-03: below min is rejected ---- */
static void test_prs03_below_min(void)
{
    unsigned long value = UNTOUCHED;
    CHECK_EQ(gt_parse_ulong("0", 1, 100, &value), 0);
}

/* ---- PRS-04: above max is rejected ---- */
static void test_prs04_above_max(void)
{
    unsigned long value = UNTOUCHED;
    CHECK_EQ(gt_parse_ulong("101", 1, 100, &value), 0);
}

/* ---- PRS-05: empty text is rejected ---- */
static void test_prs05_empty(void)
{
    unsigned long value = UNTOUCHED;
    CHECK_EQ(gt_parse_ulong("", 0, ULONG_MAX, &value), 0);
}

/* ---- PRS-06: a leading sign or space is rejected ---- */
static void test_prs06_sign_or_space(void)
{
    /* strtoul alone would accept all three ("-5" even wraps to a huge
     * positive number), which is why the first character is checked. */
    unsigned long value = UNTOUCHED;
    CHECK_EQ(gt_parse_ulong("-5", 0, ULONG_MAX, &value), 0);
    CHECK_EQ(gt_parse_ulong("+5", 0, ULONG_MAX, &value), 0);
    CHECK_EQ(gt_parse_ulong(" 5", 0, ULONG_MAX, &value), 0);
}

/* ---- PRS-07: trailing junk is rejected ---- */
static void test_prs07_trailing_junk(void)
{
    unsigned long value = UNTOUCHED;
    CHECK_EQ(gt_parse_ulong("5x", 0, ULONG_MAX, &value), 0);
    CHECK_EQ(gt_parse_ulong("5 ", 0, ULONG_MAX, &value), 0);
    CHECK_EQ(gt_parse_ulong("1.5", 0, ULONG_MAX, &value), 0);
}

/* ---- PRS-08: a number too big for unsigned long is rejected ---- */
static void test_prs08_overflow(void)
{
    unsigned long value = UNTOUCHED;
    CHECK_EQ(gt_parse_ulong("999999999999999999999999999999", 0, ULONG_MAX, &value), 0);
}

/* ---- PRS-09: the output is untouched on failure ---- */
static void test_prs09_untouched_on_fail(void)
{
    unsigned long value = UNTOUCHED;
    gt_parse_ulong("101", 1, 100, &value);
    gt_parse_ulong("abc", 0, ULONG_MAX, &value);
    gt_parse_ulong("", 0, ULONG_MAX, &value);
    CHECK_EQ(value, UNTOUCHED);
}

static const test_case_t tests[] = {
    { "PRS-01", "plain number in range is parsed", test_prs01_plain_number },
    { "PRS-02", "min and max themselves are accepted", test_prs02_bounds_inclusive },
    { "PRS-03", "below min is rejected", test_prs03_below_min },
    { "PRS-04", "above max is rejected", test_prs04_above_max },
    { "PRS-05", "empty text is rejected", test_prs05_empty },
    { "PRS-06", "leading sign or space is rejected", test_prs06_sign_or_space },
    { "PRS-07", "trailing junk is rejected", test_prs07_trailing_junk },
    { "PRS-08", "too big for unsigned long is rejected", test_prs08_overflow },
    { "PRS-09", "output untouched on failure", test_prs09_untouched_on_fail },
};

int main(void) { return RUN_TESTS(tests); }

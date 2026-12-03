#ifndef PARSE_NUM_H
#define PARSE_NUM_H

/* parse_num: strict parsing of command-line numbers, shared by every
 * process that takes a numeric argument. */

/* Parse `text` as a whole decimal number from min_value to max_value
 * (both inclusive). Only digits are accepted: no sign, no spaces, nothing
 * after the number, and nothing too big for an unsigned long. Returns 1
 * and sets *value_out on success; returns 0 and leaves *value_out
 * untouched on failure. */
int gt_parse_ulong(const char *text, unsigned long min_value, unsigned long max_value,
                   unsigned long *value_out);

#endif

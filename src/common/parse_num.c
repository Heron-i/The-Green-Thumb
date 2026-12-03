/* parse_num: strict command-line number parsing (see parse_num.h). */
#include <errno.h>
#include <stdlib.h>

#include "parse_num.h"

int gt_parse_ulong(const char *text, unsigned long min_value, unsigned long max_value,
                   unsigned long *value_out)
{
    if (text[0] < '0' || text[0] > '9') {
        return 0;   /* empty, or a sign/space strtoul would accept */
    }
    char *end = NULL;   /* strtoul points this at the first character it did not use */
    errno = 0;          /* strtoul only sets errno (to ERANGE) on overflow */
    unsigned long value = strtoul(text, &end, 10);
    if (errno != 0 || *end != '\0' || value < min_value || value > max_value) {
        return 0;
    }
    *value_out = value;
    return 1;
}

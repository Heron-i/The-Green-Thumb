/* log_dump: print every stored record as CSV (SoakTargets.md V10).
 *
 * Purpose: get the soak's values out of the binary log, for a spreadsheet
 * or a quick look (soil drift, watering response, light across the day).
 * It reads through gt_log_read_dir_ops, so it sees exactly what
 * plant_analyze sees, and never writes to the log.
 *
 * Output, one header line then one line per record, oldest first:
 *   seq,type,sensor,timestamp_us,value
 * type is DATA or GAP; sensor is light, soil or all; value is the raw
 * count for DATA (lux = raw / 1.2 for light) and the number of missing
 * readings for GAP. The reader's counts (segments, skipped records) go to
 * stderr at the end, so they never mix with the CSV.
 *
 * Usage: log_dump /var/lib/plantpi   (run with storage stopped) */
#include <stdio.h>

#include "log_read.h"
#include "storage_io.h"

/* The CSV name of a record's sensor id. */
static const char *sensor_name(uint8_t sensor_id)
{
    switch (sensor_id) {
    case GT_SENSOR_LIGHT: return "light";
    case GT_SENSOR_SOIL:  return "soil";
    case GT_SENSOR_ALL:   return "all";
    default:              return "unknown";
    }
}

/* gt_log_record_fn: print one CSV line. Never stops the read. */
static int print_record(void *fn_ctx, const gt_record *record)
{
    (void)fn_ctx;
    printf("%lu,%s,%s,%llu,%lu\n", (unsigned long)record->seq,
           record->type == GT_REC_GAP ? "GAP" : "DATA", sensor_name(record->sensor_id),
           (unsigned long long)record->timestamp_us, (unsigned long)record->value);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s /var/lib/plantpi   (run with storage stopped)\n", argv[0]);
        return 2;
    }
    const gt_file_ops *ops = NULL;
    void *ctx = NULL;
    if (gt_file_ops_linux(argv[1], &ops, &ctx) != GT_OK) {
        fprintf(stderr, "log_dump: can't open %s\n", argv[1]);
        return 1;
    }

    printf("seq,type,sensor,timestamp_us,value\n");
    gt_log_read_report report;
    gt_status status = gt_log_read_dir_ops(ops, ctx, print_record, NULL, &report);
    ops->destroy(ctx);
    if (status != GT_OK) {
        fprintf(stderr, "log_dump: reading %s failed\n", argv[1]);
        return 1;
    }
    fprintf(stderr, "log_dump: segments=%zu records=%llu bad_segments=%zu bad_records=%llu "
                    "partial_tails=%llu\n",
            report.segments, (unsigned long long)report.records, report.bad_segments,
            (unsigned long long)report.bad_records, (unsigned long long)report.partial_tails);
    return 0;
}

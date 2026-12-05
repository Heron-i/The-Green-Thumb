#ifndef VERIFY_CADENCE_H
#define VERIFY_CADENCE_H

#include <stdint.h>
#include "log_record.h"

/* Spacing check for one sensor's stored readings (sampling checks 1, 2 and
 * 4: light every 1 s, soil every 60 s, and back on schedule after a
 * restart). log_verify --cadence feeds every record of the log, oldest
 * first, to one tracker per sensor.
 *
 * For each DATA record of its sensor, the tracker measures the spacing to
 * the one before: the difference of their timestamp_us. The hub stamps
 * each record with the time it was read (receive time - age, PF-23), so
 * the spacing is the sensor's own read-to-read time. A spacing outside
 * period ± tolerance (both ends allowed) counts in off_period.
 *
 * A GAP for this sensor or for GT_SENSOR_ALL (storage or hub-queue loss)
 * means readings are knowingly missing, so the next spacing isn't
 * measured: it counts in skipped_pairs instead. The other sensor's records
 * are ignored. A sensor restart writes no record, so it shows as one
 * off-period spacing (first_off_seq points at it).
 *
 * Pure logic: no files, no clock, no output. */

typedef struct {
    /* Set by init. */
    uint8_t  sensor_id;      /* GT_SENSOR_LIGHT or GT_SENSOR_SOIL */
    uint32_t period_ms;      /* expected spacing */
    uint32_t tolerance_ms;   /* allowed distance from period_ms */

    /* Results. */
    uint64_t data_records;   /* DATA records of this sensor seen */
    uint64_t intervals;      /* spacings measured */
    uint64_t skipped_pairs;  /* spacings not measured because a GAP came between */
    uint64_t off_period;     /* measured spacings outside period ± tolerance */
    int64_t  min_us;         /* smallest spacing (int64_t, signed: a timestamp
                              * going backwards gives a negative one); valid
                              * when intervals > 0 */
    int64_t  max_us;         /* largest spacing; valid when intervals > 0 */
    int      has_off;        /* 1 once any spacing was off */
    uint32_t first_off_seq;  /* seq of the record that ended the first off
                              * spacing; valid when has_off */

    /* Where the chain stands. */
    int      has_prev;       /* 1 once a DATA of this sensor was seen */
    int      gap_since_prev; /* 1 if a GAP came since the last DATA */
    uint64_t prev_us;        /* timestamp of that DATA */
} gt_verify_cadence;

/* Start an empty tracker for `sensor_id`, expecting one reading every
 * period_ms, ± tolerance_ms. NULL is a no-op. */
void gt_verify_cadence_init(gt_verify_cadence *tracker, uint8_t sensor_id, uint32_t period_ms,
                            uint32_t tolerance_ms);

/* Take the log's next record (see the top of this file). NULL tracker or
 * record is a no-op. */
void gt_verify_cadence_add(gt_verify_cadence *tracker, const gt_record *record);

#endif

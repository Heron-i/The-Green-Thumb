#ifndef GT_LOG_H
#define GT_LOG_H

#include <stddef.h>
#include <stdint.h>
#include "ipc.h"

/* One log line format for every component (DESIGN.md failure-mode table):
 *   <timestamp_us> <LEVEL> <component> <event>[ key=value ...]
 * timestamp_us is µs since the Unix epoch, the same unit as the on-disk
 * record, so log lines and records can be joined. This only formats into a
 * caller buffer; where lines are written is up to the caller. */
typedef enum { GT_LOG_DEBUG, GT_LOG_INFO, GT_LOG_WARN, GT_LOG_ERROR } gt_log_level;

#define GT_LOG_LINE_MAX 256   /* caller buffer size that fits any normal line */

/* What one log line says, before it is formatted. A struct groups related
 * values under one name so they travel together as one argument. */
typedef struct {
    uint64_t timestamp_us;    /* µs since the Unix epoch */
    gt_log_level level;
    const char *component;    /* e.g. "storage"; no spaces */
    const char *event;        /* e.g. "sensor_offline"; no spaces */
    const char *fields;       /* caller-built "key=value key=value", or NULL/"" for none */
} gt_log_entry;

/* Write one line for *entry into line_out (always NUL-terminated when
 * line_size > 0).
 * GT_ERR_INVAL: NULL line_out/entry/component/event, line_size 0, unknown
 * level, or a space in component/event (it would break parsing).
 * GT_ERR_FULL: the line did not fit. */
gt_status gt_log_format(char *line_out, size_t line_size, const gt_log_entry *entry);

/* How one event flag is logged (DESIGN.md failure-mode table). `reason`
 * tells apart two events that share a name (storage logs both a failed
 * write and a full buffer as storage_degraded, with reason=write_failed or
 * reason=queue_full); it is NULL for every other event. Hub and storage
 * each give this type their own name with a typedef (gt_hub_event,
 * gt_storage_event). */
typedef struct {
    const char  *name;     /* the log event name, never containing a space */
    gt_log_level level;
    const char  *reason;   /* value for a reason=... field, or NULL */
} gt_log_event;

/* One row of a process's flag -> event table: one row per single-bit flag. */
typedef struct {
    unsigned     flag;
    gt_log_event event;
} gt_log_event_row;

/* Find flag in table[0..row_count) and copy its event into *out.
 * GT_ERR_INVAL for NULL out or no row with exactly this flag (which also
 * rules out 0 and two bits at once, since every row has one bit); *out is
 * untouched on failure. Each process's *_event_describe calls this with
 * its own table. */
gt_status gt_log_event_lookup(const gt_log_event_row *table, size_t row_count,
                              unsigned flag, gt_log_event *out);

#endif

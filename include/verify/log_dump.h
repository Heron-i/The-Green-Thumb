#ifndef LOG_DUMP_H
#define LOG_DUMP_H

#include <stddef.h>
#include <stdint.h>
#include "log_record.h"
#include "log_verify.h"
#include "storage_io.h"

/* The offline log dumper: prints every stored record as one CSV line, so
 * the stored timestamps and values can be read (SoakTargets.md L3, the
 * PF-23 check on the Pi: readings held by a frozen hub must be stored 1 s
 * apart). log_verify answers "is the log whole?"; this answers "what is in
 * it?". soak_report.sh and the analysis engine can read its output too.
 *
 * Segments are read oldest first, like log_verify. Each record becomes:
 *   segment,seq,type,sensor,timestamp_us,value
 * e.g. "log-20261026.bin,7,GAP,light,1764115200000000,30", where type is
 * DATA or GAP and sensor is all, light or soil. It only reads: it never
 * writes, cuts, renames or deletes. Unlike log_verify it does not check
 * the seq order, so it can show a log that fails verification. It stops at
 * a bad header, a bad record or a partial tail and reports where, after
 * emitting every good record before it (the active segment can be caught
 * mid-write while storage runs). */

#define GT_DUMP_CSV_HEADER "segment,seq,type,sensor,timestamp_us,value"
/* Room for the longest line, with the NUL: a 31-character segment name
 * (GT_FILE_NAME_MAX - 1), every number at its largest and "DATA" / "light"
 * come to 86 bytes. */
#define GT_DUMP_LINE_MAX   96

/* The emit callback: receives one CSV line (no newline), valid only during
 * the call. `typedef void (*name)(...)` names a function-pointer type: a
 * variable of this type holds the address of a function with this
 * signature, so the dumper calls whichever function the caller chose
 * (the main prints to stdout; tests store the lines). */
typedef void (*gt_dump_emit_fn)(void *emit_ctx, const char *line);

typedef struct {
    size_t      segments;         /* segments read */
    uint64_t    records;          /* lines emitted */
    const char *failure;          /* GT_VERIFY_BAD_HEADER / _BAD_RECORD / _PARTIAL_TAIL, or NULL */
    char        failed_segment[GT_FILE_NAME_MAX];   /* "" when failure is NULL */
    uint64_t    failed_offset;    /* byte offset in failed_segment */
} gt_dump_report;

/* Write one record's CSV line (see the top of this file) into buf.
 *   GT_OK         buf holds the line
 *   GT_ERR_INVAL  NULL args, or size too small for the line (buf is then
 *                 left untouched) */
gt_status gt_dump_format_record(const char *segment, const gt_record *record, char *buf,
                                size_t size);

/* Emit one line per record in every segment behind ops/ctx, oldest first,
 * stopping at the first unreadable record (see the top of this file). The
 * caller keeps ctx (it is not destroyed).
 *   GT_OK         the dump ran; *report_out says how far it got
 *   GT_ERR_IO     the directory or a segment could not be read
 *   GT_ERR_NOMEM  a segment could not be read into memory
 *   GT_ERR_INVAL  NULL ops, emit or report_out
 * *report_out is untouched unless GT_OK. */
gt_status gt_dump_dir_ops(const gt_file_ops *ops, void *ctx, gt_dump_emit_fn emit,
                          void *emit_ctx, gt_dump_report *report_out);

#endif

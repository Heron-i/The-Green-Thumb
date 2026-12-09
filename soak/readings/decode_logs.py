"""Decode plantpi GTLG binary logs into CSVs.

Layout (inferred from the bytes; every record's CRC32 checks out):
  file header, 16 bytes: b'GTLG', u16 version, u16 record size (24), u64 start time (us since epoch)
  record, 24 bytes, little-endian:
    u8 magic 0xA7, u8 version, u8 type, u8 sensor (1=light, 2=soil),
    u32 seq, u64 timestamp_us (UTC), i32 raw value, u32 crc32(first 20 bytes)
Usage: python decode_logs.py <log_dir> <out_dir>
"""
import bisect, csv, datetime as dt, glob, os, struct, sys, zlib

LOCAL = dt.timezone(dt.timedelta(hours=-7))  # Pi journal + video filenames are UTC-7
SENSORS = {1: "light", 2: "soil"}

def read(log_dir):
    for path in sorted(glob.glob(os.path.join(log_dir, "log-*.bin"))):
        data = open(path, "rb").read()
        assert data[:4] == b"GTLG", path
        for i in range(16, len(data), 24):
            r = data[i:i + 24]
            magic, _ver, _typ, sensor, seq, ts, val, crc = struct.unpack("<BBBBIQiI", r)
            if magic != 0xA7 or zlib.crc32(r[:20]) != crc:
                print(f"skipping bad record at {path}:{i}", file=sys.stderr)
                continue
            yield sensor, seq, ts, val

def stamps(ts_us):
    t = dt.datetime.fromtimestamp(ts_us / 1e6, dt.timezone.utc)
    return (t.strftime("%Y-%m-%d %H:%M:%S.%f")[:-3],
            t.astimezone(LOCAL).strftime("%Y-%m-%d %H:%M:%S.%f")[:-3])

def main(log_dir, out_dir):
    recs = sorted(read(log_dir), key=lambda r: r[2])
    light = [r for r in recs if r[0] == 1]
    soil = [r for r in recs if r[0] == 2]
    hdr = ["local_time_utc-7", "utc_time", "epoch_us", "seq"]
    with open(os.path.join(out_dir, "light_readings.csv"), "w", newline="") as f:
        w = csv.writer(f); w.writerow(hdr + ["light_raw"])
        for _, seq, ts, v in light:
            w.writerow([*stamps(ts)[::-1], ts, seq, v])
    light_ts = [r[2] for r in light]
    with open(os.path.join(out_dir, "soil_readings.csv"), "w", newline="") as f:
        w = csv.writer(f); w.writerow(hdr + ["soil_raw", "nearest_light_raw", "light_offset_ms"])
        for _, seq, ts, v in soil:
            i = bisect.bisect_left(light_ts, ts)
            j = min((k for k in (i - 1, i) if 0 <= k < len(light)), key=lambda k: abs(light_ts[k] - ts))
            w.writerow([*stamps(ts)[::-1], ts, seq, v, light[j][3], round((light_ts[j] - ts) / 1000)])
    print(f"light: {len(light)} rows, soil: {len(soil)} rows -> {out_dir}")

if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])

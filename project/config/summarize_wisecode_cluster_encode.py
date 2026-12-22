#!/usr/bin/env python3
import csv
import pathlib
import statistics
import sys


def values(rows, key):
    return [float(row[key]) for row in rows]


def summary(label, samples, unit):
    print(f"{label:<36} mean={statistics.fmean(samples):9.3f} {unit}  "
          f"median={statistics.median(samples):9.3f}  min={min(samples):9.3f}  max={max(samples):9.3f}")


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: summarize_wisecode_cluster_encode.py DIR")
    directory = pathlib.Path(sys.argv[1])
    files = sorted(directory.glob("sample-*.csv"), key=lambda path: int(path.stem.split("-")[-1]))
    if not files:
        raise SystemExit(f"no encode samples in {directory}")
    rows = []
    for path in files:
        with path.open(newline="") as stream:
            records = list(csv.DictReader(stream))
        if len(records) != 1:
            raise SystemExit(f"expected one row in {path}")
        rows.append(records[0])

    print()
    print("=" * 92)
    print(f"WiseCode real-cluster encode throughput: samples={len(rows)}, "
          f"n={rows[0]['n']}, k={rows[0]['k']}, sync_write={rows[0]['sync_write']}")
    print("=" * 92)
    print("Measured encode samples:")
    for index, row in enumerate(rows, 1):
        print(f"  round {index}: GF={float(row['encode_input_mib_per_second']):.3f} MiB/s "
              f"({float(row['encode_compute_seconds']):.3f} s), "
              f"write={float(row['cluster_write_mib_per_second']):.3f} MiB/s "
              f"({float(row['cluster_write_seconds']):.3f} s), "
              f"end-to-end={float(row['end_to_end_input_mib_per_second']):.3f} MiB/s "
              f"({float(row['total_seconds']):.3f} s)")
    print()
    summary("GF encode input throughput", values(rows, "encode_input_mib_per_second"), "MiB/s")
    summary("GF encode latency", [x * 1000 for x in values(rows, "encode_compute_seconds")], "ms")
    summary("Cluster aggregate write throughput", values(rows, "cluster_write_mib_per_second"), "MiB/s")
    summary("End-to-end input throughput", values(rows, "end_to_end_input_mib_per_second"), "MiB/s")
    summary("End-to-end encode latency", [x * 1000 for x in values(rows, "total_seconds")], "ms")
    print(f"Raw samples: {directory}")
    print("=" * 92)


if __name__ == "__main__":
    main()

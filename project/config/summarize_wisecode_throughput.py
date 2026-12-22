#!/usr/bin/env python3
import csv
import math
import pathlib
import statistics
import sys


def percentile(values, fraction):
    ordered = sorted(values)
    return ordered[max(0, math.ceil(fraction * len(ordered)) - 1)]


def rate(byte_count, seconds):
    return byte_count / seconds / 1048576.0 if seconds > 0.0 else 0.0


def summarize(label, values, unit):
    print(f"{label:<38} mean={statistics.fmean(values):9.3f} {unit}  "
          f"median={statistics.median(values):9.3f}  p95={percentile(values, 0.95):9.3f}")


def main():
    if len(sys.argv) != 4:
        raise SystemExit("usage: summarize_wisecode_throughput.py DIR MODE LOST_NODE")
    directory = pathlib.Path(sys.argv[1])
    mode = sys.argv[2]
    files = sorted(directory.glob("sample-*.csv"))
    if not files:
        raise SystemExit(f"no measured samples in {directory}")
    rows = []
    for path in files:
        with path.open(newline="") as stream:
            records = list(csv.DictReader(stream))
        if len(records) != 1:
            raise SystemExit(f"expected one row in {path}")
        rows.append(records[0])

    logical = [rate(int(row["logical_chunk_bytes"]), float(row["total_seconds"])) for row in rows]
    total = [float(row["total_seconds"]) for row in rows]
    print()
    print("=" * 92)
    print(f"WiseCode real-cluster decode throughput: mode={mode}, lost_node={sys.argv[3]}, samples={len(rows)}")
    print("=" * 92)
    summarize("End-to-end logical decode throughput", logical, "MiB/s")
    summarize("End-to-end repair latency", [value * 1000.0 for value in total], "ms")
    if mode == "direct":
        print("\nMeasured GF decode samples (output throughput):")
        for index, row in enumerate(rows, 1):
            seconds = float(row["compute_seconds"])
            throughput = rate(int(row["encoded_chunk_bytes"]), seconds)
            print(f"  round {index}: {throughput:.3f} MiB/s  ({seconds * 1000.0:.3f} ms)")
        summarize("Helper gather payload throughput", [
            rate(int(row["logical_payload_bytes"]), float(row["gather_seconds"])) for row in rows
        ], "MiB/s")
        summarize("GF decode output throughput", [
            rate(int(row["encoded_chunk_bytes"]), float(row["compute_seconds"])) for row in rows
        ], "MiB/s")
        summarize("GF decode latency", [float(row["compute_seconds"]) * 1000.0 for row in rows], "ms")
    else:
        summarize("Pipeline network throughput", [
            rate(int(row["pipeline_network_payload_bytes"]), float(row["pipeline_seconds"])) for row in rows
        ], "MiB/s")
        summarize("Pipeline execution latency", [
            float(row["pipeline_seconds"]) * 1000.0 for row in rows
        ], "ms")
    print(f"Raw samples: {directory}")
    print("=" * 92)


if __name__ == "__main__":
    main()

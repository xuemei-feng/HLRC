#!/usr/bin/env python3
import csv
import pathlib
import sys


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: summarize_wisecode_codec.py RESULT.csv HOST")
    path = pathlib.Path(sys.argv[1])
    with path.open(newline="") as stream:
        rows = {row["operation"]: row for row in csv.DictReader(stream)}
    if set(rows) != {"encode", "decode"}:
        raise SystemExit(f"expected encode and decode rows in {path}")

    print()
    print("=" * 82)
    print(f"WiseCode pure codec throughput on real host {sys.argv[2]}")
    print("=" * 82)
    for operation, title in (("encode", "Pure encode"), ("decode", "Pure decode")):
        row = rows[operation]
        print(f"{title:<16} median={float(row['median_us_per_operation']) / 1000.0:9.3f} ms  "
              f"mean={float(row['mean_us_per_operation']) / 1000.0:9.3f} ms  "
              f"throughput={float(row['effective_payload_mib_per_second']):9.3f} MiB/s")
    encode = rows["encode"]
    decode = rows["decode"]
    print("-" * 82)
    print(f"Encode payload: {int(encode['payload_bytes_per_operation']) / 1048576:.0f} MiB "
          f"(96 data chunks); decode output: {int(decode['payload_bytes_per_operation']) / 1048576:.0f} MiB")
    print(f"Kernel={decode['compute_kernel']}, workers={decode['compute_workers']}, "
          f"warmup={decode['warmup']}, iterations={decode['iterations']}")
    print(f"CSV: {path}")
    print("=" * 82)


if __name__ == "__main__":
    main()

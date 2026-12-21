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
    effective = decode.get("decode_kernel_effective", "not reported")
    print(f"Decode kernel={decode['compute_kernel']} (effective: {effective}), workers={decode['compute_workers']}, "
          f"warmup={decode['warmup']}, iterations={decode['iterations']}")
    if encode.get("sample_us") and decode.get("sample_us"):
        encode_samples = [float(value) for value in encode["sample_us"].split(";")]
        decode_samples = [float(value) for value in decode["sample_us"].split(";")]
        if not (len(encode_samples) == len(decode_samples) == int(decode["iterations"])):
            raise SystemExit(f"unexpected sample count in {path}")
        print("Measured rounds (warmup excluded; encode and decode timed separately):")
        for index, (enc, dec) in enumerate(zip(encode_samples, decode_samples), 1):
            enc_rate = int(encode["payload_bytes_per_operation"]) / 1048576 / (enc / 1e6)
            dec_rate = int(decode["payload_bytes_per_operation"]) / 1048576 / (dec / 1e6)
            print(f"  {index:2d}: encode {enc / 1000:9.3f} ms / {enc_rate:9.3f} MiB/s; "
                  f"decode {dec / 1000:9.3f} ms / {dec_rate:9.3f} MiB/s")
    print(f"CSV: {path}")
    print("=" * 82)


if __name__ == "__main__":
    main()

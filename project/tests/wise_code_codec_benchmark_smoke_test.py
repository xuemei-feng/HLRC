#!/usr/bin/env python3
import csv
import io
import pathlib
import subprocess
import sys


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    executable = pathlib.Path(sys.argv[1])
    artifact = pathlib.Path(sys.argv[2])
    command = [str(executable), "--artifact", str(artifact), "--chunk-bytes", "512",
               "--warmup", "0", "--iterations", "1", "--lost", "0",
               "--compute-workers", "2"]
    completed = subprocess.run(command, text=True, capture_output=True, timeout=60)
    require(completed.returncode == 0, completed.stderr)
    rows = list(csv.DictReader(io.StringIO(completed.stdout)))
    require(len(rows) == 2, "expected encode and decode CSV rows")
    require([row["operation"] for row in rows] == ["encode", "decode"],
            "unexpected operation rows")
    encode, decode = rows
    require(encode["payload_bytes_per_operation"] == "49152", "wrong encode bytes")
    require(decode["payload_bytes_per_operation"] == "512", "wrong decode bytes")
    require(decode["helper_bytes_per_operation"] == "17280", "wrong helper bytes")
    require(encode["lost"] == "0" and decode["lost"] == "0", "wrong loss metadata")
    positive_fields = ["mean_us_per_operation", "median_us_per_operation",
                       "p95_us_per_operation", "p99_us_per_operation",
                       "min_us_per_operation", "max_us_per_operation",
                       "operations_per_second", "effective_payload_mib_per_second"]
    for row in rows:
        samples = [float(value) for value in row["sample_us"].split(";")]
        require(len(samples) == int(row["iterations"]) and all(value > 0 for value in samples),
                "expected positive timings for each measured iteration")
        for field in positive_fields:
            require(float(row[field]) > 0.0, f"{row['operation']} {field} was not positive")

    for option, invalid, message in (("--lost", "100", "--lost must be in 0..99"),
                                      ("--chunk-bytes", "513", "positive multiple of 32"),
                                      ("--compute-workers", "0", "greater than zero")):
        bad = subprocess.run([str(executable), "--artifact", str(artifact), option, invalid],
                             text=True, capture_output=True, timeout=10)
        require(bad.returncode != 0, f"{option} {invalid} unexpectedly succeeded")
        require(message in bad.stderr, f"{option} {invalid} error was unclear")
    print("WiseCode codec benchmark smoke test passed")


if __name__ == "__main__":
    main()

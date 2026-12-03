#!/usr/bin/env python3
import csv
import pathlib
import subprocess
import sys
import tempfile


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    executable = pathlib.Path(sys.argv[1])
    artifact = pathlib.Path(sys.argv[2])
    with tempfile.TemporaryDirectory() as directory:
        output = pathlib.Path(directory) / "benchmark.csv"
        command = [str(executable), "--artifact", str(artifact), "--lanes", "2",
                   "--warmup", "0", "--iterations", "1", "--lost", "0",
                   "--output", str(output), "--no-decoder"]
        completed = subprocess.run(command, text=True, capture_output=True, timeout=60)
        require(completed.returncode == 0, completed.stderr)
        require(output.is_file(), "benchmark did not create its output file")
        with output.open(newline="") as stream:
            rows = list(csv.DictReader(stream))
        require(len(rows) == 1, "expected one CSV data row")
        row = rows[0]
        require(row["method"] == "single_low_traffic", "unexpected benchmark method")
        require(row["lost_chunk"] == "0" and row["lanes"] == "2", "unexpected CSV metadata")
        require(row["payload_elements_per_lane"] == "540", "unexpected element payload")
        require(row["payload_bytes_per_lane"] == "1080", "unexpected byte payload")

        compare_output = pathlib.Path(directory) / "benchmark_compare.csv"
        compare_command = [str(executable), "--artifact", str(artifact), "--lanes", "1",
                           "--warmup", "0", "--iterations", "1", "--lost", "0",
                           "--output", str(compare_output), "--compare-decoder", "true"]
        compared = subprocess.run(compare_command, text=True, capture_output=True, timeout=60)
        require(compared.returncode == 0, compared.stderr)
        with compare_output.open(newline="") as stream:
            compare_rows = list(csv.DictReader(stream))
        require([item["method"] for item in compare_rows] ==
                ["single_low_traffic", "reference_decoder"],
                "decoder comparison did not produce both method rows")
        require(compare_rows[1]["payload_elements_per_lane"] == "1584",
                "unexpected decoder logical element scope")
        require(compare_rows[1]["payload_bytes_per_lane"] == "3168",
                "unexpected decoder logical byte scope")

        bad = subprocess.run([str(executable), "--definitely-unknown", "value"],
                             text=True, capture_output=True, timeout=10)
        require(bad.returncode != 0, "unknown option unexpectedly succeeded")
        require("unknown option" in bad.stderr, "unknown option error was unclear")
    print("WiseCode single-repair benchmark smoke test passed")


if __name__ == "__main__":
    main()

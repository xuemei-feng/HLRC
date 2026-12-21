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
        output = pathlib.Path(directory) / "encode.csv"
        command = [str(executable), "--artifact", str(artifact), "--lanes", "2",
                   "--warmup", "0", "--iterations", "1", "--output", str(output)]
        completed = subprocess.run(command, text=True, capture_output=True, timeout=60)
        require(completed.returncode == 0, completed.stderr)
        with output.open(newline="") as stream:
            rows = list(csv.DictReader(stream))
        require(len(rows) == 1, "expected one CSV data row")
        row = rows[0]
        require(row["method"] == "reference_encode", "unexpected benchmark method")
        require(row["lanes"] == "2" and row["measured_stripes"] == "2",
                "unexpected benchmark counts")
        require(row["input_bytes_per_stripe"] == "3072", "unexpected input byte count")
        require(row["parity_bytes_per_stripe"] == "128", "unexpected parity byte count")
        require(float(row["stripes_per_second"]) > 0.0, "invalid stripe throughput")
        require(float(row["useful_input_mib_per_second"]) > 0.0, "invalid input throughput")

        bad = subprocess.run([str(executable), "--unknown", "value"],
                             text=True, capture_output=True, timeout=10)
        require(bad.returncode != 0, "unknown option unexpectedly succeeded")
        require("unknown option" in bad.stderr, "unknown option error was unclear")
    print("WiseCode encode benchmark smoke test passed")


if __name__ == "__main__":
    main()

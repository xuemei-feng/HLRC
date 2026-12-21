#!/usr/bin/env python3
import csv
import pathlib
import subprocess
import sys
import tempfile

exe, artifact = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
with tempfile.TemporaryDirectory() as directory:
    output = pathlib.Path(directory) / "bulk.csv"
    command = [str(exe), "--artifact", str(artifact), "--chunk-bytes", "1024",
               "--workers", "1", "--warmup", "0", "--iterations", "1",
               "--operation", "both", "--lost", "0", "--output", str(output)]
    result = subprocess.run(command, text=True, capture_output=True, timeout=60)
    if result.returncode != 0:
        raise RuntimeError(result.stderr)
    with output.open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    if [row["operation"] for row in rows] != ["encode", "single_decode"]:
        raise RuntimeError("missing benchmark rows")
    if rows[0]["useful_input_bytes_per_iteration"] != str(96 * 1024):
        raise RuntimeError("wrong encode byte scope")
    if rows[1]["recovered_or_parity_bytes_per_iteration"] != "1024":
        raise RuntimeError("wrong decode output scope")
print("WiseCode bulk codec benchmark smoke test passed")

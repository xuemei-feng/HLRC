#!/usr/bin/env python3
import csv
import pathlib
import shutil
import subprocess
import sys
import tempfile


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def invoke(executable, artifact, root, lost, keep=False, warmup="1", iterations="2"):
    command = [str(executable), "--artifact", str(artifact), "--work-dir", str(root),
               "--chunk-bytes", "512", "--lost", lost, "--warmup", warmup,
               "--iterations", iterations, "--compute-kernel", "optimized", "--compute-workers", "4", "--output", "-", "--sync-write", "false"]
    if keep:
        command.append("--keep-files")
    return subprocess.run(command, text=True, capture_output=True, timeout=60)


def verify_row(row, lost, keep):
    expected_inputs = 540 if lost % 8 < 4 else 528
    expected_payload = expected_inputs * (512 // 16)
    require(int(row["lost_chunk"]) == lost, "lost chunk mismatch")
    require(int(row["logical_payload_bytes"]) == expected_payload, "logical payload mismatch")
    require(int(row["actual_storage_read_bytes"]) == expected_payload, "actual read mismatch")
    require(int(row["recovered_write_bytes"]) == 512, "write size mismatch")
    require(int(row["warmup"]) == 1 and int(row["iterations"]) == 2,
            "round metadata mismatch")
    require(int(row["sample_count"]) == 2, "sample count mismatch")
    require(row["order_policy"] == "alternating_forward_reverse", "order policy mismatch")
    require(row["cache_mode"] == "warm_page_cache_uncontrolled", "cache mode mismatch")
    require(row["compute_kernel"] == "optimized" and row["compute_kernel_requested"] == "optimized" and row["compute_kernel_effective"] == "optimized" and int(row["compute_workers"]) == 4,
            "compute kernel metadata mismatch")
    require(int(row["recovery_coefficients_total"]) == expected_inputs * 16,
            "total coefficient count mismatch")
    nonzero = int(row["recovery_coefficients_nonzero"])
    require(0 < nonzero <= expected_inputs * 16, "nonzero coefficient count invalid")
    require(int(row["gf_multiply_adds_per_symbol"]) == nonzero,
            "per-symbol work mismatch")
    require(int(row["gf_multiply_adds_per_chunk"]) == nonzero * (512 // 32),
            "per-chunk work mismatch")
    for stage in ("read", "compute", "write", "sync", "total"):
        for statistic in ("mean", "median", "p95", "p99", "min", "max"):
            require(float(row[f"{stage}_seconds_{statistic}"]) >= 0.0,
                    f"negative {stage} {statistic}")
    require(row["files_kept"] == str(keep).lower(), "keep metadata mismatch")


def main():
    executable = pathlib.Path(sys.argv[1])
    artifact = pathlib.Path(sys.argv[2])
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        completed = invoke(executable, artifact, root, "0,4")
        require(completed.returncode == 0, completed.stderr)
        rows = list(csv.DictReader(completed.stdout.splitlines()))
        require(len(rows) == 2, "expected two CSV rows")
        require([int(row["lost_chunk"]) for row in rows] == [0, 4], "CSV row order mismatch")
        for row in rows:
            verify_row(row, int(row["lost_chunk"]), False)
            run_directory = pathlib.Path(row["run_directory"])
            require(not run_directory.exists(), "clean run directory remains")
        require(not list(root.glob("wise_code_phase2a_*")), "clean run directory remains")

        kept = invoke(executable, artifact, root, "0", keep=True, warmup="0", iterations="1")
        require(kept.returncode == 0, kept.stderr)
        kept_rows = list(csv.DictReader(kept.stdout.splitlines()))
        require(len(kept_rows) == 1, "expected one kept CSV row")
        run_directory = pathlib.Path(kept_rows[0]["run_directory"])
        require(run_directory.is_dir(), "kept directory missing")
        source = run_directory / "node_000" / "stripe_000000_chunk_000.bin"
        replacement = source.parent / (source.name + ".replacement")
        require(source.is_file(), "healthy source was not preserved")
        require(replacement.is_file(), "replacement missing")
        require(source.read_bytes() == replacement.read_bytes(), "kept replacement mismatch")
        shutil.rmtree(run_directory)

        all_case = [str(executable), "--artifact", str(artifact), "--work-dir", str(root),
                    "--chunk-bytes", "32", "--lost", "all", "--warmup", "0",
                    "--iterations", "1", "--output", "-", "--sync-write", "false"]
        completed = subprocess.run(all_case, text=True, capture_output=True, timeout=60)
        require(completed.returncode == 0, completed.stderr)
        all_rows = list(csv.DictReader(completed.stdout.splitlines()))
        require(len(all_rows) == 100, "--lost all did not produce 100 rows")
        require([int(row["lost_chunk"]) for row in all_rows] == list(range(100)),
                "--lost all order mismatch")
        require(all(row["compute_kernel_requested"] == "simd" for row in all_rows),
                "default SIMD kernel was not requested")
        require(all(row["compute_kernel_effective"] in ("simd", "optimized")
                    and row["compute_kernel"] == row["compute_kernel_effective"]
                    for row in all_rows), "default effective kernel metadata mismatch")

        missing_work_dir = subprocess.run([str(executable)], text=True, capture_output=True, timeout=10)
        require(missing_work_dir.returncode != 0, "missing work-dir unexpectedly succeeded")
        bad_arguments = [
            ["--chunk-bytes", "511"],
            ["--lost", "0,,4"],
            ["--lost", "0,0"],
            ["--lost", "100"],
            ["--iterations", "0"],
            ["--sync-write", "maybe"],
            ["--compute-kernel", "bad"],
            ["--compute-workers", "0"],
        ]
        for arguments in bad_arguments:
            command = [str(executable), "--work-dir", str(root), *arguments]
            completed = subprocess.run(command, text=True, capture_output=True, timeout=10)
            require(completed.returncode != 0, f"bad CLI unexpectedly succeeded: {arguments}")
    print("WiseCode file repair benchmark smoke test passed")


if __name__ == "__main__":
    main()

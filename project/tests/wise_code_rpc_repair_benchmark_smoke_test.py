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
               "--iterations", iterations, "--compute-kernel", "optimized", "--compute-workers", "4", "--rpc-workers", "4", "--output", "-", "--read-bandwidth-kbit", "0", "--write-bandwidth-kbit", "0",
               "--sync-write", "false"]
    if keep:
        command.append("--keep-files")
    return subprocess.run(command, text=True, capture_output=True, timeout=90)


def verify(row, lost, warmup, iterations, keep):
    inputs = 540 if lost % 8 < 4 else 528
    payload = inputs * 32
    require(int(row["lost_chunk"]) == lost, "lost mismatch")
    require(int(row["helper_count"]) == 99, "helper count mismatch")
    require(int(row["helper_read_rpc_count"]) == 99, "read RPC count mismatch")
    require(int(row["rpc_count"]) == 100, "RPC count mismatch")
    require(int(row["rpc_workers"]) == 4, "worker count mismatch")
    require(1 <= int(row["client_max_in_flight_observed"]) <= 4,
            "client peak concurrency invalid")
    require(1 <= int(row["server_max_concurrent_reads_observed"]) <= 4,
            "server peak concurrency invalid")
    require(int(row["logical_payload_bytes"]) == payload, "logical payload mismatch")
    require(int(row["server_storage_read_bytes"]) == payload, "storage payload mismatch")
    require(int(row["read_reply_payload_bytes"]) == payload, "reply payload mismatch")
    require(int(row["request_serialized_bytes"]) > 0, "request protobuf size invalid")
    require(int(row["read_reply_serialized_bytes"]) > payload, "reply protobuf size invalid")
    require(int(row["write_request_serialized_bytes"]) > 512, "write request protobuf size invalid")
    require(int(row["write_payload_bytes"]) == 512, "write payload mismatch")
    require(int(row["write_reply_serialized_bytes"]) > 0, "write reply protobuf size invalid")
    require(int(row["warmup"]) == warmup and int(row["iterations"]) == iterations, "round metadata mismatch")
    require(int(row["sample_count"]) == iterations, "sample count mismatch")
    require(row["cache_mode"] == "warm_page_cache_uncontrolled", "cache mode mismatch")
    require(row["compute_kernel"] == "optimized" and row["compute_kernel_requested"] == "optimized" and row["compute_kernel_effective"] == "optimized" and int(row["compute_workers"]) == 4,
            "compute kernel metadata mismatch")
    require(row["files_kept"] == str(keep).lower(), "keep metadata mismatch")
    require(int(row["read_bandwidth_kbit"]) == 0, "read rate mismatch")
    require(int(row["read_bandwidth_bytes_per_second"]) == 0, "read bytes/s mismatch")
    require(int(row["write_bandwidth_kbit"]) == 0, "write rate mismatch")
    require(int(row["write_bandwidth_bytes_per_second"]) == 0, "write bytes/s mismatch")
    require(float(row["theoretical_read_pacing_seconds"]) == 0.0, "read pacing mismatch")
    require(float(row["theoretical_write_pacing_seconds"]) == 0.0, "write pacing mismatch")
    stages = ("dispatch_to_gather_wall", "aggregate_server_read", "max_server_read",
              "coordinator_deserialize_assemble", "compute", "write_rpc_wall",
              "server_write", "server_sync", "total")
    for stage in stages:
        for stat in ("mean", "median", "p95", "p99", "min", "max"):
            require(float(row[f"{stage}_seconds_{stat}"]) >= 0.0, f"negative {stage} {stat}")


def main():
    executable = pathlib.Path(sys.argv[1])
    artifact = pathlib.Path(sys.argv[2])
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        completed = invoke(executable, artifact, root, "0,4")
        require(completed.returncode == 0, completed.stderr)
        rows = list(csv.DictReader(completed.stdout.splitlines()))
        require(len(rows) == 2, "expected two rows")
        for row, lost in zip(rows, (0, 4)):
            verify(row, lost, 1, 2, False)
            require(not pathlib.Path(row["run_directory"]).exists(), "clean run remains")
        require(not list(root.glob("wise_code_phase2b_*")), "clean run remains")

        kept = invoke(executable, artifact, root, "0", keep=True, warmup="0", iterations="1")
        require(kept.returncode == 0, kept.stderr)
        row = next(csv.DictReader(kept.stdout.splitlines()))
        verify(row, 0, 0, 1, True)
        run = pathlib.Path(row["run_directory"])
        source = run / "node_000" / "stripe_000000_chunk_000.bin"
        replacement = source.parent / (source.name + ".rpc_replacement")
        require(source.is_file() and replacement.is_file(), "kept files missing")
        require(source.read_bytes() == replacement.read_bytes(), "kept replacement mismatch")
        shutil.rmtree(run)

        for arguments in (["--rpc-workers", "0"], ["--lost", "bad"], ["--chunk-bytes", "511"],
                          ["--compute-kernel", "bad"], ["--compute-workers", "0"]):
            command = [str(executable), "--work-dir", str(root), *arguments]
            bad = subprocess.run(command, text=True, capture_output=True, timeout=10)
            require(bad.returncode != 0, f"bad CLI succeeded: {arguments}")
    print("WiseCode RPC repair benchmark smoke test passed")


if __name__ == "__main__":
    main()

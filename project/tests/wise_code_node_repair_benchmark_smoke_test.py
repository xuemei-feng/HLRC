#!/usr/bin/env python3
import csv
import pathlib
import subprocess
import sys
import tempfile

def require(value, message):
    if not value:
        raise RuntimeError(message)

def invoke(executable, artifact, root, extra=()):
    command = [str(executable), "--artifact", str(artifact), "--work-dir", str(root),
               "--chunk-bytes", "512", "--rpc-workers", "4", "--compute-kernel", "optimized", "--compute-workers", "4", "--keep-files",
               "--output", "-", "--read-bandwidth-kbit", "0", "--write-bandwidth-kbit", "0", *extra]
    return subprocess.run(command, text=True, capture_output=True, timeout=60)

def catalog(path):
    return {(int(row["stripe_id"]), int(row["chunk_index"])): row
            for row in csv.DictReader(path.read_text().splitlines())}

def main():
    executable, artifact = map(pathlib.Path, sys.argv[1:3])
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        completed = invoke(executable, artifact, root)
        require(completed.returncode == 0, completed.stderr)
        row = next(csv.DictReader(completed.stdout.splitlines()))
        expected = {"affected_stripes": 2, "succeeded_stripes": 2, "failed_stripes": 0,
                    "attempted_helper_read_rpc_count": 198, "successful_helper_read_rpc_count": 198,
                    "write_rpc_attempted_count": 2, "write_rpc_success_count": 2,
                    "total_attempted_rpc_count": 200, "failed_node_read_requests": 0,
                    "received_logical_payload_bytes": 34176, "committed_logical_payload_bytes": 34176,
                    "storage_read_bytes": 34176, "read_reply_payload_bytes": 34176,
                    "write_payload_bytes": 1024, "placement_updates": 2}
        for key, value in expected.items():
            require(int(row[key]) == value, f"{key}: {row[key]}")
        require(float(row["placement_lookup_seconds"]) >= 0, "invalid lookup time")
        require(row["compute_kernel"] == "optimized" and row["compute_kernel_requested"] == "optimized" and row["compute_kernel_effective"] == "optimized" and int(row["compute_workers"]) == 4, "compute metadata")
        require(int(row["read_bandwidth_kbit"]) == 0 and int(row["read_bandwidth_bytes_per_second"]) == 0, "read rate")
        require(int(row["write_bandwidth_kbit"]) == 0 and int(row["write_bandwidth_bytes_per_second"]) == 0, "write rate")
        require(float(row["theoretical_read_pacing_seconds"]) == 0.0 and float(row["theoretical_write_pacing_seconds"]) == 0.0, "pacing")
        require(int(row["planned_request_serialized_bytes"]) == int(row["attempted_request_serialized_bytes"]), "success request byte accounting")
        records = catalog(pathlib.Path(row["placement_report"]))
        require((int(records[(0, 0)]["node_id"]), int(records[(0, 0)]["version"])) == (100, 2), "stripe0 commit")
        require((int(records[(1, 4)]["node_id"]), int(records[(1, 4)]["version"])) == (101, 2), "stripe1 commit")
        for stripe, chunk, node in ((0, 0, 100), (1, 4, 101)):
            source = pathlib.Path(row["run_directory"]) / f"node_007/stripe_{stripe:06d}_chunk_{chunk:03d}.bin"
            replacement = pathlib.Path(row["run_directory"]) / f"node_{node:03d}/stripe_{stripe:06d}_chunk_{chunk:03d}.bin.rpc_replacement"
            require(source.read_bytes() == replacement.read_bytes(), "replacement mismatch")

        for arguments in (("--compute-kernel", "bad"), ("--compute-workers", "0")):
            invalid = invoke(executable, artifact, root, arguments)
            require(invalid.returncode != 0, f"invalid compute CLI succeeded: {arguments}")

        partial = invoke(executable, artifact, root, ("--inject-failure-stripe", "1"))
        require(partial.returncode != 0, "partial failure succeeded")
        row = next(csv.DictReader(partial.stdout.splitlines()))
        require((int(row["succeeded_stripes"]), int(row["failed_stripes"]), int(row["placement_updates"])) == (1, 1, 1), "partial stripe counts")
        require(int(row["write_rpc_attempted_count"]) == 1 and int(row["write_rpc_success_count"]) == 1, "partial writes")
        require(100 <= int(row["attempted_helper_read_rpc_count"]) <= 198, "partial attempted reads")
        require(99 <= int(row["successful_helper_read_rpc_count"]) < int(row["attempted_helper_read_rpc_count"]), "partial successful reads")
        require(int(row["committed_logical_payload_bytes"]) == 17280, "partial committed payload")
        require(int(row["planned_request_serialized_bytes"]) >= int(row["attempted_request_serialized_bytes"]), "partial request byte accounting")
        records = catalog(pathlib.Path(row["placement_report"]))
        require((int(records[(0, 0)]["node_id"]), int(records[(0, 0)]["version"])) == (100, 2), "partial stripe0")
        require((int(records[(1, 4)]["node_id"]), int(records[(1, 4)]["version"])) == (7, 1), "partial stripe1")
        run = pathlib.Path(row["run_directory"])
        require((run / "node_100/stripe_000000_chunk_000.bin.rpc_replacement").is_file(), "successful replacement missing")
        require(not (run / "node_101/stripe_000001_chunk_004.bin.rpc_replacement").exists(), "stale failed replacement survived")
    print("WiseCode node repair benchmark smoke test passed")

if __name__ == "__main__":
    main()

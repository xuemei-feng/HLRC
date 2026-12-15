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
    dataset, server, coordinator, artifact, demo = map(pathlib.Path, sys.argv[1:6])
    with tempfile.TemporaryDirectory() as directory:
        output = pathlib.Path(directory) / "pipeline.csv"
        command = [
            sys.executable, str(demo), str(dataset), str(server), str(coordinator), str(artifact),
            "--server-count", "101", "--logical-chunk-bytes", "4096", "--chunk-bytes", "4096",
            "--transport-mode", "pipeline", "--pipeline-engine", "stream", "--pipeline-slice-bytes", "32",
            "--pipeline-window", "4", "--read-bandwidth-kbit", "0",
            "--write-bandwidth-kbit", "0", "--output", str(output),
        ]
        result = subprocess.run(command, capture_output=True, text=True, timeout=180)
        require(result.returncode == 0, result.stderr)
        with output.open(newline="") as stream:
            row = next(csv.DictReader(stream))
        require(int(row["helper_server_processes"]) == 101, "expected 101 helper processes")
        require(int(row["distinct_server_endpoints"]) == 101, "expected 101 endpoints")
        require(int(row["sibling_relay_endpoint_count"]) == 12, "siblings are not distinct proxies")
        require(int(row["pipeline_logical_chain_bytes"]) == 12 * 4096,
                "logical relay traffic mismatch")
        require(row["pipeline_engine"] == "stream", "stream engine was not used")
        require(int(row["pipeline_source_rpc_count"]) <= 99, "source RPC count was not reduced")
        require(int(row["pipeline_chain_stream_count"]) == 12, "persistent chain count mismatch")
        require(int(row["pipeline_frame_count"]) == 8 * 12, "stream frame count mismatch")
        require(row["bandwidth_model"] == "per_node_full_duplex_ingress_egress",
                "wrong node bandwidth model")
    print("WiseCode one-proxy-per-node test passed")


if __name__ == "__main__":
    main()

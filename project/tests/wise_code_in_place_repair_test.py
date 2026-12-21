#!/usr/bin/env python3
import csv
import os
import pathlib
import signal
import socket
import subprocess
import sys
import tempfile
import time


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def allocate_ports(count):
    sockets = []
    values = []
    try:
        for _ in range(count):
            sock = socket.socket()
            sock.bind(("127.0.0.1", 0))
            sockets.append(sock)
            values.append(sock.getsockname()[1])
        return values
    finally:
        for sock in sockets:
            sock.close()


def owner(node):
    return node


def run_repair(coordinator, artifact, placement, nodes, mode):
    return subprocess.run([
        str(coordinator), "--artifact", str(artifact), "--placement", str(placement),
        "--node-catalog", str(nodes), "--failed-node", "0", "--replacement-node", "0",
        "--target-mode", "in-place", "--logical-chunk-bytes", "4096", "--chunk-bytes", "4096", "--transport-mode", mode,
        "--pipeline-engine", "stream", "--pipeline-slice-bytes", "32", "--pipeline-window", "4",
        "--rpc-workers", "8", "--compute-kernel",
        "simd-fused8" if mode == "direct" else "optimized", "--compute-workers", "4",
        "--read-bandwidth-kbit", "0", "--write-bandwidth-kbit", "0", "--output", "-",
    ], capture_output=True, text=True, timeout=60)


def main():
    dataset, server, coordinator, artifact = map(pathlib.Path, sys.argv[1:5])
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        ports = allocate_ports(100)
        roots = [root / f"server{i}" for i in range(100)]
        for storage in roots:
            storage.mkdir()
        nodes = root / "nodes.csv"
        roots_csv = root / "roots.csv"
        placement = root / "placement.csv"
        with nodes.open("w") as stream:
            stream.write("node_id,host,port\n")
            for node in range(100):
                stream.write(f"{node},127.0.0.1,{ports[owner(node)]}\n")
        with roots_csv.open("w") as stream:
            stream.write("node_id,storage_root\n")
            for node in range(100):
                stream.write(f"{node},{roots[owner(node)]}\n")
        generated = subprocess.run([
            str(dataset), "--artifact", str(artifact), "--node-catalog", str(nodes),
            "--storage-roots", str(roots_csv), "--placement", str(placement),
            "--logical-chunk-bytes", "4096", "--chunk-bytes", "4096", "--lost-node", "0",
        ], capture_output=True, text=True, timeout=30)
        require(generated.returncode == 0, generated.stderr)
        pristine_placement = placement.read_bytes()
        chunk = roots[owner(0)] / "node_000/stripe_000000_chunk_000.bin"
        expected = chunk.read_bytes()
        processes = []
        logs = []
        try:
            for index in range(100):
                node_ids = ",".join(str(node) for node in range(100) if owner(node) == index)
                command = [
                    str(server), "--listen-address", f"127.0.0.1:{ports[index]}",
                    "--advertise-host", "127.0.0.1", "--placement", str(placement),
                    "--artifact", str(artifact), "--node-catalog", str(nodes),
                    "--storage-root", str(roots[index]), "--node-ids", node_ids,
                    "--failed-nodes", "0", "--target-mode", "in-place",
                    "--replacement-node", "0" if index == owner(0) else str(0xFFFFFFFF),
                    "--logical-chunk-bytes", "4096", "--chunk-bytes", "4096", "--read-bandwidth-kbit", "0",
                    "--write-bandwidth-kbit", "0", "--network-egress-bandwidth-kbit", "0",
                    "--network-ingress-bandwidth-kbit", "0", "--pipeline-stream-queue-depth", "8",
                    "--ready-file", str(root / f"ready{index}"),
                ]
                log = (root / f"server{index}.log").open("w+")
                logs.append(log)
                processes.append(subprocess.Popen(command, stdout=log, stderr=log,
                                                   text=True, start_new_session=True))
            deadline = time.time() + 10
            while time.time() < deadline and not all((root / f"ready{i}").exists() for i in range(100)):
                time.sleep(0.05)
            require(all((root / f"ready{i}").exists() for i in range(100)), "servers not ready")
            for mode in ("direct", "pipeline"):
                placement.write_bytes(pristine_placement)
                chunk.unlink(missing_ok=True)
                result = run_repair(coordinator, artifact, placement, nodes, mode)
                if result.returncode != 0:
                    details = []
                    for index, log in enumerate(logs):
                        log.flush(); log.seek(0)
                        details.append(f"server{index} poll={processes[index].poll()}\n{log.read()}")
                    raise RuntimeError(result.stderr + "\n" + "\n".join(details))
                require(chunk.read_bytes() == expected, f"{mode} in-place content mismatch")
                records = list(csv.DictReader(placement.read_text().splitlines()))
                lost = next(record for record in records if record["chunk_index"] == "0")
                require((lost["node_id"], lost["version"], lost["state"]) == ("0", "2", "HEALTHY"),
                        f"{mode} in-place placement commit")
                row = next(csv.DictReader(result.stdout.splitlines()))
                require(int(row["helper_server_processes"]) == 100, f"{mode} endpoint count")
                if mode == "direct":
                    require(row["compute_kernel_requested"] == "simd-fused8", "wrong requested kernel")
                    require(row["compute_kernel_effective"] in {"simd-fused8", "optimized"},
                            "wrong effective kernel")
                if mode == "pipeline":
                    require(int(row["pipeline_source_endpoint_count"]) > 0, "missing source endpoint metric")
                    require(int(row["pipeline_peak_concurrent_source_rpcs"]) > 1,
                            "participant source prefetch was not concurrent")
        finally:
            for process in processes:
                if process.poll() is None:
                    try:
                        os.killpg(process.pid, signal.SIGTERM)
                    except ProcessLookupError:
                        pass
            for process in processes:
                if process.poll() is None:
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        os.killpg(process.pid, signal.SIGKILL)
    print("WiseCode in-place direct and pipeline repair test passed")


if __name__ == "__main__":
    main()

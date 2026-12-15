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

NODES = 106
SERVERS = 1
LOGICAL = 1816
ENCODED = 2000
SLICE = 10


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def free_port():
    sock = socket.socket()
    sock.bind(("127.0.0.1", 0))
    value = sock.getsockname()[1]
    sock.close()
    return value


def owner(node):
    return node % SERVERS


def stop(processes):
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


def start_servers(server, artifact, root, ports, roots, nodes, placement):
    processes = []
    logs = []
    for index in range(SERVERS):
        ready = root / f"ready{index}"
        ready.unlink(missing_ok=True)
        node_ids = ",".join(str(node) for node in range(NODES) if owner(node) == index)
        command = [
            str(server), "--listen-address", f"127.0.0.1:{ports[index]}",
            "--advertise-host", "127.0.0.1", "--placement", str(placement),
            "--artifact", str(artifact), "--node-catalog", str(nodes),
            "--storage-root", str(roots[index]), "--node-ids", node_ids,
            "--failed-nodes", "0", "--target-mode", "in-place",
            "--replacement-node", "0" if index == owner(0) else str(0xFFFFFFFF),
            "--logical-chunk-bytes", str(LOGICAL), "--chunk-bytes", str(ENCODED),
            "--read-bandwidth-kbit", "0", "--write-bandwidth-kbit", "0",
            "--network-egress-bandwidth-kbit", "0", "--network-ingress-bandwidth-kbit", "0",
            "--pipeline-stream-queue-depth", "8", "--pipeline-prefetch-workers", "4",
            "--ready-file", str(ready),
        ]
        log = (root / f"server{index}.log").open("w+")
        logs.append(log)
        processes.append(subprocess.Popen(command, stdout=log, stderr=log,
                                           text=True, start_new_session=True))
    deadline = time.time() + 120
    while time.time() < deadline and not all((root / f"ready{i}").exists() for i in range(SERVERS)):
        time.sleep(0.05)
    if not all((root / f"ready{i}").exists() for i in range(SERVERS)):
        details = []
        for index, log in enumerate(logs):
            log.flush()
            log.seek(0)
            details.append(f"server {index} poll={processes[index].poll()}: {log.read()}")
        stop(processes)
        raise RuntimeError("servers not ready\n" + "\n".join(details))
    return processes, logs


def run_repair(coordinator, artifact, placement, nodes, mode):
    return subprocess.run([
        str(coordinator), "--artifact", str(artifact), "--placement", str(placement),
        "--node-catalog", str(nodes), "--failed-node", "0", "--replacement-node", "0",
        "--target-mode", "in-place", "--logical-chunk-bytes", str(LOGICAL),
        "--chunk-bytes", str(ENCODED), "--transport-mode", mode,
        "--pipeline-engine", "stream", "--pipeline-slice-bytes", str(SLICE),
        "--pipeline-window", "4", "--rpc-workers", "8", "--compute-kernel", "optimized",
        "--compute-workers", "4", "--read-bandwidth-kbit", "0",
        "--write-bandwidth-kbit", "0", "--output", "-",
    ], capture_output=True, text=True, timeout=180)


def main():
    dataset, server, coordinator, artifact = map(pathlib.Path, sys.argv[1:5])
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        ports = [free_port() for _ in range(SERVERS)]
        roots = [root / f"server{i}" for i in range(SERVERS)]
        for storage in roots:
            storage.mkdir()
        nodes = root / "nodes.csv"
        roots_csv = root / "roots.csv"
        placement = root / "placement.csv"
        with nodes.open("w") as stream:
            stream.write("node_id,host,port\n")
            for node in range(NODES):
                stream.write(f"{node},127.0.0.1,{ports[owner(node)]}\n")
        with roots_csv.open("w") as stream:
            stream.write("node_id,storage_root\n")
            for node in range(NODES):
                stream.write(f"{node},{roots[owner(node)]}\n")
        generated = subprocess.run([
            str(dataset), "--artifact", str(artifact), "--node-catalog", str(nodes),
            "--storage-roots", str(roots_csv), "--placement", str(placement),
            "--logical-chunk-bytes", str(LOGICAL), "--chunk-bytes", str(ENCODED),
            "--lost-node", "0",
        ], capture_output=True, text=True, timeout=60)
        require(generated.returncode == 0, generated.stderr)
        require("logical_chunk_bytes=1816" in generated.stdout, "dataset logical size missing")
        require("encoded_chunk_bytes=2000" in generated.stdout, "dataset encoded size missing")
        require("padding_bytes=184" in generated.stdout, "dataset padding size missing")
        pristine = placement.read_bytes()
        chunk = roots[owner(0)] / "node_000/stripe_000000_chunk_000.bin"
        expected = chunk.read_bytes()
        require(len(expected) == ENCODED, "dataset stored chunk was cropped")
        digests = []
        processes, logs = start_servers(server, artifact, root, ports, roots, nodes, placement)
        try:
            for mode in ("direct", "pipeline"):
                placement.write_bytes(pristine)
                chunk.write_bytes(expected)
                chunk.unlink()
                result = run_repair(coordinator, artifact, placement, nodes, mode)
                if result.returncode != 0:
                    details = []
                    for index, log in enumerate(logs):
                        log.flush()
                        log.seek(0)
                        details.append(f"server {index} poll={processes[index].poll()}: {log.read()}")
                    raise RuntimeError(result.stderr + "\n" + "\n".join(details))
                require(chunk.read_bytes() == expected, f"{mode} byte mismatch")
                row = next(csv.DictReader(result.stdout.splitlines()))
                require((row["logical_chunk_bytes"], row["encoded_chunk_bytes"], row["padding_bytes"]) ==
                        (str(LOGICAL), str(ENCODED), str(ENCODED - LOGICAL)), f"{mode} size columns")
                digests.append(row["replacement_digest"])
                records = list(csv.DictReader(placement.read_text().splitlines()))
                lost = next(record for record in records if record["chunk_index"] == "0")
                require((lost["node_id"], lost["version"], lost["state"]) ==
                        ("0", "2", "HEALTHY"), f"{mode} placement commit")
                if mode == "pipeline":
                    require(int(row["pipeline_wave_count"]) == 2, "wrong alpha100 wave count")
                    require(int(row["pipeline_frame_count"]) > 0, "stream pipeline emitted no frames")
            require(digests[0] == digests[1], "direct and pipeline digests differ")
        finally:
            stop(processes)
            for log in logs:
                log.close()
    print("WiseCode FAIR-106 padding/direct/stream integration test passed")


if __name__ == "__main__":
    main()

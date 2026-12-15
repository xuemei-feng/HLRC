#!/usr/bin/env python3
import csv
import pathlib
import sys


def seconds(row, key):
    value = row.get(key, "")
    return f"{float(value):.6f} s" if value not in (None, "") else "-"


def integer(row, key):
    value = row.get(key, "")
    return f"{int(value):,}" if value not in (None, "") else "-"


def mib(row, key):
    value = row.get(key, "")
    return f"{int(value) / 1048576:.2f} MiB" if value not in (None, "") else "-"


def emit(label, value):
    print(f"{label:<34} {value}")


def main():
    if len(sys.argv) not in (3, 5):
        raise SystemExit("usage: format_wisecode_result.py RESULT.csv LOST_NODE [TARGET_MODE NETWORK_KBIT]")
    path = pathlib.Path(sys.argv[1])
    with path.open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != 1:
        raise SystemExit(f"expected one result row in {path}")
    row = rows[0]
    mode = row.get("transport_mode", "unknown")
    lost = int(sys.argv[2])
    target_mode = sys.argv[3] if len(sys.argv) == 5 else "spare"
    network_kbit = int(sys.argv[4]) if len(sys.argv) == 5 else 0
    target = lost if target_mode == "in-place" else 100

    print()
    print("=" * 68)
    print(f"WiseCode single-chunk repair result: mode={mode}, lost_node={lost}")
    print("=" * 68)
    emit("Status", "SUCCESS")
    emit("Repair mode", mode)
    emit("Failed logical node", str(lost))
    emit("Target mode", target_mode)
    emit("Repair target logical node", str(target))
    emit("Helper endpoints", integer(row, "distinct_server_endpoints"))

    if mode == "direct":
        emit("Decoder location", f"repair target node {target}")
        emit("Helper read RPCs", f"{integer(row, 'successful_helper_read_rpc_count')} / {integer(row, 'helper_read_rpc_count')}")
        emit("Repair payload", mib(row, "logical_payload_bytes"))
        emit("Recovered chunk write", mib(row, "write_payload_bytes"))
        emit("Audit read", mib(row, "audit_verify_bytes"))
        print("-" * 68)
        emit("Placement lookup", seconds(row, "placement_lookup_seconds"))
        emit("Helper gather", seconds(row, "gather_seconds"))
        emit("Input assembly", seconds(row, "assemble_seconds"))
        emit("GF decode", seconds(row, "compute_seconds"))
        emit("Replacement write", seconds(row, "write_seconds"))
        emit("Audit verification (excluded)", seconds(row, "verify_seconds"))
        emit("Placement commit", seconds(row, "commit_seconds"))
    else:
        emit("Pipeline engine", row.get("pipeline_engine", "-"))
        emit("Pipeline plan digest", row.get("pipeline_plan_digest", "-") or "-")
        emit("Sibling relays", integer(row, "sibling_relay_count"))
        emit("Pipeline waves", integer(row, "pipeline_wave_count"))
        emit("Source endpoints", integer(row, "pipeline_source_endpoint_count"))
        emit("Peak source RPCs / participant", integer(row, "pipeline_peak_concurrent_source_rpcs"))
        emit("Pipeline slice", f"{integer(row, 'pipeline_slice_bytes')} bytes")
        emit("Storage read", mib(row, "pipeline_storage_read_bytes"))
        emit("Local helper payload", mib(row, "pipeline_local_helper_bytes"))
        emit("Remote helper payload", mib(row, "pipeline_remote_helper_bytes"))
        emit("Logical chain payload", mib(row, "pipeline_logical_chain_bytes"))
        emit("Aggregate network payload", mib(row, "pipeline_network_payload_bytes"))
        emit("Coordinator data plane", mib(row, "coordinator_repair_data_plane_bytes"))
        print("-" * 68)
        emit("Placement lookup", seconds(row, "placement_lookup_seconds"))
        emit("Pipeline preparation", seconds(row, "prepare_pipeline_seconds"))
        prefetch = row.get("pipeline_prefetch_seconds", "")
        if prefetch:
            emit("Pipeline prefetch", seconds(row, "pipeline_prefetch_seconds"))
        stream = row.get("pipeline_stream_seconds", "")
        if stream:
            emit("Pipeline stream", seconds(row, "pipeline_stream_seconds"))
        emit("Pipeline execution", seconds(row, "pipeline_seconds"))
        emit("Pipeline finalization", seconds(row, "finalize_pipeline_seconds"))
        emit("Audit verification (excluded)", seconds(row, "verify_seconds"))
        emit("Relay cache release", seconds(row, "release_pipeline_seconds"))
        emit("Placement commit", seconds(row, "commit_seconds"))
        emit("Persistent chain streams", integer(row, "pipeline_chain_stream_count"))
        emit("Pipeline frames", integer(row, "pipeline_frame_count"))
        emit("Peak relay queue depth", integer(row, "pipeline_peak_queue_depth"))

    print("-" * 68)
    emit("Total repair time (audit excluded)", seconds(row, "total_seconds"))
    emit("Compute kernel", row.get("compute_kernel_effective", "-") or "-")
    emit("Compute workers", integer(row, "compute_workers"))
    emit("RPC workers", integer(row, "rpc_workers"))
    storage_rate = row.get("read_bandwidth_kbit")
    emit("Storage I/O rate limit", "not reported" if storage_rate in (None, "") else ("disabled" if storage_rate == "0" else f"{storage_rate} kbit/s"))
    emit("Per-node network ingress", "disabled" if network_kbit == 0 else f"{network_kbit} kbit/s")
    emit("Per-node network egress", "disabled" if network_kbit == 0 else f"{network_kbit} kbit/s")
    digest = row.get("replacement_digest", "")
    if digest:
        emit("Replacement digest", digest)
    emit("CSV file", str(path))
    print("=" * 68)


if __name__ == "__main__":
    main()

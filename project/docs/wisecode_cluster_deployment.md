# WiseCode 102-host deployment

This deployment is separate from the legacy HLRC `run_proxy`/`run_datanode` cluster.
It maps 102 physical hosts as follows:

- the local control host runs `wise_code_repair_coordinator`;
- 100 storage hosts, in file order, own logical nodes 0 through 99;
- `topology.client_ip` is the workload client. In `in-place` mode it is not a storage endpoint.

WiseCode remains fixed at `n=100`, `k=96`, `m=4`, and `alpha=16`. The first 96
logical chunks are data and chunks 96 through 99 are parity. In `in-place` mode,
the failed chunk's original node remains online as the repair target. In legacy
`spare` mode, the replacement host starts empty and receives the repaired chunk.

## Configuration

Edit `project/config/wisecode_cluster.ini`, then put exactly 100 unique IPv4
addresses in `project/config/wisecode_storage_nodes`, one per line. Do not include
the coordinator or client address. File order is the stable logical
node mapping, so keep the file under experiment provenance control.

`coordinator_ip = local` means orchestration and the repair coordinator run on the
machine where the script is invoked. A concrete address may be recorded instead,
but remote execution of the coordinator is intentionally not implicit.

Application-layer ingress and egress pacing is configured per physical helper node.
The default cluster configuration uses `2097152 kbit/s` (2 Gibit/s), matching the
HLRC proxy limit. All concurrent transfers on one helper share one ingress limiter
and one egress limiter. The reservation protocol uses absolute clocks and therefore
requires synchronized hosts. Linux `tc` shaping remains the preferred independent
validation of physical-interface limits. Stream prefetch prepares up to eight pipeline
participants concurrently (`pipeline_window = 8`) and each participant fetches
from up to `pipeline_prefetch_workers = 8` source endpoints concurrently; all of
those RPCs still share that physical helper's single ingress/egress limiter.

## Build and prepare

```sh
cmake -S project -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel 2 --target \
  wise_code_multiprocess_dataset wise_code_helper_server \
  wise_code_repair_coordinator

./wisecode_cluster_remote.sh validate
./wisecode_cluster_remote.sh generate 0
./wisecode_cluster_remote.sh deploy
./wisecode_cluster_remote.sh distribute
```

`generate` creates one stripe under `wisecode-runtime/staging`, immutable catalog
and artifact copies, a base placement, and an initial placement with one failed
chunk. `distribute` copies each chunk to its assigned host's local disk; no shared
filesystem is used.

## Run one experiment

```sh
./wisecode_cluster_remote.sh start
./wisecode_cluster_remote.sh mesh-check
./wisecode_cluster_remote.sh repair pipeline 0
./wisecode_cluster_remote.sh collect
```

Before another run, restore placement and replacement state and restart every
helper:

```sh
./wisecode_cluster_remote.sh reset 0
./wisecode_cluster_remote.sh repair direct 0
```

Use `reset 4` before testing the second repair traffic class. A run must not reuse
an already committed `placement.active.csv`, because helpers load placement only
at process startup.

## Safety and checks

- `validate` rejects a host count other than 100, duplicates, malformed addresses,
  and overlap with the coordinator or client host.
- `stop` kills only the WiseCode helper command and preserves storage/results.
- In `in-place` mode, `reset` removes only the failed chunk and temporary attempt files on its original node; in `spare` mode it clears `node_100`.
- `mesh-check` verifies all configured data-plane hosts can reach every helper endpoint;
  pipeline mode requires helper-to-helper connectivity, not only coordinator access.
- `start` requires one process, one ready file, and one reachable TCP endpoint per
  logical node.
- Host-key changes must be verified administratively before removing old
  `known_hosts` entries. The script accepts new keys but does not bypass changed-key
  protection.

The first deployment binds each helper directly to its advertised private IP.
Binding to `0.0.0.0` is not supported by this script because current route and
ownership checks compare the listening address to catalog endpoints.

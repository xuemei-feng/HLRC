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

## Compare pure decode kernels

Build `wise_code_codec_benchmark`, then compare the default AVX2 path and the
optional source-major kernels on the same client host:

```sh
./wisecode_cluster_remote.sh codec-throughput 0 2 10 simd
./wisecode_cluster_remote.sh codec-throughput 0 2 10 simd-fused4
./wisecode_cluster_remote.sh codec-throughput 0 2 10 simd-fused8
```

The fused kernels apply to bulk single-chunk decode in the (100,96) build;
encoding and pipeline repair are unchanged. The CSV records the effective
decode kernel. For a deployed direct repair, rebuild and deploy the coordinator,
then set `WISECODE_DIRECT_KERNEL=simd-fused8` on the `repair direct` or
`throughput direct` command. The default remains `simd`.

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

## FAIR-106 profile and padding

The FAIR profile is a separate build with `(N,K,M,Alpha,B,N_MSR) =
(106,96,10,100,2,20)`. It demonstrates the certified single-block repair path;
it does not claim recovery from all ten simultaneous parity/data failures.

The application-facing logical chunk is 16,777,216 bytes. WiseCode GF(2^16)
processing requires a whole number of `Alpha * 2 = 200` byte rows, so storage,
RPC payloads, digests, direct repair, and pipeline repair use the padded encoded
chunk of 16,777,400 bytes. The final 184 bytes are padding. Files stored by this
project remain encoded-sized; only a higher-level export consumer may crop them
back to the logical length.

Build and verify locally:

```sh
cmake -S project -B build-wise106 \
  -DCMAKE_BUILD_TYPE=Release -DWISE_CODE_FAIR_106=ON
cmake --build build-wise106 --parallel 2 --target \
  wise_code_multiprocess_dataset wise_code_helper_server \
  wise_code_repair_coordinator
ctest --test-dir build-wise106 -R wise_code_fair106_integration_test \
  --output-on-failure
```

For a physical deployment, copy
`project/config/wisecode_storage_nodes_106.template` to a private host file and
replace it with exactly 106 real, unique storage IPv4 addresses. Then update
`storage_hosts_file`, `client_ip`, and `coordinator_ip` in
`project/config/wisecode_cluster_106.ini` and run:

```sh
WISECODE_CONFIG=project/config/wisecode_cluster_106.ini \
WISECODE_BUILD=build-wise106 ./wisecode_cluster_remote.sh validate
WISECODE_CONFIG=project/config/wisecode_cluster_106.ini \
WISECODE_BUILD=build-wise106 ./wisecode_cluster_remote.sh generate 0
# Continue with deploy, distribute, start, mesh-check, and repair as above.
```

The physical topology is one coordinator, one client, and 106 storage hosts,
with one logical chunk per storage host. A site with only 100 storage hosts
cannot preserve this one-node-per-chunk FAIR topology; aggregating logical nodes
on fewer hosts is suitable for local integration testing, not an equivalent
physical deployment.

Pipeline waves cover one subchunk of `encoded_chunk_bytes / Alpha` bytes. Each
frame carries `Alpha * slice_bytes`; therefore a 32 KiB slice produces a
3,276,800-byte (3.125 MiB) frame, below the configured 64 MiB gRPC send/receive
limit. Both unary and stream engines derive wave count from the encoded
subchunk size rather than the logical length.

## Prototype

The architecture follows master-worker style, like many state-of-art distributed file storage such as HDFS and Ceph. Four major components are client, coordinator, proxy and datanode. 

### Environment Configuration

- Required packages

  * grpc v1.50

  * asio 1.24.0

  * jerasure

- we call them third_party libraries, and the source codes are provided in the `third_party/` directory.

- Before installing these packages, you should install the dependencies of grpc.

  - ```
    sudo apt install -y build-essential autoconf libtool pkg-config
    ```

- Run the following command to install these packages

  - ```
    sh install_third_party.sh
    ```

### System Configuration

- Cluster configuration. The cluster configuration is defined in `clusterInformation.xml`, which contains the following fields:

  * `cluster id`: The unique identifier for each cluster
  * `proxy`: The IP address and port number of the proxy server for this cluster
  * `datanodes`: A list of datanode configurations for this cluster
    - `uri`: The IP address and port number of each datanode

- System parameter configuration. The system parameters are defined in `parameterConfiguration.xml`, which contains the following fields:

  * `AlignedSize`: The size in bytes that data should be aligned to (4096 bytes)
  * `UnitSize`: The basic unit size for data operations (8192 bytes)
  * `BlockSize`: The size of data blocks (16384 bytes)
  * `DatanodeNumPerCluster`: Number of datanodes in each cluster (15)
  * `ClusterNum`: Total number of clusters in the system (12)
  * `CoordinatorIP`: IP address of the coordinator server (0.0.0.0)
  * `CoordinatorPort`: Port number for the coordinator server (55555)
  * `AppendMode`: The mode for append operations, can be:
    - REP_MODE: Replication mode
    - UNILRC_MODE: Uniform LRC mode  
    - CACHED_MODE: Cached mode
  * `alpha`: Parameter for coding (1)
  * `CodeType`: Type of erasure coding scheme, can be:
    - UniLRC: UniLRC
    - AzureLRC: Azure LRC
    - OptimalLRC: Optimal LRC
    - UniformLRC: Uniform LRC
  * `k`: Number of data blocks
  * `r`: Number of global parity blocks
  * `z`: Number of local parity blocks

### Compile and Run

- Compile

```
sh compile.sh
```

- Run

```
# Run proxy and datanode
sh start_proxy.sh

# Run coordinator
sh start_coordinator.sh

# Run client
sh test.sh
```

#### Attention

- In `parameterConfiguration.xml`, if `CodeType` is UniLRC, the `k`, `r` is computed based on `alpha` and `z`; if `CodeType` is AzureLRC, OptimalLRC or UniformLRC, the `k`, `r`, and `z` are directly specified.
- start_proxy.sh and start_coordinator.sh scripts need adjustment for different environments.



### Other

#### Directory

- directory `doc/`  is the introduction of system implementation.
- directory `project/` is the system implementation.
- create directory `storage/` to store the data blocks for data nodes.
- create directory `run_cluster_sh/` to store the running shell for each cluster.

#### Tools

- use `small_tools/generator_sh.py` to generate configuration file and running shell for proxy and data node.

## WiseCode fixed-configuration research baseline

This repository includes a correctness-oriented WiseCode research baseline for one fixed configuration. It is separate from the prototype system described above and is not integrated into Ceph or any production storage path.

### Contract and scope

The configuration is fixed at `n=100`, `k=96`, `m=4`, `alpha=16`, `n_msr=8`, and `b=2`: each stripe has 96 data chunks and 4 parity chunks. Arithmetic is polynomial-basis GF(2^16) using the primitive polynomial `x^16 + x^12 + x^3 + x + 1` (`0x1100B`). Each chunk contains exactly 16 field elements. Canonical serialization is two bytes per element in big-endian order, so a chunk is exactly 32 bytes.

Implemented:

- structural SPCM incidence and numeric `H` construction;
- deterministic coefficient candidates plus exhaustive validation of every same-group four-chunk representative matrix;
- canonical coefficient artifact loading, integrity checks, and metadata validation;
- a systematic reference encoder;
- a correctness decoder for one through four lost chunks;
- the paper's low-traffic repair path for one lost chunk; and
- the Step 7 deterministic end-to-end tests.

Not implemented, and not claimed by this baseline: Ceph or other production integration, low-traffic repair of multiple lost chunks, repair scheduling, the paper's optimized/two-stage encoder, SIMD, parallel execution, or performance optimization. The general decoder is a correctness-oriented dense solve using all parity-check equations and healthy chunks. Cross-group recovery has runtime full-rank and consistency checks and sampled tests only; it is not exhaustively proved. The Appendix A.6 implication relies on an external assumption from reference [49] and remains an explicit risk.

The checked-in official artifact is `project/config/wise_code_n100_k96_m4_a16_coefficients.json`. It was generated with seed 1 and records 465305 checks:

`C(52,4) + C(48,4) = 270725 + 194580 = 465305`.

This is exhaustive only for the Step 4 same-group four-chunk representative matrices. Loading the official artifact validates its canonical form, checksum, fixed metadata, validation summary, and distinct lambdas without rerunning the exhaustive verifier on every construction; the test suite separately reruns that verifier.

### Build and test from the repository root

The main project CMake configuration also resolves the prototype dependencies documented above. To configure once and build only the WiseCode targets with deliberately low parallelism:

```sh
cmake -S project -B build
cmake --build build --parallel 2 --target \
  wise_code_gf16_test \
  wise_code_structure_test \
  wise_code_parity_check_test \
  wise_code_coefficient_search \
  wise_code_coefficient_verifier_test \
  wise_code_reference_codec_test \
  wise_code_step6_test \
  wise_code_step7_test \
  wise_code_single_repair_benchmark
```

Run the complete WiseCode suite (9 registered tests, including the coefficient-search failure-path and benchmark CLI smoke tests):

```sh
ctest --test-dir build --output-on-failure -R '^wise_code_.*_test$'
```

Run Step 7 alone:

```sh
ctest --test-dir build --output-on-failure -R '^wise_code_step7_test$'
```

Run deterministic coefficient search without overwriting the checked-in official artifact:

```sh
./build/wise_code_coefficient_search \
  --seed 1 \
  --max-candidates 1 \
  --output /tmp/wise_code_coefficients.json
```

### Minimal element-level C++ API example

The API below uses field-element chunks; no byte API is implied. It encodes data, constructs the 100-chunk codeword, removes one chunk for general decoding, and then performs the specialized single-chunk repair. `decode` returns recovered chunks in the same order as `lost`.

```cpp
#include "wise_code/reference_codec.h"
#include "wise_code/reference_decoder.h"
#include "wise_code/single_repair.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace W = ECProject::WiseCode;
namespace C = W::ReferenceCodec;
namespace D = W::ReferenceDecoder;
namespace R = W::SingleRepair;

int main() {
    const std::string artifact =
        "project/config/wise_code_n100_k96_m4_a16_coefficients.json";

    C::DataChunks data{};
    // Fill data[0..95][0..15] with GF(2^16) elements.

    C::Encoder encoder(artifact);
    const C::ParityChunks parity = encoder.encode(data);

    C::CodewordChunks codeword{};
    std::copy(data.begin(), data.end(), codeword.begin());
    std::copy(parity.begin(), parity.end(), codeword.begin() + W::Structure::kK);

    D::PartialCodeword partial{};
    for (std::size_t i = 0; i < codeword.size(); ++i) {
        partial[i] = codeword[i];
    }

    const std::vector<std::size_t> lost{7};
    partial[lost[0]].reset();

    D::Decoder decoder(artifact);
    const D::RecoveredChunks decoded = decoder.decode(partial, lost);
    partial[lost[0]] = decoded[0];

    partial[lost[0]].reset();
    R::Repairer repairer(artifact);
    const R::RepairResult repaired = repairer.repair(partial, lost[0]);
    partial[lost[0]] = repaired.recovered;

    return 0;
}
```

The element and exact 32-byte APIs are both defined in the public headers; byte chunks must follow the fixed big-endian representation and are not arbitrary-sized storage blocks.

### Repair traffic and validation limits

Single-chunk repair contacts all 99 healthy chunks. Let the lost chunk's residue be its index modulo 8:

- residue 0--3: 12 healthy siblings contribute 16 elements each and the other 87 helpers contribute 4 each, for `12*16 + 87*4 = 540` elements = 1080 bytes = 33.75 chunks;
- residue 4--7: 11 healthy siblings contribute 16 elements each and the other 88 helpers contribute 4 each, for `11*16 + 88*4 = 528` elements = 1056 bytes = 33 chunks.

Each field element is 2 bytes, and normalized traffic divides the element count by `alpha=16` elements per chunk.

Validation claims are deliberately bounded:

- Step 4 exhaustively checks 465305 same-group four-chunk representative matrices, not all erasure patterns or all data values.
- Step 7 repairs all 100 possible lost positions for one deterministic codeword.
- Step 7 also runs 155 unique deterministic samples for two-, three-, and four-chunk general recovery, covering same-group/cross-group and data/parity categories plus every all-parity subset at those erasure counts. These are samples, not exhaustive cross-group coverage.

### Reference performance characteristics

The systematic encoder forms the data-side product densely in `O(64 * 1536)` field multiply-adds per stripe and applies a cached `64 x 64` parity inverse in `O(64^2)` after one `O(64^3)` construction-time inversion. General one-to-four-chunk decoding constructs and solves a dense rectangular system with 64 equations and 16--64 unknown field elements, including rank and redundant-equation consistency checks. These paths prioritize transparent correctness over throughput. Test duration is environment-dependent and is not evidence of production throughput.

For the full construction rationale, exact guarantees, and step-by-step status, see `project/docs/wise_code_baseline.md`. The main sources are in `project/include/wise_code/`, `project/src/wise_code/`, `project/tools/`, and `project/tests/`.


### MiB-scale bulk codec throughput

`wise_code_bulk_codec_benchmark` measures systematic encoding and low-traffic single-chunk recovery with real contiguous chunks. The default chunk size is 16 MiB, split into 16 contiguous 1 MiB subchunks. Setup, allocation, input generation, and correctness verification are outside the timed region. Use one worker for the closest comparison with the single-threaded HLRC microbenchmark:

```sh
cmake --build build-release --parallel 2 --target wise_code_bulk_codec_benchmark
./build-release/wise_code_bulk_codec_benchmark \
  --chunk-bytes 16777216 --workers 1 --warmup 1 --iterations 3 \
  --operation both --lost 0 --output /tmp/wise_code_bulk.csv
```

The encoding row reports useful input throughput using `96 * chunk_bytes`; the decoding row reports recovered-output throughput using one `chunk_bytes`, matching the HLRC numerator conventions. It also reports actual low-traffic helper bytes. `--workers 1` is the comparison baseline; larger values measure aggregate multi-thread throughput and must not be compared with a single-thread HLRC result. The benchmark requires roughly 1.7 GiB for 100 chunks plus encoding workspace at the default size.

### Reference encoding throughput baseline

The `wise_code_encode_benchmark` executable measures steady-state `Encoder::encode` throughput. Encoder setup, input generation, and correctness verification are outside the timed region. Build and run it in Release mode:

```sh
cmake -S project -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel 2 --target wise_code_encode_benchmark
./build-release/wise_code_encode_benchmark \
  --lanes 64 --warmup 20 --iterations 100 \
  --output /tmp/wise_code_encode.csv
```

`--lanes` is a serial batch of independent stripes, not a worker count. The CSV reports stripes per second, useful input throughput (3072 bytes per stripe), and parity output throughput (128 bytes per stripe). This is a fixed 32-byte-chunk reference-codec microbenchmark, not a MiB-scale bulk encoding benchmark.

### Single-chunk in-memory repair performance baseline (phase 1)

The `wise_code_single_repair_benchmark` executable measures fixed-configuration in-memory compute. Build it in Release mode and run, for example:

```sh
cmake -S project -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel 2 --target wise_code_single_repair_benchmark
./build-release/wise_code_single_repair_benchmark \
  --lanes 64 --warmup 2 --iterations 10 --lost all \
  --output /tmp/wise_code_single_repair.csv
```

The dense decoder comparison is disabled by default because running it for all 100 lost positions is expensive. Enable a bounded comparison explicitly:

```sh
./build-release/wise_code_single_repair_benchmark \
  --lanes 64 --warmup 2 --iterations 10 --lost 0 \
  --compare-decoder true --output /tmp/wise_code_compare.csv
```

`--lanes` is a batch of independent codewords/stripes; it does not change `alpha=16`. Use `--lost INDEX` for one position, `--no-decoder` to omit the dense reference, and `--help` for all options. CSV status is written to stderr, so `--output -` remains machine-readable stdout.

Before timing, the benchmark strictly audits that the reader requests every planned `(helper chunk, subchunk)` exactly once, never requests the lost or an unplanned value, and recovers the expected chunk. The timed `single_low_traffic` scope includes the provider callback, `std::map` gather, matrix and RHS construction, solve, and recovered-chunk construction. It uses `recover_with_reader`, so copying the compatibility `RepairPlan` returned by `repair_with_reader` is not timed. It excludes artifact loading, repair planning, encoding, and partial-codeword preparation. Timed batches use lightweight call counting; correctness comparison is outside the timed interval. Its audited payload is 540 elements/1080 bytes for residues 0--3 and 528 elements/1056 bytes for residues 4--7.

The optional, explicitly enabled `reference_decoder` row measures the current dense correctness decoder on the same lanes and repetitions. Its 1584 elements/3168 bytes denote the logical full-healthy input scope (99 chunks times 16 elements), not observed network traffic. The two rows compare current reference implementations' compute paths; they are not a network benchmark, do not include disk or transport, and cannot directly establish paper-system or production throughput. Results and microsecond statistics depend on compiler, CPU, load, and power state; no test asserts a timing threshold.

### Local file repair performance baseline (phase 2A)

`wise_code_file_repair_benchmark` models one stripe as 100 logical node directories under a required caller-owned work directory. It is a repeated, paired, single-machine local-filesystem benchmark, not a 100-node deployment. Build and run a Release benchmark with:

```sh
cmake -S project -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel 2 --target wise_code_file_repair_benchmark
mkdir -p /tmp/wise-code-phase2a
./build-release/wise_code_file_repair_benchmark \
  --work-dir /tmp/wise-code-phase2a --chunk-bytes 16777216 --lost 0,4 \
  --warmup 2 --iterations 10 --sync-write true \
  --output /tmp/wise_code_file_repair.csv
```

Losses 0 and 4 represent the two repair-plan traffic classes (residues 0--3 and 4--7). The tool generates one valid 100-file stripe and preserves every healthy source. Each repair excludes its lost source from input descriptors, writes a separate truncated replacement, and performs an untimed full comparison with the source. Every round visits all requested losses; odd rounds reverse their order to reduce drift bias. Warmups are excluded from statistics.

CSV emits one row per loss with nearest-rank median/p95/p99 plus mean/min/max for read, bulk compute, replacement write, sync, and end-to-end time. It also reports planned and observed bytes, recovery-coefficient sparsity, and GF multiply-add work per symbol and per chunk. The total interval starts immediately before the first planned `pread` and ends after optional `fdatasync`; generation, planning, descriptor opening, replacement truncation, and correctness comparison are excluded.

The default chunk size is 16 MiB; historical 4 MiB runs remain available by explicitly passing `--chunk-bytes 4194304`. The cache label is `warm_page_cache_uncontrolled`: generation and repeated reads make warm-cache effects prominent, but the tool does not claim reliable cache control or implement a cold-cache mode. The former one-shot result is not suitable for comparative conclusions. The paper constrains repair payload; it does not prescribe this reference implementation's latency. Results do not establish system, network, or production performance. `--keep-files` preserves the unique run directory; otherwise success removes only that directory, while failures preserve it. See `project/docs/wise_code_baseline.md` for the exact contract.


## Performance baseline phase 2B status

Phase 2B adds `wise_code_rpc_repair_benchmark`, an embedded single-process helper server reached through real `127.0.0.1` gRPC sockets. It defaults to 16 MiB chunks; smaller historical 4 MiB runs remain available by explicitly passing `--chunk-bytes 4194304`. One server manages the 100 `node_000` through `node_099` logical directories; these directories are logical nodes, not 100 physical machines or server processes. The coordinator sends one merged-range request to each of the 99 healthy logical helpers through a bounded client pool (`--rpc-workers`), performs the existing bulk repair, and sends one `WriteReplacement` RPC. The server only constructs numeric paths beneath its run directory, reads source chunks with exact `pread`, and writes a separate `.rpc_replacement` file without overwriting source data.

Bulk GF(2^16) recovery defaults to `--compute-kernel simd --compute-workers 16`. The default SIMD kernel uses runtime-dispatched AVX2 nibble split tables and 64 KiB destination tiling for GF(2^16) polynomial `0x1100B` (reduction `0x100B`); `--compute-kernel simd-shift` retains the AVX2 Russian-peasant implementation for comparison, and both fall back to the optimized kernel on unsupported CPUs. CSV reports requested and effective kernels while retaining `compute_kernel` as the effective value. The optimized kernel materializes and validates each planned helper view once, uses constructor-precomputed nonzero coefficients organized by output, and assigns disjoint output subchunks to at most 16 threads for subchunks of at least 64 KiB. `--compute-workers 1` keeps the optimized output-major ordering without parallelism; `--compute-kernel scalar` selects the auditable input-major reference implementation. Phase 2A, 2B, and 2C expose the same options and report `compute_kernel,compute_kernel_requested,compute_kernel_effective,compute_workers` in CSV; `compute_kernel` remains the effective value for compatibility. Recovery timing includes helper-view materialization, output allocation, and GF multiply-add work; coefficient/plan/inverse construction remains outside the timed recovery call. The implementation deliberately does not use the project GF(2^8) AVX2 encoder or GF-complete's native-endian GF(2^16) region API, because neither directly matches this big-endian byte layout without additional conversion and validation.


The isolated `wise_code_repair.proto` service does not alter the existing LRC RPC APIs. Read requests validate stripe zero, matching node/chunk indices in 0--99, non-empty positive ranges, overflow, file bounds, ordering, and overlap. The benchmark caps chunks at 32 MiB and configures 64 MiB gRPC send/receive limits so the default 16 MiB write request and helper replies exceed neither endpoint limit. Every RPC has a 60-second deadline. After each warmup or measured repair, a full comparison of source and server-written replacement runs outside timing.

Build and run representative unsynchronized and synchronized cases:

```sh
cmake -S project -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel 2 --target wise_code_rpc_repair_benchmark
mkdir -p /tmp/wise-code-phase2b
./build-release/wise_code_rpc_repair_benchmark \
  --work-dir /tmp/wise-code-phase2b --chunk-bytes 16777216 --lost 0,4 \
  --warmup 1 --iterations 3 --rpc-workers 16 --sync-write false \
  --output /tmp/wise_code_rpc_false.csv
./build-release/wise_code_rpc_repair_benchmark \
  --work-dir /tmp/wise-code-phase2b --chunk-bytes 16777216 --lost 0,4 \
  --warmup 1 --iterations 3 --rpc-workers 16 --sync-write true \
  --output /tmp/wise_code_rpc_true.csv
```

The measured scope begins immediately before helper dispatch and ends when the replacement write RPC returns. Dataset generation, server startup, channel readiness, artifact loading, planning, request construction, and full-file comparison are excluded. `dispatch_to_gather_wall_seconds` is elapsed coordinator wall time. `aggregate_server_read_seconds` is the sum of 99 independently measured server read durations and must not be added directly to wall time; `max_server_read_seconds` is also reported. Protobuf request/reply byte fields are `ByteSizeLong()` serialized message sizes, not TCP or HTTP/2 wire bytes. `read_reply_payload_bytes` and `write_payload_bytes` separately identify application payload.

The independent aggregate read and write application-payload pacers default to `2097152` kbit/s. Using Linux `tc` decimal-kbit units, that is 2,097,152,000 bit/s = 262,144,000 B/s, approximately 2.097 Gb/s (250 MiB/s): the repository HLRC "2 Gb/s" tier, not exactly 2.000 Gb/s. The pacers run inside the measured gather/write/total intervals, and `0` selects unlimited. This is loopback application-layer pacing, not `tc` or real-network emulation.

This baseline does not include placement, whole-node discovery, failure detection, multi-physical-node transport, or a production coordinator. Page-cache state remains uncontrolled (`warm_page_cache_uncontrolled`). The 99 logical helper RPCs are concurrent only up to `rpc_workers`; `client_max_in_flight_observed` reports the coordinator-side active-call peak, while `server_max_concurrent_reads_observed` records actual overlapping validated read handlers. Each worker owns an independent synchronous stub over the shared channel.

## WiseCode Phase 2B.1 and Phase 2C

Phase 2B.1 rejects reads from the failed logical node before storage access, suppresses replacement writes after any helper error or deadline, removes stale outputs at attempt start, and publishes successful writes by atomic rename. Test-only read failure/delay flags and `--rpc-deadline-ms` exercise these guarantees.

Phase 2C adds `wise_code_node_repair_benchmark`, a two-stripe placement-driven logical-node repair over the existing single-process embedded loopback gRPC model. Node 7 owns stripe 0 chunk 0 and stripe 1 chunk 4; successful repairs move them independently to nodes 100 and 101 only after full verification. This is a logical-node benchmark, not a physical cluster. The measured scope starts at placement lookup and ends at the final per-stripe commit or failure result. A retry-free default 16 MiB run reads 1119879168 bytes (1068 MiB) and writes 33554432 bytes (32 MiB). The summary distinguishes attempted and successful helper RPCs, planned and actually attempted request serialization bytes, attempted and successful writes, received versus committed logical payload, actual server-reported storage bytes, and placement lookup time. Helper dispatch is fail-fast: an error stops workers from taking new requests while already in-flight RPCs finish. Placement records remain `HEALTHY`; failed-node availability is a separate service view. Placement CSV export occurs after the measured interval.

```sh
cmake --build build-release --parallel 2 --target wise_code_node_repair_benchmark
mkdir -p /tmp/wise-code-phase2c
./build-release/wise_code_node_repair_benchmark --work-dir /tmp/wise-code-phase2c \
  --chunk-bytes 16777216 --failed-node 7 --replacement-nodes 100,101 \
  --rpc-workers 16 --sync-write false --output -
```


### WiseCode Phase 3A

The `project` build now provides `wise_code_helper_server`, `wise_code_multiprocess_dataset`, and `wise_code_repair_coordinator` for a single-host, multi-process repair path. See `project/docs/wise_code_baseline.md` for the placement schema, process boundary, RPC verification/commit rules, and demo command.

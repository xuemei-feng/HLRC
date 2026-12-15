# WiseCode baseline design record

## Step 1 status

This step implements only the deterministic scalar arithmetic and canonical byte mapping required for the WiseCode baseline. It intentionally does **not** implement template expansion, H-matrix construction, coefficient search, encoding, decoding, or repair.

## Field contract

WiseCode uses a polynomial-basis GF(2^16) with the irreducible primitive polynomial
`x^16 + x^12 + x^3 + x + 1`. Its complete representation is `0x1100B`, and the low reduction portion used after the `x^16` carry is `0x100B`.

An element is exactly `uint16_t`: zero is `0x0000`, one is `0x0001`, and the designated primitive generator `x` is `0x0002`. Addition and subtraction are XOR, negation is identity, multiplication is polynomial carry-and-reduce, exponentiation is deterministic binary exponentiation, and inversion is `a^65534` with zero explicitly rejected.

Search-time and runtime code must call this same `wise_code/gf16` module. A second field implementation or use of the existing GF(2^8) path is forbidden because either would permit arithmetic drift.

## Canonical serialization

Each field element is serialized as exactly two bytes in big-endian order: high byte first. A chunk is mapped by consuming consecutive two-byte groups. Odd byte lengths are rejected; there is no implicit padding.

Future configuration and coefficient artifacts must represent `lambda` either as four uppercase hexadecimal digits (for example, `00AF`) or as an explicitly typed `uint16` numeric value. This step creates no placeholder or synthetic coefficients.

## Step 2 status

Step 2 implements only the deterministic structural incidence of the Appendix A.3 SPCM for the fixed parameters `n=100`, `k=96`, `m=4`, `alpha=16`, `n_msr=8`, and `b=2`. The matrix is represented as `16 x 1600` block elements, where each future block element is a `4 x 1` coefficient vector. Its scalar-expanded dimensions are therefore `64 x 1600`.

The structure module unfolds template position `p=i mod 8`, with `s=floor(p/4)` and `x=p mod 4`, and records only structural entries `(chunk, subchunk column, sub-stripe row, parameter slot)`. The parameter slot is `c_s`, identifying the future A.3 coefficient `lambda_(i*m+c_s)`; no lambda value is selected or stored.

The extracted paper text for Lemma A.1 appears to have lost a `!=` during OCR. The implementation and tests use the mathematically consistent structural rule: a row with `r_s==x` contains the four columns obtained by replacing digit `s` with `t in {0,1,2,3}`; otherwise it contains only column `r`.

## Step 3 status

Step 3 implements numeric parity-check fill only from an explicit caller-supplied array of exactly 400 scalar lambdas. Each structural A.3 entry uses parameter index `i*m+c_s` and expands its scalar lambda to the coefficient vector `{1, lambda, lambda^2, lambda^3}` through the shared GF16 implementation. A collapsed incidence is emitted once, never XORed with itself, and this construction is not a Reed-Solomon matrix.

The numeric matrix contains 2800 unique block entries. Its `64 x 1600` scalar expansion retains all four component slots for every block entry, including components whose value is zero, so its 11200-slot list is explicitly an expanded-slot list rather than a mathematical nonzero list. Lambda zero is accepted at this layer.

No validated coefficient set or coefficient artifact exists yet. The numeric matrix cannot be claimed to support encoding, recovery, or the WiseCode guarantees until step 4 validates caller-supplied parameters.

## Planned modules (not implemented)

- `structure` / structural SPCM incidence — **implemented in step 2**.
- `parity_check` / caller-supplied numeric SPCM fill — **implemented in step 3; coefficients are unvalidated**.
- `coefficient_search`: deterministic coefficient candidate generation and validation — **implemented in step 4**.
- `reference_codec`: slow systematic reference encoder using the shared GF16 module — **implemented in step 5**.
- `reference_decoder`: correctness-oriented one-to-four erasure decoding — **implemented in step 6**.
- `single_repair`: single-erasure repair planning and execution — **implemented in step 6**.
- broad deterministic recovery coverage — **implemented in step 7 tests**.
- coefficient artifact: versioned coefficient storage, validation, and loading — **implemented in step 4**.

The implemented modules are `gf16` (step 1), structural SPCM incidence (step 2), and caller-supplied numeric parity-check fill (step 3), with their tests and CMake targets. Validated coefficient selection and its canonical artifact are implemented in step 4; the reference encoder is implemented in step 5, focused generic decoding and single-chunk repair are implemented in step 6, and broad deterministic end-to-end recovery coverage is implemented in step 7 tests.

## Step 4 status

Step 4 implements deterministic coefficient validation for the fixed `n=100`, `k=96`, `m=4`, `alpha=16`, `n_msr=8` construction. Chunks are grouped only by `Structure::chunk_position(i).s`: group 0 has 52 chunks (including 96--99) and group 1 has 48. The verifier exhaustively checks all `C(52,4)=270725` and `C(48,4)=194580` same-group quadruples, for 465305 checks total.

For each quadruple it constructs the Appendix A.5 representative `16 x 16` GF(2^16) matrix with the other base-4 digit fixed to zero. Rows are `4 * replace_digit(0,s,r) + component`; columns are the four representative subchunk columns for each of the four chunks. Full rank is computed by deterministic Gaussian elimination using log/exp tables derived at initialization from `GF16::kGenerator` and `GF16::multiply`. Tests cross-check this fast arithmetic against the shared field implementation and cross-check that test-only full `64 x 64` erased matrices consist of four equivalent representative blocks, have four times the representative rank, and yield the same full-rank decision.

The command used to create the checked-in artifact was:

`./wise_code_coefficient_search --seed 1 --max-candidates 1 --output config/wise_code_n100_k96_m4_a16_coefficients.json`

The first candidate (400 globally distinct consecutive generator powers, offset deterministically by the seed) passed all 465305 checks in approximately 3.8 seconds on the development machine. The artifact records seed 1, one attempt, exact metadata, uppercase hexadecimal lambdas, exhaustive scope, group counts, and a SHA-256 checksum over its canonical payload. Loading validates artifact integrity and metadata by checking the checksum, canonical representation, fixed metadata, and lambda distinctness; it deliberately does not repeat the exhaustive rank verification on every load. Formal tests separately run the complete verifier over the loaded lambdas. Before writing, the writer independently checks distinctness, reruns exhaustive verification, and requires the supplied validation metadata to match the result, so caller-asserted or partial validation cannot authorize an artifact.

This is a machine-exhaustive result only for `all_intra_group_four_chunk`. It does not convert the paper's theorem into a machine proof and does not assert the additional Appendix A.6 implication, whose reliance on reference [49] remains an external-assumption risk. Step 4 does not implement encoding, decoding, or repair, and the artifact alone is not a Step 5 support claim.

## Step 5 status

Step 5 implements a slow reference systematic encoder for the fixed `n=100`, `k=96`, `m=4`, `alpha=16` construction. One stripe contains 96 data chunks followed by parity chunks 96--99, and every chunk contains exactly 16 GF(2^16) elements. The scalar parity-check matrix is partitioned as `H_D` (columns 0--1535) and `H_P` (columns 1536--1599). Encoding computes `H_D D` and solves the characteristic-two equation `H_P P = H_D D`.

The encoder publicly accepts only a canonical artifact path through the Step 4 loader. The loader checks canonical form, fixed metadata, checksum, and distinctness, while the Step 4 formal test independently performs the complete 465305-case revalidation. The internal delegating constructor additionally checks complete validation metadata; arbitrary in-memory artifacts and unvalidated lambda arrays are not supported encoder inputs.

`H_P` is extracted once as a dense `64 x 64` matrix and inverted once during immutable encoder construction. Repeated encodes reuse the cached inverse. The reusable row-major GF16 linear algebra module provides square Gauss--Jordan inversion with explicit singular-matrix failure and matrix/matrix and matrix/vector multiplication through the same Step 1 arithmetic. The reference data-side computation is dense and costs `O(64 * 1536)` field multiply-adds per stripe; the cached parity solve costs `O(64^2)`, after a one-time `O(64^3)` inversion.

This is intentionally a correctness-oriented reference `H` solve, not the paper's optimized or two-stage encoder. Within Step 5's scope, it implemented neither general decoding nor low-traffic repair; those runtime paths were added in Step 6. The byte API only maps each exact 32-byte big-endian chunk to 16 field elements and returns four exact 32-byte parity chunks; it adds no extra byte dimension or padding.

## Step 6 status

Step 6 adds two correctness-oriented runtime paths over the fully validated Step 4 artifact. `ReferenceDecoder::Decoder` reconstructs one through four lost chunks in caller-provided order from all 64 parity-check equations and every healthy chunk. It accepts element chunks through `PartialCodeword` and exact 32-byte big-endian chunks through `PartialByteCodeword`. Every call validates unique in-range losses and exact presence, then uses rectangular `solve_unique`; full column rank and consistency of every redundant equation are runtime checks. Same-group four-erasure coefficient validation is the artifact's machine guarantee. Cross-group erasures are attempted and accepted only when the actual matrix has full column rank and all equations agree; no broader theorem guarantee is asserted.

`SingleRepair::Repairer` implements the paper section 3.2 single-chunk repair path. It chooses the four block rows whose base-4 digit `s` equals the lost chunk's `x`, derives exact helper subchunks from the numeric sparse parity-check entries, and reads only those planned values while solving the resulting `16 x 16` system. Every one of the 99 healthy chunks is a helper. Healthy siblings with the same residue modulo 8 contribute 16 GF elements and all other helpers contribute 4. For lost residues 0--3 this is 540 GF elements, 1080 bytes, or 33.75 normalized chunks; for residues 4--7 it is 528 GF elements, 1056 bytes, or 33 normalized chunks. Normalized traffic divides transferred GF elements by 16 elements per chunk.

The shared `CoefficientArtifact::load_fully_validated` gate checks canonical artifact integrity through `load`, then requires the recorded complete 465305-case summary, exact group counts and scope, and distinct lambdas. Encoder, decoder, and repair construction all use this gate without rerunning the exhaustive verifier on each load. Step 6 does not add Step 7 broad recovery coverage, production integration, or performance optimization.


## Step 7 status

Step 7 adds an independent deterministic end-to-end coverage test without changing the production encoder, decoder, or repair algorithms. One fixed-pattern data stripe is encoded into a valid codeword. For each lost position 0--99, the test executes the actual `SingleRepair::Repairer::repair` path, compares every recovered GF element with the original chunk, verifies the completed codeword has zero syndrome, and checks helper classification and the 540/528-element traffic contract. This is exhaustive over the 100 possible single lost positions for one deterministic codeword; it is not an exhaustive test of all possible data values.

The general decoder coverage contains 155 unique, fixed-seed deterministic end-to-end samples with erasure counts 2, 3, and 4. At each erasure count it runs 12 all-data same-group, 12 all-data cross-group, 12 mixed data/parity same-group, and 12 mixed data/parity cross-group cases. It additionally covers every all-parity subset at those sizes: 6 two-erasure, 4 three-erasure, and 1 four-erasure case. Every recovered chunk is compared element-by-element with the original codeword and the completed codeword is checked for zero syndrome. The test prints actual category counts and the 155-case total.

These Step 7 recovery cases are sampled end-to-end coverage, not an exhaustive enumeration of cross-group erasure combinations. They are also distinct from Step 4's 465305 exhaustive same-group four-chunk coefficient-matrix rank checks (`C(52,4) + C(48,4)`). Step 7 makes no claim that all cross-group combinations or all codeword values have been exhausted. Production integration and performance optimization remain outside this baseline step.

## Step 8 status

Step 8 adds the standalone user-facing `WiseCode fixed-configuration research baseline` section to the repository-root `README.md`. It documents the fixed field/chunk contract, implemented and excluded scope, root-relative build and test commands, safe non-official coefficient-search output, the element-level encoder/decoder/repair API flow, exact single-repair traffic, bounded validation claims, reference performance characteristics, and source locations. This design record remains the detailed implementation and assurance reference; Step 8 changes documentation only and adds no production code, test algorithm, or integration claim.


## Performance baseline phase 1 status

Phase 1 adds an auditable helper-reader API and a standalone single-chunk in-memory repair performance benchmark for the fixed configuration. `Repairer::recover_with_reader` uses the cached `RepairPlan`, gathers every unique planned `(helper chunk, subchunk)` exactly once through the caller's reader, and only then constructs the matrix and RHS and solves. It returns only the recovered chunk. The compatible `repair_with_reader` wrapper calls this core once and then attaches a copied plan to `RepairResult`; the benchmark intentionally calls the chunk-only core so that plan copying is outside its timed path. It never requests the lost chunk or an element outside the plan. The existing `repair(partial, lost)` API retains its strict exactly-one-absent validation and delegates to this reader path. Reader exceptions propagate and an empty reader is rejected.

A counting-reader test covers representative residue classes and verifies exact calls, uniqueness, plan membership, and recovery. The benchmark performs the same strict set-based audit once before timing each lost position. Its timed path uses only a lightweight counter so set bookkeeping does not dominate the measurement. For `single_low_traffic`, the measured scope is provider callback, `std::map` gather, matrix and RHS construction, solve, and recovered-chunk construction. Artifact loading, object construction, planning, deterministic encoding, and partial preparation are outside timing. Each iteration repairs a batch of independent codewords selected by `--lanes`; lanes do not alter `alpha=16`. Warmups are excluded and CSV statistics are based on batch time divided by lane count, with nearest-rank p50/p95/p99.

The audited reader payload remains 540 elements (1080 bytes) for lost residues 0--3 and 528 elements (1056 bytes) for residues 4--7. The optional, explicitly enabled `reference_decoder` uses the same lanes, loss, warmups, and iterations, but its 1584-element (3168-byte) payload field is explicitly the logical scope of all 99 healthy chunks, not measured network transfer. It is the existing dense correctness reference. This benchmark compares the compute cost of two different current APIs and implementations; it is not a disk or network benchmark and cannot by itself demonstrate production or paper-system speed.

A Release invocation from the repository root is:

```sh
cmake -S project -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel 2 --target wise_code_single_repair_benchmark
./build-release/wise_code_single_repair_benchmark \
  --artifact project/config/wise_code_n100_k96_m4_a16_coefficients.json \
  --lanes 64 --warmup 2 --iterations 10 --lost all \
  --output /tmp/wise_code_single_repair.csv
```

Decoder comparison defaults to disabled because the dense reference path over all 100 losses is expensive. A bounded explicit comparison is:

```sh
./build-release/wise_code_single_repair_benchmark \
  --lanes 64 --warmup 2 --iterations 10 --lost 0 \
  --compare-decoder true --output /tmp/wise_code_compare.csv
```

The CSV records method and loss metadata, lane/warmup/iteration counts, helper counts, per-lane payload and normalized chunks, mean/median/p95/p99/min/max microseconds per lane, aggregate repairs per second, effective logical/audited payload MiB/s, and a textual measured scope. Values are environment-dependent. The CTest smoke test validates CLI errors and CSV shape without imposing any time threshold. This is only the first single-machine, in-memory performance baseline phase; system-level integration and throughput remain unimplemented.

## Performance baseline phase 2A status

Phase 2A provides `wise_code_file_repair_benchmark`, a repeated, paired local-filesystem baseline with a default 16 MiB chunk size for fixed `n=100, k=96, m=4, alpha=16`. It creates one unique run directory and generates exactly one valid 100-file stripe. The directories model logical placement only; there is no RPC, network, metadata service, failure detection, or physical-node orchestration.

Every source file remains intact throughout the run. For a requested loss, the input descriptor array deliberately leaves that source unopened, and the repair callback rejects any lost-source request. Recovery uses a separate `.replacement` file opened with `O_CREAT|O_TRUNC`; truncation and descriptor opening occur before timing. After each warmup and measured repair, a full untimed byte comparison checks the replacement against the corresponding source. This permits repeated losses and multiple loss positions on the same generated dataset without allowing the expected bytes to become helper input.

`--lost` accepts `all`, one index, or a comma-separated list such as `0,4`; empty tokens, duplicates, and indices outside 0--99 are rejected. The default is `0,4`, representing the two plan traffic classes: residues 0--3 read 540 subchunks, while residues 4--7 read 528. `--warmup` defaults to 2 and may be zero; `--iterations` defaults to 10 and must be positive. Each round traverses the requested list forward, then reverses it on odd rounds (`alternating_forward_reverse`) to reduce systematic drift. Warmup samples are verified but excluded from statistics.

One end-to-end execution naturally records read, bulk compute, write, sync, and total durations; it does not rerun artificial IO-only or compute-only workloads. Total starts immediately before the first planned `pread` and ends after optional `fdatasync`. Generation, artifact loading, planning, descriptor opening, replacement truncation, and full correctness comparison are excluded. CSV emits one row per loss with mean, nearest-rank median/p95/p99, min, and max for every stage. It also records iteration count, byte and operation invariants, and `cache_mode=warm_page_cache_uncontrolled`. Generation immediately precedes repair, and repeated reads make warm-cache effects more prominent, but page-cache state is uncontrolled and no reliable cold-cache claim is made.

The repairer's read-only work estimate is derived from its cached bulk coefficients without exposing them. `recovery_coefficients_total` is planned inputs times 16 outputs; `recovery_coefficients_nonzero` counts nonzero helper-subchunk/output coefficients; `gf_multiply_adds_per_symbol` equals that nonzero count; and `gf_multiply_adds_per_chunk` multiplies it by symbols per subchunk with checked `size_t` arithmetic. These metrics describe the reference bulk loop's planned algebraic work, not CPU instructions or network operations.

A Release run is:

```sh
cmake -S project -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel 2 --target wise_code_file_repair_benchmark
mkdir -p /tmp/wise-code-phase2a
./build-release/wise_code_file_repair_benchmark \
  --artifact project/config/wise_code_n100_k96_m4_a16_coefficients.json \
  --work-dir /tmp/wise-code-phase2a --chunk-bytes 16777216 --lost 0,4 \
  --warmup 2 --iterations 10 --sync-write true \
  --output /tmp/wise_code_file_repair.csv
```

Historical 4 MiB runs remain available by explicitly passing `--chunk-bytes 4194304`; 16 MiB is the default.

The previous one-shot timing is not evidence for comparative conclusions. WiseCode's paper constrains repair payload, not the latency of this reference implementation. Reported storage reads are local `pread` return bytes, not network traffic, and the benchmark must not be represented as system or network performance.


## Performance baseline phase 2B status

Phase 2B adds `wise_code_rpc_repair_benchmark`, an embedded single-process helper server reached through real `127.0.0.1` gRPC sockets. The default chunk size is 16 MiB. Independent process-wide aggregate read and write application-payload pacers default to `2097152` kbit/s (`2,097,152,000` bit/s = `262,144,000` B/s, approximately `2.097` Gb/s or `250` MiB/s); this is the repository HLRC "2 Gb/s" tier, not exactly `2.000` Gb/s. `--read-bandwidth-kbit` and `--write-bandwidth-kbit` accept `0` for unlimited. The read pacer is shared by all helper RPCs and resets for every round, while the write pacer covers the replacement payload inside the timed RPC. One server manages the 100 `node_000` through `node_099` logical directories; these directories are logical nodes, not 100 physical machines or server processes. The coordinator sends one merged-range request to each of the 99 healthy logical helpers through a bounded client pool (`--rpc-workers`), performs the existing bulk repair, and sends one `WriteReplacement` RPC. The server only constructs numeric paths beneath its run directory, reads source chunks with exact `pread`, and writes a separate `.rpc_replacement` file without overwriting source data.

Bulk recovery defaults to `--compute-kernel optimized --compute-workers 16` in phases 2A, 2B, and 2C. The optimized implementation materializes and validates each reader view once, consumes constructor-precomputed nonzero coefficients in output-major order, and parallelizes disjoint output subchunks only when each subchunk is at least 64 KiB. `--compute-workers 1` retains the reordered optimized loop without threads; `--compute-kernel scalar` selects the auditable input-major reference. Both fields are recorded in CSV. The compute timer includes view materialization, result allocation, and recovery arithmetic, while plan, inverse, and coefficient construction remain outside it. This implementation intentionally does not use the GF(2^8) AVX2 encoder or GF-complete's native-endian GF(2^16) region operation for the big-endian byte representation.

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

This baseline does not include placement, whole-node discovery, failure detection, multi-physical-node transport, or a production coordinator. Page-cache state remains uncontrolled (`warm_page_cache_uncontrolled`). The 99 logical helper RPCs are concurrent only up to `rpc_workers`; `client_max_in_flight_observed` reports the coordinator-side active-call peak, while `server_max_concurrent_reads_observed` records actual overlapping validated read handlers. Each worker owns an independent synchronous stub over the shared channel.

## Phase 2B.1 failure safety and phase 2C logical-node repair

Phase 2B.1 treats the lost logical node as failed at the service boundary. `ReadRanges` rejects that node with `FAILED_PRECONDITION` before opening storage, helper failure or deadline prevents `WriteReplacement`, and each round removes a stale replacement. Replacement writes use an attempt-specific temporary file followed by atomic rename; verification remains outside benchmark timing.

`wise_code_node_repair_benchmark` is the phase 2C placement-driven first version. It also defaults to 16 MiB chunks and the same independent read/write aggregate payload rates, resetting both pacers for each stripe. It creates two independently encoded stripes in one process and serves them over embedded loopback gRPC. Logical node 7 owns stripe 0 chunk 0 and stripe 1 chunk 4. The catalog contains all 200 records, resolves server-side paths, enforces one chunk per node per stripe, and reserves nodes 100 and 101 for replacements. This models logical nodes and is not a physical-node deployment. The summary distinguishes attempted and successful helper RPCs, planned and actually attempted request serialization bytes, attempted and successful writes, received versus committed logical payload, actual server-reported storage bytes, and placement lookup time. Helper dispatch is fail-fast: an error stops workers from taking new requests while already in-flight RPCs finish. Placement records remain `HEALTHY`; failed-node availability is a separate service view. Placement CSV export occurs after the measured interval.

The coordinator queries node 7, gathers 99 helpers per affected stripe without reading node 7, computes and atomically writes stripe 0 to node 100 and stripe 1 to node 101, compares the complete output, then commits that stripe's placement version. Stripes commit independently: a helper failure leaves that stripe's node, path, and version unchanged while an earlier successful stripe remains committed. The CSV summary is emitted even for partial failure. Total time begins with the failed-node result processing and ends after the final commit or failed result; generation, server startup, and channel readiness are excluded. With the default 16 MiB chunks and no retries, the two plans read 1068 MiB (1119879168 bytes) and write 32 MiB (33554432 bytes). Historical 4 MiB runs remain available by explicitly passing `--chunk-bytes 4194304`.


### Loopback application-layer bandwidth pacing

Phase 2B and 2C pacing applies only to protobuf application payload bytes: successful `ReadRanges` reply payloads and validated `WriteReplacement` chunk data. Protocol headers, protobuf metadata, gRPC framing, TCP/IP overhead, and storage traffic are not charged. Failed or rejected operations do not consume pacing quota. This is a deterministic in-process loopback application-layer pacer for benchmark comparability; it is not Linux `tc`, does not emulate latency or contention, and is not a measurement of real network throughput. Read and write schedules are independent, so they model full-duplex limits. CSV output records configured kbit/s, converted bytes/s, and exact payload-by-rate theoretical pacing seconds; measured gather, write RPC, and total intervals include pacing waits.

The default bulk recovery kernel is `simd`. On x86 GCC/Clang builds it runtime-checks AVX2 before entering functions compiled with `target("avx2")`; other platforms and unsupported CPUs use the existing optimized output-major kernel. The default SIMD path uses constructor-initialized four-nibble multiplication tables, AVX2 lane-local `PSHUFB` lookups, and 64 KiB destination tiling over GF(2^16), polynomial `0x1100B` and reduction `0x100B`. `simd-shift` retains the AVX2 Russian-peasant implementation as a comparison kernel, while the original scalar input-major implementation remains available for audit and correctness comparison. Benchmark CSV distinguishes `compute_kernel_requested` from `compute_kernel_effective`.


## Phase 3A single-host multi-process repair

Phase 3A separates the coordinator and helper storage services into independent OS processes. `wise_code_helper_server` instances listen on distinct configured endpoints, own explicit logical node sets and storage roots, reject failed nodes before opening a file, and resolve only catalog-derived relative paths beneath their local roots. Linux `openat` traversal applies `O_NOFOLLOW` to the storage root, every directory component, data leaves, temporary files, and provenance markers; replacement rename/unlink operations use parent directory descriptors, so symlink components cannot escape the configured root. Clients never supply paths. `wise_code_repair_coordinator` accepts no storage-root option and contains no data-file open path: all helper reads, replacement writes, and full replacement verification use gRPC. The coordinator atomically commits placement only after the attempt-specific replacement is read back and compared byte for byte.

The persisted placement CSV is `stripe_id,chunk_index,node_id,host,port,relative_path,version,state`. It requires exactly 100 chunks and unique nodes per stripe, non-empty hosts, ports in 1--65535, and safe relative paths without CSV delimiters. A separate node catalog maps replacement nodes to endpoints. Replacing `127.0.0.1` with routable addresses does not change the coordinator protocol, although this phase has only been validated on loopback.

The helper uses an atomic `.attempt` provenance sidecar. `PrepareAttempt` removes stale output, `WriteReplacement` atomically renames the data and marker, and `ReadReplacement` rejects a mismatched attempt. A failed gather performs no write and leaves placement byte-identical. The first version intentionally repairs one failed-node placement record (one stripe) per coordinator invocation.

The integration test launches four helper processes and verifies 99 cross-process helper RPCs, failed-node rejection, a 512-byte write and audit readback, endpoint/version placement commit, no replacement provenance or metadata commit when a required helper process is killed, and rejection of a source-directory symlink escape. A manual smoke/demo invocation is:

```
python3 project/tools/wise_code_multiprocess_demo.py \
  build-release/wise_code_multiprocess_dataset \
  build-release/wise_code_helper_server \
  build-release/wise_code_repair_coordinator \
  project/config/wise_code_n100_k96_m4_a16_coefficients.json
```

The coordinator preloads the node catalog, coefficient artifact, all repair plans/SIMD tables, and channel objects before online timing. `total_seconds` starts immediately before placement CSV load and ends after atomic commit, excluding the separately reported `verify_seconds` audit read; `placement_lookup_seconds` contains placement file load, validation, and failed-node query only. `helper_server_processes` and `distinct_server_endpoints` are equal in the Phase 3A one-process-per-endpoint orchestration, but both are inferred from distinct placement/node-catalog endpoints rather than remote PID attestation.

Phase 3A removes object, memory, and file sharing between coordinator and helpers, but it is not a real multi-node benchmark: all processes still share one host, kernel, loopback stack, and page cache. Read/write bandwidth fields are coordinator-side application-payload pacing; audit verification bytes are reported separately and are not mixed into repair payload traffic.


## RP pipeline transport

The multiprocess baseline now offers `--transport-mode direct|pipeline`; `direct` remains the default and preserves the Phase 3A coordinator-gather behavior. The pipeline mode implements Repair Pipelining (RP) as described in WiseCode OSDI26 section 6.2. Only healthy chunks with the same unfolded template position `(s,x)` as the lost chunk are relay nodes. For loss 0 the ordered relays are chunks 8, 16, ..., 96; for loss 4 they are chunks 12, 20, ..., 92. The replacement target is the final participant. Non-sibling helpers never become relays.

Each canonical helper-subchunk input is assigned exactly once using deterministic least-loaded assignment across sibling relays and the target. The owner reads that input once per slice and fans it out in memory to every nonzero output coefficient. A pipeline wave is a 32 KiB slice at the same offset in all 16 subchunks, so its accumulator is 16 times the slice size. Every participant XOR-adds its assigned partial result to the incoming accumulator and forwards it server-to-server. The target writes all 16 output slices into an attempt-specific staging file. Duplicate waves are content-identical and idempotent; finalization requires every wave and atomically publishes data plus attempt provenance.

Helper data remains the exact repair plan: 540 MiB for loss residues 0--3 and 528 MiB for residues 4--7 with 16 MiB chunks. RP does not reduce repair traffic. It redistributes computation and enables overlap. The chain additionally carries one full recovered chunk across each logical hop; CSV reports logical chain bytes separately from cross-endpoint application payload. The coordinator carries no repair data-plane bytes in pipeline mode; its full replacement read is a separately labeled audit operation.

Pipeline helper servers require `--artifact` and `--node-catalog` so every hop independently reconstructs and validates the immutable coefficients, sibling-only route, owner assignment, and FNV-1a plan digest. The first version uses unary gRPC for control, batched source reads, and each wave. It intentionally does not reuse the MLRC raw TCP listener.

The default multiprocess demo now launches 101 independent helper-server OS processes and endpoints: one process owns each stripe node 0--99, and process 100 owns replacement node 100. Thus the lost-0 relay chunks 8, 16, ..., 96 occupy 12 distinct endpoints and every one of the 12 relay/target forwards crosses a process boundary. `--server-count 4` retains the coalesced topology only for the fast legacy integration test. The dedicated `wise_code_one_proxy_per_node_test` launches and validates all 101 processes.

Pipeline execution uses a bounded coordinator window (`--pipeline-window`, default 8) rather than waiting for each wave to traverse the complete chain. A fixed worker set issues at most that many head RPCs concurrently, producing the intended progression such as `hop0:w2, hop1:w1, hop2:w0`. A failed wave stops workers from taking new waves, waits for in-flight calls, and prevents finalization and placement commit. Target writes use non-overlapping `pwrite` ranges outside the attempt-state lock; bitmap and hash publication remain locked.

Each logical-node process owns independent aggregate ingress and egress queues configured by `--network-ingress-bandwidth-kbit` and `--network-egress-bandwidth-kbit`. Before payload transfer, the sender reserves its egress queue and calls the receiver's idempotent `ReserveIngress` RPC. Both reservations return absolute system-clock deadlines; the sender sleeps once until their maximum and then performs the data RPC. This avoids serial egress-plus-ingress sleeping while modeling independent full-duplex node limits on one host. Reservation IDs include attempt, wave, hop/source, and transfer kind, so retries return the original deadline without charging quota twice. Reservations consume attempted quota even if the subsequent data RPC fails. This system-clock reservation protocol is a deterministic single-host model; a real multi-host deployment should use synchronized clocks or transport-level shaping.

Pipeline raw helper replies reserve source egress and participant ingress. Relay accumulators reserve current-relay egress and next-relay ingress. Direct helper replies use the same source-node egress and replacement-node-100 ingress queues, so direct no longer relies on a coordinator-wide aggregate limiter. Direct still computes in the coordinator after transport rather than inside the replacement proxy; CSV and documentation treat this as a remaining architectural limitation rather than a fully equivalent direct data plane. Both modes report `bandwidth_model=per_node_full_duplex_ingress_egress`.

The persistent performance engine is selected with `--pipeline-engine stream` and is now the default; `--pipeline-engine unary` retains the auditable per-wave RPC implementation. Stream preparation fetches every participant-owned helper chunk once at full subchunk size and caches canonical input buffers, reducing source data RPCs to 98 remote helper nodes for lost 0 while preserving exactly 540 MiB of storage reads. After the readiness barrier, each adjacent participant pair keeps one client-streaming RPC open for the attempt, for 12 chain streams total. The 32 waves therefore produce 384 logical forwarded frames without reopening data RPCs. Every relay has an explicit reader thread and bounded queue (`--pipeline-stream-queue-depth`, default 8), followed by a single compute/sender loop; queue backpressure bounds memory and permits upstream receive to overlap local GF work and downstream sends. Relay caches are released after audit and before placement commit.

On the measured loopback host, the final 16 MiB stream run with 101 processes, 32 KiB slices, queue/window 8, and 2 Gb/s per-node ingress/egress took 1.107 seconds to prefetch and 0.663 seconds for the persistent chain, with 2.133 seconds total. It used 98 source RPCs, 12 persistent chain streams, 384 frames, and reached queue depth 8; the digest remained `022e7af76fdd0383`. The unlimited run took 0.727 seconds to prefetch, 0.602 seconds to stream, and 1.619 seconds total. The prior unary window-8 run took 3.355 seconds in pipeline and 3.533 seconds total, so persistent streaming reduced total time by about 40%. Direct under the same per-node reservation model took 2.196 seconds to gather, 0.322 seconds to compute, and 3.390 seconds total, though its compute location remains the coordinator limitation noted above. Captured stream files are `/tmp/wise_code_pipeline_stream_101nodes.csv` and `/tmp/wise_code_pipeline_stream_101nodes_unlimited.csv`; unary and direct references remain `/tmp/wise_code_pipeline_101nodes_parallel.csv` and `/tmp/wise_code_direct_101nodes_2g.csv`.

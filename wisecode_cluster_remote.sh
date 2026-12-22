#!/usr/bin/env bash
# Orchestrate a configuration-selected WiseCode repair experiment.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
ACTION="${1:-}"
CONFIG="${WISECODE_CONFIG:-$ROOT/project/config/wisecode_cluster.ini}"
STATE="${WISECODE_STATE:-$ROOT/wisecode-runtime}"
BUILD="${WISECODE_BUILD:-$ROOT/build-release}"
PARALLEL="${PARALLEL:-8}"
STARTUP_TIMEOUT="${STARTUP_TIMEOUT:-120}"
GENERATOR="$ROOT/project/config/generate_wisecode_cluster.py"
FORMATTER="$ROOT/project/config/format_wisecode_result.py"

ini() {
  python3 - "$CONFIG" "$1" "$2" <<'PY'
import configparser, sys
c=configparser.ConfigParser()
if not c.read(sys.argv[1]): raise SystemExit("cannot read config: "+sys.argv[1])
print(c.get(sys.argv[2],sys.argv[3],fallback=""))
PY
}

NODE_COUNT="$(ini topology storage_node_num)"
LOGICAL_BYTES="$(ini wisecode logical_chunk_bytes)"
ARTIFACT_NAME="$(ini wisecode coefficient_artifact)"
if [ -z "$ARTIFACT_NAME" ]; then
  if [ "$NODE_COUNT" = 106 ]; then ARTIFACT_NAME=wise_code_n106_k96_m10_a100_coefficients.json; else ARTIFACT_NAME=wise_code_n100_k96_m4_a16_coefficients.json; fi
fi
ARTIFACT_SOURCE="$ROOT/project/config/$ARTIFACT_NAME"

usage() {
  cat <<'EOF'
Usage: ./wisecode_cluster_remote.sh ACTION [arguments]
  validate                     Validate topology and local prerequisites
  generate [FAILED_NODE]       Generate node catalog and staged stripe (default failed node from INI)
  deploy                       Deploy binaries and immutable configuration
  distribute                   Copy each staged chunk to its physical storage node
  start                        Distribute active placement and start all helpers
  status                       Check helper process, ready file, and TCP port
  mesh-check                   Verify the full helper-to-helper TCP mesh
  repair direct|pipeline [N]   Run one repair for failed node N
  throughput MODE [N] [W] [I]  Benchmark end-to-end cluster decode
  codec-throughput [N] [W] [I] [KERNEL]
                               Benchmark pure encode/decode on the client host
  encode-throughput [I] [SYNC] Benchmark online encode plus 100-node RPC/disk ingest
  reset [N]                    Stop, restore initial placement N, remove replacement, restart
  collect [DESTINATION]        Collect helper logs and placement/results
  stop                         Stop WiseCode helpers only; preserve all data

Environment:
  WISECODE_CONFIG, WISECODE_STATE, WISECODE_BUILD, PARALLEL, STARTUP_TIMEOUT
  WISECODE_DIRECT_KERNEL=simd (direct repair)
  WISECODE_CODEC_HOST (pure codec host; defaults to topology.client_ip)
EOF
}

[ -f "$CONFIG" ] || { echo "Config not found: $CONFIG" >&2; exit 2; }
[ -x "$GENERATOR" ] || { echo "Generator not executable: $GENERATOR" >&2; exit 2; }
SSH_USER="$(ini ssh user)"; SSH_USER="${SSH_USER:-root}"
SSH_PORT="$(ini ssh port)"; SSH_PORT="${SSH_PORT:-22}"
REMOTE_ROOT="$(ini ssh remote_root)"; REMOTE_ROOT="${REMOTE_ROOT:-/opt/hlrc}"
COORD_IP="$(ini topology coordinator_ip)"
CLIENT_IP="$(ini topology client_ip)"
HELPER_PORT="$(ini wisecode helper_port)"
CHUNK_BYTES="$(ini wisecode chunk_bytes)"
REPLACEMENT="$(ini wisecode replacement_node_id)"
TARGET_MODE="$(ini wisecode target_mode)"; TARGET_MODE="${TARGET_MODE:-spare}"
DEFAULT_FAILED="$(ini wisecode failed_node_id)"
SLICE_BYTES="$(ini wisecode pipeline_slice_bytes)"
PIPELINE_WINDOW="$(ini wisecode pipeline_window)"
QUEUE_DEPTH="$(ini wisecode pipeline_queue_depth)"
PREFETCH_WORKERS="$(ini wisecode pipeline_prefetch_workers)"; PREFETCH_WORKERS="${PREFETCH_WORKERS:-8}"
NETWORK_RATE="$(ini wisecode network_bandwidth_kbit)"
READ_RATE="$(ini wisecode storage_read_bandwidth_kbit)"
WRITE_RATE="$(ini wisecode storage_write_bandwidth_kbit)"
DEADLINE="$(ini wisecode rpc_deadline_ms)"
RPC_WORKERS="$(ini wisecode rpc_workers)"; RPC_WORKERS="${RPC_WORKERS:-16}"
COMPUTE_WORKERS="$(ini wisecode compute_workers)"; COMPUTE_WORKERS="${COMPUTE_WORKERS:-16}"
SSH_CONTROL_PATH="/tmp/wisecode-ssh-%C"
SSH=(ssh -p "$SSH_PORT" -o BatchMode=yes -o ConnectTimeout=8 -o ConnectionAttempts=3 -o StrictHostKeyChecking=accept-new -o ControlMaster=auto -o ControlPersist=120 -o "ControlPath=$SSH_CONTROL_PATH")
RSYNC_SSH="ssh -p $SSH_PORT -o BatchMode=yes -o ConnectTimeout=8 -o ConnectionAttempts=3 -o StrictHostKeyChecking=accept-new -o ControlMaster=auto -o ControlPersist=120 -o ControlPath=$SSH_CONTROL_PATH"
REMOTE_CONFIG="$REMOTE_ROOT/wisecode/config"
REMOTE_STORAGE="$REMOTE_ROOT/wisecode/storage"
REMOTE_RESULTS="$REMOTE_ROOT/wisecode/results"
REMOTE_LOG="$REMOTE_ROOT/wisecode/log"
REMOTE_BIN="$REMOTE_ROOT/wisecode/bin"
REMOTE_LIB="$REMOTE_ROOT/wisecode/lib"
LOCAL_RUNTIME_LIB="$STATE/runtime-lib"

mapfile -t STORAGE_IPS < <(python3 - "$CONFIG" <<'PY'
import configparser, pathlib, sys
c=configparser.ConfigParser(); c.read(sys.argv[1])
p=pathlib.Path(c.get('topology','storage_hosts_file'))
if not p.is_absolute(): p=pathlib.Path(sys.argv[1]).resolve().parent/p
for line in p.read_text().splitlines():
    value=line.split('#',1)[0].strip()
    if value: print(value)
PY
)
if [ "$TARGET_MODE" = in-place ]; then ALL_DATA_HOSTS=("${STORAGE_IPS[@]}"); else ALL_DATA_HOSTS=("${STORAGE_IPS[@]}" "$CLIENT_IP"); fi

remote_once() { local host="$1"; shift; "${SSH[@]}" "$SSH_USER@$host" "$@"; }
remote() {
  local host="$1" status attempt; shift
  for attempt in 1 2 3 4 5 6 7 8 9 10; do
    if remote_once "$host" "$@"; then return 0; else status=$?; fi
    [ "$status" -eq 255 ] || return "$status"
    [ "$attempt" -lt 10 ] || break
    echo "SSH transport failed for $host (attempt $attempt/10); retrying..." >&2
    sleep "$((attempt < 5 ? attempt : 5))"
  done
  return "$status"
}
rsync_retry() {
  local status attempt
  for attempt in 1 2 3 4 5 6 7 8 9 10; do
    if rsync "$@"; then return 0; else status=$?; fi
    case "$status" in 12|255) ;; *) return "$status" ;; esac
    [ "$attempt" -lt 10 ] || break
    echo "rsync transport failed (attempt $attempt/10); retrying..." >&2
    sleep "$((attempt < 5 ? attempt : 5))"
  done
  return "$status"
}
parallel_items() {
  local fn="$1"; shift
  local -a pids=(); local status=0 pid item
  for item in "$@"; do
    "$fn" "$item" & pids+=("$!")
    if [ "${#pids[@]}" -ge "$PARALLEL" ]; then
      pid="${pids[0]}"; pids=("${pids[@]:1}")
      wait "$pid" || status=1
    fi
  done
  for pid in "${pids[@]}"; do wait "$pid" || status=1; done
  return "$status"
}
require_generated() {
  [ -f "$STATE/config/wisecode_nodes.csv" ] && [ -f "$STATE/config/placement.initial.csv" ] || {
    echo "Generated state is missing; run '$0 generate' first" >&2; exit 2;
  }
}
require_binary() {
  local name="$1"
  [ -x "$BUILD/$name" ] || { echo "Missing binary: $BUILD/$name" >&2; exit 2; }
}
validate_local() {
  [[ "$STARTUP_TIMEOUT" =~ ^[1-9][0-9]*$ ]] || { echo "STARTUP_TIMEOUT must be a positive integer" >&2; return 1; }
  python3 "$GENERATOR" generate --config "$CONFIG" --output "$STATE/.validate" >/dev/null
  rm -rf "$STATE/.validate"
  [ "$NETWORK_RATE" = 0 ] || echo "WARNING: multi-host application limiter is enabled ($NETWORK_RATE kbit/s); synchronized clocks are required." >&2
  command -v rsync >/dev/null || { echo "rsync is required" >&2; return 1; }
  command -v ssh >/dev/null || { echo "ssh is required" >&2; return 1; }
}
ssh_check() { remote "$1" true; }
port_check() { local host="$1"; timeout 3 bash -c "</dev/tcp/$host/$HELPER_PORT"; }
wait_node() {
  local spec="$1" node host
  node="${spec%%:*}"
  host="${spec#*:}"
  if remote "$host" "deadline=\$((SECONDS+$STARTUP_TIMEOUT)); while [ \$SECONDS -lt \$deadline ]; do if test -f '/tmp/wisecode-ready-$node' && pgrep -f '^$REMOTE_BIN/wise_code_helper_server( |\$)' >/dev/null && timeout 1 bash -c '</dev/tcp/$host/$HELPER_PORT' 2>/dev/null; then exit 0; fi; sleep 1; done; echo 'Helper startup timeout: node=$node host=$host port=$HELPER_PORT' >&2; tail -n 40 '$REMOTE_LOG/helper-$node.log' >&2 2>/dev/null || true; exit 1"; then
    return 0
  fi
  return 1
}

make_initial_placement() {
  local failed="$1"
  python3 "$GENERATOR" set-failed \
    --source "$STATE/config/placement.base.csv" \
    --destination "$STATE/config/placement.initial.csv" \
    --failed-node "$failed" --node-count "$NODE_COUNT"
  cp "$STATE/config/placement.initial.csv" "$STATE/config/placement.active.csv"
}

prepare_runtime_libs() {
  local binary="${1:-$BUILD/wise_code_helper_server}"
  rm -rf "$LOCAL_RUNTIME_LIB"
  mkdir -p "$LOCAL_RUNTIME_LIB"
  local library
  while IFS= read -r library; do
    [ -f "$library" ] || continue
    cp -L "$library" "$LOCAL_RUNTIME_LIB/$(basename "$library")"
  done < <(ldd "$binary" | awk '/=> \/.*\// {print $3}')
}

deploy_host() {
  local host="$1"
  remote "$host" "mkdir -p '$REMOTE_BIN' '$REMOTE_LIB' '$REMOTE_CONFIG' '$REMOTE_STORAGE' '$REMOTE_RESULTS' '$REMOTE_LOG'"
  rsync_retry -a -e "$RSYNC_SSH" "$BUILD/wise_code_helper_server" "$SSH_USER@$host:$REMOTE_BIN/"
  if [ "$TARGET_MODE" = in-place ] || [ "$host" = "$CLIENT_IP" ]; then
    rsync_retry -a -e "$RSYNC_SSH" "$BUILD/wise_code_repair_coordinator" "$SSH_USER@$host:$REMOTE_BIN/"
  fi
  if [ "$host" = "$CLIENT_IP" ]; then
    rsync_retry -a -e "$RSYNC_SSH" "$BUILD/wise_code_cluster_encode_benchmark" "$SSH_USER@$host:$REMOTE_BIN/"
  fi
  rsync_retry -a --delete -e "$RSYNC_SSH" "$LOCAL_RUNTIME_LIB/" "$SSH_USER@$host:$REMOTE_LIB/"
  rsync_retry -a -e "$RSYNC_SSH" \
    "$STATE/config/wisecode_nodes.csv" "$STATE/config/wisecode_cluster.ini" "$STATE/config/$ARTIFACT_NAME" \
    "$SSH_USER@$host:$REMOTE_CONFIG/"
  remote "$host" "LD_LIBRARY_PATH='$REMOTE_LIB' ldd '$REMOTE_BIN/wise_code_helper_server' | (! grep -q 'not found')"
  if [ "$TARGET_MODE" = in-place ] || [ "$host" = "$CLIENT_IP" ]; then
    remote "$host" "LD_LIBRARY_PATH='$REMOTE_LIB' ldd '$REMOTE_BIN/wise_code_repair_coordinator' | (! grep -q 'not found')"
  fi
}

deploy_encode_client() {
  remote "$CLIENT_IP" "mkdir -p '$REMOTE_BIN' '$REMOTE_LIB' '$REMOTE_CONFIG' '$REMOTE_RESULTS'"
  rsync_retry -a -e "$RSYNC_SSH" "$BUILD/wise_code_cluster_encode_benchmark" "$SSH_USER@$CLIENT_IP:$REMOTE_BIN/"
  rsync_retry -a --delete -e "$RSYNC_SSH" "$LOCAL_RUNTIME_LIB/" "$SSH_USER@$CLIENT_IP:$REMOTE_LIB/"
  rsync_retry -a -e "$RSYNC_SSH" \
    "$STATE/config/wisecode_nodes.csv" "$STATE/config/wisecode_cluster.ini" "$STATE/config/$ARTIFACT_NAME" \
    "$SSH_USER@$CLIENT_IP:$REMOTE_CONFIG/"
  remote "$CLIENT_IP" "LD_LIBRARY_PATH='$REMOTE_LIB' ldd '$REMOTE_BIN/wise_code_cluster_encode_benchmark' | (! grep -q 'not found')"
}

distribute_node() {
  local spec="$1" node host
  node="${spec%%:*}"
  host="${spec#*:}"
  local source="$STATE/staging/$(printf 'node_%03d' "$node")"
  [ -d "$source" ] || { echo "Missing staged node directory: $source" >&2; return 1; }
  remote "$host" "mkdir -p '$REMOTE_STORAGE/$(printf 'node_%03d' "$node")'"
  rsync_retry -a --delete -e "$RSYNC_SSH" "$source/" "$SSH_USER@$host:$REMOTE_STORAGE/$(printf 'node_%03d' "$node")/"
}

deploy_placement_host() {
  local host="$1"
  rsync_retry -a -e "$RSYNC_SSH" "$STATE/config/placement.active.csv" "$SSH_USER@$host:$REMOTE_CONFIG/placement.active.csv"
}

start_node() {
  local spec="$1" node host replacement=4294967295
  node="${spec%%:*}"
  host="${spec#*:}"
  if [ "$TARGET_MODE" = in-place ]; then
    [ "$node" = "$ACTIVE_FAILED" ] && replacement="$ACTIVE_FAILED"
  else
    [ "$node" = "$REPLACEMENT" ] && replacement="$REPLACEMENT"
  fi
  remote "$host" "pkill -f '^$REMOTE_BIN/wise_code_helper_server( |$)' 2>/dev/null || true; rm -f '/tmp/wisecode-ready-$node'; nohup env LD_LIBRARY_PATH='$REMOTE_LIB' '$REMOTE_BIN/wise_code_helper_server' --listen-address '$host:$HELPER_PORT' --advertise-host '$host' --artifact '$REMOTE_CONFIG/$ARTIFACT_NAME' --node-catalog '$REMOTE_CONFIG/wisecode_nodes.csv' --placement '$REMOTE_CONFIG/placement.active.csv' --storage-root '$REMOTE_STORAGE' --node-ids '$node' --failed-nodes '$ACTIVE_FAILED' --replacement-node '$replacement' --target-mode '$TARGET_MODE' --logical-chunk-bytes '$LOGICAL_BYTES' --chunk-bytes '$CHUNK_BYTES' --read-bandwidth-kbit '$READ_RATE' --write-bandwidth-kbit '$WRITE_RATE' --network-egress-bandwidth-kbit '$NETWORK_RATE' --network-ingress-bandwidth-kbit '$NETWORK_RATE' --pipeline-stream-queue-depth '$QUEUE_DEPTH' --pipeline-prefetch-workers '$PREFETCH_WORKERS' --ready-file '/tmp/wisecode-ready-$node' </dev/null >'$REMOTE_LOG/helper-$node.log' 2>&1 & echo \$! >'$REMOTE_LOG/helper-$node.pid'"
}

stop_host() { remote "$1" "pkill -f '^$REMOTE_BIN/wise_code_helper_server( |$)' 2>/dev/null || true; rm -f /tmp/wisecode-ready-*"; }
status_node() {
  local spec="$1" node host process ready tcp
  node="${spec%%:*}"
  host="${spec#*:}"
  process="$(remote "$host" "pgrep -fc '^$REMOTE_BIN/wise_code_helper_server( |$)' || true")"
  ready="$(remote "$host" "test -f '/tmp/wisecode-ready-$node' && echo yes || echo no")"
  tcp="$(remote "$host" "timeout 1 bash -c '</dev/tcp/$host/$HELPER_PORT' 2>/dev/null && echo yes || echo no")"
  printf 'node=%s host=%s process=%s ready=%s tcp=%s\n' "$node" "$host" "$process" "$ready" "$tcp"
  [ "$process" = 1 ] && [ "$ready" = yes ] && [ "$tcp" = yes ]
}

mesh_from_host() {
  local source="$1" targets="" host
  for host in "${ALL_DATA_HOSTS[@]}"; do targets+=" $host"; done
  remote "$source" "failed=0; for host in $targets; do timeout 3 bash -c '</dev/tcp/'\"\$host\"'/$HELPER_PORT' 2>/dev/null || { echo '$source -> '\"\$host\"':$HELPER_PORT failed'; failed=1; }; done; exit \$failed"
}

collect_host() {
  local host="$1" destination="$COLLECT_DEST/$host"
  mkdir -p "$destination"
  rsync_retry -a -e "$RSYNC_SSH" "$SSH_USER@$host:$REMOTE_LOG/" "$destination/" || true
}

case "$ACTION" in
  validate)
    validate_local
    echo "Topology valid. Checking SSH on ${#ALL_DATA_HOSTS[@]} data-plane hosts..."
    parallel_items ssh_check "${ALL_DATA_HOSTS[@]}"
    echo "Validation passed: storage=$NODE_COUNT target_mode=$TARGET_MODE coordinator=$COORD_IP endpoints=${#ALL_DATA_HOSTS[@]}"
    ;;
  generate)
    validate_local
    FAILED="${2:-$DEFAULT_FAILED}"
    [[ "$FAILED" =~ ^[0-9]+$ ]] && [ "$FAILED" -lt "$NODE_COUNT" ] || { echo "failed node must be in configured node range" >&2; exit 2; }
    require_binary wise_code_multiprocess_dataset
    rm -rf "$STATE/staging"
    mkdir -p "$STATE/config" "$STATE/results" "$STATE/staging"
    python3 "$GENERATOR" generate --config "$CONFIG" --output "$STATE/config-generated"
    cp "$STATE/config-generated/wisecode_nodes.csv" "$STATE/config/wisecode_nodes.csv"
    cp "$STATE/config-generated/wisecode_cluster.ini" "$STATE/config/wisecode_cluster.ini"
    rm -rf "$STATE/config-generated"
    cp "$ARTIFACT_SOURCE" "$STATE/config/$ARTIFACT_NAME"
    ROOTS="$STATE/config/wisecode_staging_roots.csv"
    { echo 'node_id,storage_root'; for node in $(seq 0 $((NODE_COUNT-1))); do echo "$node,$STATE/staging"; done; [ "$TARGET_MODE" = spare ] && echo "$REPLACEMENT,$STATE/staging"; } >"$ROOTS"
    "$BUILD/wise_code_multiprocess_dataset" --artifact "$STATE/config/$ARTIFACT_NAME" --node-catalog "$STATE/config/wisecode_nodes.csv" --storage-roots "$ROOTS" --placement "$STATE/config/placement.base.csv" --logical-chunk-bytes "$LOGICAL_BYTES" --chunk-bytes "$CHUNK_BYTES" --lost-node "$FAILED"
    make_initial_placement "$FAILED"
    sha256sum "$STATE/config/wisecode_nodes.csv" "$STATE/config/placement.initial.csv" "$STATE/config/$ARTIFACT_NAME" >"$STATE/config/MANIFEST.sha256"
    echo "Generated one stripe in $STATE/staging (failed node $FAILED)."
    ;;
  deploy)
    validate_local; require_generated; require_binary wise_code_helper_server; require_binary wise_code_repair_coordinator; require_binary wise_code_cluster_encode_benchmark
    prepare_runtime_libs
    echo "Deploy helper runtime and bundled libraries to ${#ALL_DATA_HOSTS[@]} data-plane hosts..."
    parallel_items deploy_host "${ALL_DATA_HOSTS[@]}"
    deploy_encode_client
    if [ "$TARGET_MODE" = in-place ]; then echo "Deployment completed. Direct repair executes on the lost-chunk target; pipeline control uses the coordinator."; else echo "Deployment completed. Direct repair executes on the spare target; pipeline control uses the coordinator."; fi
    ;;
  distribute)
    validate_local; require_generated
    specs=(); for node in $(seq 0 $((NODE_COUNT-1))); do specs+=("$node:${STORAGE_IPS[$node]}"); done
    echo "Distribute $NODE_COUNT staged chunks to local disks..."
    parallel_items distribute_node "${specs[@]}"
    if [ "$TARGET_MODE" = spare ]; then remote "$CLIENT_IP" "mkdir -p '$REMOTE_STORAGE/$(printf 'node_%03d' "$REPLACEMENT")'"; fi
    echo "Data distribution completed."
    ;;
  start)
    validate_local; require_generated
    ACTIVE_FAILED="$(python3 - "$STATE/config/placement.active.csv" <<'PY'
import csv,sys
rows=[r for r in csv.DictReader(open(sys.argv[1])) if r['state']=='FAILED']
if len(rows)!=1: raise SystemExit('active placement must contain exactly one FAILED record')
print(rows[0]['chunk_index'])
PY
)"
    export ACTIVE_FAILED
    echo "Distribute active placement and start ${#ALL_DATA_HOSTS[@]} helpers..."
    parallel_items deploy_placement_host "${ALL_DATA_HOSTS[@]}"
    specs=(); for node in $(seq 0 $((NODE_COUNT-1))); do specs+=("$node:${STORAGE_IPS[$node]}"); done; [ "$TARGET_MODE" = spare ] && specs+=("$REPLACEMENT:$CLIENT_IP")
    parallel_items start_node "${specs[@]}"
    parallel_items wait_node "${specs[@]}"
    parallel_items status_node "${specs[@]}"
    echo "All ${#ALL_DATA_HOSTS[@]} WiseCode helpers are ready."
    ;;
  status)
    validate_local
    specs=(); for node in $(seq 0 $((NODE_COUNT-1))); do specs+=("$node:${STORAGE_IPS[$node]}"); done; [ "$TARGET_MODE" = spare ] && specs+=("$REPLACEMENT:$CLIENT_IP")
    parallel_items status_node "${specs[@]}"
    ;;
  mesh-check)
    validate_local
    echo "Checking ${#ALL_DATA_HOSTS[@]} x ${#ALL_DATA_HOSTS[@]} helper connectivity; this can take time on failures..."
    parallel_items mesh_from_host "${ALL_DATA_HOSTS[@]}"
    echo "Full data-plane mesh is reachable on TCP $HELPER_PORT."
    ;;
  repair)
    MODE="${2:-}"; FAILED="${3:-$DEFAULT_FAILED}"
    [[ "$MODE" = direct || "$MODE" = pipeline ]] || { echo "repair mode must be direct or pipeline" >&2; exit 2; }
    [[ "$FAILED" =~ ^[0-9]+$ ]] && [ "$FAILED" -lt "$NODE_COUNT" ] || { echo "failed node must be in configured node range" >&2; exit 2; }
    require_generated; require_binary wise_code_repair_coordinator
    TARGET_NODE="$REPLACEMENT"; TARGET_HOST="$CLIENT_IP"
    if [ "$TARGET_MODE" = in-place ]; then TARGET_NODE="$FAILED"; TARGET_HOST="${STORAGE_IPS[$FAILED]}"; fi
    stamp="$(date -u +%Y%m%dT%H%M%SZ)"; output="$STATE/results/${MODE}-lost${FAILED}-${stamp}.csv"
    mkdir -p "$STATE/results"
    if [ "$MODE" = direct ]; then
      KERNEL="${WISECODE_DIRECT_KERNEL:-simd}"
      case "$KERNEL" in simd) ;; *) echo "invalid direct kernel: $KERNEL (wisecode2 supports simd)" >&2; exit 2 ;; esac
      remote_output="$REMOTE_RESULTS/${MODE}-lost${FAILED}-${stamp}.csv"
      remote_once "$TARGET_HOST" "env LD_LIBRARY_PATH='$REMOTE_LIB' '$REMOTE_BIN/wise_code_repair_coordinator' --artifact '$REMOTE_CONFIG/$ARTIFACT_NAME' --placement '$REMOTE_CONFIG/placement.active.csv' --node-catalog '$REMOTE_CONFIG/wisecode_nodes.csv' --failed-node '$FAILED' --replacement-node '$TARGET_NODE' --target-mode '$TARGET_MODE' --logical-chunk-bytes '$LOGICAL_BYTES' --chunk-bytes '$CHUNK_BYTES' --transport-mode direct --pipeline-engine stream --pipeline-slice-bytes '$SLICE_BYTES' --pipeline-window '$PIPELINE_WINDOW' --rpc-workers '$RPC_WORKERS' --compute-kernel '$KERNEL' --compute-workers '$COMPUTE_WORKERS' --read-bandwidth-kbit 0 --write-bandwidth-kbit 0 --rpc-deadline-ms '$DEADLINE' --output '$remote_output'"
      rsync_retry -a -e "$RSYNC_SSH" "$SSH_USER@$TARGET_HOST:$remote_output" "$output"
      rsync_retry -a -e "$RSYNC_SSH" "$SSH_USER@$TARGET_HOST:$REMOTE_CONFIG/placement.active.csv" "$STATE/config/placement.active.csv"
    else
      "$BUILD/wise_code_repair_coordinator" --artifact "$STATE/config/$ARTIFACT_NAME" --placement "$STATE/config/placement.active.csv" --node-catalog "$STATE/config/wisecode_nodes.csv" --failed-node "$FAILED" --replacement-node "$TARGET_NODE" --target-mode "$TARGET_MODE" --logical-chunk-bytes "$LOGICAL_BYTES" --chunk-bytes "$CHUNK_BYTES" --transport-mode pipeline --pipeline-engine stream --pipeline-slice-bytes "$SLICE_BYTES" --pipeline-window "$PIPELINE_WINDOW" --rpc-workers "$RPC_WORKERS" --compute-kernel simd --compute-workers "$COMPUTE_WORKERS" --read-bandwidth-kbit 0 --write-bandwidth-kbit 0 --rpc-deadline-ms "$DEADLINE" --output "$output"
    fi
    cp "$STATE/config/placement.active.csv" "$STATE/results/placement-${MODE}-lost${FAILED}-${stamp}.csv"
    rsync_retry -a -e "$RSYNC_SSH" "$SSH_USER@$TARGET_HOST:$REMOTE_STORAGE/$(printf 'node_%03d' "$TARGET_NODE")/" "$STATE/results/replacement-${MODE}-lost${FAILED}-${stamp}/"
    echo "Repair completed: $output"
    python3 "$FORMATTER" "$output" "$FAILED" "$TARGET_MODE" "$NETWORK_RATE"
    ;;
  encode-throughput)
    ITERATIONS="${2:-5}"; SYNC_WRITE="${3:-false}"
    [[ "$ITERATIONS" =~ ^[1-9][0-9]*$ ]] || { echo "iterations must be a positive integer" >&2; exit 2; }
    case "$SYNC_WRITE" in true|false|1|0) ;; *) echo "sync must be true, false, 1, or 0" >&2; exit 2 ;; esac
    require_generated; require_binary wise_code_cluster_encode_benchmark
    stamp="$(date -u +%Y%m%dT%H%M%SZ)"; directory="$STATE/results/encode-throughput-$stamp"
    mkdir -p "$directory"
    for run in $(seq 1 "$ITERATIONS"); do
      stripe=0; remote_output="$REMOTE_RESULTS/encode-stripe${stripe}-${stamp}-sample${run}.csv"
      printf '[sample %s/%s] encode + write %s nodes ... ' "$run" "$ITERATIONS" "$NODE_COUNT"
      run_log="$directory/sample-$run.log"
      if ! remote_once "$CLIENT_IP" "env LD_LIBRARY_PATH='$REMOTE_LIB' '$REMOTE_BIN/wise_code_cluster_encode_benchmark' --artifact '$REMOTE_CONFIG/$ARTIFACT_NAME' --node-catalog '$REMOTE_CONFIG/wisecode_nodes.csv' --chunk-bytes '$CHUNK_BYTES' --stripe-id '$stripe' --compute-workers '$COMPUTE_WORKERS' --rpc-workers '$RPC_WORKERS' --rpc-deadline-ms '$DEADLINE' --sync-write '$SYNC_WRITE' --output '$remote_output'" >"$run_log" 2>&1; then
        echo "FAILED"; echo "Encode error (full log: $run_log):" >&2; tail -n 30 "$run_log" >&2; exit 1
      fi
      if ! rsync_retry -a -e "$RSYNC_SSH" "$SSH_USER@$CLIENT_IP:$remote_output" "$directory/sample-$run.csv" >>"$run_log" 2>&1; then
        echo "FAILED"; echo "Result collection error (full log: $run_log):" >&2; tail -n 30 "$run_log" >&2; exit 1
      fi
      python3 - "$directory/sample-$run.csv" <<'PYROW'
import csv, sys
row = next(csv.DictReader(open(sys.argv[1])))
print(f"OK GF-encode={float(row['encode_input_mib_per_second']):.2f}MiB/s "
      f"encode-time={float(row['encode_compute_seconds']):.3f}s "
      f"write={float(row['cluster_write_mib_per_second']):.2f}MiB/s "
      f"write-time={float(row['cluster_write_seconds']):.3f}s "
      f"end-to-end={float(row['end_to_end_input_mib_per_second']):.2f}MiB/s "
      f"total={float(row['total_seconds']):.3f}s")
PYROW
    done
    python3 "$ROOT/project/config/summarize_wisecode_cluster_encode.py" "$directory"
    ;;
  codec-throughput)
    CODEC_HOST="${WISECODE_CODEC_HOST:-$CLIENT_IP}"
    LOST="${2:-0}"; WARMUP="${3:-2}"; ITERATIONS="${4:-10}"; KERNEL="${5:-simd}"
    case "$KERNEL" in simd) ;; *) echo "invalid codec kernel: $KERNEL (wisecode2 supports simd)" >&2; exit 2 ;; esac
    [[ "$LOST" =~ ^[0-9]+$ ]] && [ "$LOST" -lt "$NODE_COUNT" ] || { echo "lost node must be in configured node range" >&2; exit 2; }
    [[ "$WARMUP" =~ ^[0-9]+$ ]] || { echo "warmup must be a non-negative integer" >&2; exit 2; }
    [[ "$ITERATIONS" =~ ^[1-9][0-9]*$ ]] || { echo "iterations must be a positive integer" >&2; exit 2; }
    require_binary wise_code_codec_benchmark
    prepare_runtime_libs "$BUILD/wise_code_codec_benchmark"
    stamp="$(date -u +%Y%m%dT%H%M%SZ)"
    output="$STATE/results/codec-throughput-client-${CODEC_HOST}-lost${LOST}-${KERNEL}-${stamp}.csv"
    remote_output="$REMOTE_RESULTS/codec-throughput-lost${LOST}-${KERNEL}-${stamp}.csv"
    mkdir -p "$STATE/results"
    remote "$CODEC_HOST" "mkdir -p '$REMOTE_BIN' '$REMOTE_LIB' '$REMOTE_CONFIG' '$REMOTE_RESULTS'"
    rsync_retry -a -e "$RSYNC_SSH" "$BUILD/wise_code_codec_benchmark" "$SSH_USER@$CODEC_HOST:$REMOTE_BIN/"
    rsync_retry -a --delete -e "$RSYNC_SSH" "$LOCAL_RUNTIME_LIB/" "$SSH_USER@$CODEC_HOST:$REMOTE_LIB/"
    rsync_retry -a -e "$RSYNC_SSH" "$ARTIFACT_SOURCE" "$SSH_USER@$CODEC_HOST:$REMOTE_CONFIG/"
    echo "Running pure WiseCode encode/decode on client host $CODEC_HOST..."
    remote_once "$CODEC_HOST" "env LD_LIBRARY_PATH='$REMOTE_LIB' '$REMOTE_BIN/wise_code_codec_benchmark' --artifact '$REMOTE_CONFIG/$ARTIFACT_NAME' --chunk-bytes '$CHUNK_BYTES' --lost '$LOST' --compute-kernel '$KERNEL' --compute-workers '$COMPUTE_WORKERS' --warmup '$WARMUP' --iterations '$ITERATIONS' --output '$remote_output'"
    rsync_retry -a -e "$RSYNC_SSH" "$SSH_USER@$CODEC_HOST:$remote_output" "$output"
    python3 "$ROOT/project/config/summarize_wisecode_codec.py" "$output" "$CODEC_HOST"
    ;;
  throughput)
    MODE="${2:-direct}"; FAILED="${3:-$DEFAULT_FAILED}"; WARMUP="${4:-1}"; ITERATIONS="${5:-5}"
    [[ "$MODE" = direct || "$MODE" = pipeline ]] || { echo "throughput mode must be direct or pipeline" >&2; exit 2; }
    [[ "$FAILED" =~ ^[0-9]+$ ]] && [ "$FAILED" -lt "$NODE_COUNT" ] || { echo "failed node must be in configured node range" >&2; exit 2; }
    [[ "$WARMUP" =~ ^[0-9]+$ ]] || { echo "warmup must be a non-negative integer" >&2; exit 2; }
    [[ "$ITERATIONS" =~ ^[1-9][0-9]*$ ]] || { echo "iterations must be a positive integer" >&2; exit 2; }
    require_generated; require_binary wise_code_repair_coordinator
    BENCHMARK_DIR="$STATE/results/throughput-${MODE}-lost${FAILED}-$(date -u +%Y%m%dT%H%M%SZ)"
    mkdir -p "$BENCHMARK_DIR"
    total_runs=$((WARMUP + ITERATIONS))
    for run in $(seq 1 "$total_runs"); do
      if [ "$run" -le "$WARMUP" ]; then phase=warmup; sample="$run"; else phase=sample; sample=$((run-WARMUP)); fi
      printf '[%s %s/%s] reset ... ' "$phase" "$sample" "$([ "$phase" = warmup ] && echo "$WARMUP" || echo "$ITERATIONS")"
      reset_log="$BENCHMARK_DIR/${phase}-${sample}-reset.log"
      if ! "$0" reset "$FAILED" >"$reset_log" 2>&1; then
        echo "FAILED"; echo "Reset error (full log: $reset_log):" >&2; tail -n 30 "$reset_log" >&2; exit 1
      fi
      printf 'repair ... '
      before="$(find "$STATE/results" -maxdepth 1 -type f -name "${MODE}-lost${FAILED}-*.csv" -printf '%T@ %p\n' 2>/dev/null | sort -n | tail -n 1 | cut -d' ' -f2-)"
      repair_log="$BENCHMARK_DIR/${phase}-${sample}-repair.log"
      repair_ok=false
      for repair_attempt in 1 2 3; do
        if "$0" repair "$MODE" "$FAILED" >"$repair_log" 2>&1; then repair_ok=true; break; fi
        if [ "$repair_attempt" -lt 3 ]; then
          brief_error="$(tail -n 1 "$repair_log")"
          printf 'retry %s/3 (%s) ... ' "$((repair_attempt+1))" "$brief_error"
          sleep "$repair_attempt"
        fi
      done
      if [ "$repair_ok" != true ]; then
        echo "FAILED"; echo "Repair error (full log: $repair_log):" >&2; tail -n 30 "$repair_log" >&2; exit 1
      fi
      result="$(find "$STATE/results" -maxdepth 1 -type f -name "${MODE}-lost${FAILED}-*.csv" -printf '%T@ %p\n' | sort -n | tail -n 1 | cut -d' ' -f2-)"
      [ -n "$result" ] && [ "$result" != "$before" ] || { echo "FAILED"; echo "repair result CSV was not created; see $repair_log" >&2; exit 1; }
      cp "$result" "$BENCHMARK_DIR/${phase}-${sample}.csv"
      python3 - "$result" <<'PYROW'
import csv, sys
row = next(csv.DictReader(open(sys.argv[1])))
total = float(row['total_seconds'])
logical = int(row['logical_chunk_bytes']) / 1048576 / total
if row.get('transport_mode') == 'direct':
    compute_seconds = float(row['compute_seconds'])
    compute_ms = compute_seconds * 1000
    decode_mib_s = int(row['encoded_chunk_bytes']) / 1048576 / compute_seconds
    print(f"OK GF-decode={decode_mib_s:.2f}MiB/s decode-time={compute_ms:.2f}ms total={total:.3f}s end-to-end={logical:.2f}MiB/s")
else:
    print(f"OK total={total:.3f}s throughput={logical:.2f}MiB/s pipeline={float(row['pipeline_seconds']):.3f}s")
PYROW
    done
    python3 "$ROOT/project/config/summarize_wisecode_throughput.py" "$BENCHMARK_DIR" "$MODE" "$FAILED"
    ;;
  reset)
    validate_local; require_generated; FAILED="${2:-$DEFAULT_FAILED}"
    [[ "$FAILED" =~ ^[0-9]+$ ]] && [ "$FAILED" -lt "$NODE_COUNT" ] || { echo "failed node must be in configured node range" >&2; exit 2; }
    parallel_items stop_host "${ALL_DATA_HOSTS[@]}"
    python3 "$GENERATOR" set-failed --source "$STATE/config/placement.base.csv" --destination "$STATE/config/placement.initial.csv" --failed-node "$FAILED" --node-count "$NODE_COUNT"
    cp "$STATE/config/placement.initial.csv" "$STATE/config/placement.active.csv"
    if [ "$TARGET_MODE" = in-place ]; then
      target_host="${STORAGE_IPS[$FAILED]}"
      remote "$target_host" "rm -f '$REMOTE_STORAGE/$(printf 'node_%03d' "$FAILED")/stripe_000000_chunk_$(printf '%03d' "$FAILED").bin' '$REMOTE_STORAGE/$(printf 'node_%03d' "$FAILED")/'*.attempt '$REMOTE_STORAGE/$(printf 'node_%03d' "$FAILED")/'*.pipeline.*"
    else
      remote "$CLIENT_IP" "rm -rf '$REMOTE_STORAGE/$(printf 'node_%03d' "$REPLACEMENT")'; mkdir -p '$REMOTE_STORAGE/$(printf 'node_%03d' "$REPLACEMENT")'"
    fi
    "$0" start
    ;;
  collect)
    validate_local; COLLECT_DEST="${2:-$STATE/collected/$(date -u +%Y%m%dT%H%M%SZ)}"; export COLLECT_DEST
    mkdir -p "$COLLECT_DEST"
    parallel_items collect_host "${ALL_DATA_HOSTS[@]}"
    cp -a "$STATE/config" "$STATE/results" "$COLLECT_DEST/"
    echo "Collected artifacts: $COLLECT_DEST"
    ;;
  stop)
    validate_local
    parallel_items stop_host "${ALL_DATA_HOSTS[@]}"
    echo "Stopped WiseCode helpers; storage and results were preserved."
    ;;
  *) usage; [ -n "$ACTION" ] && exit 2 || exit 0 ;;
esac

"""Verify the full-node repair benchmark source contract."""

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
benchmark = (ROOT / "run_cpp" / "repair_benchmark.cpp").read_text()
header = (ROOT / "include" / "client.h").read_text()
client = (ROOT / "src" / "client.cpp").read_text()

assert 'failure_type == "node"' in benchmark
assert "std::chrono::steady_clock::now()" in benchmark
assert re.search(
    r"client\.repair_boost_node\(\s*options\.failed_node, block_num, "
    r"recovery_time, &rpc_error,\s*options\.transport, "
    r"&effective_transport, options\.rp_slice_size",
    benchmark,
)
assert "mode=logical-overwrite" in benchmark
assert "--failed-node" in benchmark and "--expected-blocks" in benchmark
assert "node mode forbids --stripe-id" in benchmark
assert "node mode forbids --check-plan" in benchmark
assert "only valid in node mode" in benchmark
assert re.search(
    r"const int expected_blocks = options\.expected_blocks >= 0\s*"
    r"\? options\.expected_blocks\s*: config->RepairStripeCount;",
    benchmark,
)
assert re.search(
    r'expected_blocks_source\s*=\s*options\.expected_blocks >= 0\s*'
    r'\? "cli" : "config";',
    benchmark,
)
assert "block_num != expected_blocks" in benchmark
assert "measured_block_count" not in benchmark
assert "config->n != config->NodeNum" in benchmark
assert "explicit layout support is required" in benchmark
assert "options.failed_node >= config->NodeNum" in benchmark
assert "mean=" in benchmark and "median=" in benchmark and "p95=" in benchmark
assert (
    "round,failed_node,block_count,repair_concurrency,block_size_bytes,"
    in benchmark
)

node_body = re.search(
    r"int run_node_benchmark\(.*?\n\}\n\n\} // namespace", benchmark, re.S
)
assert node_body, "node benchmark function missing"
body = node_body.group(0)
assert re.search(r"config_path,\s*false\)", body)
assert ".list_stripes(" not in body
assert ".set(" not in body
assert "make_repair_plan(" not in body
assert re.search(r"for \(int iteration.*?if \(block_num != expected_blocks\)", body, re.S)

assert re.search(
    r"bool\s+repair_boost_node\(int node_id, int &block_num,\s*"
    r"double &recovery_time,\s*"
    r"std::string \*error = nullptr,.*?rp_slice_size = 0",
    header,
    re.S,
)
assert re.search(r"bool Client::repair_boost_node\(", client)
assert "block_num = reply.block_num();" in client
assert "recovery_time = reply.custom_recovery_time();" in client
assert re.search(
    r"if \(!status\.ok\(\)\).*?return false;.*?block_num = reply\.block_num\(\);"
    r".*?recovery_time = reply\.custom_recovery_time\(\);.*?return true;",
    client,
    re.S,
)
assert re.search(
    r"int Client::recovery_full_node\(int node_id\).*?"
    r"repair_boost_node\(node_id, block_num, recovery_time\) \? block_num : 0;",
    client,
    re.S,
)

print("Full-node repair benchmark source verification passed")

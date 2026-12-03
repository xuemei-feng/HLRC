#!/usr/bin/env python3
import pathlib
import re
import sys


def function_body(source: str, signature: str) -> str:
    start = source.find(signature)
    if start < 0:
        raise AssertionError(f"missing function: {signature}")
    brace = source.find("{", start)
    if brace < 0:
        raise AssertionError(f"missing function body: {signature}")
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1:index]
    raise AssertionError(f"unterminated function body: {signature}")


def main() -> None:
    source_path = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else (
        pathlib.Path(__file__).parents[1] / "src" / "coordinator.cpp"
    )
    body = function_body(source_path.read_text(), "CoordinatorImpl::fullNodeRecovery")

    assert "build_node_repair_plan" in body
    assert "m_sys_config->RepairConcurrency" in body
    assert re.search(r"std::min\s*\([^;]*RepairConcurrency[^;]*plan\.tasks\.size\(\)", body, re.S)
    assert re.search(r"std::atomic\s*<\s*size_t\s*>", body)
    assert re.search(r"std::atomic\s*<\s*bool\s*>", body)
    assert "fetch_add" in body
    assert re.search(r"stop\.(?:load|store)\s*\(", body)
    assert re.search(r"workers\.reserve\s*\([^)]*(?:thread_count|concurrency)", body)
    assert re.search(r"worker_index\s*<\s*(?:thread_count|concurrency)", body)
    assert "workers.emplace_back" in body
    assert re.search(r"\.join\s*\(\s*\)", body)
    assert "plan.tasks.size()" in body and "response->set_block_num" in body

    assert "task.worker_node_id != task.failed_node_id" in body
    assert "m_node_table.find(task.failed_node_id)" in body
    assert "m_node_table.find(task.worker_node_id)" in body
    assert "destination_endpoint" in body
    assert "m_proxy_ptrs.find(destination_endpoint)" in body
    assert "set_replaced_node_ip(target_it->second.proxy_ip)" in body
    assert "set_replaced_node_port(target_it->second.proxy_port)" in body
    assert "proxy_it->second->recovery" in body
    assert "recovery_one_block(" not in body
    assert re.search(r"if\s*\(has_failure\).*?return first_failure", body, re.S)
    assert body.find("return first_failure") < body.find("full node recovery succeeded")
    print("coordinator full-node RepairBoost source verification passed")


if __name__ == "__main__":
    main()

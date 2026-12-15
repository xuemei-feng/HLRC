#!/usr/bin/env python3
import argparse
import configparser
import csv
import ipaddress
import pathlib
import shutil
import sys


def fail(message):
    raise SystemExit(f"generate_wisecode_cluster: {message}")


def read_config(path):
    parser = configparser.ConfigParser()
    if not parser.read(path):
        fail(f"cannot read config: {path}")
    if parser.get("topology", "mode", fallback="") != "distributed":
        fail("topology.mode must be distributed")
    return parser


def positive_int(parser, section, key, maximum=None, allow_zero=False):
    try:
        value = parser.getint(section, key)
    except (ValueError, configparser.Error) as error:
        fail(f"invalid {section}.{key}: {error}")
    if value < (0 if allow_zero else 1) or (maximum is not None and value > maximum):
        fail(f"invalid {section}.{key}: {value}")
    return value


def read_hosts(path):
    hosts = []
    for raw in path.read_text().splitlines():
        value = raw.split("#", 1)[0].strip()
        if not value:
            continue
        try:
            address = str(ipaddress.ip_address(value))
        except ValueError:
            fail(f"invalid storage IPv4 address: {value}")
        if ":" in address:
            fail(f"IPv6 is not supported for helper endpoints: {value}")
        hosts.append(address)
    return hosts


def validate(parser, config_path):
    expected = positive_int(parser, "topology", "storage_node_num")
    if expected not in (100, 106):
        fail("WiseCode requires topology.storage_node_num = 100 or 106")
    hosts_path = pathlib.Path(parser.get("topology", "storage_hosts_file"))
    if not hosts_path.is_absolute():
        hosts_path = config_path.parent / hosts_path
    if not hosts_path.is_file():
        fail(f"storage hosts file not found: {hosts_path}")
    hosts = read_hosts(hosts_path)
    if len(hosts) != expected:
        fail(f"storage host count is {len(hosts)}, expected {expected}")
    duplicates = sorted({host for host in hosts if hosts.count(host) > 1})
    if duplicates:
        fail("duplicate storage hosts: " + ", ".join(duplicates))
    client = str(ipaddress.ip_address(parser.get("topology", "client_ip")))
    if client in hosts:
        fail("client/replacement host must not occur in storage hosts")
    coordinator = parser.get("topology", "coordinator_ip", fallback="local")
    if coordinator != "local":
        coordinator = str(ipaddress.ip_address(coordinator))
        if coordinator == client or coordinator in hosts:
            fail("coordinator must be distinct from client and storage hosts")
    port = positive_int(parser, "wisecode", "helper_port", 65535)
    chunk = positive_int(parser, "wisecode", "chunk_bytes")
    alpha = 16 if expected == 100 else 100
    logical = positive_int(parser, "wisecode", "logical_chunk_bytes")
    encoded = ((logical + alpha * 2 - 1) // (alpha * 2)) * (alpha * 2)
    if chunk != encoded:
        fail(f"wisecode.chunk_bytes must equal round_up(logical_chunk_bytes, {alpha * 2}) = {encoded}")
    target_mode = parser.get("wisecode", "target_mode", fallback="spare")
    if target_mode not in {"spare", "in-place"}:
        fail("wisecode.target_mode must be spare or in-place")
    replacement = positive_int(parser, "wisecode", "replacement_node_id", allow_zero=True)
    if target_mode == "spare" and replacement != expected:
        fail(f"spare mode requires wisecode.replacement_node_id = {expected}")
    failed = positive_int(parser, "wisecode", "failed_node_id", expected - 1, allow_zero=True)
    return hosts, client, port, chunk, failed, target_mode, expected


def generate(config_path, output):
    parser = read_config(config_path)
    hosts, client, port, _, _, target_mode, node_count = validate(parser, config_path)
    output.mkdir(parents=True, exist_ok=True)
    nodes = output / "wisecode_nodes.csv"
    roots = output / "wisecode_staging_roots.csv"
    staging = output / "staging"
    staging.mkdir(exist_ok=True)
    with nodes.open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(["node_id", "host", "port"])
        for node_id, host in enumerate(hosts):
            writer.writerow([node_id, host, port])
        if target_mode == "spare":
            writer.writerow([node_count, client, port])
    with roots.open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(["node_id", "storage_root"])
        for node_id in range(node_count + 1 if target_mode == "spare" else node_count):
            writer.writerow([node_id, staging])
    shutil.copyfile(config_path, output / "wisecode_cluster.ini")
    endpoints = node_count + 1 if target_mode == "spare" else node_count
    print(f"generated={output} storage_nodes={node_count} endpoints={endpoints} target_mode={target_mode}")


def set_failed(source, destination, failed_node, node_count):
    if not 0 <= failed_node < node_count:
        fail(f"failed node must be in 0..{node_count - 1}")
    with source.open(newline="") as stream:
        rows = list(csv.DictReader(stream))
        fields = stream.seek(0) or next(csv.reader(stream))
    expected = ["stripe_id", "chunk_index", "node_id", "host", "port", "relative_path", "version", "state"]
    if fields != expected or len(rows) != node_count:
        fail("invalid placement base")
    chunks = {int(row["chunk_index"]) for row in rows}
    if chunks != set(range(node_count)):
        fail(f"placement must contain chunks 0..{node_count - 1} exactly once")
    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary = destination.with_name(destination.name + ".tmp")
    with temporary.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=expected, lineterminator="\n")
        writer.writeheader()
        for row in rows:
            row["state"] = "FAILED" if int(row["chunk_index"]) == failed_node else "HEALTHY"
            writer.writerow(row)
    temporary.replace(destination)
    print(f"placement={destination} failed_node={failed_node}")


def main():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    generate_parser = sub.add_parser("generate")
    generate_parser.add_argument("--config", type=pathlib.Path, required=True)
    generate_parser.add_argument("--output", type=pathlib.Path, required=True)
    failed_parser = sub.add_parser("set-failed")
    failed_parser.add_argument("--source", type=pathlib.Path, required=True)
    failed_parser.add_argument("--destination", type=pathlib.Path, required=True)
    failed_parser.add_argument("--failed-node", type=int, required=True)
    failed_parser.add_argument("--node-count", type=int, default=100)
    args = parser.parse_args()
    if args.command == "generate":
        generate(args.config.resolve(), args.output.resolve())
    else:
        set_failed(args.source.resolve(), args.destination.resolve(), args.failed_node, args.node_count)


if __name__ == "__main__":
    main()

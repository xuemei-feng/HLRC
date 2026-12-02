#!/usr/bin/env python3
import pathlib
import re
import sys


def main() -> None:
    root = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).parents[1]
    header = (root / "include" / "config.h").read_text()
    config = (root / "src" / "config.cpp").read_text()
    client_header = (root / "include" / "client.h").read_text()
    client = (root / "src" / "client.cpp").read_text()
    prepare = (root / "run_cpp" / "prepare_repair_experiment.cpp").read_text()
    cmake = (root / "CMakeLists.txt").read_text()

    assert re.search(r"int\s+RepairStripeCount\s*=\s*30\s*;", header)
    assert 'FirstChildElement("RepairStripeCount")' in config
    assert re.search(r"RepairStripeCount\s*=\s*30\s*;", config)
    assert "Invalid configuration field 'RepairStripeCount'" in config
    assert re.search(r"RepairStripeCount\s*<=\s*0", config)
    assert '"  RepairStripeCount: "' in config
    assert "--target-stripe-count" in prepare and "--stripe-count" in prepare
    assert "options.has_target_stripe_count" in prepare
    assert "duplicate target stripe count option" in prepare
    assert "config->RepairStripeCount" in prepare
    assert re.search(r"bool\s+list_stripes\s*\(\s*std::vector<int>\s*&", client_header)
    assert re.search(r"bool\s+Client::list_stripes\s*\(", client)
    reliable = client[client.index("bool Client::list_stripes"):client.index("std::vector<int> Client::list_stripes")]
    assert "return false;" in reliable and "return true;" in reliable
    assert "to_create = static_cast<size_t>(target_count) - existing_count" in prepare
    assert re.search(r"for\s*\(\s*;\s*completed\s*<\s*to_create", prepare)
    assert "if (!client.set())" in prepare
    excess = prepare.index("existing_count > static_cast<size_t>(target_count)")
    first_set = prepare.index("client.set()")
    assert excess < first_set
    assert "no stripes created or deleted" in prepare
    equal = prepare.index("if (to_create == 0)")
    assert equal < first_set and "Already at target" in prepare[equal:first_set]
    assert prepare.count("client.list_stripes(") >= 2
    assert "std::set_difference" in prepare
    assert "after.size() != static_cast<size_t>(target_count)" in prepare
    assert "created.size() != to_create" in prepare
    assert "before_set" in prepare and "after_set.count(id) == 0" in prepare
    assert not re.search(r"for\s*\([^)]*<\s*30\b", prepare)
    assert "prepare_repair_experiment" in cmake
    assert "prepare_repair_experiment_verify" in cmake
    print("Repair experiment preparation source verification passed")


if __name__ == "__main__":
    main()

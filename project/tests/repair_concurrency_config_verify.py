#!/usr/bin/env python3
import pathlib
import re
import sys


def main() -> None:
    root = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).parents[1]
    header = (root / "include" / "config.h").read_text()
    source = (root / "src" / "config.cpp").read_text()
    xml = (root / "config" / "parameterConfiguration.xml").read_text()

    assert re.search(r"int\s+RepairConcurrency\s*=\s*1\s*;", header)
    assert 'FirstChildElement("RepairConcurrency")' in source
    assert re.search(r"RepairConcurrency\s*=\s*1\s*;", source)
    assert "QueryIntText" in source
    assert re.search(r"value\s*<=\s*0", source)
    assert "Invalid configuration field 'RepairConcurrency'" in source
    assert re.search(r"validateConfig\(\).*?RepairConcurrency\s*<=\s*0", source, re.S)
    assert '"  RepairConcurrency: "' in source
    assert re.search(r"<RepairConcurrency>\s*1\s*</RepairConcurrency>", xml)
    print("RepairConcurrency configuration source verification passed")


if __name__ == "__main__":
    main()

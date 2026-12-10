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
    assert re.search(r"std::string\s+RepairTransport", header)
    assert 'FirstChildElement("RepairTransport")' in source
    assert "parse_repair_transport" in source
    assert re.search(r"uint32_t\s+RepairPipelineSliceSize\s*=\s*32768", header)
    assert 'FirstChildElement("RepairPipelineSliceSize")' in source
    assert "QueryUnsignedText" in source
    assert "kRpMaxSliceSize" in source
    assert '"  RepairPipelineSliceSize: "' in source
    assert re.search(r"<RepairPipelineSliceSize>\s*32768\s*</RepairPipelineSliceSize>", xml)
    assert re.search(r"<RepairTransport>\s*ppr\s*</RepairTransport>", xml)
    print("RepairConcurrency configuration source verification passed")


if __name__ == "__main__":
    main()

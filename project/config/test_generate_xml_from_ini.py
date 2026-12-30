import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from generate_xml_from_ini import parse_code_parameters, validate_node_capacity


class ParameterConfigurationTest(unittest.TestCase):
    def parse(self, body):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "parameters.xml"
            path.write_text(f"<Configuration>{body}</Configuration>", encoding="utf-8")
            return parse_code_parameters(path)

    def test_lotus_k24_uses_four_local_parities(self):
        self.assertEqual(self.parse("<CodeType>LotusLRC</CodeType><k>24</k><r>1</r><z>4</z>"),
                         ("LotusLRC", 24, 1, 4, 29))

    def test_plus_variants_only_support_k96_r3_z7(self):
        for code in ("ALRC+", "OLRC+", "ULRC+"):
            self.assertEqual(self.parse(f"<CodeType>{code}</CodeType><k>96</k><r>3</r><z>7</z>"),
                             (code, 96, 3, 7, 106))
            for k, r, z in ((64, 3, 7), (96, 2, 7), (96, 3, 4)):
                with self.assertRaisesRegex(ValueError, rf"invalid {code[:-1]}\+ parameters"):
                    self.parse(f"<CodeType>{code}</CodeType><k>{k}</k><r>{r}</r><z>{z}</z>")

    def test_lotus_k24_rejects_other_local_parity_counts(self):
        with self.assertRaisesRegex(ValueError, "required r=1, z=4"):
            self.parse("<CodeType>LotusLRC</CodeType><k>24</k><r>1</r><z>8</z>")

    def test_lotus_rejects_odd_local_parity_count(self):
        with self.assertRaisesRegex(ValueError, "positive even"):
            self.parse("<CodeType>LotusLRC</CodeType><k>48</k><r>2</r><z>5</z>")

    def test_lotus_108(self):
        self.assertEqual(self.parse("<CodeType>LotusLRC</CodeType><k>96</k><r>4</r><z>8</z>"),
                         ("LotusLRC", 96, 4, 8, 108))

    def test_smaller_non_uni(self):
        self.assertEqual(self.parse("<CodeType>AzureLRC</CodeType><k>8</k><r>2</r><z>2</z>"),
                         ("AzureLRC", 8, 2, 2, 12))

    def test_hlrc_and_nlrc_are_accepted(self):
        self.assertEqual(self.parse("<CodeType>HLRC</CodeType><k>64</k><r>2</r><z>6</z>"),
                         ("HLRC", 64, 2, 6, 72))
        self.assertEqual(self.parse("<CodeType>NLRC</CodeType><k>64</k><r>3</r><z>5</z>"),
                         ("NLRC", 64, 3, 5, 72))
        self.assertEqual(self.parse("<CodeType>ALRC</CodeType><k>64</k><r>3</r><z>5</z>"),
                         ("ALRC", 64, 3, 5, 72))
        self.assertEqual(self.parse("<CodeType>ALRC</CodeType><k>96</k><r>3</r><z>7</z>"),
                         ("ALRC", 96, 3, 7, 106))
        self.assertEqual(self.parse("<CodeType>ALRC</CodeType><k>128</k><r>3</r><z>9</z>"),
                         ("ALRC", 128, 3, 9, 140))
        self.assertEqual(self.parse("<CodeType>OLRC</CodeType><k>64</k><r>3</r><z>5</z>"),
                         ("OLRC", 64, 3, 5, 72))
        self.assertEqual(self.parse("<CodeType>OLRC</CodeType><k>96</k><r>3</r><z>7</z>"),
                         ("OLRC", 96, 3, 7, 106))
        self.assertEqual(self.parse("<CodeType>OLRC</CodeType><k>128</k><r>3</r><z>9</z>"),
                         ("OLRC", 128, 3, 9, 140))

    def test_alrc_rejects_other_parameters(self):
        with self.assertRaisesRegex(ValueError, r"required .*64.*96.*or .*128"):
            self.parse("<CodeType>ALRC</CodeType><k>64</k><r>2</r><z>5</z>")

    def test_uni_derivation(self):
        self.assertEqual(self.parse("<CodeType>UniLRC</CodeType><alpha>2</alpha><z>4</z>"),
                         ("UniLRC", 24, 8, 4, 36))

    def test_equal_capacity_succeeds(self):
        validate_node_capacity(12, "AzureLRC", 12)

    def test_insufficient_capacity_reports_context(self):
        with self.assertRaisesRegex(ValueError, r"actual=11, required=12"):
            validate_node_capacity(11, "AzureLRC", 12)

    def test_unknown_code_type_fails(self):
        with self.assertRaisesRegex(ValueError, "unsupported code type"):
            self.parse("<CodeType>Unknown</CodeType><k>8</k><r>2</r><z>2</z>")

    def test_missing_field_fails(self):
        with self.assertRaisesRegex(ValueError, "invalid r.*actual=None"):
            self.parse("<CodeType>OptimalLRC</CodeType><k>8</k><z>2</z>")

    def test_dynamic_parameter_channel_is_absent(self):
        project = Path(__file__).resolve().parents[1]
        sources = [
            project / "src/proto/coordinator.proto",
            project / "include/client.h",
            project / "include/coordinator.h",
            project / "src/client.cpp",
            project / "src/coordinator.cpp",
        ]
        combined = "\n".join(path.read_text(encoding="utf-8") for path in sources)
        for removed_name in ("setParameter", "SetParameterByGrpc", "m_encode_parameters"):
            self.assertNotIn(removed_name, combined)

    def test_generator_has_no_fixed_stripe_width(self):
        source = Path(__file__).with_name("generate_xml_from_ini.py").read_text(encoding="utf-8")
        self.assertNotIn("len(layout.nodes) < 108", source)
        self.assertIn("parse_code_parameters(PARAM_XML_PATH)", source)


if __name__ == "__main__":
    unittest.main()

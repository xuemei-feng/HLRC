import pathlib
import sys
import unittest


class CustomDoublePprSourceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = pathlib.Path(sys.argv[1]).read_text()
        start = cls.source.index("grpc::Status CoordinatorImpl::customDoubleRecovery(")
        end = cls.source.index("grpc::Status\nCoordinatorImpl::getRecovery", start)
        cls.body = cls.source[start:end]

    def test_transport_is_explicit_and_has_no_fallback(self):
        self.assertIn('transport_env ? transport_env : "ppr"', self.body)
        self.assertIn('transport != "centralized"', self.body)
        self.assertIn('if (transport == "ppr")', self.body)
        ppr_start = self.body.index('if (transport == "ppr")')
        ppr_end = self.body.index("\n  if (request->optimal_g0_d0_chain())", ppr_start)
        ppr_body = self.body[ppr_start:ppr_end]
        self.assertIn("return finish(execute_ppr_double_block_plan", ppr_body)
        self.assertNotIn("execute_legacy", ppr_body)

    def test_shape_and_chain_contract_precede_transport(self):
        transport = self.body.index("const char *transport_env")
        self.assertLess(self.body.index("requested_failure_count != 2"), transport)
        self.assertLess(self.body.index('m_sys_config->CodeType != "OptimalLRC"'),
                        transport)
        self.assertLess(self.body.index("OptimalLRC G0+D0 source order mismatch"),
                        transport)

    def test_double_opcode_mapping(self):
        executor_start = cls_start = self.source.index(
            "grpc::Status CoordinatorImpl::execute_ppr_double_block_plan(")
        executor_end = self.source.index(
            "grpc::Status CoordinatorImpl::execute_legacy_single_block_task(",
            executor_start)
        executor = self.source[cls_start:executor_end]
        for opcode in ("PREPARE_DOUBLE_LEAF", "FORWARD_DOUBLE",
                       "REDUCE_DOUBLE", "FINALIZE_DOUBLE"):
            self.assertIn(opcode, executor)
        self.assertIn("entry.second.node_ip", executor)
        self.assertIn("entry.second.node_port", executor)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])

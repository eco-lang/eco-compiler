"""Source-level guards for the eco run boundary, runnable before the native bootstrap."""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
ENTRY = (ROOT / "runtime/src/codegen/eco_entry.cpp").read_text()
EXEC = (ROOT / "runtime/src/codegen/EcoJitExec.cpp").read_text()
STUB = (ROOT / "runtime/src/codegen/eco_native_stub.cpp").read_text()


class RuntimeContractTest(unittest.TestCase):
    def test_windows_has_runner_declarations(self):
        declarations = ENTRY.split('// Optional in-process EcoJIT runner,', 1)[1].split('} // extern "C"', 1)[0]
        self.assertNotIn('#if !defined(_WIN32)', declarations)
        self.assertIn('eco_native_has_jit_runner', declarations)

    def test_runner_options_are_not_parsed_with_atoi(self):
        dispatch = ENTRY.split('static void *eco_main_thread(void *arg)', 1)[1].split('Elm::Allocator::instance().initialize()', 1)[0]
        self.assertNotIn('std::atoi', dispatch)
        self.assertIn('"--"', dispatch)
        self.assertIn('eco_native_has_jit_runner', dispatch)

    def test_guest_argument_view_has_embed_fallback(self):
        self.assertIn('eco_runtime_get_guest_args', ENTRY)
        self.assertIn('return -1;', ENTRY)

    def test_exit_status_is_not_reset_after_globals(self):
        reset = EXEC.index('eco_set_exit_code(0)')
        globals_call = EXEC.index('reinterpret_cast<void (*)()>(initGlobalsSym.get())()')
        self.assertLess(reset, globals_call)
        self.assertIn('eco_get_exit_code()', EXEC)

    def test_stack_maps_precede_globals(self):
        self.assertLess(EXEC.index('globalStackMap().parse'), EXEC.index('reinterpret_cast<void (*)()>(initGlobalsSym.get())()'))

    def test_ready_marker_follows_successful_startup(self):
        marker = EXEC.index('std::fputs("ready\\n", status)')
        self.assertLess(EXEC.index('engine->initialize()'), marker)
        self.assertLess(EXEC.index('reinterpret_cast<void (*)()>(initGlobalsSym.get())()'), marker)
        self.assertLess(marker, EXEC.index('(*mainLookup)(packedArgs)'))
        self.assertRegex(STUB, r'eco_native_lower_and_link_configured\([\s\S]*?return -1;')

    def test_lowering_instrumentation_is_observational(self):
        self.assertIn('ECO_REPORT_LOWERING', EXEC)
        self.assertIn('makePassInstrumentation()', EXEC)
        self.assertRegex(EXEC, r'job\.stats\s*=')
        for phase in ('JIT MLIR parse + load', 'JIT engine creation + translation + backend',
                      'JIT runtime symbol registration', 'JIT main lookup + materialization',
                      'JIT stack map parsing', 'JIT allocator + globals startup', 'JIT guest invocation'):
            self.assertIn('"' + phase + '"', EXEC)


if __name__ == '__main__':
    unittest.main()

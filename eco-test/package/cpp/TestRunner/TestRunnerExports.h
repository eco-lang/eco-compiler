//===- TestRunnerExports.h - C declarations of Eco.Kernel.TestRunner ------===//
//
// eco/test's worker kernels (TestRunnerExports.cpp). Parameters and results follow the compiler's kernel ABI
// (REP_ABI_001): `int64_t` for an Int, `uint64_t` (an encoded HPointer) for every other value, `()` included. Each
// returns a Task.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_TEST_RUNNER_EXPORTS_H
#define ECO_TEST_TEST_RUNNER_EXPORTS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint64_t Eco_Kernel_TestRunner_start(uint64_t unit);
uint64_t Eco_Kernel_TestRunner_announce(int64_t count, uint64_t json);
uint64_t Eco_Kernel_TestRunner_next(uint64_t unit);
uint64_t Eco_Kernel_TestRunner_enter(int64_t id);
uint64_t Eco_Kernel_TestRunner_begin(int64_t id, int64_t sub);
uint64_t Eco_Kernel_TestRunner_finish(uint64_t unit);
uint64_t Eco_Kernel_TestRunner_pass(int64_t id, int64_t sub);
uint64_t Eco_Kernel_TestRunner_record(int64_t id, int64_t sub, uint64_t json);
uint64_t Eco_Kernel_TestRunner_skipFiltered(int64_t id);
uint64_t Eco_Kernel_TestRunner_labels(int64_t id, uint64_t json);

#ifdef __cplusplus
}
#endif

#endif // ECO_TEST_TEST_RUNNER_EXPORTS_H

//===- EffectManagerRegistry.cpp - Central effect manager registration -----===//
//
// Lets a host register the effect managers written in this library with one call,
// without naming each of them. `KernelExports.h` declares the function and says
// when to call it.
//
// Each registrar called here allocates its manager's closures on the calling
// thread's GC heap.
//
//===----------------------------------------------------------------------===//

#include "KernelExports.h"

extern "C" {

void eco_register_all_effect_managers() {
    // Changing the order can change a program's behaviour, because the order in which `PlatformRuntime` gives a batch
    // of effects to the managers can depend on it. The JVM runtime repeats this order in `Effects.BUILTIN_ORDER`.
    eco_register_time_effect_manager();
    eco_register_http_effect_manager();
    eco_register_task_effect_manager();
    eco_register_random_effect_manager();
}

} // extern "C"

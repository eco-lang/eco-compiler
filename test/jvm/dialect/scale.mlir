// Scale: 250 stack-form methods of about 5,000 ops each (1.25 M ops: loads, stores, constants,
// arithmetic, getstatic, checkcast, invokestatic of a module method, pop, iinc, branches) are
// built, verified (symbol uses included), printed, reparsed and printed identically, and emitted
// with each class erased once written. Times and peak memory go to stderr (dialect/README.md
// records them); the test checks only the counts and the round trip.
//
// RUN: %tool --bench=250 | %FileCheck %s
//
// CHECK: bench: 250 methods, 1251250 ops
// CHECK-NEXT: bench: round trip identical
// CHECK-NEXT: bench: emitted 1 classes

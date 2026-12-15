---
status: done
updated: 2026-12-12
---

# JVM backend 04 — C++ class-file and jar writer

Parent: [jvm-backend-00-master.md](jvm-backend-00-master.md) (D1, D6, D7). Research:
`design_docs/jvm-backend/README.md` §1.2, §7.2 Specification: JVMS (Java SE 27), chapter 4.

## Goal

A small, dependency-free C++20 library that writes valid Java 27 class files and a stored
(uncompressed) jar. It knows nothing about MLIR or Eco. Directory `runtime/src/codegen/jvm/`,
namespace `eco::jvm`, files `ClassFile.{h,cpp}`, `CodeBuilder.{h,cpp}`, `JarWriter.{h,cpp}`.

## Design

- **`ClassWriter`**: class name, super, access flags, `major` version (parameter, default 71),
  constant pool with de-duplication (Utf8, Integer, Long, Double, String, Class, NameAndType,
  Fieldref, Methodref, InterfaceMethodref, MethodHandle, MethodType), fields, methods, `SourceFile`
  attribute. Errors (not UB) on overflow of the 65,535 constant-pool entries, fields or methods:
  the caller partitions.
- **`CodeBuilder`** (one per method): typed locals allocated by JVM type (`int`, `long`, `double`,
  reference with class name; long/double take two slots), labels, and emit functions for the
  instruction subset the lowering needs: constants (`iconst`/`bipush`/`sipush`/`ldc`/`ldc2_w`
  picked automatically), loads/stores (short and wide forms picked automatically), arithmetic
  and comparison for int/long/double, conversions, `if*`/`goto` (with automatic `goto_w`/branch
  inversion when an offset exceeds 16 bits), `tableswitch`/`lookupswitch`, `invokestatic`,
  `invokevirtual`, `invokeinterface`, `getstatic`/`putstatic`, `getfield`, `new`/`dup`/
  `invokespecial`, `anewarray`/`aastore`/`aaload`, `newarray` for `long[]`, `checkcast`,
  returns, `athrow`, `pop`/`pop2`/`dup`/`swap`, `ldc` of a MethodHandle constant.
- **Stack maps by construction (D6).** The builder supports one discipline and enforces it:
  the operand stack is empty at every label that is a branch target, and every local is
  definitely assigned from method entry (the builder emits the default-initialising prologue
  when asked: `0`, `0L`, `0.0`, `aconst_null`). So every frame is "all locals at their declared
  type, empty stack", written as a `full_frame`. The builder tracks operand-stack depth and types
  as instructions are emitted, asserts the empty-stack rule at labels, and computes `max_stack`
  and `max_locals`. Reference locals are typed `java/lang/Object` in frames unless declared
  otherwise.
- Code longer than 65,535 bytes is an error naming the method (the caller decides what to do).
- **`JarWriter`**: stored entries with CRC-32 (`llvm::crc32` is available; the library may take a
  CRC function to stay LLVM-free), sizes in the local headers, a `META-INF/MANIFEST.MF` with
  `Main-Class`, deterministic order and a fixed timestamp so output is reproducible. Also a
  "write classes to a directory" mode.

## Tests

`test/jvm/classfile/`: a small C++ test executable (`jvm-classfile-test`) that writes a handful
of classes exercising every emit function (arithmetic, a loop, a `tableswitch`, a
`lookupswitch`, long/double locals past slot 255, a branch over 32 KB, static fields, a
MethodHandle `ldc` invoked through `invokeExact`, array ops), then runs them on the pinned JDK
with `-Xverify:all` and checks printed results; plus `javap -v` succeeding on each. Negative
tests: constant-pool overflow and oversized method produce the documented errors.

## Done when

- `cmake --build build --target jvm-classfile-test` builds and passes on JDK 27.
- No dependency on MLIR; LLVM only for `raw_ostream`/`crc32` if used at all.
- STYLE.md followed (4 spaces, C++20).

## Owner and files

One agent (the only C++ builder while it runs). Owns `runtime/src/codegen/jvm/{ClassFile,
CodeBuilder,JarWriter}.*`, `runtime/src/codegen/jvm/CMakeLists.txt` (added from
`runtime/src/codegen/CMakeLists.txt` under `ECO_JVM_BACKEND`), `test/jvm/classfile/**`.

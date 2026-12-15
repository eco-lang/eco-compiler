// A cursor class that two spans reach (scf.if yielding the cursors of two allocations) is an error
// (JVM_SPAN_001, JVM_CGEN_003).
// ERROR: eco-jvmc: a cursor class reaches two spans
// ERROR: in @pick
module {
  func.func private @pick(%p: i1) -> !eco.value {
    %n = arith.constant 1 : i32
    %b1, %a0 = eco.span.alloc %n : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %b2, %d0 = eco.span.alloc %n : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %c = scf.if %p -> (!eco.span.cursor<bytes, u8>) {
      scf.yield %a0 : !eco.span.cursor<bytes, u8>
    } else {
      scf.yield %d0 : !eco.span.cursor<bytes, u8>
    }
    %v = arith.constant 1 : i64
    %c1 = eco.span.write %b1, %c, %v : i64, !eco.span.cursor<bytes, u8>
    eco.span.finish %b1, %c1 : !eco.value, !eco.span.cursor<bytes, u8>
    eco.return %b1 : !eco.value
  }
  func.func @main() -> i64 {
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}

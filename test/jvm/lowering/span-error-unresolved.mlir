// A span cursor that no eco.span.alloc or eco.span.cursor reaches (here a parameter) is an error, never
// a guess (JVM_SPAN_001, JVM_CGEN_003).
// ERROR: eco-jvmc: a span cursor of type !eco.span.cursor<bytes, u8> whose span is unknown
// ERROR: in @w
module {
  func.func private @w(%buf: !eco.value, %c: !eco.span.cursor<bytes, u8>) -> !eco.value {
    %v = arith.constant 1 : i64
    %c1 = eco.span.write %buf, %c, %v : i64, !eco.span.cursor<bytes, u8>
    eco.span.finish %buf, %c1 : !eco.value, !eco.span.cursor<bytes, u8>
    eco.return %buf : !eco.value
  }
  func.func @main() -> i64 {
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}

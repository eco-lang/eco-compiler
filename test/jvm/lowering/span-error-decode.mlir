// The bytes decoder side stays unlowered (K1: the JVM profile keeps bytesFusion.decode off), and
// eco-jvmc names the switch.
// ERROR: eco-jvmc: unsupported op 'eco.span.require' in @first (JVM profile: bytesFusion.decode=false)
module {
  func.func private @first(%b: !eco.value) -> i1 {
    %c = eco.span.cursor %b : !eco.value -> !eco.span.cursor<bytes, u8>
    %one = arith.constant 1 : i32
    %ok = eco.span.require %c, %one : !eco.span.cursor<bytes, u8>, i32
    eco.return %ok : i1
  }
  func.func @main() -> i64 {
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}

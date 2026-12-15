// Fused Bytes encoders on the JVM (JVM phase 6 K1/K10, JVM_SPAN_001; EcoToJvmSpan.cpp): the bytes
// family's encoder-side span ops. Covered: eco.span.write's u8 truncation; eco.span.write_scalar for
// u16, i16, u32, i32, f32 and f64 in both byte orders (an i64 above 32 bits truncated, an f32 NaN payload
// kept through the rounding, an f64 NaN payload, -0.1 big-endian); a 0-byte alloc giving the empty Bytes
// (Empty); eco.string.utf8_width / utf8_encode of a String with 2- and 4-byte sequences and of ""; an
// eco.span.cursor + eco.span.length + eco.span.copy of a Bytes slice at a non-zero offset of a shared
// array (Elm_Kernel_Bytes_read_bytes of 40 >= 32 bytes) and of Empty; partial fusion
// (eco.bytes.encoder_width / encoder_write) of an opaque Utf8, U8 and Bytes encoder after a fixed
// write; cursors carried through scf.while and scf.if; two independent allocations (two cursor
// classes) with interleaved writes; eco.span.length as i64 and i32. @dump prints -1, the width twice,
// then every byte. Expected output: native `ecoc -emit=jit` of this file (2026-12-14).
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 53
// CHECK: [eco.dbg] 53
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 52
// CHECK: [eco.dbg] 18
// CHECK: [eco.dbg] 18
// CHECK: [eco.dbg] 52
// CHECK: [eco.dbg] 254
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 254
// CHECK: [eco.dbg] 137
// CHECK: [eco.dbg] 103
// CHECK: [eco.dbg] 69
// CHECK: [eco.dbg] 35
// CHECK: [eco.dbg] 35
// CHECK: [eco.dbg] 69
// CHECK: [eco.dbg] 103
// CHECK: [eco.dbg] 137
// CHECK: [eco.dbg] 254
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 254
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 192
// CHECK: [eco.dbg] 63
// CHECK: [eco.dbg] 63
// CHECK: [eco.dbg] 192
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 8
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 192
// CHECK: [eco.dbg] 127
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 248
// CHECK: [eco.dbg] 127
// CHECK: [eco.dbg] 191
// CHECK: [eco.dbg] 185
// CHECK: [eco.dbg] 153
// CHECK: [eco.dbg] 153
// CHECK: [eco.dbg] 153
// CHECK: [eco.dbg] 153
// CHECK: [eco.dbg] 153
// CHECK: [eco.dbg] 154
// CHECK: [eco.dbg] <empty>
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 9
// CHECK: [eco.dbg] 9
// CHECK: [eco.dbg] 33
// CHECK: [eco.dbg] 97
// CHECK: [eco.dbg] 195
// CHECK: [eco.dbg] 169
// CHECK: [eco.dbg] 240
// CHECK: [eco.dbg] 159
// CHECK: [eco.dbg] 152
// CHECK: [eco.dbg] 128
// CHECK: [eco.dbg] 122
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 33
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 42
// CHECK: [eco.dbg] 42
// CHECK: [eco.dbg] 170
// CHECK: [eco.dbg] 10
// CHECK: [eco.dbg] 11
// CHECK: [eco.dbg] 12
// CHECK: [eco.dbg] 13
// CHECK: [eco.dbg] 14
// CHECK: [eco.dbg] 15
// CHECK: [eco.dbg] 16
// CHECK: [eco.dbg] 17
// CHECK: [eco.dbg] 18
// CHECK: [eco.dbg] 19
// CHECK: [eco.dbg] 20
// CHECK: [eco.dbg] 21
// CHECK: [eco.dbg] 22
// CHECK: [eco.dbg] 23
// CHECK: [eco.dbg] 24
// CHECK: [eco.dbg] 25
// CHECK: [eco.dbg] 26
// CHECK: [eco.dbg] 27
// CHECK: [eco.dbg] 28
// CHECK: [eco.dbg] 29
// CHECK: [eco.dbg] 30
// CHECK: [eco.dbg] 31
// CHECK: [eco.dbg] 32
// CHECK: [eco.dbg] 33
// CHECK: [eco.dbg] 34
// CHECK: [eco.dbg] 35
// CHECK: [eco.dbg] 36
// CHECK: [eco.dbg] 37
// CHECK: [eco.dbg] 38
// CHECK: [eco.dbg] 39
// CHECK: [eco.dbg] 40
// CHECK: [eco.dbg] 41
// CHECK: [eco.dbg] 42
// CHECK: [eco.dbg] 43
// CHECK: [eco.dbg] 44
// CHECK: [eco.dbg] 45
// CHECK: [eco.dbg] 46
// CHECK: [eco.dbg] 47
// CHECK: [eco.dbg] 48
// CHECK: [eco.dbg] 49
// CHECK: [eco.dbg] 187
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 170
// CHECK: [eco.dbg] 187
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 11
// CHECK: [eco.dbg] 11
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 97
// CHECK: [eco.dbg] 195
// CHECK: [eco.dbg] 169
// CHECK: [eco.dbg] 240
// CHECK: [eco.dbg] 159
// CHECK: [eco.dbg] 152
// CHECK: [eco.dbg] 128
// CHECK: [eco.dbg] 122
// CHECK: [eco.dbg] 69
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 9
// CHECK: [eco.dbg] 69
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 43
// CHECK: [eco.dbg] 43
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 10
// CHECK: [eco.dbg] 11
// CHECK: [eco.dbg] 12
// CHECK: [eco.dbg] 13
// CHECK: [eco.dbg] 14
// CHECK: [eco.dbg] 15
// CHECK: [eco.dbg] 16
// CHECK: [eco.dbg] 17
// CHECK: [eco.dbg] 18
// CHECK: [eco.dbg] 19
// CHECK: [eco.dbg] 20
// CHECK: [eco.dbg] 21
// CHECK: [eco.dbg] 22
// CHECK: [eco.dbg] 23
// CHECK: [eco.dbg] 24
// CHECK: [eco.dbg] 25
// CHECK: [eco.dbg] 26
// CHECK: [eco.dbg] 27
// CHECK: [eco.dbg] 28
// CHECK: [eco.dbg] 29
// CHECK: [eco.dbg] 30
// CHECK: [eco.dbg] 31
// CHECK: [eco.dbg] 32
// CHECK: [eco.dbg] 33
// CHECK: [eco.dbg] 34
// CHECK: [eco.dbg] 35
// CHECK: [eco.dbg] 36
// CHECK: [eco.dbg] 37
// CHECK: [eco.dbg] 38
// CHECK: [eco.dbg] 39
// CHECK: [eco.dbg] 40
// CHECK: [eco.dbg] 41
// CHECK: [eco.dbg] 42
// CHECK: [eco.dbg] 43
// CHECK: [eco.dbg] 44
// CHECK: [eco.dbg] 45
// CHECK: [eco.dbg] 46
// CHECK: [eco.dbg] 47
// CHECK: [eco.dbg] 48
// CHECK: [eco.dbg] 49
// CHECK: [eco.dbg] 69
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 8
// CHECK: [eco.dbg] 8
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 9
// CHECK: [eco.dbg] 16
// CHECK: [eco.dbg] 25
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 255
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 9
// CHECK: [eco.dbg] 16
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 3
// CHECK: [eco.dbg] 3
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
module {
  func.func private @Elm_Kernel_Bytes_read_u8(!eco.value, i64) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_Bytes_read_bytes(i64, !eco.value, i64) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_Bytes_write_string(!eco.value) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_Bytes_write_u8(i64) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_Bytes_write_bytes(!eco.value) -> !eco.value attributes {is_kernel = true}

  // Prints the width of a Bytes value (its eco.span.length, i64 and i32) and then each byte.
  func.func private @dump(%b: !eco.value) -> i64 {
    %n = eco.span.length bytes %b : !eco.value -> i64
    %n32 = eco.span.length bytes %b : !eco.value -> i32
    %n64 = arith.extsi %n32 : i32 to i64
    %marker = arith.constant -1 : i64
    eco.dbg %marker : i64
    eco.dbg %n : i64
    eco.dbg %n64 : i64
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %r = scf.for %i = %z to %n step %one iter_args(%acc = %z) -> (i64) : i64 {
      %t = "eco.call"(%b, %i) <{callee = @Elm_Kernel_Bytes_read_u8}> : (!eco.value, i64) -> !eco.value
      %v = eco.project.tuple2 %t[1] <layout = [1, 1]> : !eco.value -> i64
      eco.dbg %v : i64
      %acc2 = arith.addi %acc, %v : i64
      scf.yield %acc2 : i64
    }
    eco.return %r : i64
  }

  // Every scalar width and byte order, the u8 truncation, an f32 NaN payload and an f64 NaN payload.
  func.func private @scalars() -> !eco.value {
    %size = arith.constant 53 : i32
    %buf, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %v1ff = arith.constant 511 : i64
    %c1 = eco.span.write %buf, %c0, %v1ff : i64, !eco.span.cursor<bytes, u8>
    %v1234 = arith.constant 4660 : i64
    %c2 = eco.span.write_scalar %buf, %c1, %v1234 u16 (le) : i64 -> !eco.span.cursor<bytes, u8>
    %c3 = eco.span.write_scalar %buf, %c2, %v1234 u16 (be) : i64 -> !eco.span.cursor<bytes, u8>
    %vm2 = arith.constant -2 : i64
    %c4 = eco.span.write_scalar %buf, %c3, %vm2 i16 (le) : i64 -> !eco.span.cursor<bytes, u8>
    %c5 = eco.span.write_scalar %buf, %c4, %vm2 i16 (be) : i64 -> !eco.span.cursor<bytes, u8>
    %v12345678 = arith.constant 4886718345 : i64
    %c6 = eco.span.write_scalar %buf, %c5, %v12345678 u32 (le) : i64 -> !eco.span.cursor<bytes, u8>
    %c7 = eco.span.write_scalar %buf, %c6, %v12345678 u32 (be) : i64 -> !eco.span.cursor<bytes, u8>
    %c8 = eco.span.write_scalar %buf, %c7, %vm2 i32 (le) : i64 -> !eco.span.cursor<bytes, u8>
    %c9 = eco.span.write_scalar %buf, %c8, %vm2 i32 (be) : i64 -> !eco.span.cursor<bytes, u8>
    %f15 = arith.constant 1.5 : f64
    %c10 = eco.span.write_scalar %buf, %c9, %f15 f32 (le) : f64 -> !eco.span.cursor<bytes, u8>
    %c11 = eco.span.write_scalar %buf, %c10, %f15 f32 (be) : f64 -> !eco.span.cursor<bytes, u8>
    %nanbits = arith.constant 9221120241336057857 : i64
    %nan = arith.bitcast %nanbits : i64 to f64
    %c12 = eco.span.write_scalar %buf, %c11, %nan f32 (le) : f64 -> !eco.span.cursor<bytes, u8>
    %c13 = eco.span.write_scalar %buf, %c12, %nan f64 (le) : f64 -> !eco.span.cursor<bytes, u8>
    %fm = arith.constant -0.1 : f64
    %c14 = eco.span.write_scalar %buf, %c13, %fm f64 (be) : f64 -> !eco.span.cursor<bytes, u8>
    eco.span.finish %buf, %c14 : !eco.value, !eco.span.cursor<bytes, u8>
    eco.return %buf : !eco.value
  }

  // A 0-byte encode is the empty Bytes (Empty).
  func.func private @empty() -> !eco.value {
    %size = arith.constant 0 : i32
    %buf, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    eco.span.finish %buf, %c0 : !eco.value, !eco.span.cursor<bytes, u8>
    eco.return %buf : !eco.value
  }

  // UTF-8 of a String: its width, then its bytes after one fixed byte.
  func.func private @utf8(%s: !eco.value) -> !eco.value {
    %w = eco.string.utf8_width %s : !eco.value -> i32
    %one = arith.constant 1 : i32
    %size = arith.addi %w, %one : i32
    %buf, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %v = arith.constant 33 : i64
    %c1 = eco.span.write %buf, %c0, %v : i64, !eco.span.cursor<bytes, u8>
    %c2 = eco.string.utf8_encode %c1, %s : (!eco.value) -> !eco.span.cursor<bytes, u8>
    eco.span.finish %buf, %c2 : !eco.value, !eco.span.cursor<bytes, u8>
    eco.return %buf : !eco.value
  }

  // Bytes.Encode.bytes inside a fused encoder: a u8, the whole of `src` (a slice with a non-zero
  // offset into a shared array, or Empty), a u8.
  func.func private @copy(%src: !eco.value) -> !eco.value {
    %len = eco.span.length bytes %src : !eco.value -> i32
    %two = arith.constant 2 : i32
    %size = arith.addi %len, %two : i32
    %buf, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %a = arith.constant 170 : i64
    %c1 = eco.span.write %buf, %c0, %a : i64, !eco.span.cursor<bytes, u8>
    %sc = eco.span.cursor %src : !eco.value -> !eco.span.cursor<bytes, u8>
    %n = eco.span.length bytes %src : !eco.value -> i32
    %c2, %sc2 = eco.span.copy %buf, %c1, %src, %sc, %n : !eco.span.cursor<bytes, u8>, !eco.span.cursor<bytes, u8>, i32
    %b = arith.constant 187 : i64
    %c3 = eco.span.write %buf, %c2, %b : i64, !eco.span.cursor<bytes, u8>
    eco.span.finish %buf, %c3 : !eco.value, !eco.span.cursor<bytes, u8>
    eco.return %buf : !eco.value
  }

  // Partial fusion: an opaque encoder written by the run-time walker after fixed writes.
  func.func private @opaque(%enc: !eco.value) -> !eco.value {
    %w = eco.bytes.encoder_width %enc : !eco.value -> i32
    %three = arith.constant 3 : i32
    %size = arith.addi %w, %three : i32
    %buf, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %v = arith.constant 258 : i64
    %c1 = eco.span.write_scalar %buf, %c0, %v u16 (be) : i64 -> !eco.span.cursor<bytes, u8>
    %c2 = eco.bytes.encoder_write %c1, %enc : (!eco.value) -> !eco.span.cursor<bytes, u8>
    %e = arith.constant 69 : i64
    %c3 = eco.span.write %buf, %c2, %e : i64, !eco.span.cursor<bytes, u8>
    eco.span.finish %buf, %c3 : !eco.value, !eco.span.cursor<bytes, u8>
    eco.return %buf : !eco.value
  }

  // A cursor through scf.while (bytes k*k for k = 1..n) and scf.if (a u16 when n is odd, else a u8).
  func.func private @loops(%n: i64) -> !eco.value {
    %n32 = arith.trunci %n : i64 to i32
    %three = arith.constant 3 : i32
    %size = arith.addi %n32, %three : i32
    %buf, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %one = arith.constant 1 : i64
    %cend, %kend = scf.while (%c = %c0, %k = %one) : (!eco.span.cursor<bytes, u8>, i64) -> (!eco.span.cursor<bytes, u8>, i64) {
      %more = arith.cmpi sle, %k, %n : i64
      scf.condition(%more) %c, %k : !eco.span.cursor<bytes, u8>, i64
    } do {
    ^bb0(%c: !eco.span.cursor<bytes, u8>, %k: i64):
      %sq = arith.muli %k, %k : i64
      %cn = eco.span.write %buf, %c, %sq : i64, !eco.span.cursor<bytes, u8>
      %k1 = arith.addi %k, %one : i64
      scf.yield %cn, %k1 : !eco.span.cursor<bytes, u8>, i64
    }
    %two = arith.constant 2 : i64
    %r = arith.remsi %n, %two : i64
    %odd = arith.cmpi eq, %r, %one : i64
    %cif = scf.if %odd -> (!eco.span.cursor<bytes, u8>) {
      %v = arith.constant 65535 : i64
      %cw = eco.span.write_scalar %buf, %cend, %v u16 (le) : i64 -> !eco.span.cursor<bytes, u8>
      scf.yield %cw : !eco.span.cursor<bytes, u8>
    } else {
      %v = arith.constant 7 : i64
      %cw = eco.span.write %buf, %cend, %v : i64, !eco.span.cursor<bytes, u8>
      scf.yield %cw : !eco.span.cursor<bytes, u8>
    }
    eco.span.finish %buf, %cif : !eco.value, !eco.span.cursor<bytes, u8>
    eco.return %buf : !eco.value
  }

  // Two independent allocations (two cursor classes) with interleaved writes; returns the second.
  func.func private @two() -> !eco.value {
    %s1 = arith.constant 2 : i32
    %s2 = arith.constant 3 : i32
    %b1, %a0 = eco.span.alloc %s1 : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %b2, %d0 = eco.span.alloc %s2 : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %x = arith.constant 1 : i64
    %y = arith.constant 2 : i64
    %a1 = eco.span.write %b1, %a0, %x : i64, !eco.span.cursor<bytes, u8>
    %d1 = eco.span.write %b2, %d0, %y : i64, !eco.span.cursor<bytes, u8>
    %a2 = eco.span.write %b1, %a1, %y : i64, !eco.span.cursor<bytes, u8>
    %d2 = eco.span.write_scalar %b2, %d1, %x u16 (be) : i64 -> !eco.span.cursor<bytes, u8>
    eco.span.finish %b1, %a2 : !eco.value, !eco.span.cursor<bytes, u8>
    eco.span.finish %b2, %d2 : !eco.value, !eco.span.cursor<bytes, u8>
    %r1 = "eco.call"(%b1) <{callee = @dump}> : (!eco.value) -> i64
    eco.return %b2 : !eco.value
  }

  // A 64-byte Bytes value holding 0..63.
  func.func private @ramp() -> !eco.value {
    %size = arith.constant 64 : i32
    %buf, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %z = arith.constant 0 : i64
    %n = arith.constant 64 : i64
    %one = arith.constant 1 : i64
    %cend, %kend = scf.while (%c = %c0, %k = %z) : (!eco.span.cursor<bytes, u8>, i64) -> (!eco.span.cursor<bytes, u8>, i64) {
      %more = arith.cmpi slt, %k, %n : i64
      scf.condition(%more) %c, %k : !eco.span.cursor<bytes, u8>, i64
    } do {
    ^bb0(%c: !eco.span.cursor<bytes, u8>, %k: i64):
      %cn = eco.span.write %buf, %c, %k : i64, !eco.span.cursor<bytes, u8>
      %k1 = arith.addi %k, %one : i64
      scf.yield %cn, %k1 : !eco.span.cursor<bytes, u8>, i64
    }
    eco.span.finish %buf, %cend : !eco.value, !eco.span.cursor<bytes, u8>
    eco.return %buf : !eco.value
  }

  func.func @main() -> i64 {
    %b1 = "eco.call"() <{callee = @scalars}> : () -> !eco.value
    %r1 = "eco.call"(%b1) <{callee = @dump}> : (!eco.value) -> i64
    %b2 = "eco.call"() <{callee = @empty}> : () -> !eco.value
    eco.dbg %b2 : !eco.value
    %r2 = "eco.call"(%b2) <{callee = @dump}> : (!eco.value) -> i64
    %s = "eco.string_literal"() {value = "a\C3\A9\F0\9F\98\80z"} : () -> !eco.value
    %b3 = "eco.call"(%s) <{callee = @utf8}> : (!eco.value) -> !eco.value
    %r3 = "eco.call"(%b3) <{callee = @dump}> : (!eco.value) -> i64
    %es = "eco.string_literal"() {value = ""} : () -> !eco.value
    %b3e = "eco.call"(%es) <{callee = @utf8}> : (!eco.value) -> !eco.value
    %r3e = "eco.call"(%b3e) <{callee = @dump}> : (!eco.value) -> i64
    %ramp = "eco.call"() <{callee = @ramp}> : () -> !eco.value
    %forty = arith.constant 40 : i64
    %ten = arith.constant 10 : i64
    %t = "eco.call"(%forty, %ramp, %ten) <{callee = @Elm_Kernel_Bytes_read_bytes}> : (i64, !eco.value, i64) -> !eco.value
    %slice = eco.project.tuple2 %t[1] <layout = [1, 0]> : !eco.value -> !eco.value
    %b4 = "eco.call"(%slice) <{callee = @copy}> : (!eco.value) -> !eco.value
    %r4 = "eco.call"(%b4) <{callee = @dump}> : (!eco.value) -> i64
    %b5 = "eco.call"(%b2) <{callee = @copy}> : (!eco.value) -> !eco.value
    %r5 = "eco.call"(%b5) <{callee = @dump}> : (!eco.value) -> i64
    %enc = "eco.call"(%s) <{callee = @Elm_Kernel_Bytes_write_string}> : (!eco.value) -> !eco.value
    %b6 = "eco.call"(%enc) <{callee = @opaque}> : (!eco.value) -> !eco.value
    %r6 = "eco.call"(%b6) <{callee = @dump}> : (!eco.value) -> i64
    %v9 = arith.constant 265 : i64
    %enc2 = "eco.call"(%v9) <{callee = @Elm_Kernel_Bytes_write_u8}> : (i64) -> !eco.value
    %b7 = "eco.call"(%enc2) <{callee = @opaque}> : (!eco.value) -> !eco.value
    %r7 = "eco.call"(%b7) <{callee = @dump}> : (!eco.value) -> i64
    %enc3 = "eco.call"(%slice) <{callee = @Elm_Kernel_Bytes_write_bytes}> : (!eco.value) -> !eco.value
    %b8 = "eco.call"(%enc3) <{callee = @opaque}> : (!eco.value) -> !eco.value
    %r8 = "eco.call"(%b8) <{callee = @dump}> : (!eco.value) -> i64
    %five = arith.constant 5 : i64
    %b9 = "eco.call"(%five) <{callee = @loops}> : (i64) -> !eco.value
    %r9 = "eco.call"(%b9) <{callee = @dump}> : (!eco.value) -> i64
    %four = arith.constant 4 : i64
    %b10 = "eco.call"(%four) <{callee = @loops}> : (i64) -> !eco.value
    %r10 = "eco.call"(%b10) <{callee = @dump}> : (!eco.value) -> i64
    %b11 = "eco.call"() <{callee = @two}> : () -> !eco.value
    %r11 = "eco.call"(%b11) <{callee = @dump}> : (!eco.value) -> i64
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}

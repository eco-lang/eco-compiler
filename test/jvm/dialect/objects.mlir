// A small class hierarchy, the shape of what sub-plan 08 generates: an interface with an abstract
// and a static method, an abstract class implementing it with instance and static fields, a
// protected constructor, an abstract method and a private method; two final subclasses with typed
// instance fields (double, long, String) whose constructors call the superclass's. Main uses
// new + dup + invokespecial_init, putfield/getfield (also through a superclass's field),
// getstatic/putstatic, checkcast (to classes, an interface and an array), instanceof,
// invokevirtual (overridden, inherited, interface-declared), invokeinterface, invokespecial (a
// private method), invokestatic of an interface method (`itf`), ldc_class, and every array kind.
//
// RUN: %tool %s -o %t/1.mlir && %tool %t/1.mlir -o %t/2.mlir && cmp %t/1.mlir %t/2.mlir
// RUN: %tool %s --mlir-print-op-generic -o %t/g.mlir && %tool %t/g.mlir -o %t/3.mlir && cmp %t/1.mlir %t/3.mlir
// RUN: %tool %s --emit=jar -o %t/a.jar && %java -jar %t/a.jar | %FileCheck %s
// RUN: %tool %s --emit=jar -o %t/b.jar && cmp %t/a.jar %t/b.jar
// RUN: %tool %t/1.mlir --emit=jar -o %t/c.jar && cmp %t/a.jar %t/c.jar
// RUN: %tool %t/g.mlir --emit=jar -o %t/d.jar && cmp %t/a.jar %t/d.jar
// RUN: %tool %s --emit=classes -o %t/classes && %javap -p -c %t/classes/t/Circle.class %t/classes/t/Named.class | %FileCheck %s --check-prefix=JAVAP
//
// CHECK: circle#1=12.0
// CHECK-NEXT: rect#2=12.0
// CHECK-NEXT: 1
// CHECK-NEXT: 0
// CHECK-NEXT: rect
// CHECK-NEXT: hello from an interface
// CHECK-NEXT: rect#2=40.0
// CHECK-NEXT: 10
// CHECK-NEXT: 2
// CHECK-NEXT: 2
// CHECK-NEXT: t.Circle
// CHECK-NEXT: 1
// CHECK-NEXT: -56
// CHECK-NEXT: 65535
// CHECK-NEXT: -25536
// CHECK-NEXT: 7
// CHECK-NEXT: 1234567890123
// CHECK-NEXT: 1.5
// CHECK-NEXT: -2.5
// CHECK-NEXT: 3
// CHECK-NEXT: 4
//
// JAVAP: public final class t.Circle extends t.Shape
// JAVAP: private final double r;
// JAVAP: public t.Circle(int, double);
// JAVAP: invokespecial {{.*}}Method t/Shape."<init>":(I)V
// JAVAP: putfield {{.*}}Field r:D
// JAVAP: public double area();
// JAVAP: public interface t.Named
// JAVAP: public abstract java.lang.String name();
// JAVAP: public static java.lang.String greeting();

module attributes {jvm.main_class = "t/Main"} {
  // Printers: t/Out.i(I)V, l(J)V, f(F)V, d(D)V, s(Ljava/lang/String;)V, o(Ljava/lang/Object;)V.
  jvm.class @"t/Out" extends "java/lang/Object" access public|super {
    jvm.method @i "(I)V" access public|static stack locals [i32] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : i32
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(I)V" : (!jvm.ref<"java/io/PrintStream">, i32) -> ()
      jvm.return
    }
    jvm.method @l "(J)V" access public|static stack locals [i64] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : i64
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(J)V" : (!jvm.ref<"java/io/PrintStream">, i64) -> ()
      jvm.return
    }
    jvm.method @f "(F)V" access public|static stack locals [f32] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : f32
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(F)V" : (!jvm.ref<"java/io/PrintStream">, f32) -> ()
      jvm.return
    }
    jvm.method @d "(D)V" access public|static stack locals [f64] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : f64
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(D)V" : (!jvm.ref<"java/io/PrintStream">, f64) -> ()
      jvm.return
    }
    jvm.method @s "(Ljava/lang/String;)V" access public|static stack locals [!jvm.ref<"java/lang/String">] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : !jvm.ref<"java/lang/String">
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(Ljava/lang/String;)V" : (!jvm.ref<"java/io/PrintStream">, !jvm.ref<"java/lang/String">) -> ()
      jvm.return
    }
    jvm.method @o "(Ljava/lang/Object;)V" access public|static stack locals [!jvm.ref<"java/lang/Object">] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : !jvm.ref<"java/lang/Object">
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/io/PrintStream">, !jvm.ref<"java/lang/Object">) -> ()
      jvm.return
    }
  }
  jvm.class @"t/Named" extends "java/lang/Object" access public|interface|abstract {
    jvm.method @name "()Ljava/lang/String;" access public|abstract {
    }
    jvm.method @greeting "()Ljava/lang/String;" access public|static stack locals [] {
      %s = jvm.ldc_string "hello from an interface"
      jvm.return %s : !jvm.ref<"java/lang/String">
    }
  }

  jvm.class @"t/Shape" extends "java/lang/Object" access public|super|abstract implements ["t/Named"] {
    jvm.field @id : "I" access protected|final
    jvm.field @count : "I" access public|static
    // this.id = id; count += 1. The receiver is uninitialised until Object.<init> runs.
    jvm.method @"<init>" "(I)V" access protected stack locals [!jvm.ref<"t/Shape">, i32] {
      %this = jvm.load 0 : !jvm.uninit<"t/Shape">
      jvm.invokespecial_init %this() @"java/lang/Object"::@"<init>" "()V" : !jvm.uninit<"t/Shape">
      %t = jvm.load 0 : !jvm.ref<"t/Shape">
      %i = jvm.load 1 : i32
      jvm.putfield %t, %i, @"t/Shape"::@id "I" : !jvm.ref<"t/Shape">, i32
      %c = jvm.getstatic @"t/Shape"::@count "I" : i32
      %one = jvm.iconst 1
      %c2 = jvm.iadd %c, %one
      jvm.putstatic %c2, @"t/Shape"::@count "I" : i32
      jvm.return
    }
    jvm.method @area "()D" access public|abstract {
    }
    jvm.method @tag "()Ljava/lang/String;" access private stack locals [!jvm.ref<"t/Shape">] {
      %s = jvm.ldc_string "#"
      jvm.return %s : !jvm.ref<"java/lang/String">
    }
    // name() + tag() + id + "=" + area()
    jvm.method @describe "()Ljava/lang/String;" access public stack locals [!jvm.ref<"t/Shape">] {
      %u = jvm.new : !jvm.uninit<"java/lang/StringBuilder">
      %u1, %u2 = jvm.dup %u : !jvm.uninit<"java/lang/StringBuilder">
      %sb = jvm.invokespecial_init keep %u1, %u2() @"java/lang/StringBuilder"::@"<init>" "()V"
          : keep !jvm.uninit<"java/lang/StringBuilder">, !jvm.uninit<"java/lang/StringBuilder"> -> !jvm.ref<"java/lang/StringBuilder">
      %t1 = jvm.load 0 : !jvm.ref<"t/Shape">
      %n = jvm.invokevirtual @"t/Shape"::@name(%t1) "()Ljava/lang/String;"
          : (!jvm.ref<"t/Shape">) -> !jvm.ref<"java/lang/String">
      %sb2 = jvm.invokevirtual @"java/lang/StringBuilder"::@append(%sb, %n) "(Ljava/lang/String;)Ljava/lang/StringBuilder;"
          : (!jvm.ref<"java/lang/StringBuilder">, !jvm.ref<"java/lang/String">) -> !jvm.ref<"java/lang/StringBuilder">
      %t2 = jvm.load 0 : !jvm.ref<"t/Shape">
      %tg = jvm.invokespecial @"t/Shape"::@tag(%t2) "()Ljava/lang/String;" : (!jvm.ref<"t/Shape">) -> !jvm.ref<"java/lang/String">
      %sb3 = jvm.invokevirtual @"java/lang/StringBuilder"::@append(%sb2, %tg) "(Ljava/lang/String;)Ljava/lang/StringBuilder;"
          : (!jvm.ref<"java/lang/StringBuilder">, !jvm.ref<"java/lang/String">) -> !jvm.ref<"java/lang/StringBuilder">
      %t3 = jvm.load 0 : !jvm.ref<"t/Shape">
      %id = jvm.getfield %t3, @"t/Shape"::@id "I" : !jvm.ref<"t/Shape"> -> i32
      %sb4 = jvm.invokevirtual @"java/lang/StringBuilder"::@append(%sb3, %id) "(I)Ljava/lang/StringBuilder;"
          : (!jvm.ref<"java/lang/StringBuilder">, i32) -> !jvm.ref<"java/lang/StringBuilder">
      %eq = jvm.ldc_string "="
      %sb5 = jvm.invokevirtual @"java/lang/StringBuilder"::@append(%sb4, %eq) "(Ljava/lang/String;)Ljava/lang/StringBuilder;"
          : (!jvm.ref<"java/lang/StringBuilder">, !jvm.ref<"java/lang/String">) -> !jvm.ref<"java/lang/StringBuilder">
      %t4 = jvm.load 0 : !jvm.ref<"t/Shape">
      %a = jvm.invokevirtual @"t/Shape"::@area(%t4) "()D" : (!jvm.ref<"t/Shape">) -> f64
      %sb6 = jvm.invokevirtual @"java/lang/StringBuilder"::@append(%sb5, %a) "(D)Ljava/lang/StringBuilder;"
          : (!jvm.ref<"java/lang/StringBuilder">, f64) -> !jvm.ref<"java/lang/StringBuilder">
      %s = jvm.invokevirtual @"java/lang/StringBuilder"::@toString(%sb6) "()Ljava/lang/String;"
          : (!jvm.ref<"java/lang/StringBuilder">) -> !jvm.ref<"java/lang/String">
      jvm.return %s : !jvm.ref<"java/lang/String">
    }
  }

  jvm.class @"t/Circle" extends "t/Shape" access public|final|super {
    jvm.field @r : "D" access private|final
    jvm.method @"<init>" "(ID)V" access public stack locals [!jvm.ref<"t/Circle">, i32, f64] {
      %this = jvm.load 0 : !jvm.uninit<"t/Circle">
      %id = jvm.load 1 : i32
      jvm.invokespecial_init %this(%id) @"t/Shape"::@"<init>" "(I)V" : !jvm.uninit<"t/Circle">, i32
      %t = jvm.load 0 : !jvm.ref<"t/Circle">
      %r = jvm.load 2 : f64
      jvm.putfield %t, %r, @"t/Circle"::@r "D" : !jvm.ref<"t/Circle">, f64
      jvm.return
    }
    jvm.method @area "()D" access public stack locals [!jvm.ref<"t/Circle">] {
      %t1 = jvm.load 0 : !jvm.ref<"t/Circle">
      %r1 = jvm.getfield %t1, @"t/Circle"::@r "D" : !jvm.ref<"t/Circle"> -> f64
      %t2 = jvm.load 0 : !jvm.ref<"t/Circle">
      %r2 = jvm.getfield %t2, @"t/Circle"::@r "D" : !jvm.ref<"t/Circle"> -> f64
      %sq = jvm.dmul %r1, %r2
      %three = jvm.dconst 3.0
      %a = jvm.dmul %sq, %three
      jvm.return %a : f64
    }
    jvm.method @name "()Ljava/lang/String;" access public stack locals [!jvm.ref<"t/Circle">] {
      %s = jvm.ldc_string "circle"
      jvm.return %s : !jvm.ref<"java/lang/String">
    }
  }

  jvm.class @"t/Rect" extends "t/Shape" access public|final|super {
    jvm.field @w : "J" access public
    jvm.field @h : "J" access public|final
    jvm.field @label : "Ljava/lang/String;" access public|final
    jvm.method @"<init>" "(IJJLjava/lang/String;)V" access public stack
        locals [!jvm.ref<"t/Rect">, i32, i64, i64, !jvm.ref<"java/lang/String">] {
      %this = jvm.load 0 : !jvm.uninit<"t/Rect">
      %id = jvm.load 1 : i32
      jvm.invokespecial_init %this(%id) @"t/Shape"::@"<init>" "(I)V" : !jvm.uninit<"t/Rect">, i32
      %t1 = jvm.load 0 : !jvm.ref<"t/Rect">
      %w = jvm.load 2 : i64
      jvm.putfield %t1, %w, @"t/Rect"::@w "J" : !jvm.ref<"t/Rect">, i64
      %t2 = jvm.load 0 : !jvm.ref<"t/Rect">
      %h = jvm.load 3 : i64
      jvm.putfield %t2, %h, @"t/Rect"::@h "J" : !jvm.ref<"t/Rect">, i64
      %t3 = jvm.load 0 : !jvm.ref<"t/Rect">
      %l = jvm.load 4 : !jvm.ref<"java/lang/String">
      jvm.putfield %t3, %l, @"t/Rect"::@label "Ljava/lang/String;" : !jvm.ref<"t/Rect">, !jvm.ref<"java/lang/String">
      jvm.return
    }
    jvm.method @area "()D" access public stack locals [!jvm.ref<"t/Rect">] {
      %t1 = jvm.load 0 : !jvm.ref<"t/Rect">
      %w = jvm.getfield %t1, @"t/Rect"::@w "J" : !jvm.ref<"t/Rect"> -> i64
      %t2 = jvm.load 0 : !jvm.ref<"t/Rect">
      %h = jvm.getfield %t2, @"t/Rect"::@h "J" : !jvm.ref<"t/Rect"> -> i64
      %p = jvm.lmul %w, %h
      %d = jvm.l2d %p
      jvm.return %d : f64
    }
    jvm.method @name "()Ljava/lang/String;" access public stack locals [!jvm.ref<"t/Rect">] {
      %t = jvm.load 0 : !jvm.ref<"t/Rect">
      %l = jvm.getfield %t, @"t/Rect"::@label "Ljava/lang/String;" : !jvm.ref<"t/Rect"> -> !jvm.ref<"java/lang/String">
      jvm.return %l : !jvm.ref<"java/lang/String">
    }
  }

  jvm.class @"t/Main" extends "java/lang/Object" access public|final|super {
    // Locals: 0 args, 1 a Circle as Object, 2 a Rect as Object, 3 Shape[], 4 the loop index.
    jvm.method @main "([Ljava/lang/String;)V" access public|static stack
        locals [!jvm.array<!jvm.ref<"java/lang/String">>, !jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">,
                !jvm.array<!jvm.ref<"t/Shape">>, i32] {
      %cu = jvm.new : !jvm.uninit<"t/Circle">
      %cu1, %cu2 = jvm.dup %cu : !jvm.uninit<"t/Circle">
      %cid = jvm.iconst 1
      %cr = jvm.dconst 2.0
      %c = jvm.invokespecial_init keep %cu1, %cu2(%cid, %cr) @"t/Circle"::@"<init>" "(ID)V"
          : keep !jvm.uninit<"t/Circle">, !jvm.uninit<"t/Circle">, i32, f64 -> !jvm.ref<"t/Circle">
      jvm.store %c, 1 : !jvm.ref<"t/Circle">
      %ru = jvm.new : !jvm.uninit<"t/Rect">
      %ru1, %ru2 = jvm.dup %ru : !jvm.uninit<"t/Rect">
      %rid = jvm.iconst 2
      %rw = jvm.lconst 3
      %rh = jvm.lconst 4
      %rl = jvm.ldc_string "rect"
      %r = jvm.invokespecial_init keep %ru1, %ru2(%rid, %rw, %rh, %rl) @"t/Rect"::@"<init>" "(IJJLjava/lang/String;)V"
          : keep !jvm.uninit<"t/Rect">, !jvm.uninit<"t/Rect">, i32, i64, i64, !jvm.ref<"java/lang/String"> -> !jvm.ref<"t/Rect">
      jvm.store %r, 2 : !jvm.ref<"t/Rect">
      // shapes = new Shape[2]; shapes[0] = (Shape) circle; shapes[1] = (Shape) rect.
      %two = jvm.iconst 2
      %arr = jvm.anewarray %two : !jvm.array<!jvm.ref<"t/Shape">>
      jvm.store %arr, 3 : !jvm.array<!jvm.ref<"t/Shape">>
      %a0 = jvm.load 3 : !jvm.array<!jvm.ref<"t/Shape">>
      %i0 = jvm.iconst 0
      %o1 = jvm.load 1 : !jvm.ref<"java/lang/Object">
      %s1 = jvm.checkcast %o1 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"t/Shape">
      jvm.aastore %a0[%i0], %s1 : !jvm.array<!jvm.ref<"t/Shape">>, !jvm.ref<"t/Shape">
      %a1 = jvm.load 3 : !jvm.array<!jvm.ref<"t/Shape">>
      %i1 = jvm.iconst 1
      %o2 = jvm.load 2 : !jvm.ref<"java/lang/Object">
      %s2 = jvm.checkcast %o2 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"t/Shape">
      jvm.aastore %a1[%i1], %s2 : !jvm.array<!jvm.ref<"t/Shape">>, !jvm.ref<"t/Shape">
      %zero = jvm.iconst 0
      jvm.store %zero, 4 : i32
      jvm.fallthrough ^head
    ^head:
      %i = jvm.load 4 : i32
      %al = jvm.load 3 : !jvm.array<!jvm.ref<"t/Shape">>
      %len = jvm.arraylength %al : !jvm.array<!jvm.ref<"t/Shape">>
      jvm.if_icmp ge %i, %len, ^done, ^body
    ^body:
      %ab = jvm.load 3 : !jvm.array<!jvm.ref<"t/Shape">>
      %ib = jvm.load 4 : i32
      %e = jvm.aaload %ab[%ib] : !jvm.array<!jvm.ref<"t/Shape">> -> !jvm.ref<"t/Shape">
      %d = jvm.invokevirtual @"t/Shape"::@describe(%e) "()Ljava/lang/String;" : (!jvm.ref<"t/Shape">) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%d) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      jvm.iinc 4, 1
      jvm.goto ^head
    ^done:
      %x1 = jvm.load 1 : !jvm.ref<"java/lang/Object">
      %is1 = jvm.instanceof %x1, !jvm.ref<"t/Circle"> : !jvm.ref<"java/lang/Object">
      jvm.invokestatic @"t/Out"::@i(%is1) "(I)V" : (i32) -> ()
      %x2 = jvm.load 2 : !jvm.ref<"java/lang/Object">
      %is2 = jvm.instanceof %x2, !jvm.ref<"t/Circle"> : !jvm.ref<"java/lang/Object">
      jvm.invokestatic @"t/Out"::@i(%is2) "(I)V" : (i32) -> ()
      // ((Named) rect).name(): invokeinterface.
      %x3 = jvm.load 2 : !jvm.ref<"java/lang/Object">
      %nm = jvm.checkcast %x3 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"t/Named">
      %nms = jvm.invokeinterface @"t/Named"::@name(%nm) "()Ljava/lang/String;"
          : (!jvm.ref<"t/Named">) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%nms) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      %g = jvm.invokestatic @"t/Named"::@greeting() "()Ljava/lang/String;" itf : () -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%g) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      // ((Rect) rect).w = 10; describe it again (describe is inherited from Shape).
      %x4 = jvm.load 2 : !jvm.ref<"java/lang/Object">
      %rc = jvm.checkcast %x4 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"t/Rect">
      %ten = jvm.lconst 10
      jvm.putfield %rc, %ten, @"t/Rect"::@w "J" : !jvm.ref<"t/Rect">, i64
      %x5 = jvm.load 2 : !jvm.ref<"java/lang/Object">
      %rc2 = jvm.checkcast %x5 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"t/Rect">
      %d2 = jvm.invokevirtual @"t/Rect"::@describe(%rc2) "()Ljava/lang/String;" : (!jvm.ref<"t/Rect">) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%d2) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      %x6 = jvm.load 2 : !jvm.ref<"java/lang/Object">
      %rc3 = jvm.checkcast %x6 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"t/Rect">
      %w = jvm.getfield %rc3, @"t/Rect"::@w "J" : !jvm.ref<"t/Rect"> -> i64
      jvm.invokestatic @"t/Out"::@l(%w) "(J)V" : (i64) -> ()
      // The superclass's field through a subclass receiver.
      %x7 = jvm.load 2 : !jvm.ref<"java/lang/Object">
      %rc4 = jvm.checkcast %x7 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"t/Rect">
      %rid2 = jvm.getfield %rc4, @"t/Shape"::@id "I" : !jvm.ref<"t/Rect"> -> i32
      jvm.invokestatic @"t/Out"::@i(%rid2) "(I)V" : (i32) -> ()
      %count = jvm.getstatic @"t/Shape"::@count "I" : i32
      jvm.invokestatic @"t/Out"::@i(%count) "(I)V" : (i32) -> ()
      %cls = jvm.ldc_class !jvm.ref<"t/Circle">
      %cn = jvm.invokevirtual @"java/lang/Class"::@getName(%cls) "()Ljava/lang/String;"
          : (!jvm.ref<"java/lang/Class">) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%cn) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      // Primitive arrays: store element 1, load it back.
      %n3 = jvm.iconst 3
      %zb = jvm.newarray %n3 : !jvm.array<i1>
      %zb1, %zb2 = jvm.dup %zb : !jvm.array<i1>
      %zi = jvm.iconst 1
      %zv = jvm.iconst 1
      jvm.bastore %zb2[%zi], %zv : !jvm.array<i1>
      %zi2 = jvm.iconst 1
      %zr = jvm.baload %zb1[%zi2] : !jvm.array<i1>
      jvm.invokestatic @"t/Out"::@i(%zr) "(I)V" : (i32) -> ()
      %n4 = jvm.iconst 3
      %bb = jvm.newarray %n4 : !jvm.array<i8>
      %bb1, %bb2 = jvm.dup %bb : !jvm.array<i8>
      %bi = jvm.iconst 1
      %bv = jvm.iconst 200
      jvm.bastore %bb2[%bi], %bv : !jvm.array<i8>
      %bi2 = jvm.iconst 1
      %br = jvm.baload %bb1[%bi2] : !jvm.array<i8>
      jvm.invokestatic @"t/Out"::@i(%br) "(I)V" : (i32) -> ()
      %n5 = jvm.iconst 3
      %cb = jvm.newarray %n5 : !jvm.array<ui16>
      %cb1, %cb2 = jvm.dup %cb : !jvm.array<ui16>
      %ci = jvm.iconst 1
      %cv = jvm.iconst -1
      jvm.castore %cb2[%ci], %cv : !jvm.array<ui16>
      %ci2 = jvm.iconst 1
      %cr2 = jvm.caload %cb1[%ci2] : !jvm.array<ui16>
      jvm.invokestatic @"t/Out"::@i(%cr2) "(I)V" : (i32) -> ()
      %n6 = jvm.iconst 3
      %sb = jvm.newarray %n6 : !jvm.array<i16>
      %sb1, %sb2 = jvm.dup %sb : !jvm.array<i16>
      %si = jvm.iconst 1
      %sv = jvm.iconst 40000
      jvm.sastore %sb2[%si], %sv : !jvm.array<i16>
      %si2 = jvm.iconst 1
      %sr = jvm.saload %sb1[%si2] : !jvm.array<i16>
      jvm.invokestatic @"t/Out"::@i(%sr) "(I)V" : (i32) -> ()
      %n7 = jvm.iconst 3
      %ib7 = jvm.newarray %n7 : !jvm.array<i32>
      %ib71, %ib72 = jvm.dup %ib7 : !jvm.array<i32>
      %ii = jvm.iconst 1
      %iv = jvm.iconst 7
      jvm.iastore %ib72[%ii], %iv : !jvm.array<i32>
      %ii2 = jvm.iconst 1
      %ir = jvm.iaload %ib71[%ii2] : !jvm.array<i32>
      jvm.invokestatic @"t/Out"::@i(%ir) "(I)V" : (i32) -> ()
      %n8 = jvm.iconst 3
      %lb = jvm.newarray %n8 : !jvm.array<i64>
      %lb1, %lb2 = jvm.dup %lb : !jvm.array<i64>
      %li = jvm.iconst 1
      %lv = jvm.lconst 1234567890123
      jvm.lastore %lb2[%li], %lv : !jvm.array<i64>
      %li2 = jvm.iconst 1
      %lr = jvm.laload %lb1[%li2] : !jvm.array<i64>
      jvm.invokestatic @"t/Out"::@l(%lr) "(J)V" : (i64) -> ()
      %n9 = jvm.iconst 3
      %fb = jvm.newarray %n9 : !jvm.array<f32>
      %fb1, %fb2 = jvm.dup %fb : !jvm.array<f32>
      %fi = jvm.iconst 1
      %fv = jvm.fconst 1.5
      jvm.fastore %fb2[%fi], %fv : !jvm.array<f32>
      %fi2 = jvm.iconst 1
      %fr = jvm.faload %fb1[%fi2] : !jvm.array<f32>
      jvm.invokestatic @"t/Out"::@f(%fr) "(F)V" : (f32) -> ()
      %n10 = jvm.iconst 3
      %db = jvm.newarray %n10 : !jvm.array<f64>
      %db1, %db2 = jvm.dup %db : !jvm.array<f64>
      %di = jvm.iconst 1
      %dv = jvm.dconst -2.5
      jvm.dastore %db2[%di], %dv : !jvm.array<f64>
      %di2 = jvm.iconst 1
      %dr = jvm.daload %db1[%di2] : !jvm.array<f64>
      jvm.invokestatic @"t/Out"::@d(%dr) "(D)V" : (f64) -> ()
      // A long[] through an Object local and a checkcast to the array type.
      %n11 = jvm.iconst 3
      %la = jvm.newarray %n11 : !jvm.array<i64>
      jvm.store %la, 1 : !jvm.array<i64>
      %lo = jvm.load 1 : !jvm.ref<"java/lang/Object">
      %lc = jvm.checkcast %lo : !jvm.ref<"java/lang/Object"> -> !jvm.array<i64>
      %ll = jvm.arraylength %lc : !jvm.array<i64>
      jvm.invokestatic @"t/Out"::@i(%ll) "(I)V" : (i32) -> ()
      // int[][] (anewarray of an array class).
      %n12 = jvm.iconst 4
      %mm = jvm.anewarray %n12 : !jvm.array<!jvm.array<i32>>
      %ml = jvm.arraylength %mm : !jvm.array<!jvm.array<i32>>
      jvm.invokestatic @"t/Out"::@i(%ml) "(I)V" : (i32) -> ()
      jvm.return
    }
  }
}

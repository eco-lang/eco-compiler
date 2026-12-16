package eco.program.fn.support;

/**
 * A hand-written instance of a capture-layout class (design_docs/jvm-backend/closures-and-calls.md §6.2): what
 * sub-plan 03 emits as {@code eco/program/fn/caps/CapsJ} for the program's targets whose captures are one
 * Int. Every target class of that layout extends it, so a stamped site, whose stamp proves the layout and
 * not the class, reads the capture by position ({@code checkcast CapsJ; getfield c0}). The field is
 * final. Used by eco.runtime.ClosureClassesTest.
 */
public abstract class CapsJ extends Fn {
    public final long c0;

    protected CapsJ(int arity, int resultKind, long c0) {
        super(arity, resultKind);
        this.c0 = c0;
    }
}

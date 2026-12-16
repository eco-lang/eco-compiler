package eco.program.fn.support;

/**
 * A hand-written instance of a capture-layout class (design_docs/jvm-backend/closures-and-calls.md §6.2): what
 * sub-plan 03 emits as {@code eco/program/fn/caps/CapsO} for the program's targets whose captures are one
 * boxed. Every target class of that layout extends it, so a stamped site, whose stamp proves the layout and
 * not the class, reads the capture by position ({@code checkcast CapsO; getfield c0}). The field is
 * not final: a self slot (Fact) and a group sibling slot (IsEven, IsOdd) of this layout are written after the constructor. Used by eco.runtime.ClosureClassesTest.
 */
public abstract class CapsO extends Fn {
    public Object c0;

    protected CapsO(int arity, int resultKind, Object c0) {
        super(arity, resultKind);
        this.c0 = c0;
    }
}

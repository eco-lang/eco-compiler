package eco.runtime;

/**
 * A constructor with at least one field (D4): {@code tag} is the constructor's tag (natively the
 * 16-bit {@code Custom::ctor}; elm/core's {@code RBNode_elm_builtin} has the reserved tag 0xFFFF),
 * {@code fields} its fields, boxed. Nullary constructors are {@link NullCons} or
 * {@link Empty#INSTANCE}, never a Custom. The array is never written after publication.
 */
public final class Custom {
    public final int tag;
    public final Object[] fields;

    public Custom(int tag, Object[] fields) {
        this.tag = tag;
        this.fields = fields;
    }
}

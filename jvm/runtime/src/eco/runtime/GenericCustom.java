package eco.runtime;

/**
 * The fallback constructor class: the fields boxed in an {@code Object[]} (values-and-shapes.md §2 "Generic
 * classes"). {@link Shapes#custom} builds one when the program registered no class for the values'
 * layout (F9), and always for layouts wider than {@link Shapes#MAX_TYPED_ARITY} slots. A slot's kind is
 * the kind of the value's runtime class ({@link Shapes#kindOf}), which is the program's layout under F7.
 */
public final class GenericCustom extends Custom {
    /** The fields, boxed (package-private: Java code reads them through the accessor API). */
    final Object[] fields;

    GenericCustom(int tag, Object[] fields) {
        super(tag);
        this.fields = fields;
    }

    @Override
    public int arity() {
        return fields.length;
    }

    @Override
    public int kind(int i) {
        return Shapes.kindOf(fields[i]);
    }

    @Override
    public Object get(int i) {
        return fields[i];
    }

    @Override
    public long getLong(int i) {
        return ((Long) fields[i]).longValue();
    }

    @Override
    public double getDouble(int i) {
        return ((Double) fields[i]).doubleValue();
    }

    @Override
    public int getChar(int i) {
        return ((ElmChar) fields[i]).code;
    }
}

package eco.runtime;

/**
 * A non-empty record (D4). {@code fields} is in the compiler's layout order
 * ({@code Types.computeRecordLayout}: unboxable fields first, each group sorted by name), so an
 * {@code eco.project.record field_index} is an index into it. The empty record is
 * {@link Empty#INSTANCE}, never a Record of length 0 ({@link Rt#record}). The array is never written
 * after publication.
 */
public final class Record {
    public final Object[] fields;

    public Record(Object[] fields) {
        this.fields = fields;
    }
}

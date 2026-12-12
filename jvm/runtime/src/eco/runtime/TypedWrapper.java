package eco.runtime;

/**
 * Implemented by runtime objects of a kernel type that the typed printer shows as the value they wrap,
 * printed at the type of the type's one constructor field: eco/system's {@code Hash.Hashed}
 * ({@code eco.kernel.eco.Hashed}, HEAP_089), as natively print_typed_value prints a Tag_Hashed object
 * (runtime/src/allocator/RuntimeExports.cpp:4503-4525). The untyped printer is unaffected (it uses
 * {@link DebugRender}).
 */
public interface TypedWrapper {
    /** The wrapped value (an Int, Float or Char boxed as Long, Double or ElmChar). */
    Object wrappedValue();
}

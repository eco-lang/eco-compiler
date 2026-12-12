package eco.runtime;

/**
 * Implemented by runtime objects of kernel types that the untyped printer shows by a fixed text
 * rather than by structure, as natively a Process prints {@code <process:N>} and a Task
 * {@code <task>} (runtime/src/allocator/RuntimeExports.cpp:3738-3747). Sub-plan 06's Process and
 * Task classes implement it.
 */
public interface DebugRender {
    /** Returns the text the untyped printer writes for this object. */
    String debugRender();
}

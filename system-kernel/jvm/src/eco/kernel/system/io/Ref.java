package eco.kernel.system.io;

import eco.runtime.DebugRender;

/**
 * A mutable cell held by an Elm value: the JVM form of the native kernels' opaque handles to state
 * kept off the Elm heap (an MVar, a stream, a socket, a file handle). Elm code only passes a Ref
 * around; kernel code reads and writes {@link #value}. A Ref compares by identity under Elm's
 * {@code ==} only if the equality kernel is told so; kernels that need Elm equality on handles use a
 * {@link HandleTable} id (an Int) instead.
 *
 * <p>Eco thread only, like every Elm value (E4): a service thread that needs the state gets it
 * handed over explicitly, not through the Ref.
 *
 * <p>The printers show it as {@code <internals>}, as elm/core prints kernel values it cannot show.
 */
public final class Ref<T> implements DebugRender {
    /** The current value. */
    public T value;

    /** A Ref holding {@code initial}. */
    public Ref(T initial) {
        this.value = initial;
    }

    /** A Ref holding {@code initial}. */
    public static <T> Ref<T> of(T initial) {
        return new Ref<>(initial);
    }

    /** Returns the value. */
    public T get() {
        return value;
    }

    /** Replaces the value. */
    public void set(T v) {
        value = v;
    }

    @Override
    public String debugRender() {
        return "<internals>";
    }

    @Override
    public String toString() {
        return "<internals>";
    }
}

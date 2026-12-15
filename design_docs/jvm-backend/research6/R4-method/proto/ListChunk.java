package eco.runtime;

/** R4 prototype: a chunk view, a Cons whose run of elements lies in a primitive backing array. */
public interface ListChunk {
    /** The number of elements of this view in its backing (at least 1). */
    int run();

    /** The list after the run. */
    Object next();

    /** The view from element {@code k} of the run on (0 < k < run). */
    Cons viewAt(int k);
}

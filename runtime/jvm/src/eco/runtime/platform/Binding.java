package eco.runtime.platform;

/**
 * The body of a Binding task (runtime/src/platform/TaskBinding.hpp): what a kernel function that
 * returns a Task does when the scheduler steps that task, each time it is stepped. A synchronous
 * body ({@code makeBinding}) resumes at once with the task to continue with; an asynchronous one
 * ({@code makeAsyncBinding}) keeps the {@link Resume} under a hold and resumes later. Either way it
 * returns the kill handle, or null for none.
 */
@FunctionalInterface
public interface Binding {
    /** Starts one run of the binding; returns its kill handle, or null. */
    Runnable start(Resume resume);
}

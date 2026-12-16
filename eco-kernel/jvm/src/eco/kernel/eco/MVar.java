package eco.kernel.eco;

import eco.kernel.system.io.Errno;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Resume;
import eco.runtime.platform.Task;
import eco.runtime.platform.KSlot;
import eco.runtime.Empty;
import java.util.ArrayDeque;
import eco.runtime.LongMap;

/**
 * eco/kernel's MVar (eco-kernel/src/eco-kernel/MVar.{hpp,cpp}): one-slot boxes, named by Int ids from 1
 * that are never reused, through which processes on the eco thread hand values to each other.
 *
 * <p>Reading or taking from an empty MVar, or putting into a full one, parks the process: its resume is
 * queued under a TASK hold ("MVar.wait", as {@code parkResume}) on one of three FIFO queues, and the
 * complementary operation resumes it. A put into an empty MVar resumes every parked reader with the value,
 * then hands it to the first parked taker, and stores it only when there is no taker; the putter is
 * resumed after them. A take that empties the MVar lets the first parked putter put its value (with the
 * same delivery) and resumes it before the taker is resumed, repeating while a taker consumed the value
 * and putters remain. A woken process is resumed with {@code Task.succeed} and then its hold released
 * (MVar.cpp:99-115). Resuming only queues the process, so the run order of woken processes is the order
 * above, as natively.
 *
 * <p>As natively, the parked operations have no kill handle: killing a parked process leaves its waiter
 * queued (a value handed to it is lost with it) until it is woken or the MVar dropped. {@code drop} discards
 * every waiter and releases its hold. read, take and put of an id that names no MVar fail with the IO error
 * tuple {@code ( 0, "", "MVar not found: <id>" )}; drop of one succeeds. Each Task performs its operation
 * each time it is run. A value is held as a slot, raw with its kind (HEAP_046: "the MVar table"), and a
 * woken process gets it through a Task of that kind, so an Int, Float or Char is never boxed. Eco thread
 * only.
 *
 * <p>{@code Eco_Kernel_MVar_new} binds to {@code new_}: {@code new} is a Java keyword, and the lowering
 * appends {@code _} to a kernel name that is a Java reserved word.
 */
public final class MVar {
    private MVar() {}

    /** A parked process: its resume, its hold and, for a putter, the value it puts. */
    private record Waiter(Resume resume, EventLoop.Hold hold, KSlot pending) {}

    /** One MVar: its value when full, and its three queues in arrival order. */
    private static final class Slot {
        boolean full;
        final KSlot value = new KSlot();
        final ArrayDeque<Waiter> readers = new ArrayDeque<>();
        final ArrayDeque<Waiter> takers = new ArrayDeque<>();
        final ArrayDeque<Waiter> putters = new ArrayDeque<>();
    }

    private static final LongMap<Slot> MVARS = new LongMap<>();
    private static long nextId = 1;

    /** {@code Eco_Kernel_MVar_new : Task x Int}: a new empty MVar each time the Task runs. */
    public static Object new_() {
        return Task.binding(resume -> {
            long id = nextId++;
            MVARS.put(id, new Slot());
            resume.resume(Task.succeedJ(id));
            return null;
        });
    }

    /** {@code Eco_Kernel_MVar_read id : Task IOErrorTuple a}. */
    public static Object read(long id) {
        return Task.binding(resume -> {
            Slot s = MVARS.get(id);
            if (s == null) {
                resume.resume(notFound(id));
            } else if (s.full) {
                resume.resume(s.value.succeed());
            } else {
                s.readers.add(park(resume, null));
            }
            return null;
        });
    }

    /** {@code Eco_Kernel_MVar_take id : Task IOErrorTuple a}. */
    public static Object take(long id) {
        return Task.binding(resume -> {
            Slot s = MVARS.get(id);
            if (s == null) {
                resume.resume(notFound(id));
            } else if (s.full) {
                Task taken = s.value.succeed();
                s.full = false;
                s.value.set((Object) null);
                takeDeparture(s);
                resume.resume(taken);
            } else {
                s.takers.add(park(resume, null));
            }
            return null;
        });
    }

    /** {@code Eco_Kernel_MVar_put id value : Task IOErrorTuple ()}. */
    public static Object put(long id, Object value) {
        return putSlot(id, new KSlot().set(value));
    }

    /** {@code put} of a slot (a fresh one per call: the Task may run more than once, it only reads it). */
    private static Object putSlot(long id, KSlot value) {
        return Task.binding(resume -> {
            Slot s = MVARS.get(id);
            if (s == null) {
                resume.resume(notFound(id));
            } else if (!s.full) {
                putArrival(s, value);
                resume.resume(Task.succeed(Empty.INSTANCE));
            } else {
                s.putters.add(park(resume, value));
            }
            return null;
        });
    }

    /** {@code Eco_Kernel_MVar_put_Int}. */
    public static Object put_Int(long id, long value) {
        return putSlot(id, new KSlot().setJ(value));
    }

    /** {@code Eco_Kernel_MVar_put_Float}. */
    public static Object put_Float(long id, double value) {
        return putSlot(id, new KSlot().setD(value));
    }

    /** {@code Eco_Kernel_MVar_put_Char}. */
    public static Object put_Char(long id, int value) {
        return putSlot(id, new KSlot().setC(value));
    }

    /** {@code Eco_Kernel_MVar_drop id : Task x ()}: removes the MVar, abandoning its waiters. */
    public static Object drop(long id) {
        return Task.binding(resume -> {
            Slot s = MVARS.remove(id);
            if (s != null) {
                for (ArrayDeque<Waiter> q : java.util.List.of(s.readers, s.takers, s.putters)) {
                    while (!q.isEmpty()) {
                        q.poll().hold().release();
                    }
                }
            }
            resume.resume(Task.succeed(Empty.INSTANCE));
            return null;
        });
    }

    private static Waiter park(Resume resume, KSlot pending) {
        return new Waiter(resume, EventLoop.acquireHold(EventLoop.HoldKind.TASK, "MVar.wait"), pending);
    }

    private static void wake(Waiter w, Task result) {
        w.resume().resume(result);
        w.hold().release();
    }

    private static final Task UNIT = Task.succeed(Empty.INSTANCE);

    /** {@code processPutArrival}: {@code v} arrives at the empty {@code s}. */
    private static void putArrival(Slot s, KSlot v) {
        while (!s.readers.isEmpty()) {
            wake(s.readers.poll(), v.succeed());
        }
        if (!s.takers.isEmpty()) {
            wake(s.takers.poll(), v.succeed());
        } else {
            s.full = true;
            s.value.set(v);
        }
    }

    /** {@code processTakeDeparture}: refills the just-emptied {@code s} from its putters. */
    private static void takeDeparture(Slot s) {
        while (!s.full && !s.putters.isEmpty()) {
            Waiter w = s.putters.poll();
            wake(w, UNIT);
            putArrival(s, w.pending());
        }
    }

    private static Task notFound(long id) {
        return Task.fail(Errno.ioErrorTuple(0, "", "MVar not found: " + id));
    }

    /** Forgets every MVar (self-tests only); ids keep counting up, as natively across a heap reset. */
    static void resetForTest() {
        MVARS.clear();
    }
}

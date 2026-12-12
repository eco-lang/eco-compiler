package eco.kernel.elm.http;

import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Manager;
import eco.kernel.platform.Router;
import eco.kernel.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import java.util.List;

/**
 * The {@code Http} effect manager, a port of elm-kernel-cpp/src/http/HttpEffectManager.cpp. A command
 * ({@code MyCmd}) is {@code Cancel tracker} (constructor 0) or {@code Request r} (constructor 1); a
 * subscription ({@code MySub}) is {@code MySub tracker toMsg} (constructor 0); the state is the
 * subscription list. Commands are handled last first (PORT_005), as stock elm/http handles the list
 * Elm 0.19.1 hands it; so are the subscriptions a progress tick is delivered to.
 */
public final class HttpManager implements Manager {
    /** The home string of elm/http's commands and subscriptions. */
    public static final String HOME = "Http";

    /** {@code httpInitEvaluator}: {@code Task.succeed []}. */
    @Override
    public Task init() {
        return Task.succeed(Empty.INSTANCE);
    }

    /** {@code makeSuccessHandler}: sends the request's result to the app and succeeds with (). */
    private static Object successHandler(Router router) {
        return Closure.ofFn1(value -> {
            router.sendToApp(value);
            return Task.succeed(Empty.INSTANCE);
        });
    }

    /**
     * {@code httpOnEffectsEvaluator}: each Request's Task is spawned (it starts when the scheduler runs
     * it), each Cancel withdraws its tracker's latest request, a command that is a Task is spawned with
     * its result sent to the app; last first. Succeeds with the subscription list as the new state.
     */
    @Override
    public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
        for (int i = cmds.size() - 1; i >= 0; i--) {
            Object cmd = cmds.get(i);
            if (cmd instanceof Custom c && c.tag() == 1) {
                Object req = c.get(0);
                Object success = successHandler(router);
                String tracker = null;
                if (req instanceof Record r && r.get(HttpKernel.REQ_TRACKER) instanceof Custom just) {
                    tracker = HttpKernel.utf8(just.get(0));
                }
                EventLoop.rawSpawn(HttpKernel.toTaskForSpawn(router, success, req, tracker));
            } else if (cmd instanceof Custom c && c.tag() == 0) {
                HttpKernel.cancelTracker(HttpKernel.utf8(c.get(0)));
            } else if (cmd instanceof Task t) {
                EventLoop.rawSpawn(Task.andThen(successHandler(router), t));
            }
        }
        return Task.succeed(HttpKernel.list(subs));
    }

    /**
     * {@code httpOnSelfMsgEvaluator}: a tick {@code (tracker, progress)} goes, as {@code toMsg progress},
     * to every subscription with the same tracker text, last first. The state is unchanged.
     */
    @Override
    public Task onSelfMsg(Router router, Object msg, Object state) {
        if (msg instanceof Tuple2 sm) {
            String want = Rt.str(sm.get(0));
            List<Object> subs = HttpKernel.elements(state);
            for (int i = subs.size() - 1; i >= 0; i--) {
                if (subs.get(i) instanceof Custom sub && Rt.str(sub.get(0)).equals(want)) {
                    router.sendToApp(Closure.apply1(sub.get(1), sm.get(1)));
                }
            }
        }
        return Task.succeed(state);
    }

    @Override
    public boolean hasCmdMap() {
        return true;
    }

    /**
     * {@code httpCmdMapEvaluator}: a Request gets {@code expect = mapExpect func expect}; a command that is
     * a Task is mapped with {@code andThen}; anything else is returned unchanged.
     */
    @Override
    public Object cmdMap(Object tagger, Object cmd) {
        if (cmd instanceof Custom c) {
            if (c.tag() != 1 || !(c.get(0) instanceof Record req)) {
                return cmd;
            }
            Object[] fields = new Object[req.arity()];
            for (int i = 0; i < fields.length; i++) {
                fields[i] = req.get(i);
            }
            fields[HttpKernel.REQ_EXPECT] = HttpKernel.mapExpect(tagger, fields[HttpKernel.REQ_EXPECT]);
            return Shapes.custom(1, Shapes.record(fields));
        }
        if (!(cmd instanceof Task t)) {
            return cmd;
        }
        return Task.andThen(Closure.ofFn1(v -> Task.succeed(Closure.apply1(tagger, v))), t);
    }

    @Override
    public boolean hasSubMap() {
        return true;
    }

    /** {@code httpSubMapEvaluator}: {@code MySub tracker (toMsg >> func)}. */
    @Override
    public Object subMap(Object tagger, Object sub) {
        if (!(sub instanceof Custom c)) {
            return sub;
        }
        Object toMsg = c.get(1);
        return Shapes.custom(0, c.get(0), Closure.ofFn1(v -> Closure.apply1(tagger, Closure.apply1(toMsg, v))));
    }
}

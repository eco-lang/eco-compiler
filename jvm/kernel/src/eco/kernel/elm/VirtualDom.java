package eco.kernel.elm;

/**
 * A stub of elm/virtual-dom's kernel: only {@code Elm_Kernel_VirtualDom_text}.
 *
 * <p>This is the only non-core kernel in gate G1 (plans/jvm-backend-00-master.md, "Scope"). It is
 * here because nearly every E2E test's {@code main} is {@code Html.text "..."}, whose result the
 * program entry discards; the tests' output is their {@code Debug.log} lines. Nothing renders HTML.
 */
public final class VirtualDom {
    private VirtualDom() {}

    /** The opaque node {@link #text} returns. It keeps its text only to make a debugger's view useful. */
    public static final class TextNode {
        private final Object text;

        TextNode(Object text) {
            this.text = text;
        }

        @Override
        public java.lang.String toString() {
            return "<text node " + text + ">";
        }
    }

    /** {@code Elm_Kernel_VirtualDom_text}: an opaque placeholder node for {@code text}. */
    public static Object text(Object text) {
        return new TextNode(text);
    }
}

package eco.kernel.system.io.stream;

/**
 * The answer to one channel request ({@code ChannelResult}, system-kernel/src/eco-system/Core/
 * ByteChannel.hpp:44-66). Plain data: any thread may build and post one ({@link Channels#post}).
 */
public final class ChannelResult {
    /** Which kind of request this answers. */
    public enum Op { READ, WRITE, CLOSE }

    private static final byte[] NONE = new byte[0];

    public long channelId;
    public long token;
    public Op op = Op.READ;
    /** 0 on success, otherwise an errno value (Linux numbering). */
    public int err;
    /** Read: the input has ended, and {@code bytes} is empty. */
    public boolean eof;
    /** Read: the data read (never null). */
    public byte[] bytes = NONE;
    /** Write: how many bytes were written. */
    public long written;
    /** When {@code err} is nonzero, a description preferred to the errno text, or empty. */
    public String reason = "";
    /** Read, from a channel that labels its chunks: the label; 0 otherwise. */
    public long tag;
    /** Read: whether {@code bytes} is UTF-8 text. */
    public boolean text;

    public ChannelResult() {}

    /** A result for {@code op} with error {@code err} (0 for success). */
    public ChannelResult(long channelId, long token, Op op, int err) {
        this.channelId = channelId;
        this.token = token;
        this.op = op;
        this.err = err;
    }
}

package eco.kernel.elm.regex;

/**
 * SRELL's {@code groupname_mapper<char16_t>} (elm-kernel-cpp/vendor/srell.hpp:15670-15859): the
 * names of named capturing groups and the group numbers each name stands for. A name is a string
 * of UTF-16 units. {@code keysize_classno_} keeps the C++ layout: [count of names], then per name
 * [name length, number of groups, group numbers...].
 */
final class GroupNameMapper {
    private final StringBuilder names = new StringBuilder();
    private long[] k = new long[0];

    void clear() {
        names.setLength(0);
        k = new long[0];
    }

    /** {@code operator[](view)} (srell.hpp:15724-15740): the index into {@link #list} of the name's entry, or -1. */
    int find(CharSequence v) {
        int pos = 0;
        for (int i = 1; i < k.length;) {
            long keysize = k[i];
            long keynum = k[++i];
            if (keysize == v.length() && sameseq(pos, v)) {
                return i;
            }
            pos += (int) keysize;
            i += (int) keynum + 1;
        }
        return -1;
    }

    /** The raw layout array; {@code list(at)[0]} is a found entry's group count, followed by its numbers. */
    long at(int i) {
        return k[i];
    }

    /** {@code operator[](indexno)} (srell.hpp:15742-15758): the name whose list holds {@code indexno}, or "". */
    java.lang.String name(long indexno) {
        int pos = 0;
        for (int i = 1; i < k.length; ++i) {
            long keysize = k[i];
            for (long keynum = k[++i]; keynum != 0; --keynum) {
                if (k[++i] == indexno) {
                    return names.substring(pos, pos + (int) keysize);
                }
            }
            pos += (int) keysize;
        }
        return "";
    }

    /** {@code size} (srell.hpp:15760-15763): the number of distinct names. */
    long size() {
        return k.length != 0 ? k[0] : 0;
    }

    private void addNew(CharSequence gname, long gno) {
        int curpos = k.length;
        names.append(gname);
        k = java.util.Arrays.copyOf(k, curpos != 0 ? (curpos + 3) : 4);
        if (curpos != 0) {
            ++k[0];
        } else {
            k[curpos++] = 1;
        }
        k[curpos++] = gname.length();
        k[curpos++] = 1;
        k[curpos] = gno;
    }

    /**
     * {@code push_back} (srell.hpp:15765-15812): registers group {@code gno} under {@code gname};
     * false when the name is already used by a group that is not in a different alternative
     * ({@code dupranges} lists the alternatives' group number ranges).
     */
    boolean pushBack(CharSequence gname, long gno, LongArray dupranges) {
        int list = find(gname);
        if (list < 0) {
            addNew(gname, gno);
            return true;
        }
        int offset = list;
        long keynum = k[list];
        for (int i = 1; i <= keynum; ++i) {
            long no = k[list + i];
            for (int j = 0;; ++j) {
                if (j >= dupranges.size()) {
                    return false;
                }
                if (no < dupranges.get(j)) {
                    if ((j & 1) != 0) {
                        break;
                    }
                    return false;
                }
            }
        }
        long newkeynum = ++k[offset];
        int ins = offset + (int) newkeynum;
        long[] nk = new long[k.length + 1];
        System.arraycopy(k, 0, nk, 0, ins);
        nk[ins] = gno;
        System.arraycopy(k, ins, nk, ins + 1, k.length - ins);
        k = nk;
        return true;
    }

    /** {@code assign_number} (srell.hpp:15814-15834). */
    long assignNumber(CharSequence gname, long gno) {
        int list = find(gname);
        if (list < 0) {
            addNew(gname, gno);
            return gno;
        }
        return k[list + 1];
    }

    private boolean sameseq(int pos, CharSequence v) {
        for (int i = 0; i < v.length(); ++i, ++pos) {
            if (pos >= names.length() || names.charAt(pos) != v.charAt(i)) {
                return false;
            }
        }
        return true;
    }
}

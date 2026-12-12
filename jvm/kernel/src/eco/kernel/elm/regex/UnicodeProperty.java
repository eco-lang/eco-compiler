package eco.kernel.elm.regex;

/**
 * SRELL's {@code unicode_property} (elm-kernel-cpp/vendor/srell.hpp:14553-14660): the names and
 * code point ranges of the Unicode properties {@code \p{...}} accepts. The tables are SRELL's own
 * {@code propertynumbertable}, {@code positiontable} and {@code rangetable} (Unicode 17.0.0), as
 * {@link UnicodeTables} holds them.
 */
final class UnicodeProperty {
    private UnicodeProperty() {}

    /** {@code up_constants::error_property}. */
    static final long ERROR_PROPERTY = 0xFFFFFFFFL;
    /** {@code upid_error}. */
    private static final int UPID_ERROR = 0;

    private static final class Data {
        static final java.lang.String[] NAMES;
        static final int[] NAME_PNO;
        static final int[] POS_OFFSET;
        static final int[] POS_COUNT;
        static final int[] RANGES;

        static {
            java.lang.String text = UnicodeTables.namesText();
            java.util.ArrayList<java.lang.String> names = new java.util.ArrayList<>();
            java.util.ArrayList<Integer> pnos = new java.util.ArrayList<>();
            int at = 0;
            while (at < text.length()) {
                int eq = text.indexOf('=', at);
                int semi = text.indexOf(';', eq);
                names.add(text.substring(at, eq));
                pnos.add(Integer.parseInt(text.substring(eq + 1, semi)));
                at = semi + 1;
            }
            NAMES = names.toArray(new java.lang.String[0]);
            NAME_PNO = new int[pnos.size()];
            for (int i = 0; i < NAME_PNO.length; i++) {
                NAME_PNO[i] = pnos.get(i);
            }
            int[] pos = UnicodeTables.decode(UnicodeTables.posText());
            POS_OFFSET = new int[pos.length / 2];
            POS_COUNT = new int[pos.length / 2];
            for (int i = 0; i < POS_OFFSET.length; i++) {
                POS_OFFSET[i] = pos[2 * i];
                POS_COUNT[i] = pos[2 * i + 1];
            }
            int[] r = UnicodeTables.decode(UnicodeTables.rangesText());
            int prev = 0;
            for (int i = 0; i < r.length; i++) {
                prev += UnicodeTables.unzig(r[i]);
                r[i] = prev;
            }
            RANGES = r;
        }
    }

    /**
     * {@code lookup_property} (srell.hpp:14559-14574): the property number of {@code name=value},
     * or of {@code value} alone (a General_Category value, else a binary property) when
     * {@code name} is empty; {@link #ERROR_PROPERTY} when there is none.
     */
    static long lookupProperty(long[] name, long[] value) {
        int ptype = name.length > 0 ? lookupPropertyName(name) : UnicodeTables.UPTYPE_GC;
        int pno = lookupPropertyValue(value, Data.POS_OFFSET[ptype], Data.POS_COUNT[ptype]);
        if (pno == UPID_ERROR && name.length < 2) {
            ptype = UnicodeTables.UPTYPE_BP;
            pno = lookupPropertyValue(value, Data.POS_OFFSET[ptype], Data.POS_COUNT[ptype]);
        }
        return pno != UPID_ERROR ? pno : ERROR_PROPERTY;
    }

    /** The ranges of property {@code pno}, as first/last pairs: {@code ranges_address}. */
    static int rangesOffset(long pno) {
        return Data.POS_OFFSET[(int) pno] << 1;
    }

    /** {@code number_of_ranges} (srell.hpp:14581-14584). */
    static int numberOfRanges(long pno) {
        return Data.POS_COUNT[(int) pno];
    }

    /** The flat range table that {@link #rangesOffset} indexes. */
    static int[] rangeTable() {
        return Data.RANGES;
    }

    /** {@code is_valid_pno} (srell.hpp:14591-14594). */
    static boolean isValidPno(long pno) {
        return pno != ERROR_PROPERTY && pno <= UnicodeTables.MAX_PROPERTY_NUMBER;
    }

    /** {@code is_pos} (srell.hpp:14596-14599): a property of strings. */
    static boolean isPos(long pno) {
        return pno > UnicodeTables.MAX_PROPERTY_NUMBER && pno <= UnicodeTables.MAX_POS_NUMBER;
    }

    private static int lookupPropertyName(long[] name) {
        return lookupPropertyValue(name, 1, Data.NAME_PNO[0]);
    }

    /** {@code lookup_property_value} (srell.hpp:14614-14637): a binary search of one name segment. */
    private static int lookupPropertyValue(long[] value, int offset, int count) {
        int base = offset;
        while (count != 0) {
            int mid = count >>> 1;
            int cmp = compare(value, Data.NAMES[base + mid]);
            if (cmp < 0) {
                count = mid;
            } else if (cmp > 0) {
                ++mid;
                count -= mid;
                base += mid;
            } else {
                return Data.NAME_PNO[base + mid];
            }
        }
        return UPID_ERROR;
    }

    /** {@code compare} (srell.hpp:14639-14649): the names hold ASCII only. */
    private static int compare(long[] value, java.lang.String pname) {
        for (int i = 0;; ++i) {
            if (i == value.length) {
                return i == pname.length() ? 0 : -1;
            }
            long pc = i < pname.length() ? pname.charAt(i) : 0;
            if (value[i] != pc) {
                return value[i] < pc ? -1 : 1;
            }
        }
    }
}

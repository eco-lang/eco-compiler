package org.commonmark.ext.gfm.tables.internal;

import java.util.ArrayList;
import java.util.List;
import org.commonmark.ext.gfm.tables.*;
import org.commonmark.internal.ParagraphParser;
import org.commonmark.node.Block;
import org.commonmark.node.Node;
import org.commonmark.node.SourceSpan;
import org.commonmark.parser.InlineParser;
import org.commonmark.parser.SourceLine;
import org.commonmark.parser.SourceLines;
import org.commonmark.parser.block.*;
import org.commonmark.text.Characters;

public class TableBlockParser extends AbstractBlockParser {

    private final TableBlock block = new TableBlock();
    private final List<SourceLine> rowLines = new ArrayList<>();
    private final List<TableCellInfo> columns;
    private final Integer maxCells;
    private int cells = 0;

    private boolean canHaveLazyContinuationLines = true;

    private TableBlockParser(List<TableCellInfo> columns, SourceLine headerLine, Integer maxCells) {
        this.columns = columns;
        this.rowLines.add(headerLine);
        this.maxCells = maxCells;
    }

    @Override
    public boolean canHaveLazyContinuationLines() {
        return canHaveLazyContinuationLines;
    }

    @Override
    public Block getBlock() {
        return block;
    }

    /**
     * eco patch (vendor/commonmark-java/README.md): md4c's rule for the end of a table body, so that eco's two
     * backends parse the same tables. Every line that continues the table's containers is a row, unless it is
     * blank, indented by four or more columns (indented code), a thematic break, or the start of a list item or
     * a block quote; and no row is added by lazy continuation. (Upstream: a row is a line holding a pipe that is
     * not only a pipe, lazily too.)
     */
    @Override
    public BlockContinue tryContinue(ParserState state) {
        canHaveLazyContinuationLines = false;
        if (state.isBlank() || state.getIndent() >= 4) {
            return BlockContinue.none();
        }
        CharSequence content = state.getLine().getContent();
        int at = state.getNextNonSpaceIndex();
        if (isThematicBreak(content, at) || isContainerMark(content, at)) {
            return BlockContinue.none();
        }
        return BlockContinue.atIndex(state.getIndex());
    }

    /** md4c's md_is_hr_line: three or more of one of -, _, * with only spaces and tabs around them. */
    private static boolean isThematicBreak(CharSequence s, int at) {
        char c = s.charAt(at);
        if (c != '-' && c != '_' && c != '*') {
            return false;
        }
        int n = 0;
        for (int i = at; i < s.length(); i++) {
            char d = s.charAt(i);
            if (d == c) {
                n++;
            } else if (d != ' ' && d != '\t' && d != '\n' && d != '\r') {
                return false;
            }
        }
        return n >= 3;
    }

    /**
     * md4c's md_is_container_mark: a block quote marker, a bullet (-, +, *) or an ordered marker (1 to 9 digits
     * then . or )) followed by a space, a tab or the end of the line.
     */
    private static boolean isContainerMark(CharSequence s, int at) {
        char c = s.charAt(at);
        if (c == '>') {
            return true;
        }
        int after;
        if (c == '-' || c == '+' || c == '*') {
            after = at + 1;
        } else {
            int i = at;
            while (i < s.length() && i - at < 9 && s.charAt(i) >= '0' && s.charAt(i) <= '9') {
                i++;
            }
            if (i == at || i >= s.length() || (s.charAt(i) != '.' && s.charAt(i) != ')')) {
                return false;
            }
            after = i + 1;
        }
        if (after >= s.length()) {
            return true;
        }
        char d = s.charAt(after);
        return d == ' ' || d == '\t' || d == '\n' || d == '\r';
    }

    @Override
    public void addLine(SourceLine line) {
        rowLines.add(line);
    }

    @Override
    public void parseInlines(InlineParser inlineParser) {
        List<SourceSpan> sourceSpans = block.getSourceSpans();

        SourceSpan headerSourceSpan = !sourceSpans.isEmpty() ? sourceSpans.get(0) : null;
        Node head = new TableHead();
        if (headerSourceSpan != null) {
            head.addSourceSpan(headerSourceSpan);
        }
        block.appendChild(head);

        TableRow headerRow = new TableRow();
        headerRow.setSourceSpans(head.getSourceSpans());
        head.appendChild(headerRow);

        List<SourceLine> headerCells = split(rowLines.get(0));
        // eco patch: the delimiter row's column count, the header padded or cut to it (md4c).
        int headerColumns = columns.size();
        for (int i = 0; i < headerColumns; i++) {
            SourceLine cell = i < headerCells.size() ? headerCells.get(i) : SourceLine.of("", null);
            TableCell tableCell = parseCell(cell, i, inlineParser);
            tableCell.setHeader(true);
            headerRow.appendChild(tableCell);
        }

        TableBody body = null;
        // Body starts at index 2. 0 is header, 1 is separator.
        for (int rowIndex = 2; rowIndex < rowLines.size(); rowIndex++) {
            SourceLine rowLine = rowLines.get(rowIndex);
            SourceSpan sourceSpan =
                    rowIndex < sourceSpans.size() ? sourceSpans.get(rowIndex) : null;
            List<SourceLine> cells = split(rowLine);
            TableRow row = new TableRow();
            if (sourceSpan != null) {
                row.addSourceSpan(sourceSpan);
            }

            // Body can not have more columns than head
            for (int i = 0; i < headerColumns; i++) {
                SourceLine cell = i < cells.size() ? cells.get(i) : SourceLine.of("", null);
                TableCell tableCell = parseCell(cell, i, inlineParser);
                row.appendChild(tableCell);
            }

            if (body == null) {
                // It's valid to have a table without body. In that case, don't add an empty
                // TableBody node.
                body = new TableBody();
                block.appendChild(body);
            }
            body.appendChild(row);
            body.addSourceSpan(sourceSpan);
        }
    }

    private TableCell parseCell(SourceLine cell, int column, InlineParser inlineParser) {
        if (maxCells != null) {
            if (cells >= maxCells) {
                throw new IllegalArgumentException(
                        "Aborting parsing because maximum number of cells reached (maxCells = "
                                + maxCells
                                + ")");
            }
            cells++;
        }
        TableCell tableCell = new TableCell();
        SourceSpan sourceSpan = cell.getSourceSpan();
        if (sourceSpan != null) {
            tableCell.addSourceSpan(sourceSpan);
        }

        if (column < columns.size()) {
            TableCellInfo cellInfo = columns.get(column);
            tableCell.setAlignment(cellInfo.getAlignment());
            tableCell.setWidth(cellInfo.getWidth());
        }

        CharSequence content = cell.getContent();
        int start = Characters.skipSpaceTab(content, 0, content.length());
        int end = Characters.skipSpaceTabBackwards(content, content.length() - 1, start);
        inlineParser.parse(SourceLines.of(cell.substring(start, end + 1)), tableCell);

        return tableCell;
    }

    /**
     * eco patch: the end of the backtick run of exactly {@code n} backticks that closes a code span opened just
     * before {@code from}, searching up to {@code end}; -1 when there is none.
     */
    private static int codeSpanEnd(CharSequence row, int from, int end, int n) {
        int i = from;
        while (i < end) {
            if (row.charAt(i) != '`') {
                i++;
                continue;
            }
            int j = i;
            while (j < end && row.charAt(j) == '`') {
                j++;
            }
            if (j - i == n) {
                return j;
            }
            i = j;
        }
        return -1;
    }

    private static List<SourceLine> split(SourceLine line) {
        CharSequence row = line.getContent();
        int nonSpace = Characters.skipSpaceTab(row, 0, row.length());
        int cellStart = nonSpace;
        int cellEnd = row.length();
        if (row.charAt(nonSpace) == '|') {
            // This row has leading/trailing pipes - skip the leading pipe
            cellStart = nonSpace + 1;
            // Strip whitespace from the end but not the pipe or we could miss an empty ("||") cell
            int nonSpaceEnd = Characters.skipSpaceTabBackwards(row, row.length() - 1, cellStart);
            cellEnd = nonSpaceEnd + 1;
        }
        List<SourceLine> cells = new ArrayList<>();
        StringBuilder sb = new StringBuilder();
        // eco patch (vendor/commonmark-java/README.md): md4c's cell boundaries. A backslash and the character
        // after it stay as they are (so `\|` is no boundary and reaches inline parsing as an escape), and a pipe
        // inside a code span (a backtick run up to the next run of the same length) is no boundary. Upstream
        // splits at every pipe not preceded by a backslash and passes `\|` on as `|`.
        for (int i = cellStart; i < cellEnd; i++) {
            char c = row.charAt(i);
            switch (c) {
                case '\\':
                    sb.append(c);
                    if (i + 1 < cellEnd) {
                        sb.append(row.charAt(++i));
                    }
                    break;
                case '`': {
                    int runEnd = i;
                    while (runEnd < cellEnd && row.charAt(runEnd) == '`') {
                        runEnd++;
                    }
                    int closeEnd = codeSpanEnd(row, runEnd, cellEnd, runEnd - i);
                    int stop = closeEnd < 0 ? runEnd : closeEnd;
                    sb.append(row, i, stop);
                    i = stop - 1;
                    break;
                }
                case '|':
                    String content = sb.toString();

                    cells.add(SourceLine.of(content, line.substring(cellStart, i).getSourceSpan()));
                    sb.setLength(0);
                    // + 1 to skip the pipe itself for the next cell's span
                    cellStart = i + 1;
                    break;
                default:
                    sb.append(c);
            }
        }
        if (sb.length() > 0) {
            String content = sb.toString();
            cells.add(
                    SourceLine.of(
                            content,
                            line.substring(cellStart, line.getContent().length()).getSourceSpan()));
        }
        return cells;
    }

    // Examples of valid separators:
    //
    // |-
    // -|
    // |-|
    // -|-
    // |-|-|
    // --- | ---
    private static List<TableCellInfo> parseSeparator(CharSequence s) {
        List<TableCellInfo> columns = new ArrayList<>();
        int pipes = 0;
        boolean valid = false;
        int i = 0;
        int width = 0;
        while (i < s.length()) {
            char c = s.charAt(i);
            switch (c) {
                case '|':
                    i++;
                    pipes++;
                    if (pipes > 1) {
                        // More than one adjacent pipe not allowed
                        return null;
                    }
                    // Need at lest one pipe, even for a one column table
                    valid = true;
                    break;
                case '-':
                case ':':
                    if (pipes == 0 && !columns.isEmpty()) {
                        // Need a pipe after the first column (first column doesn't need to start
                        // with one)
                        return null;
                    }
                    boolean left = false;
                    boolean right = false;
                    if (c == ':') {
                        left = true;
                        i++;
                        width++;
                    }
                    boolean haveDash = false;
                    while (i < s.length() && s.charAt(i) == '-') {
                        i++;
                        width++;
                        haveDash = true;
                    }
                    if (!haveDash) {
                        // Need at least one dash
                        return null;
                    }
                    if (i < s.length() && s.charAt(i) == ':') {
                        right = true;
                        i++;
                        width++;
                    }
                    columns.add(new TableCellInfo(getAlignment(left, right), width));
                    width = 0;
                    // Next, need another pipe
                    pipes = 0;
                    break;
                case ' ':
                case '\t':
                    // White space is allowed between pipes and columns
                    i++;
                    break;
                default:
                    // Any other character is invalid
                    return null;
            }
        }
        if (!valid) {
            return null;
        }
        return columns;
    }

    private static TableCell.Alignment getAlignment(boolean left, boolean right) {
        if (left && right) {
            return TableCell.Alignment.CENTER;
        } else if (left) {
            return TableCell.Alignment.LEFT;
        } else if (right) {
            return TableCell.Alignment.RIGHT;
        } else {
            return null;
        }
    }

    public static class Factory extends AbstractBlockParserFactory {

        private final Integer maxCells;

        public Factory(Integer maxCells) {
            this.maxCells = maxCells;
        }

        @Override
        public BlockStart tryStart(ParserState state, MatchedBlockParser matchedBlockParser) {
            List<SourceLine> paragraphLines = matchedBlockParser.getParagraphLines().getLines();
            // eco patch (vendor/commonmark-java/README.md): as md4c, only a paragraph of one line, counting
            // the lines that became link reference definitions, can become a table's header (upstream: the
            // last line of any paragraph).
            if (paragraphLines.size() != 1
                    || (matchedBlockParser.getMatchedBlockParser() instanceof ParagraphParser paragraphParser
                            && paragraphParser.ecoLineCount() != 1)) {
                return BlockStart.none();
            }
            // eco patch: as md4c, the header line needs no pipe and may have any number of cells; the
            // delimiter row alone gives the column count (upstream: a header line holding a pipe, with no more
            // cells than the delimiter row has columns).
            SourceLine line = state.getLine();
            // eco patch: a list item start ("- " and more) wins over a delimiter row, as in md4c.
            if (startsListItem(line.getContent(), state.getNextNonSpaceIndex())) {
                return BlockStart.none();
            }
            SourceLine separatorLine = line.substring(state.getIndex(), line.getContent().length());
            List<TableCellInfo> columns = parseSeparator(separatorLine.getContent());
            if (columns != null && !columns.isEmpty()) {
                SourceLine paragraph = paragraphLines.get(paragraphLines.size() - 1);
                var parser = new TableBlockParser(columns, paragraph, maxCells);
                return BlockStart.of(parser)
                        .atIndex(state.getIndex())
                        .replaceParagraphLines(1);
            }
            return BlockStart.none();
        }
    }

    /** eco patch: whether {@code s} has a bullet "-" at {@code at}, then a space or tab, then more than blanks. */
    private static boolean startsListItem(CharSequence s, int at) {
        if (at + 1 >= s.length() || s.charAt(at) != '-' || (s.charAt(at + 1) != ' ' && s.charAt(at + 1) != '\t')) {
            return false;
        }
        return Characters.skipSpaceTab(s, at + 1, s.length()) < s.length();
    }

    private static class TableCellInfo {
        private final TableCell.Alignment alignment;
        private final int width;

        public TableCell.Alignment getAlignment() {
            return alignment;
        }

        public int getWidth() {
            return width;
        }

        public TableCellInfo(TableCell.Alignment alignment, int width) {
            this.alignment = alignment;
            this.width = width;
        }
    }
}

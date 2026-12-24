// The native regex kernel and the JVM one are meant to fold case and classify characters alike. The native one uses
// SRELL, a regex library vendored as one header, which carries its own Unicode tables. This program prints those tables
// as text, so that the JVM kernel, which is written in Java, can be given the same data.
//
// `gen_regex_tables.py`, beside this file, compiles and runs the program, parses what it prints, and writes
// `elm-kernel/jvm/src/eco/kernel/elm/regex/UnicodeTables.java`. The script must change with the output format. The
// tables are internals of SRELL, in `srell::re_detail`, and the program is written for version 4.140 of it.
//
// There are two groups of tables. The first is Unicode simple case folding, which maps one code point to one code
// point, and the reverse, which gives the code points that have the same folding. The second is character properties,
// such as `General_Category=Letter`. SRELL gives each property a number and keeps three tables:
//
// - The name table pairs names with numbers. Entry 0 has no name, and its number is the count of the names that follow
//   it for General_Category, Script and Script_Extensions, the properties that take a value. After those come four
//   segments: the values of General_Category, the binary properties, such as `Alphabetic`, the values of Script, and
//   the values of Script_Extensions. The names counted by entry 0 are sorted, and so are those in each segment, because
//   SRELL finds them by binary search.
// - The position table is indexed by number and gives an offset and a count. Entry 0 stands for no property. Numbers 1
//   to 4 are the property types, in the order binary, General_Category, Script and Script_Extensions, and each of their
//   entries locates that type's segment of the name table. From 5 on an entry locates a property's data in the range
//   table, in pairs of values. The count for Assigned is 0, because SRELL computes that property as the complement of
//   Unassigned.
// - The range table holds the first and last code point of each range. The properties with the highest numbers are
//   sets of strings, such as emoji sequences. Their data is packed in another way, but still measured in pairs.
//
// The output is lines of a keyword and its values, in this order. Code points and the values of the range table are in
// hexadecimal, other numbers in decimal.
//
//   UCF_MAX <cp>                  the last code point the folding table covers
//   REV_MAX <cp>                  the last code point the reverse table covers
//   F <cp> <folded>               a code point that folds to another
//   R <cp> <variant>...           a code point with a reverse set, and the set: the folded form first, `cp` included
//   MAXPROP <n>                   the highest number of a property that is a set of single code points
//   MAXPOS <n>                    the highest number of all
//   IDS <n> <n> <n> <n> <n>       the numbers of ID_Start, ID_Continue, Unassigned, Assigned and the type
//                                 General_Category
//   P <number> <offset> <count>   an entry of the position table
//   N <index> <name> <number>     an entry of the name table, with `-` for an empty name
//   RANGELEN <n>                  how many values of the range table follow, up to 16 to a line, without a keyword
//   END
#include "srell.hpp"  // elm-kernel/vendor (-I)
#include <cstdio>
using namespace srell::re_detail;
/// Prints the tables to standard output in the format above. Does not check for write errors.
int main() {
  typedef ucf_internal::ucfdata U;
  std::printf("UCF_MAX %X\nREV_MAX %X\n", (unsigned)U::ucf_maxcodepoint, (unsigned)U::rev_maxcodepoint);
  for (ui_l32 cp = 0; cp <= U::ucf_maxcodepoint; ++cp) {
    ui_l32 f = unicode_case_folding::do_casefolding(cp);
    if (f != cp) std::printf("F %X %X\n", cp, f);
  }
  for (ui_l32 cp = 0; cp <= U::rev_maxcodepoint; ++cp) {
    const ui_l32 off = U::rev_indextable[U::rev_segmenttable[cp >> 8] + (cp & 0xff)];
    const ui_l32 *p = &U::rev_charsettable[off];
    if (*p == 0) continue;
    std::printf("R %X", cp);
    for (int k = 0; p[k] != 0 && k < (int)U::rev_maxset; ++k) std::printf(" %X", p[k]);
    std::printf("\n");
  }
  typedef up_internal::updata D;
  const int npos = up_constants::upid_max_pos_number + 1;
  std::printf("MAXPROP %d\nMAXPOS %d\n", (int)up_constants::upid_max_property_number, (int)up_constants::upid_max_pos_number);
  std::printf("IDS %d %d %d %d %d\n", (int)up_constants::bp_ID_Start, (int)up_constants::bp_ID_Continue, (int)up_constants::gc_Unassigned, (int)up_constants::bp_Assigned, (int)up_constants::uptype_gc);
  ui_l32 maxrange = 0;
  for (int i = 0; i < npos; ++i) {
    std::printf("P %d %u %u\n", i, D::positiontable[i].offset, D::positiontable[i].numofpairs);
  }
  // SRELL does not state the size of the name table, so it is taken to end where its last segment does.
  int nnames = 1 + D::propertynumbertable[0].pno;
  for (int t = 1; t <= 4; ++t) { int e = D::positiontable[t].offset + D::positiontable[t].numofpairs; if (e > nnames) nnames = e; }
  for (int i = 0; i < nnames; ++i) std::printf("N %d %s %d\n", i, D::propertynumbertable[i].name[0] ? D::propertynumbertable[i].name : "-", D::propertynumbertable[i].pno);
  // The size of the range table is not stated either. Entries 1 to 4 are left out because they locate names.
  for (int i = 5; i < npos; ++i) {
    ui_l32 e = (D::positiontable[i].offset + D::positiontable[i].numofpairs) * 2;
    if (e > maxrange) maxrange = e;
  }
  std::printf("RANGELEN %u\n", maxrange);
  for (ui_l32 i = 0; i < maxrange; ++i) std::printf("%X%c", D::rangetable[i], (i % 16 == 15) ? '\n' : ' ');
  std::printf("\nEND\n");
}

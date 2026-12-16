// Dumps the Unicode tables of the vendored SRELL 4.140 (case folding and properties) as text for
// gen_regex_tables.py, which writes elm-kernel/jvm/src/eco/kernel/elm/regex/UnicodeTables.java.
#include "srell.hpp"  // elm-kernel/vendor (-I)
#include <cstdio>
using namespace srell::re_detail;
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
  // property-name table: entry 0's pno = count of names; entries are sorted segments
  // positiontable size: upid_max_pos_number + 1
  const int npos = up_constants::upid_max_pos_number + 1;
  std::printf("MAXPROP %d\nMAXPOS %d\n", (int)up_constants::upid_max_property_number, (int)up_constants::upid_max_pos_number);
  std::printf("IDS %d %d %d %d %d\n", (int)up_constants::bp_ID_Start, (int)up_constants::bp_ID_Continue, (int)up_constants::gc_Unassigned, (int)up_constants::bp_Assigned, (int)up_constants::uptype_gc);
  ui_l32 maxrange = 0;
  for (int i = 0; i < npos; ++i) {
    std::printf("P %d %u %u\n", i, D::positiontable[i].offset, D::positiontable[i].numofpairs);
  }
  // number of names: compute max index referenced by positiontable[1..4] (value lists) and [0].pno
  int nnames = 1 + D::propertynumbertable[0].pno;
  for (int t = 1; t <= 4; ++t) { int e = D::positiontable[t].offset + D::positiontable[t].numofpairs; if (e > nnames) nnames = e; }
  for (int i = 0; i < nnames; ++i) std::printf("N %d %s %d\n", i, D::propertynumbertable[i].name[0] ? D::propertynumbertable[i].name : "-", D::propertynumbertable[i].pno);
  // rangetable length: max over positiontable[5..npos) of (offset+num)*2 for props; pos entries are sequences
  for (int i = 5; i < npos; ++i) {
    ui_l32 e = (D::positiontable[i].offset + D::positiontable[i].numofpairs) * 2;
    if (e > maxrange) maxrange = e;
  }
  std::printf("RANGELEN %u\n", maxrange);
  for (ui_l32 i = 0; i < maxrange; ++i) std::printf("%X%c", D::rangetable[i], (i % 16 == 15) ? '\n' : ' ');
  std::printf("\nEND\n");
}

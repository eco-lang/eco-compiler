//===- RuntimeSymbols.cpp - JIT Symbol Registration for Eco Runtime -------===//

#include "RuntimeSymbols.h"

#include "EcoJIT.h"

#include "llvm/ExecutionEngine/Orc/Core.h"
#include "llvm/ExecutionEngine/Orc/SelfExecutorProcessControl.h"
#include "llvm/ExecutionEngine/Orc/Mangling.h"
#include "llvm/IR/DataLayout.h"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../allocator/RuntimeExports.h"
#include "../allocator/PermanentSpace.hpp"
#include "../allocator/ValueHash.hpp"

#include "../allocator/ElmBytesRuntime.h"

#include "KernelExports.h"

using namespace mlir;

namespace eco {

// Returns the map from each name listed below, mangled by `interner`, to the
// address of that function in this process, as an exported absolute symbol.
static llvm::orc::SymbolMap buildRuntimeSymbolMap(
    llvm::orc::MangleAndInterner interner) {
    llvm::orc::SymbolMap symbolMap;

        // Heap allocation functions.
        symbolMap[interner("eco_alloc_custom")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_custom),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_custom_hash_slot")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_custom_hash_slot),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_hashed_view_hash")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_hashed_view_hash),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_cons")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_cons),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_tuple2")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_tuple2),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_tuple3")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_tuple3),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_string")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_string),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_string_literal")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_string_literal),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_string_literal_utf8")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_string_literal_utf8),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_literal_fill")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_literal_fill),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_literal_utf8_fill")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_literal_utf8_fill),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_closure")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_closure),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_closure_k")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_closure_k),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_intern_closure0")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_intern_closure0),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_int")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_int),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_float")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_float),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_char),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_allocate")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_allocate),
                llvm::JITSymbolFlags::Exported);

        // Inline nursery allocation: the bump-state accessor and the slow path. The
        // `__eco_alloc_inline` marker is deliberately not mapped; `RuntimeSymbols.h` says why.
        symbolMap[interner("eco_bump_state")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_bump_state),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_inline_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_inline_slow),
                llvm::JITSymbolFlags::Exported);
        // Typed field getters (tuples, records, arrays), the hybrid list head / tail of chunked-list
        // mode, and the dispatch-census hooks (ECO_DISPATCH_STATS).
        symbolMap[interner("eco_ctor_census_mark")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_ctor_census_mark),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_ctor_census_count")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_ctor_census_count),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_gencall_stats")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_gencall_stats),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_dispatch_stats_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_dispatch_stats_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_array_get_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_array_get_char),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_array_get_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_array_get_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_array_get_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_array_get_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_record_get_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_record_get_char),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_record_get_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_record_get_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_record_get_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_record_get_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple2_get0_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple2_get0_char),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple2_get0_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple2_get0_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple2_get0_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple2_get0_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple2_get1_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple2_get1_char),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple2_get1_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple2_get1_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple2_get1_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple2_get1_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple3_get0_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple3_get0_char),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple3_get0_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple3_get0_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple3_get0_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple3_get0_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple3_get1_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple3_get1_char),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple3_get1_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple3_get1_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple3_get1_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple3_get1_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple3_get2_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple3_get2_char),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple3_get2_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple3_get2_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_tuple3_get2_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_tuple3_get2_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_list_head_hybrid")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_list_head_hybrid),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_list_tail_hybrid")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_list_tail_hybrid),
                llvm::JITSymbolFlags::Exported);
        // libm functions the lowering calls directly (Basics.acos / asin / atan / atan2).
        symbolMap[interner("acos")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(static_cast<double (*)(double)>(&::acos)),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("asin")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(static_cast<double (*)(double)>(&::asin)),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("atan")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(static_cast<double (*)(double)>(&::atan)),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("atan2")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(static_cast<double (*)(double, double)>(&::atan2)),
                llvm::JITSymbolFlags::Exported);
        // Called at the start of @main in chunked-list mode (EcoToLLVM).
        symbolMap[interner("eco_enable_list_chunks")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_enable_list_chunks),
                llvm::JITSymbolFlags::Exported);

        // Slow path of a hoisted nursery capacity check.
        symbolMap[interner("eco_ensure_nursery_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_ensure_nursery_slow),
                llvm::JITSymbolFlags::Exported);

        // Fast allocation functions, which never collect and return 0 when the nursery has no room.
        symbolMap[interner("eco_alloc_custom_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_custom_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_cons_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_cons_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_tuple2_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_tuple2_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_tuple3_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_tuple3_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_record_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_record_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_string_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_string_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_closure_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_closure_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_int_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_int_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_float_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_float_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_char_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_char_fast),
                llvm::JITSymbolFlags::Exported);

        // Slow allocation functions, which may collect.
        symbolMap[interner("eco_alloc_custom_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_custom_slow),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_cons_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_cons_slow),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_tuple2_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_tuple2_slow),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_tuple3_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_tuple3_slow),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_record_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_record_slow),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_string_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_string_slow),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_closure_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_closure_slow),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_closure_group_l")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_closure_group_l),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_int_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_int_slow),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_float_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_float_slow),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_char_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_char_slow),
                llvm::JITSymbolFlags::Exported);

        // Region allocation: the fast form returns null when the nursery has no room, the slow one
        // may collect.
        symbolMap[interner("eco_gc_alloc_region_fast")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_gc_alloc_region_fast),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_gc_alloc_region_slow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_gc_alloc_region_slow),
                llvm::JITSymbolFlags::Exported);

        // Init-at-pointer functions (for group allocation).
        symbolMap[interner("eco_init_int_at")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_init_int_at),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_init_float_at")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_init_float_at),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_init_char_at")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_init_char_at),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_init_cons_at")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_init_cons_at),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_init_tuple2_at")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_init_tuple2_at),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_init_tuple3_at")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_init_tuple3_at),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_init_record_at")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_init_record_at),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_init_custom_at")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_init_custom_at),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_init_string_at")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_init_string_at),
                llvm::JITSymbolFlags::Exported);

        // Field store functions.
        symbolMap[interner("eco_store_field")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_field),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_field_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_field_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_field_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_field_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_set_unboxed")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_set_unboxed),
                llvm::JITSymbolFlags::Exported);

        // Record allocation and field store functions.
        symbolMap[interner("eco_alloc_record")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_record),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_record_field")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_record_field),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_record_field_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_record_field_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_record_field_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_record_field_f64),
                llvm::JITSymbolFlags::Exported);

        // Allocators whose fields are filled afterwards, and the stores that fill them.
        symbolMap[interner("eco_alloc_tuple2_uninit")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_tuple2_uninit),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_tuple3_uninit")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_tuple3_uninit),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_alloc_cons_uninit")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_alloc_cons_uninit),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_tuple_field")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_tuple_field),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_tuple_field_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_tuple_field_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_tuple_field_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_tuple_field_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_cons_head")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_cons_head),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_cons_head_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_cons_head_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_cons_head_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_cons_head_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_store_cons_tail")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_store_cons_tail),
                llvm::JITSymbolFlags::Exported);

        // Closure operations.
        symbolMap[interner("eco_apply_closure")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_apply_closure),
                llvm::JITSymbolFlags::Exported);
        // Typed-args entry point for generic apply.
        symbolMap[interner("eco_apply_closure_typed")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_apply_closure_typed),
                llvm::JITSymbolFlags::Exported);
        // Typed-result entry point: the result is written to a caller-supplied slot, converted to
        // the kind the caller asks for.
        symbolMap[interner("eco_apply_closure_eval")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_apply_closure_eval),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_pap_extend_l")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_pap_extend_l),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_closure_call_saturated")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_closure_call_saturated),
                llvm::JITSymbolFlags::Exported);
        // Typed-result form of eco_closure_call_saturated.
        symbolMap[interner("eco_closure_call_saturated_eval")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_closure_call_saturated_eval),
                llvm::JITSymbolFlags::Exported);

        // Runtime utilities.
        symbolMap[interner("eco_crash")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_crash),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_dbg_print")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_dbg_print),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_dbg_print_int")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_dbg_print_int),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_dbg_print_float")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_dbg_print_float),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_dbg_print_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_dbg_print_char),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_dbg_print_typed")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_dbg_print_typed),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_register_type_graph")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_register_type_graph),
                llvm::JITSymbolFlags::Exported);

        // GC interface.
        symbolMap[interner("eco_safepoint")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_safepoint),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_minor_gc")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_minor_gc),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_major_gc")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_major_gc),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_gc_add_root")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_gc_add_root),
                llvm::JITSymbolFlags::Exported);
        // CAF memo guard, called on a caf_memo thunk's result.
        symbolMap[interner("eco_caf_promote")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_caf_promote),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_gc_remove_root")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_gc_remove_root),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_gc_jit_root_count")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_gc_jit_root_count),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_gc_stack_range_point")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_gc_stack_range_point),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_gc_push_stack_range")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_gc_push_stack_range),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_gc_restore_stack_range_point")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_gc_restore_stack_range_point),
                llvm::JITSymbolFlags::Exported);

        // Tag extraction.
        symbolMap[interner("eco_get_header_tag")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_get_header_tag),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_get_custom_ctor")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_get_custom_ctor),
                llvm::JITSymbolFlags::Exported);

        // Arithmetic helpers.
        symbolMap[interner("eco_int_pow")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_int_pow),
                llvm::JITSymbolFlags::Exported);

        // The value hash (eco.hash, ValueHash.hpp).
        for (auto [name, fn] : {std::pair<const char*, void*>{"eco_hash_value", reinterpret_cast<void*>(&eco_hash_value)},
                                {"eco_hash_string", reinterpret_cast<void*>(&eco_hash_string)},
                                {"eco_hash_i64", reinterpret_cast<void*>(&eco_hash_i64)},
                                {"eco_hash_f64", reinterpret_cast<void*>(&eco_hash_f64)},
                                {"eco_hash_char", reinterpret_cast<void*>(&eco_hash_char)},
                                {"eco_hash_mix_string", reinterpret_cast<void*>(&eco_hash_mix_string)},
                                {"eco_hash_walk", reinterpret_cast<void*>(&eco_hash_walk)}}) {
            symbolMap[interner(name)] = llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(fn), llvm::JITSymbolFlags::Exported);
        }

        // Array cloning (for immutable Array.set operations).
        symbolMap[interner("eco_clone_array")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_clone_array),
                llvm::JITSymbolFlags::Exported);

        symbolMap[interner("eco_array_check_kind")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_array_check_kind),
                llvm::JITSymbolFlags::Exported);

        // The result arrays of the JsArray span templates (plans/eco-span-03).
        symbolMap[interner("eco_array_builder_alloc")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_array_builder_alloc),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_array_builder_finish")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_array_builder_finish),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_array_fill")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_array_fill),
                llvm::JITSymbolFlags::Exported);

        // HPointer conversion.
        symbolMap[interner("eco_resolve_hptr")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_resolve_hptr),
                llvm::JITSymbolFlags::Exported);

        // Slow path of an inlined dereference, taken when the object has a forward header.
        symbolMap[interner("eco_follow_forward")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_follow_forward),
                llvm::JITSymbolFlags::Exported);

        // Stale-pointer check in front of direct heap stores. Mapped in every build, although
        // calls to it are emitted only when the code generator is built with
        // ECO_LOWERING_VALIDATION, and it checks anything only in a runtime built with
        // ECO_HEAP_VALIDATE.
        symbolMap[interner("eco_validate_nursery_hptr_bits")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_validate_nursery_hptr_bits),
                llvm::JITSymbolFlags::Exported);

        // String.uncons without its Maybe (EcoUnconsFusion).
        symbolMap[interner("eco_string_uncons_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_uncons_char),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_uncons_rest")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_uncons_rest),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_data")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_data),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_leaves_mark")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_leaves_mark),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_leaves_push")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_leaves_push),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_leaf_at")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_leaf_at),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_leaves_pop")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_leaves_pop),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_check_width")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_check_width),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_flat")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_flat),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_extract")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_extract),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_view")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_view),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_utf8_strings_enabled")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_utf8_strings_enabled),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_builder_alloc")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_builder_alloc),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_scratch_mark")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_scratch_mark),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_scratch_push_cp")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_scratch_push_cp),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_scratch_push_unit")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_scratch_push_unit),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_string_scratch_finish")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_string_scratch_finish),
                llvm::JITSymbolFlags::Exported);

        // Constructor tag extraction (handles both heap objects and embedded constants).
        symbolMap[interner("eco_get_tag")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_get_tag),
                llvm::JITSymbolFlags::Exported);

        // List element access (handles both boxed and unboxed heads).
        symbolMap[interner("eco_cons_head_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_cons_head_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_cons_head_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_cons_head_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_cons_head_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_cons_head_char),
                llvm::JITSymbolFlags::Exported);

        // Typed Custom-field getters, called by the lowering of `eco.project.custom` to an i64,
        // f64 or i32 result.
        symbolMap[interner("eco_custom_get_i64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_custom_get_i64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_custom_get_f64")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_custom_get_f64),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("eco_custom_get_char")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_custom_get_char),
                llvm::JITSymbolFlags::Exported);

        // =================================================================
        // ByteFusion Runtime Symbols (for fused Bytes.Encode/Decode)
        // =================================================================

        // ByteBuffer operations
        symbolMap[interner("elm_alloc_bytebuffer")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_alloc_bytebuffer),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("elm_bytebuffer_len")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_bytebuffer_len),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("elm_bytebuffer_data")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_bytebuffer_data),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("elm_bytebuffer_builder_begin")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_bytebuffer_builder_begin),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("elm_bytebuffer_builder_end")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_bytebuffer_builder_end),
                llvm::JITSymbolFlags::Exported);

        // UTF-8 string operations
        symbolMap[interner("elm_utf8_width")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_utf8_width),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("elm_utf8_copy")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_utf8_copy),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("elm_utf8_decode")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_utf8_decode),
                llvm::JITSymbolFlags::Exported);

        // Encoder-tree operations (bytes-fusion escape hatch)
        symbolMap[interner("elm_encoder_size")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_encoder_size),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("elm_encoder_write_into")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_encoder_write_into),
                llvm::JITSymbolFlags::Exported);

        // Maybe operations for decoder results
        symbolMap[interner("elm_maybe_nothing")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_maybe_nothing),
                llvm::JITSymbolFlags::Exported);
        symbolMap[interner("elm_maybe_just")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_maybe_just),
                llvm::JITSymbolFlags::Exported);

        // List operations for fused byte decoders
        symbolMap[interner("elm_list_reverse")] =
            llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&elm_list_reverse),
                llvm::JITSymbolFlags::Exported);

        // =================================================================
        // Elm Kernel Function Symbols
        // =================================================================

        // Maps the function `name` under its own name. Expands to a statement that uses the
        // enclosing `symbolMap` and `interner`.
        #define KERNEL_SYM(name) \
            symbolMap[interner(#name)] = \
                llvm::orc::ExecutorSymbolDef( \
                    llvm::orc::ExecutorAddr::fromPtr(&name), \
                    llvm::JITSymbolFlags::Exported);

        // Basics module
        KERNEL_SYM(Elm_Kernel_Basics_acos)
        KERNEL_SYM(Elm_Kernel_Basics_asin)
        KERNEL_SYM(Elm_Kernel_Basics_atan)
        KERNEL_SYM(Elm_Kernel_Basics_atan2)
        KERNEL_SYM(Elm_Kernel_Basics_cos)
        KERNEL_SYM(Elm_Kernel_Basics_sin)
        KERNEL_SYM(Elm_Kernel_Basics_tan)
        KERNEL_SYM(Elm_Kernel_Basics_sqrt)
        KERNEL_SYM(Elm_Kernel_Basics_log)
        KERNEL_SYM(Elm_Kernel_Basics_e)
        KERNEL_SYM(Elm_Kernel_Basics_pi)
        // add, sub, mul and pow have `_Int` and `_Float` per-instance variants beside their boxed
        // polymorphic form.
        KERNEL_SYM(Elm_Kernel_Basics_add_Int)
        KERNEL_SYM(Elm_Kernel_Basics_add_Float)
        KERNEL_SYM(Elm_Kernel_Basics_add)
        KERNEL_SYM(Elm_Kernel_Basics_sub_Int)
        KERNEL_SYM(Elm_Kernel_Basics_sub_Float)
        KERNEL_SYM(Elm_Kernel_Basics_sub)
        KERNEL_SYM(Elm_Kernel_Basics_mul_Int)
        KERNEL_SYM(Elm_Kernel_Basics_mul_Float)
        KERNEL_SYM(Elm_Kernel_Basics_mul)
        KERNEL_SYM(Elm_Kernel_Basics_pow_Int)
        KERNEL_SYM(Elm_Kernel_Basics_pow_Float)
        KERNEL_SYM(Elm_Kernel_Basics_pow)
        KERNEL_SYM(Elm_Kernel_Basics_fdiv)
        KERNEL_SYM(Elm_Kernel_Basics_idiv)
        KERNEL_SYM(Elm_Kernel_Basics_modBy)
        KERNEL_SYM(Elm_Kernel_Basics_remainderBy)
        KERNEL_SYM(Elm_Kernel_Basics_ceiling)
        KERNEL_SYM(Elm_Kernel_Basics_floor)
        KERNEL_SYM(Elm_Kernel_Basics_round)
        KERNEL_SYM(Elm_Kernel_Basics_truncate)
        KERNEL_SYM(Elm_Kernel_Basics_toFloat)
        KERNEL_SYM(Elm_Kernel_Basics_isInfinite)
        KERNEL_SYM(Elm_Kernel_Basics_isNaN)
        KERNEL_SYM(Elm_Kernel_Basics_and)
        KERNEL_SYM(Elm_Kernel_Basics_or)
        KERNEL_SYM(Elm_Kernel_Basics_xor)
        KERNEL_SYM(Elm_Kernel_Basics_not)

        // Bitwise module
        KERNEL_SYM(Elm_Kernel_Bitwise_and)
        KERNEL_SYM(Elm_Kernel_Bitwise_or)
        KERNEL_SYM(Elm_Kernel_Bitwise_xor)
        KERNEL_SYM(Elm_Kernel_Bitwise_complement)
        KERNEL_SYM(Elm_Kernel_Bitwise_shiftLeftBy)
        KERNEL_SYM(Elm_Kernel_Bitwise_shiftRightBy)
        KERNEL_SYM(Elm_Kernel_Bitwise_shiftRightZfBy)

        // Char module
        KERNEL_SYM(Elm_Kernel_Char_fromCode)
        KERNEL_SYM(Elm_Kernel_Char_toCode)
        KERNEL_SYM(Elm_Kernel_Char_toLower)
        KERNEL_SYM(Elm_Kernel_Char_toUpper)
        KERNEL_SYM(Elm_Kernel_Char_toLocaleLower)
        KERNEL_SYM(Elm_Kernel_Char_toLocaleUpper)

        // String module
        KERNEL_SYM(Elm_Kernel_String_length)
        KERNEL_SYM(Elm_Kernel_String_append)
        KERNEL_SYM(Elm_Kernel_String_join)
        KERNEL_SYM(Elm_Kernel_String_cons)
        KERNEL_SYM(Elm_Kernel_String_uncons)
        KERNEL_SYM(Elm_Kernel_String_fromList)
        KERNEL_SYM(Elm_Kernel_String_slice)
        KERNEL_SYM(Elm_Kernel_String_split)
        KERNEL_SYM(Elm_Kernel_String_lines)
        KERNEL_SYM(Elm_Kernel_String_words)
        KERNEL_SYM(Elm_Kernel_String_reverse)
        KERNEL_SYM(Elm_Kernel_String_toUpper)
        KERNEL_SYM(Elm_Kernel_String_toLower)
        KERNEL_SYM(Elm_Kernel_String_trim)
        KERNEL_SYM(Elm_Kernel_String_trimLeft)
        KERNEL_SYM(Elm_Kernel_String_trimRight)
        KERNEL_SYM(Elm_Kernel_String_startsWith)
        KERNEL_SYM(Elm_Kernel_String_endsWith)
        KERNEL_SYM(Elm_Kernel_String_contains)
        KERNEL_SYM(Elm_Kernel_String_indexes)
        KERNEL_SYM(Elm_Kernel_String_toInt)
        KERNEL_SYM(Elm_Kernel_String_toFloat)
        KERNEL_SYM(Elm_Kernel_String_fromNumber)
        // Per-instance variants.
        KERNEL_SYM(Elm_Kernel_String_fromNumber_Int)
        KERNEL_SYM(Elm_Kernel_String_fromNumber_Float)
        KERNEL_SYM(Elm_Kernel_String_map)
        KERNEL_SYM(Elm_Kernel_String_filter)
        KERNEL_SYM(Elm_Kernel_String_any)
        KERNEL_SYM(Elm_Kernel_String_all)
        KERNEL_SYM(Elm_Kernel_String_foldl)
        KERNEL_SYM(Elm_Kernel_String_foldr)
        // Unboxed-arg trampolines (eco.string.from_int / from_float lowering)
        KERNEL_SYM(elm_string_from_int)
        KERNEL_SYM(elm_string_from_double)

        // List module
        KERNEL_SYM(Elm_Kernel_List_cons)
        // Per-instance variants.
        KERNEL_SYM(Elm_Kernel_List_cons_Int)
        KERNEL_SYM(Elm_Kernel_List_cons_Float)
        KERNEL_SYM(Elm_Kernel_List_cons_Char)
        KERNEL_SYM(Elm_Kernel_List_fromArray)
        KERNEL_SYM(Elm_Kernel_List_toArray)
        KERNEL_SYM(Elm_Kernel_List_map2)
        KERNEL_SYM(Elm_Kernel_List_map3)
        KERNEL_SYM(Elm_Kernel_List_map4)
        KERNEL_SYM(Elm_Kernel_List_map5)
        KERNEL_SYM(Elm_Kernel_List_map2_Int)
        KERNEL_SYM(Elm_Kernel_List_map2_Float)
        KERNEL_SYM(Elm_Kernel_List_map2_Char)
        KERNEL_SYM(Elm_Kernel_List_map3_Int)
        KERNEL_SYM(Elm_Kernel_List_map3_Float)
        KERNEL_SYM(Elm_Kernel_List_map3_Char)
        KERNEL_SYM(Elm_Kernel_List_map4_Int)
        KERNEL_SYM(Elm_Kernel_List_map4_Float)
        KERNEL_SYM(Elm_Kernel_List_map4_Char)
        KERNEL_SYM(Elm_Kernel_List_map5_Int)
        KERNEL_SYM(Elm_Kernel_List_map5_Float)
        KERNEL_SYM(Elm_Kernel_List_map5_Char)
        KERNEL_SYM(Elm_Kernel_List_sortBy)
        KERNEL_SYM(Elm_Kernel_List_sortWith)

        // Utils module
        KERNEL_SYM(Elm_Kernel_Utils_compare)
        KERNEL_SYM(Elm_Kernel_Utils_equal)
        KERNEL_SYM(Elm_Kernel_Utils_notEqual)
        KERNEL_SYM(Elm_Kernel_Utils_lt)
        KERNEL_SYM(Elm_Kernel_Utils_le)
        KERNEL_SYM(Elm_Kernel_Utils_gt)
        KERNEL_SYM(Elm_Kernel_Utils_ge)
        KERNEL_SYM(Elm_Kernel_Utils_append)
        // Per-instance variants of Utils.compare.
        KERNEL_SYM(Elm_Kernel_Utils_compare_Int)
        KERNEL_SYM(Elm_Kernel_Utils_compare_Float)
        KERNEL_SYM(Elm_Kernel_Utils_compare_Char)
        // Per-instance variants of the equality and ordering functions.
        KERNEL_SYM(Elm_Kernel_Utils_equal_Int)
        KERNEL_SYM(Elm_Kernel_Utils_equal_Float)
        KERNEL_SYM(Elm_Kernel_Utils_equal_Char)
        KERNEL_SYM(Elm_Kernel_Utils_notEqual_Int)
        KERNEL_SYM(Elm_Kernel_Utils_notEqual_Float)
        KERNEL_SYM(Elm_Kernel_Utils_notEqual_Char)
        KERNEL_SYM(Elm_Kernel_Utils_lt_Int)
        KERNEL_SYM(Elm_Kernel_Utils_lt_Float)
        KERNEL_SYM(Elm_Kernel_Utils_lt_Char)
        KERNEL_SYM(Elm_Kernel_Utils_le_Int)
        KERNEL_SYM(Elm_Kernel_Utils_le_Float)
        KERNEL_SYM(Elm_Kernel_Utils_le_Char)
        KERNEL_SYM(Elm_Kernel_Utils_gt_Int)
        KERNEL_SYM(Elm_Kernel_Utils_gt_Float)
        KERNEL_SYM(Elm_Kernel_Utils_gt_Char)
        KERNEL_SYM(Elm_Kernel_Utils_ge_Int)
        KERNEL_SYM(Elm_Kernel_Utils_ge_Float)
        KERNEL_SYM(Elm_Kernel_Utils_ge_Char)
        // Order singleton getters for eco.{int,float,char}.cmp_order lowering
        KERNEL_SYM(Eco_Runtime_getOrderLT)
        KERNEL_SYM(Eco_Runtime_getOrderEQ)
        KERNEL_SYM(Eco_Runtime_getOrderGT)
        // Three-way compare helpers: eco.string.cmp_order / eco.string.cmp3
        // lowering, and the compare-case rewrite's boxed fallback.
        KERNEL_SYM(eco_string_cmp_order)
        KERNEL_SYM(eco_order_from_sign)
        KERNEL_SYM(eco_string_cmp3)
        // eco.string.eq lowering (plans/native-vs-js-gaps-2.md M4).
        KERNEL_SYM(eco_string_eq)
        // eco.string.append / eco.list.append lowering.
        KERNEL_SYM(eco_string_append)
        KERNEL_SYM(eco_list_append)
        // Utils.cmp3.
        KERNEL_SYM(Elm_Kernel_Utils_cmp3)

        // JsArray module
        KERNEL_SYM(Elm_Kernel_JsArray_empty)
        KERNEL_SYM(Elm_Kernel_JsArray_singleton)
        KERNEL_SYM(Elm_Kernel_JsArray_length)
        KERNEL_SYM(Elm_Kernel_JsArray_unsafeGet)
        KERNEL_SYM(Elm_Kernel_JsArray_unsafeSet)
        KERNEL_SYM(Elm_Kernel_JsArray_push)
        KERNEL_SYM(Elm_Kernel_JsArray_slice)
        KERNEL_SYM(Elm_Kernel_JsArray_appendN)
        KERNEL_SYM(Elm_Kernel_JsArray_initialize)
        KERNEL_SYM(Elm_Kernel_JsArray_initializeFromList)
        KERNEL_SYM(Elm_Kernel_JsArray_map)
        KERNEL_SYM(Elm_Kernel_JsArray_indexedMap)
        KERNEL_SYM(Elm_Kernel_JsArray_foldl)
        KERNEL_SYM(Elm_Kernel_JsArray_foldr)
        // Unboxed-arg trampolines (eco.array.* lowering)
        KERNEL_SYM(elm_array_empty)
        KERNEL_SYM(elm_array_singleton_int)
        KERNEL_SYM(elm_array_singleton_float)
        KERNEL_SYM(elm_array_singleton_char)
        KERNEL_SYM(elm_array_singleton_box)
        KERNEL_SYM(elm_array_push_int)
        KERNEL_SYM(elm_array_push_float)
        KERNEL_SYM(elm_array_push_char)
        KERNEL_SYM(elm_array_push_box)
        KERNEL_SYM(elm_array_slice)
        KERNEL_SYM(elm_array_append_n)
        // Per-instance JsArray variants.
        KERNEL_SYM(Elm_Kernel_Scheduler_succeed_Int)
        KERNEL_SYM(Elm_Kernel_Scheduler_succeed_Float)
        KERNEL_SYM(Elm_Kernel_Scheduler_succeed_Char)
        KERNEL_SYM(Elm_Kernel_Scheduler_fail_Int)
        KERNEL_SYM(Elm_Kernel_Scheduler_fail_Float)
        KERNEL_SYM(Elm_Kernel_Scheduler_fail_Char)
        KERNEL_SYM(Elm_Kernel_JsArray_singleton_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_singleton_Float)
        KERNEL_SYM(Elm_Kernel_JsArray_singleton_Char)
        KERNEL_SYM(Elm_Kernel_JsArray_unsafeGet_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_unsafeSet_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_unsafeSet_Float)
        KERNEL_SYM(Elm_Kernel_JsArray_unsafeSet_Char)
        KERNEL_SYM(Elm_Kernel_JsArray_push_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_push_Float)
        KERNEL_SYM(Elm_Kernel_JsArray_push_Char)
        KERNEL_SYM(Elm_Kernel_JsArray_slice_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_appendN_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_initialize_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_initializeFromList_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_indexedMap_Int)
        // Element-kind JsArray variants (the result's element type selects them).
        KERNEL_SYM(Elm_Kernel_JsArray_map_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_map_Float)
        KERNEL_SYM(Elm_Kernel_JsArray_map_Char)
        KERNEL_SYM(Elm_Kernel_JsArray_indexedMap_Int_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_indexedMap_Int_Float)
        KERNEL_SYM(Elm_Kernel_JsArray_indexedMap_Int_Char)
        KERNEL_SYM(Elm_Kernel_JsArray_initialize_Int_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_initialize_Int_Float)
        KERNEL_SYM(Elm_Kernel_JsArray_initialize_Int_Char)
        KERNEL_SYM(Elm_Kernel_JsArray_initializeFromList_Int_Int)
        KERNEL_SYM(Elm_Kernel_JsArray_initializeFromList_Int_Float)
        KERNEL_SYM(Elm_Kernel_JsArray_initializeFromList_Int_Char)

        // VirtualDom module
        KERNEL_SYM(Elm_Kernel_VirtualDom_text)
        KERNEL_SYM(Elm_Kernel_VirtualDom_node)
        KERNEL_SYM(Elm_Kernel_VirtualDom_nodeNS)
        KERNEL_SYM(Elm_Kernel_VirtualDom_keyedNode)
        KERNEL_SYM(Elm_Kernel_VirtualDom_keyedNodeNS)
        KERNEL_SYM(Elm_Kernel_VirtualDom_attribute)
        KERNEL_SYM(Elm_Kernel_VirtualDom_attributeNS)
        KERNEL_SYM(Elm_Kernel_VirtualDom_property)
        KERNEL_SYM(Elm_Kernel_VirtualDom_style)
        KERNEL_SYM(Elm_Kernel_VirtualDom_on)
        KERNEL_SYM(Elm_Kernel_VirtualDom_map)
        KERNEL_SYM(Elm_Kernel_VirtualDom_mapAttribute)
        KERNEL_SYM(Elm_Kernel_VirtualDom_lazy)
        KERNEL_SYM(Elm_Kernel_VirtualDom_lazy2)
        KERNEL_SYM(Elm_Kernel_VirtualDom_lazy3)
        KERNEL_SYM(Elm_Kernel_VirtualDom_lazy4)
        KERNEL_SYM(Elm_Kernel_VirtualDom_lazy5)
        KERNEL_SYM(Elm_Kernel_VirtualDom_lazy6)
        KERNEL_SYM(Elm_Kernel_VirtualDom_lazy7)
        KERNEL_SYM(Elm_Kernel_VirtualDom_lazy8)
        KERNEL_SYM(Elm_Kernel_VirtualDom_noScript)
        KERNEL_SYM(Elm_Kernel_VirtualDom_noOnOrFormAction)
        KERNEL_SYM(Elm_Kernel_VirtualDom_noInnerHtmlOrFormAction)
        KERNEL_SYM(Elm_Kernel_VirtualDom_noJavaScriptUri)
        KERNEL_SYM(Elm_Kernel_VirtualDom_noJavaScriptOrHtmlUri)
        KERNEL_SYM(Elm_Kernel_VirtualDom_noJavaScriptOrHtmlJson)

        // Debug module
        KERNEL_SYM(Elm_Kernel_Debug_log)
        KERNEL_SYM(Elm_Kernel_Debug_todo)
        KERNEL_SYM(Elm_Kernel_Debug_todo_Int)
        KERNEL_SYM(Elm_Kernel_Debug_todo_Float)
        KERNEL_SYM(Elm_Kernel_Debug_todo_Char)
        KERNEL_SYM(Elm_Kernel_Debug_toString)
        KERNEL_SYM(Elm_Kernel_Debug_toString_typed)
        KERNEL_SYM(Elm_Kernel_Debug_toString_typed_Int)
        KERNEL_SYM(Elm_Kernel_Debug_toString_typed_Float)
        KERNEL_SYM(Elm_Kernel_Debug_toString_typed_Char)

        // Scheduler module
        KERNEL_SYM(Elm_Kernel_Scheduler_succeed)
        KERNEL_SYM(Elm_Kernel_Scheduler_fail)
        KERNEL_SYM(Elm_Kernel_Scheduler_andThen)
        KERNEL_SYM(Elm_Kernel_Scheduler_onError)
        KERNEL_SYM(Elm_Kernel_Scheduler_spawn)
        KERNEL_SYM(Elm_Kernel_Scheduler_kill)

        // Debugger module
        KERNEL_SYM(Elm_Kernel_Debugger_init)
        KERNEL_SYM(Elm_Kernel_Debugger_isOpen)
        KERNEL_SYM(Elm_Kernel_Debugger_open)
        KERNEL_SYM(Elm_Kernel_Debugger_scroll)
        KERNEL_SYM(Elm_Kernel_Debugger_messageToString)
        KERNEL_SYM(Elm_Kernel_Debugger_download)
        KERNEL_SYM(Elm_Kernel_Debugger_upload)
        KERNEL_SYM(Elm_Kernel_Debugger_unsafeCoerce)

        // Platform module
        KERNEL_SYM(Elm_Kernel_Platform_batch)
        KERNEL_SYM(Elm_Kernel_Platform_map)
        KERNEL_SYM(Elm_Kernel_Platform_sendToApp)
        KERNEL_SYM(Elm_Kernel_Platform_sendToSelf)
        KERNEL_SYM(Elm_Kernel_Platform_worker)
        KERNEL_SYM(Elm_Kernel_Platform_leaf)
        KERNEL_SYM(Elm_Kernel_Platform_leaf_Int)
        KERNEL_SYM(Elm_Kernel_Platform_leaf_Float)
        KERNEL_SYM(Elm_Kernel_Platform_leaf_Char)
        KERNEL_SYM(Elm_Kernel_Platform_registerIncomingPort)
        KERNEL_SYM(Elm_Kernel_Platform_registerOutgoingPort)
        KERNEL_SYM(Elm_Kernel_Platform_registerFlagsType)
        KERNEL_SYM(Elm_Kernel_Platform_registerFlagsInit)

        // Process module
        KERNEL_SYM(Elm_Kernel_Process_sleep)

        // Browser module
        KERNEL_SYM(Elm_Kernel_Browser_element)
        KERNEL_SYM(Elm_Kernel_Browser_document)
        KERNEL_SYM(Elm_Kernel_Browser_application)
        KERNEL_SYM(Elm_Kernel_Browser_load)
        KERNEL_SYM(Elm_Kernel_Browser_reload)
        KERNEL_SYM(Elm_Kernel_Browser_pushUrl)
        KERNEL_SYM(Elm_Kernel_Browser_replaceUrl)
        KERNEL_SYM(Elm_Kernel_Browser_go)
        KERNEL_SYM(Elm_Kernel_Browser_getViewport)
        KERNEL_SYM(Elm_Kernel_Browser_getViewportOf)
        KERNEL_SYM(Elm_Kernel_Browser_setViewport)
        KERNEL_SYM(Elm_Kernel_Browser_setViewportOf)
        KERNEL_SYM(Elm_Kernel_Browser_getElement)
        KERNEL_SYM(Elm_Kernel_Browser_on)
        KERNEL_SYM(Elm_Kernel_Browser_decodeEvent)
        KERNEL_SYM(Elm_Kernel_Browser_doc)
        KERNEL_SYM(Elm_Kernel_Browser_window)
        KERNEL_SYM(Elm_Kernel_Browser_withWindow)
        KERNEL_SYM(Elm_Kernel_Browser_rAF)
        KERNEL_SYM(Elm_Kernel_Browser_now)
        KERNEL_SYM(Elm_Kernel_Browser_visibilityInfo)
        KERNEL_SYM(Elm_Kernel_Browser_call)

        // Json module
        KERNEL_SYM(Elm_Kernel_Json_decodeString)
        KERNEL_SYM(Elm_Kernel_Json_decodeBool)
        KERNEL_SYM(Elm_Kernel_Json_decodeInt)
        KERNEL_SYM(Elm_Kernel_Json_decodeFloat)
        KERNEL_SYM(Elm_Kernel_Json_decodeNull)
        KERNEL_SYM(Elm_Kernel_Json_decodeList)
        KERNEL_SYM(Elm_Kernel_Json_decodeArray)
        KERNEL_SYM(Elm_Kernel_Json_decodeField)
        KERNEL_SYM(Elm_Kernel_Json_decodeIndex)
        KERNEL_SYM(Elm_Kernel_Json_decodeKeyValuePairs)
        KERNEL_SYM(Elm_Kernel_Json_decodeValue)
        KERNEL_SYM(Elm_Kernel_Json_succeed)
        KERNEL_SYM(Elm_Kernel_Json_succeed_Int)
        KERNEL_SYM(Elm_Kernel_Json_succeed_Float)
        KERNEL_SYM(Elm_Kernel_Json_succeed_Char)
        KERNEL_SYM(Elm_Kernel_Json_decodeNull_Int)
        KERNEL_SYM(Elm_Kernel_Json_decodeNull_Float)
        KERNEL_SYM(Elm_Kernel_Json_decodeNull_Char)
        KERNEL_SYM(Elm_Kernel_Json_fail)
        KERNEL_SYM(Elm_Kernel_Json_andThen)
        KERNEL_SYM(Elm_Kernel_Json_oneOf)
        KERNEL_SYM(Elm_Kernel_Json_map1)
        KERNEL_SYM(Elm_Kernel_Json_map2)
        KERNEL_SYM(Elm_Kernel_Json_map3)
        KERNEL_SYM(Elm_Kernel_Json_map4)
        KERNEL_SYM(Elm_Kernel_Json_map5)
        KERNEL_SYM(Elm_Kernel_Json_map6)
        KERNEL_SYM(Elm_Kernel_Json_map7)
        KERNEL_SYM(Elm_Kernel_Json_map8)
        KERNEL_SYM(Elm_Kernel_Json_run)
        KERNEL_SYM(Elm_Kernel_Json_runOnString)
        KERNEL_SYM(Elm_Kernel_Json_encode)
        KERNEL_SYM(Elm_Kernel_Json_wrap)
        // Per-instance variants.
        KERNEL_SYM(Elm_Kernel_Json_wrap_Int)
        KERNEL_SYM(Elm_Kernel_Json_wrap_Float)
        KERNEL_SYM(Elm_Kernel_Json_wrap_Char)
        KERNEL_SYM(Elm_Kernel_Json_encodeNull)
        KERNEL_SYM(Elm_Kernel_Json_emptyArray)
        KERNEL_SYM(Elm_Kernel_Json_emptyObject)
        KERNEL_SYM(Elm_Kernel_Json_addEntry)
        KERNEL_SYM(Elm_Kernel_Json_addEntry_Int)
        KERNEL_SYM(Elm_Kernel_Json_addEntry_Float)
        KERNEL_SYM(Elm_Kernel_Json_addEntry_Char)
        KERNEL_SYM(Elm_Kernel_Json_addField)

        // Time module
        KERNEL_SYM(Elm_Kernel_Time_now)
        KERNEL_SYM(Elm_Kernel_Time_here)
        KERNEL_SYM(Elm_Kernel_Time_getZoneName)
        KERNEL_SYM(Elm_Kernel_Time_setInterval)

        // Url module
        KERNEL_SYM(Elm_Kernel_Url_percentEncode)
        KERNEL_SYM(Elm_Kernel_Url_percentDecode)

        // Http module
        KERNEL_SYM(Elm_Kernel_Http_emptyBody)
        KERNEL_SYM(Elm_Kernel_Http_pair)
        KERNEL_SYM(Elm_Kernel_Http_toTask)
        KERNEL_SYM(Elm_Kernel_Http_expect)
        KERNEL_SYM(Elm_Kernel_Http_mapExpect)
        KERNEL_SYM(Elm_Kernel_Http_bytesToBlob)
        KERNEL_SYM(Elm_Kernel_Http_toDataView)
        KERNEL_SYM(Elm_Kernel_Http_toFormData)

        // Bytes module
        KERNEL_SYM(Elm_Kernel_Bytes_width)
        KERNEL_SYM(Elm_Kernel_Bytes_getHostEndianness)
        KERNEL_SYM(Elm_Kernel_Bytes_getStringWidth)
        KERNEL_SYM(Elm_Kernel_Bytes_encode)
        KERNEL_SYM(Elm_Kernel_Bytes_decode)
        KERNEL_SYM(Elm_Kernel_Bytes_decodeFailure)
        KERNEL_SYM(Elm_Kernel_Bytes_read_i8)
        KERNEL_SYM(Elm_Kernel_Bytes_read_i16)
        KERNEL_SYM(Elm_Kernel_Bytes_read_i32)
        KERNEL_SYM(Elm_Kernel_Bytes_read_u8)
        KERNEL_SYM(Elm_Kernel_Bytes_read_u16)
        KERNEL_SYM(Elm_Kernel_Bytes_read_u32)
        KERNEL_SYM(Elm_Kernel_Bytes_read_f32)
        KERNEL_SYM(Elm_Kernel_Bytes_read_f64)
        KERNEL_SYM(Elm_Kernel_Bytes_read_bytes)
        KERNEL_SYM(Elm_Kernel_Bytes_read_string)
        KERNEL_SYM(Elm_Kernel_Bytes_write_i8)
        KERNEL_SYM(Elm_Kernel_Bytes_write_i16)
        KERNEL_SYM(Elm_Kernel_Bytes_write_i32)
        KERNEL_SYM(Elm_Kernel_Bytes_write_u8)
        KERNEL_SYM(Elm_Kernel_Bytes_write_u16)
        KERNEL_SYM(Elm_Kernel_Bytes_write_u32)
        KERNEL_SYM(Elm_Kernel_Bytes_write_f32)
        KERNEL_SYM(Elm_Kernel_Bytes_write_f64)
        KERNEL_SYM(Elm_Kernel_Bytes_write_bytes)
        KERNEL_SYM(Elm_Kernel_Bytes_write_string)

        // File module
        KERNEL_SYM(Elm_Kernel_File_decoder)
        KERNEL_SYM(Elm_Kernel_File_name)
        KERNEL_SYM(Elm_Kernel_File_mime)
        KERNEL_SYM(Elm_Kernel_File_size)
        KERNEL_SYM(Elm_Kernel_File_lastModified)
        KERNEL_SYM(Elm_Kernel_File_toString)
        KERNEL_SYM(Elm_Kernel_File_toBytes)
        KERNEL_SYM(Elm_Kernel_File_toUrl)
        KERNEL_SYM(Elm_Kernel_File_download)
        KERNEL_SYM(Elm_Kernel_File_downloadUrl)
        KERNEL_SYM(Elm_Kernel_File_uploadOne)
        KERNEL_SYM(Elm_Kernel_File_uploadOneOrMore)
        KERNEL_SYM(Elm_Kernel_File_makeBytesSafeForInternetExplorer)

        // Parser module
        KERNEL_SYM(Elm_Kernel_Parser_isSubChar)
        KERNEL_SYM(Elm_Kernel_Parser_isSubString)
        KERNEL_SYM(Elm_Kernel_Parser_findSubString)
        KERNEL_SYM(Elm_Kernel_Parser_chompBase10)
        KERNEL_SYM(Elm_Kernel_Parser_consumeBase)
        KERNEL_SYM(Elm_Kernel_Parser_consumeBase16)
        KERNEL_SYM(Elm_Kernel_Parser_isAsciiCode)

        // Regex module
        KERNEL_SYM(Elm_Kernel_Regex_never)
        KERNEL_SYM(Elm_Kernel_Regex_infinity)
        KERNEL_SYM(Elm_Kernel_Regex_fromStringWith)
        KERNEL_SYM(Elm_Kernel_Regex_contains)
        KERNEL_SYM(Elm_Kernel_Regex_findAtMost)
        KERNEL_SYM(Elm_Kernel_Regex_replaceAtMost)
        KERNEL_SYM(Elm_Kernel_Regex_splitAtMost)

        // Effect Manager Registration
        KERNEL_SYM(eco_register_time_effect_manager)
        KERNEL_SYM(eco_register_http_effect_manager)
        KERNEL_SYM(eco_register_task_effect_manager)
        KERNEL_SYM(eco_register_all_effect_managers)

        #undef KERNEL_SYM

    return symbolMap;
}

std::vector<std::string> runtimeSymbolNames() {
    // ELF mangling ("m:e") adds no prefix, so each interned name is the C name itself.
    llvm::orc::ExecutionSession session(
        llvm::cantFail(llvm::orc::SelfExecutorProcessControl::Create()));
    std::vector<std::string> names;
    {
        // MangleAndInterner keeps a reference to the layout, so it must outlive the interner.
        const llvm::DataLayout layout("e-m:e");
        llvm::orc::MangleAndInterner interner(session, layout);
        llvm::orc::SymbolMap map = buildRuntimeSymbolMap(interner);
        names.reserve(map.size());
        for (const auto& entry : map) names.push_back((*entry.first).str());
    }
    llvm::cantFail(session.endSession());
    return names;
}

llvm::Error registerRuntimeSymbols(eco::EcoJIT &engine) {
    return engine.registerSymbols([](llvm::orc::MangleAndInterner interner) {
        return buildRuntimeSymbolMap(interner);
    });
}

} // namespace eco

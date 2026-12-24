#include "StatepointFramePointerTest.hpp"

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoBackend.h"

#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/SourceMgr.h"

#include <memory>
#include <string>

namespace {

/// Returns the text of an LLVM IR module in which a function `@f` calls `@g` through a statepoint.
///
/// `attrs` is inserted as it stands directly before the `gc` clause of `@f`, so any space needed between them must be
/// part of `attrs`.
std::string statepointModule(const std::string& attrs) {
    return "declare void @g()\n"
           "declare token @llvm.experimental.gc.statepoint.p0(i64 immarg, i32 immarg, ptr, i32 immarg, "
           "i32 immarg, ...)\n"
           "\n"
           "define void @f() " + attrs + "gc \"statepoint-example\" {\n"
           "entry:\n"
           "  %t = call token (i64, i32, ptr, i32, i32, ...) @llvm.experimental.gc.statepoint.p0(i64 0, i32 0, "
           "ptr elementtype(void ()) @g, i32 0, i32 0, i32 0, i32 0)\n"
           "  ret void\n"
           "}\n";
}

/// Parses `ir`, runs `eco::checkStatepointFramePointers` on the module, and returns the text of its error, or an empty
/// string if the check passes. Fails the test, by throwing, if `ir` does not parse.
std::string checkText(const std::string& ir) {
    llvm::LLVMContext ctx;
    llvm::SMDiagnostic diag;
    std::unique_ptr<llvm::Module> m = llvm::parseAssemblyString(ir, diag, ctx);
    if (!m) {
        std::string text;
        llvm::raw_string_ostream os(text);
        diag.print("StatepointFramePointerTest", os);
        TEST_FAIL("the test module does not parse: " + os.str());
    }
    if (llvm::Error err = eco::checkStatepointFramePointers(*m))
        return llvm::toString(std::move(err));
    return "";
}

/// Checks that a statepoint in a function with no `frame-pointer` attribute gives a `[gc-fp]` error that names the
/// function. The rest of the message is not checked.
void test_statepoint_without_frame_pointer() {
    const std::string text = checkText(statepointModule(""));
    if (text.find("[gc-fp] function 'f'") == std::string::npos)
        TEST_FAIL("expected a [gc-fp] error naming 'f', got '" + text + "'");
}

/// Checks that the same function passes once it has `"frame-pointer"="all"`.
void test_statepoint_with_frame_pointer() {
    const std::string text = checkText(statepointModule("\"frame-pointer\"=\"all\" "));
    if (!text.empty()) TEST_FAIL("unexpected error: " + text);
}

/// Checks that a defined function whose only call is an ordinary one passes without the attribute.
void test_no_statepoint() {
    const std::string text = checkText("declare void @g()\n"
                                       "define void @h() {\n"
                                       "entry:\n"
                                       "  call void @g()\n"
                                       "  ret void\n"
                                       "}\n");
    if (!text.empty()) TEST_FAIL("unexpected error: " + text);
}

/// Checks that a module of two declarations, neither with the attribute, passes.
void test_declarations_only() {
    const std::string text = checkText("declare void @g()\ndeclare i64 @k(i64)\n");
    if (!text.empty()) TEST_FAIL("unexpected error: " + text);
}

}  // namespace

void registerStatepointFramePointerTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("StatepointFramePointer: a statepoint without frame-pointer=all is refused (S1)",
                                test_statepoint_without_frame_pointer));
    suite.add(Testing::TestCase("StatepointFramePointer: a statepoint with frame-pointer=all passes (S2)",
                                test_statepoint_with_frame_pointer));
    suite.add(Testing::TestCase("StatepointFramePointer: a function without statepoints passes (S3)",
                                test_no_statepoint));
    suite.add(Testing::TestCase("StatepointFramePointer: a module of declarations passes (S4)",
                                test_declarations_only));
}

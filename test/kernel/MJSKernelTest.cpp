// The native vector and matrix kernels of elm-explorations/linear-algebra must give the numbers that `MJS.js`, the
// package's JavaScript kernel, gives. A formula that adds in another order, or that the compiler rounds differently,
// may be wrong only in the last bits of its result, so most results are compared bit by bit.
//
// The expected bits are the table `kExpected`. It is the output of
//
//     node test/kernel/mjs-reference.js
//
// which runs the package's own `MJS.js` on the same operands. The script and this file each spell the operands out,
// here in `Inputs`, `calls` and the constants between them, and the two must be kept the same by hand. A Vec2, Vec3 or
// Vec4 is an F64 tensor of 2, 3 or 4 elements. A Mat4 is an F64 tensor of shape 4 by 4 that holds the matrix column by
// column.
//
// What the cases check:
//
// - `test_every_export` calls each of the 86 kernels on one set of operands, and `m4x4inverse` on two more. The results
//   must have the bits in the table, except those of `m4x4makePerspective`, `m4x4makeRotate` and `m4x4rotate`. These
//   call the C++ library's tan, sin or cos, which may differ from JavaScript's, and may be up to 4 ulps away. An ulp is
//   the distance from one double to the next.
// - `test_fma_canary` compares the inverse of `Inputs::M` alone. A compiler may fuse a multiplication and an addition
//   into one operation, FMA, that rounds once instead of twice. If every addition and subtraction of the inverse is
//   fused, elements 7 and 10 are among those that change. Only a build whose target has FMA can fail in this way.
// - `test_record_orders` checks which slot of a record holds which element. Slots are in the order of the field names,
//   so slot 0 of a Vec4's record is `w`, and the record of a Mat4 holds the matrix row by row. It also checks that each
//   `fromRecord` kernel reads a record in which one slot holds a boxed Float, a heap object of its own.
// - `test_permanent_operands` passes operands that are in `PermanentSpace`, outside the collected heap. A top-level
//   Elm constant such as `Matrix4.identity` may be there.
// - `test_gc_during_use` makes 10^5 calls of `v3add`, then 10^5 rounds of `m4x4translate3`, `m4x4inverse` and
//   `m4x4mul`, with a small nursery, so that collections run between uses of the operands.
//
// Every case opens a `G1SyntheticHeapScope`, inside which `validateListSlotKind` and `validateCanonicalKinds`, two
// checks for boxed primitives, check nothing on the case's thread.
//
// Among what is not tested: NaN and infinite operands, a zero vector to normalize, and a parallel `up` in
// `m4x4makeLookAt`. Only the first loop of `test_gc_during_use` checks that an operand moved.

#include "MJSKernelTest.hpp"

#include "../allocator/TestHelpers.hpp"

#include "../../elm-explorations-kernel/src/ExplorationsKernelExports.h"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/ListKindCheck.hpp"
#include "../../runtime/src/allocator/PermanentSpace.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::TestHelpers;
namespace Export = Elm::Kernel::Export;

namespace {

// ---- The expected results

/// The result that one call must have, as the bits of its doubles.
///
/// The elements of a vector or matrix are in storage order, and the fields of a record in slot order.
struct Expected {
    const char* name;           ///< The key of the call in the map that `calls` returns.
    std::vector<uint64_t> bits; ///< Empty for a result of `Nothing`.
};

/// The results that `MJS.js` gives, as `mjs-reference.js` prints them: one row for each call in `calls`.
const Expected kExpected[] = {
    {"v2", {0x3fe6666666666666ULL, 0xbff4cccccccccccdULL}},
    {"v2getX", {0x3ff8000000000000ULL}},
    {"v2getY", {0xc002000000000000ULL}},
    {"v2setX", {0x3fe6666666666666ULL, 0xc002000000000000ULL}},
    {"v2setY", {0x3ff8000000000000ULL, 0xbff4cccccccccccdULL}},
    {"v2toRecord", {0x3ff8000000000000ULL, 0xc002000000000000ULL}},
    {"v2fromRecord", {0x3fb999999999999aULL, 0xbfc999999999999aULL}},
    {"v2add", {0x3ff999999999999aULL, 0xbff8cccccccccccdULL}},
    {"v2sub", {0x3ff6666666666666ULL, 0xc00799999999999aULL}},
    {"v2negate", {0xbff8000000000000ULL, 0x4002000000000000ULL}},
    {"v2direction", {0x3fdb708c9242ca13ULL, 0xbfece8dd3eaaf055ULL}},
    {"v2length", {0x4005a22073490377ULL}},
    {"v2lengthSquared", {0x401d400000000000ULL}},
    {"v2distance", {0x400a1f6ef7d027cfULL}},
    {"v2distanceSquared", {0x4025533333333333ULL}},
    {"v2normalize", {0x3fe1c01aa03be896ULL, 0xbfeaa027f059dce0ULL}},
    {"v2scale", {0x3fdcccccccccccccULL, 0xbfe5999999999999ULL}},
    {"v2dot", {0xbff6ccccccccccccULL}},
    {"v3", {0x3fe6666666666666ULL, 0xbff4cccccccccccdULL, 0x4007333333333333ULL}},
    {"v3getX", {0x3ff8000000000000ULL}},
    {"v3getY", {0xc002000000000000ULL}},
    {"v3getZ", {0x4009000000000000ULL}},
    {"v3setX", {0x3fe6666666666666ULL, 0xc002000000000000ULL, 0x4009000000000000ULL}},
    {"v3setY", {0x3ff8000000000000ULL, 0xbff4cccccccccccdULL, 0x4009000000000000ULL}},
    {"v3setZ", {0x3ff8000000000000ULL, 0xc002000000000000ULL, 0x4007333333333333ULL}},
    {"v3toRecord", {0x3ff8000000000000ULL, 0xc002000000000000ULL, 0x4009000000000000ULL}},
    {"v3fromRecord", {0x3fb999999999999aULL, 0xbfc999999999999aULL, 0x3fd3333333333333ULL}},
    {"v3add", {0x3ff999999999999aULL, 0xbff8cccccccccccdULL, 0x400699999999999aULL}},
    {"v3sub", {0x3ff6666666666666ULL, 0xc00799999999999aULL, 0x400b666666666666ULL}},
    {"v3negate", {0xbff8000000000000ULL, 0x4002000000000000ULL, 0xc009000000000000ULL}},
    {"v3direction", {0x3fd2ef324b8cd552ULL, 0xbfe3f2de21e2179cULL, 0x3fe72928f3456982ULL}},
    {"v3length", {0x401087c01e7d50abULL}},
    {"v3lengthSquared", {0x4031140000000000ULL}},
    {"v3distance", {0x4012edb571a7cfbdULL}},
    {"v3distanceSquared", {0x403664a3d70a3d70ULL}},
    {"v3normalize", {0x3fd73ae80afe55b9ULL, 0xbfe16c2e083ec04bULL, 0x3fe832b1b61e43f6ULL}},
    {"v3scale", {0x3fdcccccccccccccULL, 0xbfe5999999999999ULL, 0x3fee000000000000ULL}},
    {"v3dot", {0xc002e66666666666ULL}},
    {"v3cross", {0xbff8333333333334ULL, 0x3fe8666666666666ULL, 0x3ff4666666666666ULL}},
    {"v3mul4x4", {0x3fd813429bafbfcdULL, 0xc009db15aaef25b8ULL, 0x4005d1745d1745d1ULL}},
    {"v4", {0x3fe6666666666666ULL, 0xbff4cccccccccccdULL, 0x4007333333333333ULL, 0x3fbc28f5c28f5c29ULL}},
    {"v4getX", {0x3ff8000000000000ULL}},
    {"v4getY", {0xc002000000000000ULL}},
    {"v4getZ", {0x4009000000000000ULL}},
    {"v4getW", {0x3fc999999999999aULL}},
    {"v4setX", {0x3fe6666666666666ULL, 0xc002000000000000ULL, 0x4009000000000000ULL, 0x3fc999999999999aULL}},
    {"v4setY", {0x3ff8000000000000ULL, 0xbff4cccccccccccdULL, 0x4009000000000000ULL, 0x3fc999999999999aULL}},
    {"v4setZ", {0x3ff8000000000000ULL, 0xc002000000000000ULL, 0x4007333333333333ULL, 0x3fc999999999999aULL}},
    {"v4setW", {0x3ff8000000000000ULL, 0xc002000000000000ULL, 0x4009000000000000ULL, 0x3fbc28f5c28f5c29ULL}},
    {"v4toRecord", {0x3fc999999999999aULL, 0x3ff8000000000000ULL, 0xc002000000000000ULL, 0x4009000000000000ULL}},
    {"v4fromRecord", {0x3fb999999999999aULL, 0xbfc999999999999aULL, 0x3fd3333333333333ULL, 0x3fd999999999999aULL}},
    {"v4add", {0x3ff999999999999aULL, 0xbff8cccccccccccdULL, 0x400699999999999aULL, 0x3ff4cccccccccccdULL}},
    {"v4sub", {0x3ff6666666666666ULL, 0xc00799999999999aULL, 0x400b666666666666ULL, 0xbfecccccccccccceULL}},
    {"v4negate", {0xbff8000000000000ULL, 0x4002000000000000ULL, 0xc009000000000000ULL, 0xbfc999999999999aULL}},
    {"v4direction", {0x3fd299d6dc7ae9eeULL, 0xbfe398f016017f9cULL, 0x3fe6c0bff6d65994ULL, 0xbfc7ea5d649e0834ULL}},
    {"v4length", {0x40108cb40cebcaf3ULL}},
    {"v4lengthSquared", {0x40311e3d70a3d70aULL}},
    {"v4distance", {0x40134491be50521aULL}},
    {"v4distanceSquared", {0x403733ffffffffffULL}},
    {"v4normalize", {0x3fd733f44b34bbe6ULL, 0xbfe166f738678cecULL, 0x3fe82b73ce56ee65ULL, 0x3fa8bff3836b7318ULL}},
    {"v4scale", {0x3fdcccccccccccccULL, 0xbfe5999999999999ULL, 0x3fee000000000000ULL, 0x3faeb851eb851eb8ULL}},
    {"v4dot", {0xc00123d70a3d70a3ULL}},
    {"m4x4identity", {0x3ff0000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL}},
    {"m4x4fromRecord", {0x4027000000000000ULL, 0x4035800000000000ULL, 0x403f800000000000ULL, 0x4044c00000000000ULL, 0x4029000000000000ULL, 0x4036800000000000ULL, 0x4040400000000000ULL, 0x4045400000000000ULL, 0x402b000000000000ULL, 0x4037800000000000ULL, 0x4040c00000000000ULL, 0x4045c00000000000ULL, 0x402d000000000000ULL, 0x4038800000000000ULL, 0x4041400000000000ULL, 0x4046400000000000ULL}},
    {"m4x4toRecord", {0x4000000000000000ULL, 0x3fe6666666666666ULL, 0xbfe3333333333333ULL, 0x3ff3333333333333ULL, 0x3fd3333333333333ULL, 0x3ffe666666666666ULL, 0x3fd0000000000000ULL, 0xc00b333333333333ULL, 0xbff199999999999aULL, 0x3fd999999999999aULL, 0x4002666666666666ULL, 0x3fe999999999999aULL, 0x3fa999999999999aULL, 0xbfc999999999999aULL, 0x3fc3333333333333ULL, 0x3ff0000000000000ULL}},
    {"m4x4inverse", {0x3ffc3a246e0ed6c1ULL, 0xbff7e4aade6bac2aULL, 0x3ff4e60ff88f749bULL, 0xbfe2a64cc82463b9ULL, 0xbfff6944454d3f33ULL, 0x400519d0fa094258ULL, 0xbffb444fa70c457eULL, 0x3fec33ac4ddf9d0cULL, 0x3ff50ce0b9aacee9ULL, 0xbff742efb9cf0938ULL, 0x3ff852a5018e815dULL, 0xbfe2b4db108ea597ULL, 0xc023b058f3ba895dULL, 0x4027d889a2131ff0ULL, 0xc02127ce593c2f28ULL, 0x4014a76440c5f576ULL}},
    {"m4x4inverseSingular", {}},
    {"m4x4inverseNegZeroDet", {}},
    {"m4x4inverseOrthonormal", {0x4000000000000000ULL, 0x3fe6666666666666ULL, 0xbfe3333333333333ULL, 0x0000000000000000ULL, 0x3fd3333333333333ULL, 0x3ffe666666666666ULL, 0x3fd0000000000000ULL, 0x0000000000000000ULL, 0xbff199999999999aULL, 0x3fd999999999999aULL, 0x4002666666666666ULL, 0x0000000000000000ULL, 0xbfdffffffffffffcULL, 0x4015333333333333ULL, 0xbfd147ae147ae148ULL, 0x3ff0000000000000ULL}},
    {"m4x4makeFrustum", {0x3fdaaaaaaaaaaaaaULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3fe4000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3fb5555555555553ULL, 0x3fc0000000000001ULL, 0xbff029100a440291ULL, 0xbff0000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0xbff0148805220149ULL, 0x0000000000000000ULL}},
    {"m4x4makePerspective", {0x3ffcfa51929afbe5ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x4003504f333f9de7ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0xbff0083340520083ULL, 0xbff0000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0xbfc9a02900419a02ULL, 0x0000000000000000ULL}},
    {"m4x4makeOrtho", {0x3feaaaaaaaaaaaaaULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff4000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0xbf94880522014880ULL, 0x0000000000000000ULL, 0xbfb5555555555553ULL, 0xbfc0000000000001ULL, 0xbff029100a440291ULL, 0x3ff0000000000000ULL}},
    {"m4x4makeOrtho2D", {0x3feaaaaaaaaaaaaaULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff4000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0xbff0000000000000ULL, 0x0000000000000000ULL, 0xbfb5555555555553ULL, 0xbfc0000000000001ULL, 0x8000000000000000ULL, 0x3ff0000000000000ULL}},
    {"m4x4mul", {0x3ff883126e978d50ULL, 0x3fc4ccccccccccceULL, 0xbfd15810624dd2f2ULL, 0x3fbd4fdf3b645a1dULL, 0x3ff970a3d70a3d70ULL, 0x3fff999999999999ULL, 0xbff63d70a3d70a3dULL, 0xbfd428f5c28f5c29ULL, 0x3fe147ae147ae148ULL, 0x3ff9999999999999ULL, 0x4005e147ae147ae1ULL, 0x3fb8f5c28f5c28f7ULL, 0xc0148a3d70a3d709ULL, 0xbfff333333333334ULL, 0x4025f5c28f5c28f6ULL, 0x3ff30a3d70a3d70aULL}},
    {"m4x4mulAffine", {0x3ff883126e978d50ULL, 0x3fc4ccccccccccceULL, 0xbfd15810624dd2f2ULL, 0x0000000000000000ULL, 0x3ff970a3d70a3d70ULL, 0x3fff999999999999ULL, 0xbff63d70a3d70a3dULL, 0x0000000000000000ULL, 0x3fe147ae147ae148ULL, 0x3ff9999999999999ULL, 0x4005e147ae147ae1ULL, 0x0000000000000000ULL, 0xc0148a3d70a3d709ULL, 0xbfff333333333334ULL, 0x4025f5c28f5c28f6ULL, 0x3ff0000000000000ULL}},
    {"m4x4makeRotate", {0x3fe9776322076cb5ULL, 0x3fdc341020f5e782ULL, 0x3fda942753394891ULL, 0x0000000000000000ULL, 0xbfe1136e7eb26128ULL, 0x3feab4a325492fa0ULL, 0x3fc189b43febd30eULL, 0x0000000000000000ULL, 0xbfd251273d82dfc9ULL, 0xbfd5295a408786b4ULL, 0x3fecc7265dee9ed1ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL}},
    {"m4x4rotate", {0x3ffa6a4674e9dd89ULL, 0x3ff2e0b296c31935ULL, 0x3fd062ed34ef6124ULL, 0x3f8c9192c304ee84ULL, 0xbfe216ac39ae80a2ULL, 0x3ff75b64d8d08a10ULL, 0x3ff3c6679f848ba4ULL, 0xbfc62623fa614047ULL, 0xbff57ec21fd3f0b6ULL, 0xbfdf5024114b0d44ULL, 0x400202008b3e068eULL, 0x3fc7e650cc051865ULL, 0x3ff3333333333333ULL, 0xc00b333333333333ULL, 0x3fe999999999999aULL, 0x3ff0000000000000ULL}},
    {"m4x4makeScale3", {0x3fe6666666666666ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0xbff4cccccccccccdULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x4007333333333333ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL}},
    {"m4x4makeScale", {0x3ff8000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0xc002000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x4009000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL}},
    {"m4x4scale3", {0x3ff6666666666666ULL, 0x3fcae147ae147ae1ULL, 0xbfe8a3d70a3d70a4ULL, 0x3fa1eb851eb851ebULL, 0xbfed1eb851eb851eULL, 0xc003c28f5c28f5c2ULL, 0xbfe0a3d70a3d70a4ULL, 0x3fd0a3d70a3d70a4ULL, 0xbffbd70a3d70a3d7ULL, 0x3fe7333333333333ULL, 0x401aae147ae147adULL, 0x3fdbd70a3d70a3d7ULL, 0x3ff3333333333333ULL, 0xc00b333333333333ULL, 0x3fe999999999999aULL, 0x3ff0000000000000ULL}},
    {"m4x4scale", {0x4008000000000000ULL, 0x3fdcccccccccccccULL, 0xbffa666666666667ULL, 0x3fb3333333333334ULL, 0xbff9333333333333ULL, 0xc011199999999999ULL, 0xbfeccccccccccccdULL, 0x3fdccccccccccccdULL, 0xbffe000000000000ULL, 0x3fe9000000000000ULL, 0x401cbfffffffffffULL, 0x3fde000000000000ULL, 0x3ff3333333333333ULL, 0xc00b333333333333ULL, 0x3fe999999999999aULL, 0x3ff0000000000000ULL}},
    {"m4x4makeTranslate3", {0x3ff0000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL, 0x0000000000000000ULL, 0x3fe6666666666666ULL, 0xbff4cccccccccccdULL, 0x4007333333333333ULL, 0x3ff0000000000000ULL}},
    {"m4x4makeTranslate", {0x3ff0000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL, 0x0000000000000000ULL, 0x3ff8000000000000ULL, 0xc002000000000000ULL, 0x4009000000000000ULL, 0x3ff0000000000000ULL}},
    {"m4x4translate3", {0x4000000000000000ULL, 0x3fd3333333333333ULL, 0xbff199999999999aULL, 0x3fa999999999999aULL, 0x3fe6666666666666ULL, 0x3ffe666666666666ULL, 0x3fd999999999999aULL, 0xbfc999999999999aULL, 0xbfe3333333333333ULL, 0x3fd0000000000000ULL, 0x4002666666666666ULL, 0x3fc3333333333333ULL, 0xbfa99999999999a0ULL, 0xc013bd70a3d70a3dULL, 0x4018b851eb851eb7ULL, 0x3ffbae147ae147aeULL}},
    {"m4x4translate", {0x4000000000000000ULL, 0x3fd3333333333333ULL, 0xbff199999999999aULL, 0x3fa999999999999aULL, 0x3fe6666666666666ULL, 0x3ffe666666666666ULL, 0x3fd999999999999aULL, 0xbfc999999999999aULL, 0xbfe3333333333333ULL, 0x3fd0000000000000ULL, 0x4002666666666666ULL, 0x3fc3333333333333ULL, 0x3fe8000000000000ULL, 0xc019c66666666666ULL, 0x4015bfffffffffffULL, 0x3fffe66666666666ULL}},
    {"m4x4makeLookAt", {0x3febfbdd00c47549ULL, 0x3fd899550d7f899eULL, 0x3fd2ef324b8cd552ULL, 0x0000000000000000ULL, 0xbfc0662d8e3691ceULL, 0x3fe8aecc94ac24ceULL, 0xbfe3f2de21e2179cULL, 0x0000000000000000ULL, 0xbfddf0903c00fc1aULL, 0x3fe03b6c5f65a626ULL, 0x3fe72928f3456982ULL, 0x0000000000000000ULL, 0xbfc1ad8f0d8f6028ULL, 0xbfdb46cc4b73f738ULL, 0xc0106ecf2fa3e7dbULL, 0x3ff0000000000000ULL}},
    {"m4x4transpose", {0x4000000000000000ULL, 0x3fe6666666666666ULL, 0xbfe3333333333333ULL, 0x3ff3333333333333ULL, 0x3fd3333333333333ULL, 0x3ffe666666666666ULL, 0x3fd0000000000000ULL, 0xc00b333333333333ULL, 0xbff199999999999aULL, 0x3fd999999999999aULL, 0x4002666666666666ULL, 0x3fe999999999999aULL, 0x3fa999999999999aULL, 0xbfc999999999999aULL, 0x3fc3333333333333ULL, 0x3ff0000000000000ULL}},
    {"m4x4makeBasis", {0x3ff8000000000000ULL, 0xc002000000000000ULL, 0x4009000000000000ULL, 0x0000000000000000ULL, 0x3fb999999999999aULL, 0x3fe6666666666666ULL, 0xbfd3333333333333ULL, 0x0000000000000000ULL, 0x3fc999999999999aULL, 0x3ff0000000000000ULL, 0x3fb999999999999aULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x0000000000000000ULL, 0x3ff0000000000000ULL}},
};

/// Returns the bits of `d`.
uint64_t bitsOf(double d) {
    uint64_t b;
    std::memcpy(&b, &d, 8);
    return b;
}

/// Returns `b` as `0x` and 16 hexadecimal digits.
std::string hex(uint64_t b) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "0x%016llx", static_cast<unsigned long long>(b));
    return buf;
}

/// Returns the heap word `p` in the form that kernels take. It is stale once a collection moves the object.
HPtr hp(HPointer p) { return HPtr::fromHPointer(p); }

/// Returns a new F64 tensor of shape `dims` that holds `xs`, made without the kernels under test. It may collect.
///
/// `xs` must have as many elements as the product of `dims`, which is not checked.
HPointer tensor(std::vector<i64> dims, const std::vector<double>& xs) {
    alloc::BlankTensor b = alloc::allocTensorBlank(TDT_F64, static_cast<u32>(dims.size()), dims.data());
    std::memcpy(b.data, xs.data(), xs.size() * 8);
    return b.hp;
}

/// Returns the elements of the tensor `v`, and fails the case unless it is an F64 tensor of shape `dims`.
///
/// `v` must refer to a tensor. Nothing is allocated on the Elm heap.
std::vector<double> elements(HPtr v, std::vector<i64> dims) {
    const ElmTensor* t = alloc::tensorOf(v.toHPointer());
    if (t->dtype != TDT_F64 || t->rank != dims.size()) TEST_FAIL("result: not an F64 tensor of the expected rank");
    for (size_t i = 0; i < dims.size(); i++)
        if (t->dims[i] != dims[i]) TEST_FAIL("result: dims");
    const i64 n = tensorCount(t);
    std::vector<double> out(static_cast<size_t>(n));
    std::memcpy(out.data(), tensorData(t), static_cast<size_t>(n) * 8);
    return out;
}

/// Returns the elements of the Vec2 `v`, as `elements` does.
std::vector<double> v2(HPtr v) { return elements(v, {2}); }
/// Returns the elements of the Vec3 `v`, as `elements` does.
std::vector<double> v3(HPtr v) { return elements(v, {3}); }
/// Returns the elements of the Vec4 `v`, as `elements` does.
std::vector<double> v4(HPtr v) { return elements(v, {4}); }
/// Returns the elements of the Mat4 `v`, column by column, as `elements` does.
std::vector<double> m4(HPtr v) { return elements(v, {4, 4}); }

/// Returns the slots of the record `v`, and fails the case unless it has `n` slots that all hold raw, unboxed Floats.
std::vector<double> recordSlots(HPtr v, u32 n) {
    const Record* r = static_cast<const Record*>(Export::toPtr(v.toBits()));
    if (!r || r->header.tag != Tag_Record || r->header.size != n) TEST_FAIL("result: not a record of the expected size");
    std::vector<double> out;
    for (u32 i = 0; i < n; i++) {
        if (recordSlotKind(r, i) != 2) TEST_FAIL("result: a record slot is not an unboxed Float");
        out.push_back(r->values[i].f);
    }
    return out;
}

/// Returns the elements of the matrix inside `v`, a `Maybe Mat4`, or no elements if `v` is `Nothing`.
///
/// Any embedded constant is taken for `Nothing`. Fails the case if `v` is an object other than a `Just` with one boxed
/// field, or if the tensor in that field, which must be one, is not a Mat4.
std::vector<double> maybeM4(HPtr v) {
    void* p = Export::toPtr(v.toBits());
    if (!p) return {};
    const Custom* just = static_cast<const Custom*>(p);
    if (just->header.tag != Tag_Custom || just->ctor != 0 || just->header.size != 1 || customSlotKind(just, 0) != 0)
        TEST_FAIL("result: not Just with a boxed field");
    return m4(HPtr::fromHPointer(just->values[0].p));
}

/// Returns a new record whose slots hold the Floats `xs`, in slot order. It may collect.
///
/// The Floats are raw, except that the one in slot `boxedSlot` is a boxed Float. No slot is boxed if it is negative.
HPointer floatRecord(const std::vector<double>& xs, int boxedSlot = -1) {
    std::vector<Unboxable> values(xs.size());
    std::vector<u8> kinds(xs.size(), 2);
    for (size_t i = 0; i < xs.size(); i++) values[i].f = xs[i];
    if (boxedSlot >= 0) {
        values[boxedSlot].p = alloc::allocFloat(xs[boxedSlot]);   // Allowed: the test program permits boxes.
        kinds[boxedSlot] = 0;
    }
    return alloc::record(values, kinds);
}

// ---- The operands

/// The heap operands of the calls in `calls`, with the same values as those of `mjs-reference.js`.
///
/// Each operand is a root of the calling thread's heap from construction to destruction, so a collection updates the
/// member when it moves the operand. An `Inputs` must not be copied, because the roots are the addresses of its operand
/// members. The heap must not be reset while it exists.
///
/// The number in a name is that of the elements, and a `REC` is a record. `M` and `N` are matrices. `N` is affine, its
/// last row being 0, 0, 0, 1, and `M` is not. The determinant of `SINGULAR` is 0, and that of `NEG_ZERO_DET` comes out
/// as -0.
struct Inputs {
    HPointer A2, B2, A3, B3, C3, A4, B4, M, N, SINGULAR, NEG_ZERO_DET, REC2, REC3, REC4, REC16;
    RootSet& roots; ///< The root set of the calling thread's heap, which must outlive this object.

    /// Makes and roots the operands on the heap of the calling thread, which must already have been set up in `a`.
    explicit Inputs(Allocator& a) : roots(a.getRootSet()) {
        // All are rooted first, because each allocation below may move the operands already made.
        for (HPointer* p : all()) {
            *p = alloc::unit();
            roots.addRoot(p);
        }
        A2 = tensor({2}, {1.5, -2.25});
        B2 = tensor({2}, {0.1, 0.7});
        A3 = tensor({3}, {1.5, -2.25, 3.125});
        B3 = tensor({3}, {0.1, 0.7, -0.3});
        C3 = tensor({3}, {0.2, 1, 0.1});
        A4 = tensor({4}, {1.5, -2.25, 3.125, 0.2});
        B4 = tensor({4}, {0.1, 0.7, -0.3, 1.1});
        M = tensor({4, 4}, {2, 0.3, -1.1, 0.05, 0.7, 1.9, 0.4, -0.2, -0.6, 0.25, 2.3, 0.15, 1.2, -3.4, 0.8, 1});
        N = tensor({4, 4}, {0.9, -0.1, 0.33, 0, 0.2, 1.1, -0.7, 0, 0.45, 0.6, 1.3, 0, -2.5, 0.75, 3.1, 1});
        SINGULAR = tensor({4, 4}, {1, 2, 3, 4, 2, 4, 6, 8, 0.5, 0.25, 0.125, 1, 3, 1, 4, 1});
        NEG_ZERO_DET = tensor({4, 4}, {-1, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
        REC2 = floatRecord({0.1, -0.2});                 // Slots x, y.
        REC3 = floatRecord({0.1, -0.2, 0.3});            // Slots x, y, z.
        REC4 = floatRecord({0.4, 0.1, -0.2, 0.3});       // Slots w, x, y, z.
        std::vector<double> m16;                         // Row by row; row r, column c holds 10r + c + 0.5.
        for (int r = 1; r <= 4; r++)
            for (int c = 1; c <= 4; c++) m16.push_back(10 * r + c + 0.5);
        REC16 = floatRecord(m16);
    }
    ~Inputs() {
        for (HPointer* p : all()) roots.removeRoot(p);
    }
    /// Returns the addresses of the operand members, valid for the life of this object.
    std::vector<HPointer*> all() {
        return {&A2, &B2, &A3, &B3, &C3, &A4, &B4, &M, &N, &SINGULAR, &NEG_ZERO_DET, &REC2, &REC3, &REC4, &REC16};
    }
};

/// Float operands that several calls share: `k` is a scale factor. The others are elements, or amounts for each axis.
const double k = 0.3, x = 0.7, y = -1.3, z = 2.9, w = 0.11;
/// The planes of `makeFrustum` and `makeOrtho`, in the order of their parameters: left, right, bottom, top, near, far.
const double FR[6] = {-1.1, 1.3, -0.7, 0.9, 0.5, 100.25};

/// Returns one function for each row of `kExpected`, by the row's name. It calls a kernel and returns the elements of
/// the result.
///
/// The functions refer to `in`, which must outlive them. Those that return one number also refer to the local `f`,
/// which is gone by the time they are called. `f` captures nothing, so it has no state to read. Each function reads its
/// heap operands from `in` when it is called, so collections between calls do no harm, and reads its result before
/// anything else is allocated on the Elm heap.
std::map<std::string, std::function<std::vector<double>()>> calls(Inputs& in) {
    std::map<std::string, std::function<std::vector<double>()>> c;
    auto f = [](double d) { return std::vector<double>{d}; };
    c["v2"] = [&] { return v2(Elm_Kernel_MJS_v2(x, y)); };
    c["v2getX"] = [&] { return f(Elm_Kernel_MJS_v2getX(hp(in.A2))); };
    c["v2getY"] = [&] { return f(Elm_Kernel_MJS_v2getY(hp(in.A2))); };
    c["v2setX"] = [&] { return v2(Elm_Kernel_MJS_v2setX(x, hp(in.A2))); };
    c["v2setY"] = [&] { return v2(Elm_Kernel_MJS_v2setY(y, hp(in.A2))); };
    c["v2toRecord"] = [&] { return recordSlots(Elm_Kernel_MJS_v2toRecord(hp(in.A2)), 2); };
    c["v2fromRecord"] = [&] { return v2(Elm_Kernel_MJS_v2fromRecord(hp(in.REC2))); };
    c["v2add"] = [&] { return v2(Elm_Kernel_MJS_v2add(hp(in.A2), hp(in.B2))); };
    c["v2sub"] = [&] { return v2(Elm_Kernel_MJS_v2sub(hp(in.A2), hp(in.B2))); };
    c["v2negate"] = [&] { return v2(Elm_Kernel_MJS_v2negate(hp(in.A2))); };
    c["v2direction"] = [&] { return v2(Elm_Kernel_MJS_v2direction(hp(in.A2), hp(in.B2))); };
    c["v2length"] = [&] { return f(Elm_Kernel_MJS_v2length(hp(in.A2))); };
    c["v2lengthSquared"] = [&] { return f(Elm_Kernel_MJS_v2lengthSquared(hp(in.A2))); };
    c["v2distance"] = [&] { return f(Elm_Kernel_MJS_v2distance(hp(in.A2), hp(in.B2))); };
    c["v2distanceSquared"] = [&] { return f(Elm_Kernel_MJS_v2distanceSquared(hp(in.A2), hp(in.B2))); };
    c["v2normalize"] = [&] { return v2(Elm_Kernel_MJS_v2normalize(hp(in.A2))); };
    c["v2scale"] = [&] { return v2(Elm_Kernel_MJS_v2scale(k, hp(in.A2))); };
    c["v2dot"] = [&] { return f(Elm_Kernel_MJS_v2dot(hp(in.A2), hp(in.B2))); };

    c["v3"] = [&] { return v3(Elm_Kernel_MJS_v3(x, y, z)); };
    c["v3getX"] = [&] { return f(Elm_Kernel_MJS_v3getX(hp(in.A3))); };
    c["v3getY"] = [&] { return f(Elm_Kernel_MJS_v3getY(hp(in.A3))); };
    c["v3getZ"] = [&] { return f(Elm_Kernel_MJS_v3getZ(hp(in.A3))); };
    c["v3setX"] = [&] { return v3(Elm_Kernel_MJS_v3setX(x, hp(in.A3))); };
    c["v3setY"] = [&] { return v3(Elm_Kernel_MJS_v3setY(y, hp(in.A3))); };
    c["v3setZ"] = [&] { return v3(Elm_Kernel_MJS_v3setZ(z, hp(in.A3))); };
    c["v3toRecord"] = [&] { return recordSlots(Elm_Kernel_MJS_v3toRecord(hp(in.A3)), 3); };
    c["v3fromRecord"] = [&] { return v3(Elm_Kernel_MJS_v3fromRecord(hp(in.REC3))); };
    c["v3add"] = [&] { return v3(Elm_Kernel_MJS_v3add(hp(in.A3), hp(in.B3))); };
    c["v3sub"] = [&] { return v3(Elm_Kernel_MJS_v3sub(hp(in.A3), hp(in.B3))); };
    c["v3negate"] = [&] { return v3(Elm_Kernel_MJS_v3negate(hp(in.A3))); };
    c["v3direction"] = [&] { return v3(Elm_Kernel_MJS_v3direction(hp(in.A3), hp(in.B3))); };
    c["v3length"] = [&] { return f(Elm_Kernel_MJS_v3length(hp(in.A3))); };
    c["v3lengthSquared"] = [&] { return f(Elm_Kernel_MJS_v3lengthSquared(hp(in.A3))); };
    c["v3distance"] = [&] { return f(Elm_Kernel_MJS_v3distance(hp(in.A3), hp(in.B3))); };
    c["v3distanceSquared"] = [&] { return f(Elm_Kernel_MJS_v3distanceSquared(hp(in.A3), hp(in.B3))); };
    c["v3normalize"] = [&] { return v3(Elm_Kernel_MJS_v3normalize(hp(in.A3))); };
    c["v3scale"] = [&] { return v3(Elm_Kernel_MJS_v3scale(k, hp(in.A3))); };
    c["v3dot"] = [&] { return f(Elm_Kernel_MJS_v3dot(hp(in.A3), hp(in.B3))); };
    c["v3cross"] = [&] { return v3(Elm_Kernel_MJS_v3cross(hp(in.A3), hp(in.B3))); };
    c["v3mul4x4"] = [&] { return v3(Elm_Kernel_MJS_v3mul4x4(hp(in.M), hp(in.A3))); };

    c["v4"] = [&] { return v4(Elm_Kernel_MJS_v4(x, y, z, w)); };
    c["v4getX"] = [&] { return f(Elm_Kernel_MJS_v4getX(hp(in.A4))); };
    c["v4getY"] = [&] { return f(Elm_Kernel_MJS_v4getY(hp(in.A4))); };
    c["v4getZ"] = [&] { return f(Elm_Kernel_MJS_v4getZ(hp(in.A4))); };
    c["v4getW"] = [&] { return f(Elm_Kernel_MJS_v4getW(hp(in.A4))); };
    c["v4setX"] = [&] { return v4(Elm_Kernel_MJS_v4setX(x, hp(in.A4))); };
    c["v4setY"] = [&] { return v4(Elm_Kernel_MJS_v4setY(y, hp(in.A4))); };
    c["v4setZ"] = [&] { return v4(Elm_Kernel_MJS_v4setZ(z, hp(in.A4))); };
    c["v4setW"] = [&] { return v4(Elm_Kernel_MJS_v4setW(w, hp(in.A4))); };
    c["v4toRecord"] = [&] { return recordSlots(Elm_Kernel_MJS_v4toRecord(hp(in.A4)), 4); };
    c["v4fromRecord"] = [&] { return v4(Elm_Kernel_MJS_v4fromRecord(hp(in.REC4))); };
    c["v4add"] = [&] { return v4(Elm_Kernel_MJS_v4add(hp(in.A4), hp(in.B4))); };
    c["v4sub"] = [&] { return v4(Elm_Kernel_MJS_v4sub(hp(in.A4), hp(in.B4))); };
    c["v4negate"] = [&] { return v4(Elm_Kernel_MJS_v4negate(hp(in.A4))); };
    c["v4direction"] = [&] { return v4(Elm_Kernel_MJS_v4direction(hp(in.A4), hp(in.B4))); };
    c["v4length"] = [&] { return f(Elm_Kernel_MJS_v4length(hp(in.A4))); };
    c["v4lengthSquared"] = [&] { return f(Elm_Kernel_MJS_v4lengthSquared(hp(in.A4))); };
    c["v4distance"] = [&] { return f(Elm_Kernel_MJS_v4distance(hp(in.A4), hp(in.B4))); };
    c["v4distanceSquared"] = [&] { return f(Elm_Kernel_MJS_v4distanceSquared(hp(in.A4), hp(in.B4))); };
    c["v4normalize"] = [&] { return v4(Elm_Kernel_MJS_v4normalize(hp(in.A4))); };
    c["v4scale"] = [&] { return v4(Elm_Kernel_MJS_v4scale(k, hp(in.A4))); };
    c["v4dot"] = [&] { return f(Elm_Kernel_MJS_v4dot(hp(in.A4), hp(in.B4))); };

    c["m4x4identity"] = [&] { return m4(Elm_Kernel_MJS_m4x4identity()); };
    c["m4x4fromRecord"] = [&] { return m4(Elm_Kernel_MJS_m4x4fromRecord(hp(in.REC16))); };
    c["m4x4toRecord"] = [&] { return recordSlots(Elm_Kernel_MJS_m4x4toRecord(hp(in.M)), 16); };
    c["m4x4inverse"] = [&] { return maybeM4(Elm_Kernel_MJS_m4x4inverse(hp(in.M))); };
    c["m4x4inverseSingular"] = [&] { return maybeM4(Elm_Kernel_MJS_m4x4inverse(hp(in.SINGULAR))); };
    c["m4x4inverseNegZeroDet"] = [&] { return maybeM4(Elm_Kernel_MJS_m4x4inverse(hp(in.NEG_ZERO_DET))); };
    c["m4x4inverseOrthonormal"] = [&] { return m4(Elm_Kernel_MJS_m4x4inverseOrthonormal(hp(in.M))); };
    c["m4x4makeFrustum"] = [&] { return m4(Elm_Kernel_MJS_m4x4makeFrustum(FR[0], FR[1], FR[2], FR[3], FR[4], FR[5])); };
    c["m4x4makePerspective"] = [&] { return m4(Elm_Kernel_MJS_m4x4makePerspective(45, 1.333, 0.1, 100)); };
    c["m4x4makeOrtho"] = [&] { return m4(Elm_Kernel_MJS_m4x4makeOrtho(FR[0], FR[1], FR[2], FR[3], FR[4], FR[5])); };
    c["m4x4makeOrtho2D"] = [&] { return m4(Elm_Kernel_MJS_m4x4makeOrtho2D(FR[0], FR[1], FR[2], FR[3])); };
    c["m4x4mul"] = [&] { return m4(Elm_Kernel_MJS_m4x4mul(hp(in.M), hp(in.N))); };
    c["m4x4mulAffine"] = [&] { return m4(Elm_Kernel_MJS_m4x4mulAffine(hp(in.M), hp(in.N))); };
    c["m4x4makeRotate"] = [&] { return m4(Elm_Kernel_MJS_m4x4makeRotate(0.7, hp(in.A3))); };
    c["m4x4rotate"] = [&] { return m4(Elm_Kernel_MJS_m4x4rotate(0.7, hp(in.A3), hp(in.M))); };
    c["m4x4makeScale3"] = [&] { return m4(Elm_Kernel_MJS_m4x4makeScale3(x, y, z)); };
    c["m4x4makeScale"] = [&] { return m4(Elm_Kernel_MJS_m4x4makeScale(hp(in.A3))); };
    c["m4x4scale3"] = [&] { return m4(Elm_Kernel_MJS_m4x4scale3(x, y, z, hp(in.M))); };
    c["m4x4scale"] = [&] { return m4(Elm_Kernel_MJS_m4x4scale(hp(in.A3), hp(in.M))); };
    c["m4x4makeTranslate3"] = [&] { return m4(Elm_Kernel_MJS_m4x4makeTranslate3(x, y, z)); };
    c["m4x4makeTranslate"] = [&] { return m4(Elm_Kernel_MJS_m4x4makeTranslate(hp(in.A3))); };
    c["m4x4translate3"] = [&] { return m4(Elm_Kernel_MJS_m4x4translate3(x, y, z, hp(in.M))); };
    c["m4x4translate"] = [&] { return m4(Elm_Kernel_MJS_m4x4translate(hp(in.A3), hp(in.M))); };
    c["m4x4makeLookAt"] = [&] { return m4(Elm_Kernel_MJS_m4x4makeLookAt(hp(in.A3), hp(in.B3), hp(in.C3))); };
    c["m4x4transpose"] = [&] { return m4(Elm_Kernel_MJS_m4x4transpose(hp(in.M))); };
    c["m4x4makeBasis"] = [&] { return m4(Elm_Kernel_MJS_m4x4makeBasis(hp(in.A3), hp(in.B3), hp(in.C3))); };
    return c;
}

/// Returns whether `name` is a row whose kernel calls tan, sin or cos, and so is compared within 4 ulps.
bool isTrig(const std::string& name) {
    return name == "m4x4makePerspective" || name == "m4x4makeRotate" || name == "m4x4rotate";
}

/// Returns how many doubles apart `a` and `b` are, or `UINT64_MAX` if their signs differ. It is 0 for 0 and -0.
///
/// Neither should be NaN, for which the number means nothing.
uint64_t ulps(double a, double b) {
    if (a == b) return 0;
    if (std::signbit(a) != std::signbit(b)) return UINT64_MAX;
    const uint64_t x = bitsOf(std::fabs(a)), y = bitsOf(std::fabs(b));
    return x > y ? x - y : y - x;
}

/// Makes the calls of the rows `names`, or of all rows if `names` is empty, on a newly reset heap, and compares each
/// result with the row.
///
/// Fails the case after the last row with a list of the elements that differ, or, for a result of another length, the
/// two lengths. A result that its function in `calls` rejects, such as a tensor of another shape, or a row that has no
/// function there, fails the case at once, without the list. The case also fails if no row was run. A name in `names`
/// without a row is ignored as long as another has one.
void runCases(const std::vector<std::string>& names) {
    Allocator& a = initAllocator();
    Inputs in(a);
    auto c = calls(in);
    std::string failures;
    size_t run = 0;
    for (const Expected& e : kExpected) {
        if (!names.empty() && std::find(names.begin(), names.end(), e.name) == names.end()) continue;
        auto it = c.find(e.name);
        if (it == c.end()) TEST_FAIL(std::string("no call for case ") + e.name);
        const std::vector<double> got = it->second();
        run++;
        if (got.size() != e.bits.size()) {
            failures += std::string(e.name) + ": " + std::to_string(got.size()) + " results, expected " +
                        std::to_string(e.bits.size()) + "\n";
            continue;
        }
        for (size_t i = 0; i < got.size(); i++) {
            double want;
            std::memcpy(&want, &e.bits[i], 8);
            const bool ok = isTrig(e.name) ? ulps(got[i], want) <= 4 : bitsOf(got[i]) == e.bits[i];
            if (!ok)
                failures += std::string(e.name) + "[" + std::to_string(i) + "]: " + hex(bitsOf(got[i])) +
                            ", node " + hex(e.bits[i]) + "\n";
        }
    }
    if (run == 0) TEST_FAIL("no case ran");
    if (!failures.empty()) TEST_FAIL("results differ from MJS.js on node:\n" + failures);
}

// ---- The cases

/// Checks all the rows of `kExpected`, and that there are 88 of them.
void test_every_export() { G1SyntheticHeapScope g1Synthetic;
    // One row for each of the 86 kernels, and two more for `m4x4inverse`: a determinant of 0, and one of -0.
    TEST_ASSERT(sizeof(kExpected) / sizeof(kExpected[0]) == 88);
    runCases({});
}

/// Checks that `m4x4inverse` of `Inputs::M` has the bits of its row in `kExpected`, and that the row itself has the
/// expected bits in elements 7 and 10.
///
/// The check of the row guards against a table made again from fused arithmetic. The kernel is compiled with fusing
/// turned off. The case is there to fail if that setting is lost and the compiler fuses.
void test_fma_canary() { G1SyntheticHeapScope g1Synthetic;
    const Expected* e = nullptr;
    for (const Expected& x : kExpected)
        if (std::string(x.name) == "m4x4inverse") e = &x;
    TEST_ASSERT(e && e->bits.size() == 16);
    TEST_ASSERT(e->bits[7] == 0x3fec33ac4ddf9d0cULL && e->bits[10] == 0x3ff852a5018e815dULL);
    runCases({"m4x4inverse"});
}

/// Checks the slot orders of the Vec4 and Mat4 records, that `m4x4fromRecord` undoes `m4x4toRecord`, and that the four
/// `fromRecord` kernels read a boxed Float in one slot.
///
/// Of the Mat4 with a boxed slot, only the element from that slot is checked.
void test_record_orders() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer v = tensor({4}, {1, 2, 3, 4});
    roots.addRoot(&v);
    std::vector<double> s = recordSlots(Elm_Kernel_MJS_v4toRecord(hp(v)), 4);
    TEST_ASSERT(s == (std::vector<double>{4, 1, 2, 3}));
    // Each element of the matrix holds 100 plus its place in storage, which is column by column.
    std::vector<double> xs;
    for (int e = 0; e < 16; e++) xs.push_back(100 + e);
    HPointer m = tensor({4, 4}, xs);
    roots.addRoot(&m);
    s = recordSlots(Elm_Kernel_MJS_m4x4toRecord(hp(m)), 16);
    for (int r = 1; r <= 4; r++)
        for (int c = 1; c <= 4; c++) TEST_ASSERT(s[4 * (r - 1) + (c - 1)] == 100 + 4 * (c - 1) + (r - 1));
    HPointer rec = Elm_Kernel_MJS_m4x4toRecord(hp(m)).toHPointer();
    roots.addRoot(&rec);
    TEST_ASSERT(m4(Elm_Kernel_MJS_m4x4fromRecord(hp(rec))) == xs);
    // The boxed slots are x of the Vec2, z of the Vec3, w of the Vec4, and m32, row 3 and column 2, of the Mat4.
    HPointer r2 = floatRecord({0.5, -0.25}, 0);
    roots.addRoot(&r2);
    TEST_ASSERT(v2(Elm_Kernel_MJS_v2fromRecord(hp(r2))) == (std::vector<double>{0.5, -0.25}));
    HPointer r3 = floatRecord({0.5, -0.25, 7.5}, 2);
    roots.addRoot(&r3);
    TEST_ASSERT(v3(Elm_Kernel_MJS_v3fromRecord(hp(r3))) == (std::vector<double>{0.5, -0.25, 7.5}));
    HPointer r4 = floatRecord({9, 1, 2, 3}, 0);
    roots.addRoot(&r4);
    TEST_ASSERT(v4(Elm_Kernel_MJS_v4fromRecord(hp(r4))) == (std::vector<double>{1, 2, 3, 9}));
    std::vector<double> m16;
    for (int i = 0; i < 16; i++) m16.push_back(i + 0.5);
    HPointer r16 = floatRecord(m16, 4 * 2 + 1);   // Row by row.
    roots.addRoot(&r16);
    const std::vector<double> got = m4(Elm_Kernel_MJS_m4x4fromRecord(hp(r16)));
    TEST_ASSERT(got[4 * 1 + 2] == 9.5);   // Column by column.
    for (HPointer* p : {&v, &m, &rec, &r2, &r3, &r4, &r16}) roots.removeRoot(p);
}

/// Checks that `v3getZ`, `v3mul4x4` and `m4x4mul` give the right results for operands in `PermanentSpace`.
///
/// The operands get there through `eco_caf_promote`, and the case checks that they did. It therefore fails if the
/// environment variable `ECO_CAF_PERMANENT` turns promotion off.
void test_permanent_operands() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    // Static, because `eco_caf_promote` may make the slot a root, which outlives this function.
    static uint64_t slot3 = 0, slot16 = 0;
    HPointer v = tensor({3}, {1.5, -2.25, 3.125});
    roots.addRoot(&v);
    HPointer id = Elm_Kernel_MJS_m4x4identity().toHPointer();
    roots.addRoot(&id);
    const uint64_t pv = eco_caf_promote(hpBits(v), &slot3);
    const uint64_t pid = eco_caf_promote(hpBits(id), &slot16);
    TEST_ASSERT(PermanentSpace::instance().contains(reinterpret_cast<void*>(pv)));
    TEST_ASSERT(PermanentSpace::instance().contains(reinterpret_cast<void*>(pid)));
    TEST_ASSERT(Elm_Kernel_MJS_v3getZ(HPtr::fromBits(pv)) == 3.125);
    const std::vector<double> t = v3(Elm_Kernel_MJS_v3mul4x4(HPtr::fromBits(pid), HPtr::fromBits(pv)));
    TEST_ASSERT(t == (std::vector<double>{1.5, -2.25, 3.125}));
    TEST_ASSERT(m4(Elm_Kernel_MJS_m4x4mul(HPtr::fromBits(pid), HPtr::fromBits(pid))) ==
                m4(Elm_Kernel_MJS_m4x4identity()));
    roots.removeRoot(&v);
    roots.removeRoot(&id);
}

/// Checks the results of two loops of 10^5 rounds under a nursery of the smallest size `scaledHeapConfig` gives.
///
/// The first loop adds a rooted vector to a sum, which must come out exact, and the vector must have moved by the end.
/// The second moves a matrix along x by 1 in each round, inverts another matrix, and multiplies the first by the
/// identity. It checks the x translation of each inverse, and three elements of the final matrix.
void test_gc_during_use() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator(scaledHeapConfig(0));
    RootSet& roots = a.getRootSet();
    constexpr int kIterations = 100000;

    HPointer acc = tensor({3}, {0, 0, 0});
    roots.addRoot(&acc);
    HPointer b = tensor({3}, {0.5, -1, 0.25});
    roots.addRoot(&b);
    const void* b0 = a.resolve(b);
    double want[3] = {0, 0, 0};
    for (int i = 0; i < kIterations; i++) {
        acc = Elm_Kernel_MJS_v3add(hp(acc), hp(b)).toHPointer();
        want[0] = want[0] + 0.5;
        want[1] = want[1] + -1;
        want[2] = want[2] + 0.25;
    }
    TEST_ASSERT(a.resolve(b) != b0);   // Different only if a collection ran.
    TEST_ASSERT(v3(hp(acc)) == (std::vector<double>{want[0], want[1], want[2]}));

    HPointer m = Elm_Kernel_MJS_m4x4identity().toHPointer();
    roots.addRoot(&m);
    HPointer t = Elm_Kernel_MJS_m4x4makeTranslate3(2, 0, 0).toHPointer();
    roots.addRoot(&t);
    HPointer id = Elm_Kernel_MJS_m4x4identity().toHPointer();
    roots.addRoot(&id);
    for (int i = 0; i < kIterations; i++) {
        m = Elm_Kernel_MJS_m4x4translate3(1, 0, 0, hp(m)).toHPointer();
        HPointer inv = Elm_Kernel_MJS_m4x4inverse(hp(t)).toHPointer();
        const std::vector<double> got = maybeM4(hp(inv));
        if (got.size() != 16 || got[12] != -2) TEST_FAIL("inverse of a translation during collections");
        m = Elm_Kernel_MJS_m4x4mul(hp(m), hp(id)).toHPointer();
    }
    const std::vector<double> got = m4(hp(m));
    TEST_ASSERT(got[12] == kIterations && got[0] == 1 && got[15] == 1);
    for (HPointer* p : {&acc, &b, &m, &t, &id}) roots.removeRoot(p);
}

} // anonymous namespace

void registerMJSKernelTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("MJSKernel: every export equals MJS.js on node (86 kernels, trig within 4 ulp)", test_every_export));
    suite.add(Testing::TestCase("MJSKernel: FMA canary: m4x4inverse keeps node's last bits", test_fma_canary));
    suite.add(Testing::TestCase("MJSKernel: record slot orders (Vec4 w first, Mat4 transposed) and boxed slots", test_record_orders));
    suite.add(Testing::TestCase("MJSKernel: operands in PermanentSpace", test_permanent_operands));
    suite.add(Testing::TestCase("MJSKernel: 10^5 calls under the smallest nursery (Design 8)", test_gc_during_use));
}

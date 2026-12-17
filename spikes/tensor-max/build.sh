#!/bin/sh
# Builds sub-plan 13's spike (plans/eco-0.3.0-elm-explorations-13-tensor-max-study.md) against a glibc
# build tree with MAX enabled (cmake --preset build; build/toolchain/max-env present). Never part of a gate.
#
#   spikes/tensor-max/build.sh [OUT_DIR]          (default /tmp/tensor-max-spike)
#
# Produces in OUT_DIR:
#   tensor-max-unit    the conversion's unit tests (MoGraphTest.cpp); `--with-max` also runs graphs on MAX
#   tensor-max-probe   step 1's probe of MAX's dtypes, in-place writes, alignment and compile cache (Probe.cpp)
#   MatmulSum          the acceptance program, hand-linked (eco make has no option for extra libraries)
#
# The Elm project is copied to OUT_DIR/proj first, so the build leaves no eco-stuff/ in the source tree.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
BUILD=${ECO_BUILD_DIR:-$REPO/build}
OUT=${1:-/tmp/tensor-max-spike}
ECO=${ECO:-$BUILD/compiler/build-kernel/bin/eco}
MLIR=${MLIR_PREFIX:-/opt/llvm-mlir}
CXX=${CXX:-clang++}

SITE=$(ls -d "$BUILD"/toolchain/max-env/lib/python*/site-packages)
MAX_ROOT=$SITE/modular
MAX_INCLUDE=$SITE/max/include
MAX_VERSION=$(sed -n 's/^MAX_VERSION=//p' "$REPO/deps/versions.env")
[ -f "$MAX_ROOT/lib/libmax.so" ] || { echo "build.sh: no MAX at $MAX_ROOT (configure with ECO_MAX=AUTO or ON)" >&2; exit 1; }
[ -f "$BUILD/runtime/src/max/libeco_max.a" ] || cmake --build "$BUILD" --target eco_max

mkdir -p "$OUT"
NATIVE=$HERE/native
CXXFLAGS="-std=gnu++20 -O2 -g -UNDEBUG -fPIC -Wall -Wextra -Wno-unused-parameter"
MAXINC="-I$REPO/runtime/src/max -isystem $MAX_INCLUDE -isystem $MLIR/include"
# eco_max's link dependencies (MLIR's parser for verifyModule), as CMake links max-smoke-test.
MLIRLIBS="$BUILD/runtime/src/max/libeco_max.a $MLIR/lib/libMLIRBytecodeWriter.a $MLIR/lib/libMLIRParser.a \
$MLIR/lib/libMLIRBytecodeReader.a $MLIR/lib/libMLIRAsmParser.a $MLIR/lib/libMLIRBytecodeOpInterface.a \
$MLIR/lib/libMLIRIR.a $MLIR/lib/libMLIRSupport.a $MLIR/lib/libLLVMSupport.a $MLIR/lib/libLLVMDemangle.a -lrt -ldl"

# Compiles C++ with the MAX headers, MLIR's, and where MAX is (paths without spaces assumed).
cxx() {
    # shellcheck disable=SC2086
    "$CXX" $CXXFLAGS $MAXINC "-DECO_MAX_PACKAGE_ROOT=\"$MAX_ROOT\"" "-DECO_MAX_VERSION=\"$MAX_VERSION\"" "$@"
}

echo "== MaxRun.o"
cxx -c "$NATIVE/MaxRun.cpp" -o "$OUT/MaxRun.o"

echo "== tensor-max-unit, tensor-max-probe"
# shellcheck disable=SC2086
cxx "-DECO_MAX_FIXTURES=\"$REPO/test/max\"" -fuse-ld=lld "$NATIVE/MoGraphTest.cpp" "$OUT/MaxRun.o" $MLIRLIBS \
    -lpthread -lm -o "$OUT/tensor-max-unit"
# shellcheck disable=SC2086
cxx -fuse-ld=lld "$NATIVE/Probe.cpp" "$OUT/MaxRun.o" $MLIRLIBS -lpthread -lm -o "$OUT/tensor-max-probe"

echo "== TensorMaxExports.o (the kernel; the eco/experimental Tensor kernel's flags)"
cxx -ffp-contract=off -DENABLE_GC_PHASE_TIMERS=0 -DENABLE_GC_STATS=1 -DENABLE_P1_CENSUS=0 \
    -I"$REPO/experimental-kernel/src" -I"$REPO/system-kernel/src" -I"$REPO/runtime/src" -I"$REPO/eco-kernel/src" \
    -I"$REPO/elm-kernel/src" -c "$NATIVE/TensorMaxExports.cpp" -o "$OUT/TensorMaxExports.o"

echo "== MatmulSum.o (eco make, optimized, Debug allowed, as a kernel package so it may import Eco.Kernel.*)"
rm -rf "$OUT/proj"
mkdir -p "$OUT/proj"
cp -r "$HERE/elm.json" "$HERE/src" "$OUT/proj/"
(cd "$OUT/proj" && "$ECO" make --kernel-package eco/tensor-max-spike \
    --local-package=eco/experimental="$REPO/experimental-kernel" \
    --local-package=eco/system="$REPO/system-kernel" \
    --optimize --debug --output="$OUT/MatmulSum.o" src/MatmulSum.elm >"$OUT/make-native.log" 2>&1) ||
    { tail -40 "$OUT/make-native.log"; exit 1; }

echo "== MatmulSum (hand link)"
# The link eco's native driver does for a glibc build tree (EcoNativeDriver.cpp, printed by
# `eco-boot-native --verbose`), minus its temporary text-placement script (-T, layout only), plus the spike's
# objects and eco_max with its MLIR libraries, outside the --start-group of eco's archives.
GCC=/usr/lib/gcc/x86_64-linux-gnu/12
B=$BUILD
"$MLIR/bin/ld.lld" --eh-frame-hdr -pie -z notext -dynamic-linker /lib64/ld-linux-x86-64.so.2 -o "$OUT/MatmulSum" \
    -L "$GCC" -L /lib/x86_64-linux-gnu -L /usr/lib/x86_64-linux-gnu \
    /usr/lib/x86_64-linux-gnu/Scrt1.o /usr/lib/x86_64-linux-gnu/crti.o "$GCC/crtbeginS.o" \
    "$OUT/MatmulSum.o" "$OUT/TensorMaxExports.o" "$OUT/MaxRun.o" \
    --start-group "$B/runtime/src/codegen/libEcoEntryStatic.a" "$B/runtime/src/codegen/libEcoRuntimeStatic.a" \
    "$B/elm-kernel/libElmKernel_Basics.a" "$B/elm-kernel/libElmKernel_Bitwise.a" "$B/elm-kernel/libElmKernel_Char.a" \
    "$B/elm-kernel/libElmKernel_String.a" "$B/elm-kernel/libElmKernel_List.a" \
    --whole-archive "$B/elm-kernel/libElmKernel_Utils.a" --no-whole-archive \
    "$B/elm-kernel/libElmKernel_JsArray.a" "$B/elm-kernel/libElmKernel_Debug.a" "$B/elm-kernel/libElmKernel_Scheduler.a" \
    "$B/elm-kernel/libElmKernel_Platform.a" "$B/elm-kernel/libElmKernel_Process.a" \
    "$B/elm-kernel/libElmKernel_VirtualDom.a" "$B/elm-kernel/libElmKernel_Json.a" "$B/elm-kernel/libElmKernel_Browser.a" \
    "$B/elm-kernel/libElmKernel_Bytes.a" "$B/elm-kernel/libElmKernel_File.a" "$B/elm-kernel/libElmKernel_Http.a" \
    "$B/elm-kernel/libElmKernel_Parser.a" "$B/elm-kernel/libElmKernel_Regex.a" "$B/elm-kernel/libElmKernel_Time.a" \
    "$B/elm-kernel/libElmKernel_Url.a" "$B/elm-kernel/libElmKernel_EffectRegistry.a" \
    "$B/eco-kernel/libEcoKernel_MVar.a" "$B/eco-kernel/libEcoKernel_Hash.a" "$B/eco-kernel/libEcoKernel_NativeDriver.a" \
    "$B/eco-kernel/libEcoKernel_GC.a" "$B/eco-kernel/libEcoKernel_Crash.a" \
    "$B/system-kernel/libEcoSystem_Core.a" "$B/system-kernel/libEcoSystem_System.a" \
    "$B/system-kernel/libEcoSystem_Stream.a" "$B/system-kernel/libEcoSystem_FileSystem.a" \
    "$B/system-kernel/libEcoSystem_ChildProcess.a" "$B/system-kernel/libEcoSystem_Terminal.a" \
    "$B/system-kernel/libEcoSystem_HttpServer.a" "$B/system-kernel/libEcoSystem_HttpStream.a" \
    "$B/system-kernel/libEcoSystem_Socket.a" "$B/system-kernel/libEcoSystem_Tls.a" \
    "$B/system-kernel/libEcoSystem_WebSocket.a" "$B/system-kernel/libEcoSystem_Dom.a" "$B/system-kernel/libEcoSystem_FNV.a" \
    "$B/system-kernel/libEcoSystem_Bitmap.a" "$B/system-kernel/libEcoSystem_SeqDictTrie.a" \
    "$B/experimental-kernel/libEcoExperimental_Dynamic.a" "$B/experimental-kernel/libEcoExperimental_JsonAuto.a" \
    "$B/experimental-kernel/libEcoExperimental_Tensor.a" \
    --end-group \
    $BUILD/runtime/src/max/libeco_max.a $MLIR/lib/libMLIRParser.a $MLIR/lib/libMLIRBytecodeReader.a \
    $MLIR/lib/libMLIRAsmParser.a $MLIR/lib/libMLIRBytecodeOpInterface.a $MLIR/lib/libMLIRIR.a \
    $MLIR/lib/libMLIRSupport.a $MLIR/lib/libLLVMSupport.a $MLIR/lib/libLLVMDemangle.a \
    -lpthread -lm -lc -lstdc++ -lcurl -lssl -lcrypto -lzip -lz -ldl -lrt -lgcc_s "$GCC/libgcc.a" -lgcc_s \
    "$MLIR/lib/x86_64-unknown-linux-gnu/libunwind.so" "$GCC/crtendS.o" /usr/lib/x86_64-linux-gnu/crtn.o \
    -rpath "$MLIR/lib/x86_64-unknown-linux-gnu"

echo "== TensorMax.js (syntax only)"
# eco's JavaScript backend cannot link a kernel that lives in an application's own source directory: `eco make
# --kernel-package ... --output=*.js` of a program importing Tensor.Graph crashes ("Map.!: given key is not an
# element in the map"; apparently because Build.elm records such kernels as RKernel without their chunks). So the stub is only
# checked for syntax here; see plans/tensor-max.md.
node --check "$HERE/src/Eco/Kernel/TensorMax.js"

echo "built in $OUT"

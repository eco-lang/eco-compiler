# The JVM backend's C++ side (plans/jvm-backend-00-master.md D1, D11).
#
#   EcoJvmClassFile      static library: class-file writer, method-body builder, jar writer
#                        (plans/jvm-backend-04-classfile.md). Standard C++20 only: no MLIR, no
#                        LLVM. A sibling target links it with
#                            target_link_libraries(<tgt> PRIVATE EcoJvmClassFile)
#                        and includes "ClassFile.h", "CodeBuilder.h", "JarWriter.h".
#   jvm-classfile-test   builds eco-jvm-classfile-test (test/jvm/classfile/) and runs it: it
#                        writes classes and jars, runs them on the pinned JDK with -Xverify:all,
#                        checks their output and javap -v, and checks the writer's errors.
#
# Nothing here is in ALL. Added from runtime/src/codegen/CMakeLists.txt under ECO_JVM_BACKEND
# (with ECO_NATIVE_BACKEND off, right after the eco dialect, ../dialect),
# after the root CMakeLists.txt has added jvm/ (which defines jvm-jdk and ECO_JAVA & co.).

add_library(EcoJvmClassFile STATIC EXCLUDE_FROM_ALL
    ClassFile.cpp
    CodeBuilder.cpp
    JarWriter.cpp
)
target_include_directories(EcoJvmClassFile PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(EcoJvmClassFile PUBLIC cxx_std_20)

set(_eco_jvm_cf_test_dir "${CMAKE_SOURCE_DIR}/test/jvm/classfile")
add_executable(eco-jvm-classfile-test EXCLUDE_FROM_ALL
    "${_eco_jvm_cf_test_dir}/ClassFileTest.cpp"
)
target_link_libraries(eco-jvm-classfile-test PRIVATE EcoJvmClassFile)
target_compile_features(eco-jvm-classfile-test PRIVATE cxx_std_20)

set(_eco_jvm_cf_out "${CMAKE_CURRENT_BINARY_DIR}/classfile-test")
add_custom_target(jvm-classfile-test
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_eco_jvm_cf_out}"
    COMMAND $<TARGET_FILE:eco-jvm-classfile-test>
        --java "${ECO_JAVA}"
        --javac "${ECO_JAVAC}"
        --javap "${ECO_JAVAP}"
        --src "${_eco_jvm_cf_test_dir}"
        --out "${_eco_jvm_cf_out}"
    DEPENDS eco-jvm-classfile-test
    USES_TERMINAL
    COMMENT "JVM class-file writer tests (JDK: ${ECO_JAVA})"
)
add_dependencies(jvm-classfile-test jvm-jdk eco-jvm-classfile-test)

# --- EcoJvmDriverStatic + eco-jvmc (plans/jvm-backend-05-lowering.md, jvm-phase2-08-driver.md) ---
# The lowering eco dialect -> JVM classes and the file-to-jar driver (EcoJvmDriver.h), as a static
# library. Like ecogen it links only the eco dialect and MLIR's IR/parser libraries (no LLVM
# lowering). Two consumers:
#   eco-jvmc   the command-line tool, a thin main over lowerFileToJar (not in ALL);
#   eco        the unified binary links the library whole-archive (compiler/CMakeLists.txt
#              eco_apply_unified_link), so EcoJvmNativeAPI.cpp's strong eco_jvm_lower_to_jar
#              (EcoNativeAPI.h) replaces the weak stub and `eco make --output=x.jar` lowers in
#              process. That object resolves eco-runtime.jar through eco::config::resolveFile
#              (EcoBootConfig.cpp, in EcoNativeDriverStatic, which eco links); eco-jvmc never
#              references it, so it is not linked there.
set(_eco_jvm_lowering_srcs
    EcoJvmDriver.cpp
    JvmConversion.cpp
    JvmSsaBuilder.cpp
    EcoToJvmModule.cpp
    EcoToJvmFunction.cpp
    EcoToJvmScalar.cpp
    EcoToJvmHeap.cpp
    EcoToJvmCall.cpp
    EcoToJvmClosures.cpp
    EcoToJvmList.cpp
    EcoToJvmListCursor.cpp
    EcoToJvmHash.cpp
    EcoToJvmEquality.cpp
    EcoToJvmArray.cpp
    EcoToJvmUncons.cpp
    EcoToJvmString.cpp
    EcoToJvmSpan.cpp
    EcoToJvmShapes.cpp
    JvmSymbols.cpp
    JvmTypes.cpp
    JvmTypeTable.cpp
)
# EcoJvmNativeAPI.cpp (the strong eco_jvm_lower_to_jar) serves only the native `eco`, and reads
# EcoBootConfig.h, which the native backend generates: it is in the library only when that backend is.
set(_eco_jvm_native_api)
if(ECO_NATIVE_BACKEND)
    set(_eco_jvm_native_api EcoJvmNativeAPI.cpp)
endif()
add_library(EcoJvmDriverStatic STATIC EXCLUDE_FROM_ALL
    ${_eco_jvm_lowering_srcs}
    ${_eco_jvm_native_api}
)
target_include_directories(EcoJvmDriverStatic PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_BINARY_DIR}/../include
)
target_link_libraries(EcoJvmDriverStatic PUBLIC
    EcoJvmClassFile
    EcoJvmEmitter
    EcoJvmTransforms
    EcoJvmDialect
    EcoDialect
    MLIRIR MLIRParser MLIRPass MLIRSupport MLIRFuncDialect MLIRArithDialect MLIRSCFDialect LLVMSupport
)
target_compile_features(EcoJvmDriverStatic PRIVATE cxx_std_20)
target_compile_options(EcoJvmDriverStatic PRIVATE -Wno-ambiguous-reversed-operator)
# The build tree's runtime jar, the resolver's last fallback (cmake/EcoJvm.cmake sets the path).
target_compile_definitions(EcoJvmDriverStatic PRIVATE
    "ECO_JVM_RUNTIME_JAR_BUILD_PATH=\"${ECO_JVM_RUNTIME_JAR}\"")
set_source_files_properties(${_eco_jvm_lowering_srcs} EcoJvmNativeAPI.cpp eco-jvmc.cpp
    PROPERTIES OBJECT_DEPENDS "${ECO_TABLEGEN_OUTPUTS}")
add_dependencies(EcoJvmDriverStatic EcoOpsIncGen EcoJvmOpsIncGen)

add_llvm_executable(eco-jvmc
    eco-jvmc.cpp
    PARTIAL_SOURCES_INTENDED
)
set_target_properties(eco-jvmc PROPERTIES EXCLUDE_FROM_ALL TRUE)
target_include_directories(eco-jvmc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(eco-jvmc PRIVATE EcoJvmDriverStatic LLVMSupport)
target_compile_features(eco-jvmc PRIVATE cxx_std_20)
add_dependencies(eco-jvmc EcoOpsIncGen)

# jvm-lowering-test: lowers each text-MLIR fixture in test/jvm/lowering/, runs it on the pinned JDK
# with -Xverify:all and compares its output (test/jvm/lowering/run-lowering-tests.sh).
add_custom_target(jvm-lowering-test
    COMMAND "${CMAKE_SOURCE_DIR}/test/jvm/lowering/run-lowering-tests.sh"
        --eco-jvmc $<TARGET_FILE:eco-jvmc>
        --java "${ECO_JAVA}"
        --runtime-jar "${ECO_JVM_RUNTIME_JAR}"
        --out "${CMAKE_CURRENT_BINARY_DIR}/lowering-test"
    USES_TERMINAL
    COMMENT "JVM lowering fixtures (test/jvm/lowering)"
)
add_dependencies(jvm-lowering-test eco-jvmc jvm-runtime jvm-jdk)
# --- the `jvm` MLIR dialect and its emitter (plans/jvm-phase3-03-dialect-and-emitter.md) ---
# EcoJvmDialect, EcoJvmEmitter, jvm-dialect-tool and the jvm-dialect-test target (dialect/README.md).
# They link MLIR core and EcoJvmClassFile only (not EcoDialect, not EcoJvmDriverStatic).
add_subdirectory(dialect)

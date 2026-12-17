#!/bin/sh
# check-kernel-homes.sh — fail if a kernel home is shared where it must not be:
#   1. an eco/system kernel home collides with any other kernel home;
#   2. an eco/kernel kernel home collides with an Elm kernel home (elm/core, elm/*), other than
#      the homes listed in SHARED_ELM_ECO below;
#   3. an elm-explorations kernel home (elm-explorations-kernel/, the homes its C++ declares or defines)
#      collides with an Elm kernel home.
#      Both use the prefix Elm_Kernel_, so a shared home would give two definitions of one C symbol
#      and one JVM class name (eco.kernel.elm.<Home> vs eco.kernel.explorations.<jpkg>.<Home>);
#   4. an eco/experimental kernel home (experimental-kernel/: Dynamic, JsonAuto, Tensor) collides with
#      any other kernel home: Visibility.kernelUse keys a kernel by (home, name) without its package,
#      and the JS backend names it `_<Home>_<name>` (`_Eco_<Home>_<name>`), so a home must be unique
#      across all kernel packages (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md, step 9);
#   5. an eco/test kernel home (eco-test/package/: TestRunner) collides with any other kernel home, for the
#      same reasons (plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-worker.md).
#
# Since SD-16 the prefix is part of every kernel key: the JS backend keys and names an Eco kernel
# with it (`elm/kernel:Eco.Kernel.File.$`, `_Eco_File_size`), and KernelTypes, KernelFacts and
# KernelSetFacts key rows by (prefix, home, name) (plans/kernel-table-prefix-keys.md). So an
# eco/kernel home that an Elm package also has would be safe there; the eco/kernel homes File,
# Http and Process were such homes until they were removed (plans/compiler-io-on-eco-system.md). What still keys by home alone are the hard-coded elm/core dispatches
# (GenerateMlir/Intrinsics, both KernelAbi modules, BytesFusion/Reify), which match kernels by
# (home, name) and none of which names a shared home today. A new shared home must be added to
# SHARED_ELM_ECO deliberately, after checking those dispatches for its home.
# Scans the repository only.
#
# Usage: test/scripts/check-kernel-homes.sh [REPO_ROOT]
set -eu
root=${1:-$(cd "$(dirname "$0")/../.." && pwd)}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# E: elm-explorations kernel homes: the module list ECO_EXPLORATIONS_KERNEL_MODS, the C symbol
# prefixes of elm-explorations-kernel/src, and the JS kernel files of the elm-explorations packages in
# eco's package cache (when downloaded; the homes are MJS, WebGL, Texture, Test, HtmlAsJson, Markdown
# and Benchmark).
{
    awk '/^set\(ECO_EXPLORATIONS_KERNEL_MODS/{on=1} on{print} on&&/\)/{on=0}' \
        "$root/runtime/src/codegen/CMakeLists.txt" \
        | grep -E -v 'CACHE' | sed 's/set(ECO_[A-Z_]*//' | tr ' ' '\n'
    # Only declarations and definitions (a return type at column 0): the C++ also calls elm/* kernels
    # (HtmlAsJson builds Json.Values with Elm_Kernel_Json_*), which are not homes of its own.
    grep -r -h -o -E '^[A-Za-z_][A-Za-z0-9_]*\*? +Elm_Kernel_[A-Z][A-Za-z0-9]*_' "$root/elm-explorations-kernel/src" \
        | sed -E 's/.*Elm_Kernel_//; s/_$//'
    for f in "${ECO_HOME:-$HOME/.eco}"/*/packages/elm-explorations/*/*/src/Elm/Kernel/*.js; do
        if [ -f "$f" ]; then basename "$f" .js; fi
    done
} | grep -E '^[A-Z][A-Za-z0-9]*$' | sort -u > "$tmp/explorations"

# X: eco/experimental kernel homes: the module list ECO_EXPERIMENTAL_MODS, the C symbol prefixes of
# experimental-kernel/src and its JS kernel files.
{
    awk '/^set\(ECO_EXPERIMENTAL_MODS/{on=1} on{print} on&&/\)/{on=0}' \
        "$root/runtime/src/codegen/CMakeLists.txt" \
        | grep -E -v 'CACHE' | sed 's/set(ECO_[A-Z_]*//' | tr ' ' '\n'
    grep -r -h -o -E 'Eco_Kernel_[A-Z][A-Za-z0-9]*_' "$root/experimental-kernel/src" \
        | sed -E 's/^Eco_Kernel_//; s/_$//'
    for f in "$root"/experimental-kernel/src/Eco/Kernel/*.js; do basename "$f" .js; done
} | grep -E '^[A-Z][A-Za-z0-9]*$' | sort -u > "$tmp/experimental"

# T: eco/test kernel homes: the module list ECO_TEST_MODS, the C symbol prefixes of eco-test/package/cpp and
# its JS kernel files.
{
    awk '/^set\(ECO_TEST_MODS/{on=1} on{print} on&&/\)/{on=0}' \
        "$root/runtime/src/codegen/CMakeLists.txt" \
        | grep -E -v 'CACHE' | sed 's/set(ECO_[A-Z_]*//' | tr ' ' '\n'
    grep -r -h -o -E 'Eco_Kernel_[A-Z][A-Za-z0-9]*_' "$root/eco-test/package/cpp" \
        | sed -E 's/^Eco_Kernel_//; s/_$//'
    for f in "$root"/eco-test/package/src/Eco/Kernel/*.js; do basename "$f" .js; done
} | grep -E '^[A-Z][A-Za-z0-9]*$' | sort -u > "$tmp/ecotest"

# A: every other kernel home.
{
    # Module lists that drive the ElmKernel_* / EcoKernel_* libraries.
    awk '/^set\(ECO_(ELM_)?KERNEL_MODS/{on=1} on{print} on&&/\)/{on=0}' \
        "$root/runtime/src/codegen/CMakeLists.txt" \
        | grep -E -v 'ECO_SYSTEM_MODS|CACHE' | sed 's/set(ECO_[A-Z_]*//' | tr ' ' '\n'
    # The elm-explorations homes (E).
    cat "$tmp/explorations"
    # Homes named in the compiler's fact tables: ( "Home", "name" ) keys.
    grep -h -o -E '\( *"[A-Z][A-Za-z0-9]*" *, *"[a-z]' \
        "$root/compiler/src/Compiler/IR/Kernel/Facts.elm" \
        "$root/compiler/src/Compiler/Monomorphize/Solver/KernelSetFacts.elm" \
        | sed -E 's/\( *"([A-Za-z0-9]*)".*/\1/'
    # C symbol prefixes in the two existing kernel trees.
    grep -r -h -o -E '(Elm|Eco)_Kernel_[A-Z][A-Za-z0-9]*_' \
        "$root/elm-kernel/src" "$root/eco-kernel/src" \
        | sed -E 's/^(Elm|Eco)_Kernel_//; s/_$//'
    # JS kernel files of eco/kernel.
    for f in "$root"/eco-kernel/src/Eco/Kernel/*.js; do basename "$f" .js; done
} | grep -E '^[A-Z][A-Za-z0-9]*$' | sort -u > "$tmp/others"

# B: eco/system kernel homes.
for f in "$root"/system-kernel/src/Eco/Kernel/*.js; do basename "$f" .js; done | sort -u > "$tmp/system"

# eco/experimental homes vs every other home (A and B).
clash=$(sort -u "$tmp/others" "$tmp/system" | comm -12 - "$tmp/experimental")
if [ -n "$clash" ]; then
    echo "check-kernel-homes: eco/experimental kernel homes collide with other kernel homes:" >&2
    echo "$clash" | sed 's/^/  /' >&2
    exit 1
fi

clash=$(comm -12 "$tmp/others" "$tmp/system")
if [ -n "$clash" ]; then
    echo "check-kernel-homes: eco/system kernel homes collide with existing kernel homes:" >&2
    echo "$clash" | sed 's/^/  /' >&2
    exit 1
fi

# C: Elm kernel homes (elm/core and the elm/* packages): the Elm module list and the C symbol
# prefixes of elm-kernel.
SHARED_ELM_ECO=""
{
    awk '/^set\(ECO_ELM_KERNEL_MODS/{on=1} on{print} on&&/\)/{on=0}' \
        "$root/runtime/src/codegen/CMakeLists.txt" \
        | grep -E -v 'CACHE' | sed 's/set(ECO_[A-Z_]*//' | tr ' ' '\n'
    grep -r -h -o -E 'Elm_Kernel_[A-Z][A-Za-z0-9]*_' "$root/elm-kernel/src" \
        | sed -E 's/^Elm_Kernel_//; s/_$//'
} | grep -E '^[A-Z][A-Za-z0-9]*$' | sort -u > "$tmp/elm"

# D: eco/kernel kernel homes: the Eco module list, its C symbol prefixes and its JS kernel files.
{
    awk '/^set\(ECO_KERNEL_MODS/{on=1} on{print} on&&/\)/{on=0}' \
        "$root/runtime/src/codegen/CMakeLists.txt" \
        | grep -E -v 'CACHE' | sed 's/set(ECO_[A-Z_]*//' | tr ' ' '\n'
    grep -r -h -o -E 'Eco_Kernel_[A-Z][A-Za-z0-9]*_' "$root/eco-kernel/src" \
        | sed -E 's/^Eco_Kernel_//; s/_$//'
    for f in "$root"/eco-kernel/src/Eco/Kernel/*.js; do basename "$f" .js; done
} | grep -E '^[A-Z][A-Za-z0-9]*$' | sort -u > "$tmp/ecokernel"

echo "$SHARED_ELM_ECO" | tr ' ' '\n' | sort -u > "$tmp/shared"
unexpected=$(comm -12 "$tmp/elm" "$tmp/ecokernel" | comm -23 - "$tmp/shared")
if [ -n "$unexpected" ]; then
    echo "check-kernel-homes: eco/kernel kernel homes collide with Elm kernel homes (not in SHARED_ELM_ECO):" >&2
    echo "$unexpected" | sed 's/^/  /' >&2
    exit 1
fi
# eco/test homes vs every other home (A, B and eco/experimental's).
clash=$(sort -u "$tmp/others" "$tmp/system" "$tmp/experimental" | comm -12 - "$tmp/ecotest")
if [ -n "$clash" ]; then
    echo "check-kernel-homes: eco/test kernel homes collide with other kernel homes:" >&2
    echo "$clash" | sed 's/^/  /' >&2
    exit 1
fi
# Explorations homes vs Elm homes: no sharing allowed (same prefix, Elm_Kernel_).
clash=$(comm -12 "$tmp/elm" "$tmp/explorations")
if [ -n "$clash" ]; then
    echo "check-kernel-homes: elm-explorations kernel homes collide with Elm kernel homes:" >&2
    echo "$clash" | sed 's/^/  /' >&2
    exit 1
fi
echo "check-kernel-homes: OK ($(wc -l < "$tmp/system") eco/system homes, $(wc -l < "$tmp/others") others;" \
    "$(wc -l < "$tmp/ecokernel") eco/kernel homes vs $(wc -l < "$tmp/elm") Elm homes, shared: $SHARED_ELM_ECO;" \
    "$(wc -l < "$tmp/explorations") elm-explorations homes vs Elm homes;" \
    "$(wc -l < "$tmp/experimental") eco/experimental homes vs all others;" \
    "$(wc -l < "$tmp/ecotest") eco/test homes vs all others)"

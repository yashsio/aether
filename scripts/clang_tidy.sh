#!/usr/bin/env bash
# Run clang-tidy over the project sources.
#
# The Nix compiler wrapper injects include paths and toolchain flags through
# environment/support files that clang-tidy does not read on its own, so pass
# the same flags through --extra-arg-before. On non-Nix toolchains the support
# file is absent and clang-tidy relies on the system compiler's defaults.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
build=${1:-"$root/build-tidy"}

cmake -S "$root" -B "$build" -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DAETHER_GL=OFF
# Building the main target generates the Wayland protocol headers that the
# platform sources include.
cmake --build "$build" --target aether -j"$(nproc)"

clang_tidy=$(command -v clang-tidy)
wrapper=$(readlink -f "$(command -v clang++)")
support="$(dirname "$(dirname "$wrapper")")/nix-support"

extra=()
add_tokens() {
    local tok
    for tok in $1; do
        extra+=("--extra-arg-before=$tok")
    done
}

if [ -d "$support" ]; then
    if [ -f "$support/cc-cflags" ]; then
        add_tokens "$(cat "$support/cc-cflags")"
    fi
    if [ -f "$support/libc-cflags" ]; then
        add_tokens "$(cat "$support/libc-cflags")"
    fi
fi
add_tokens "${NIX_CFLAGS_COMPILE-}"
if [ -d "$support" ] && [ -f "$support/libcxx-cxxflags" ]; then
    add_tokens "$(cat "$support/libcxx-cxxflags")"
fi

log="${TIDY_LOG:-$build/tidy.log}"
: >"$log"
while IFS= read -r file; do
    "$clang_tidy" -p "$build" "$file" "${extra[@]}" >>"$log" 2>&1 || true
done < <(find "$root/src" -name '*.cpp' | sort)

status=0
# clang-tidy reports analyzer path diagnostics inside vendored stb headers
# without honoring header filters; only our code must be warning-free.
if grep -E 'warning:' "$log" | grep -v '/third_party/'; then
    echo "clang-tidy reported warnings outside third_party" >&2
    status=1
fi
if grep -E 'error:' "$log"; then
    echo "clang-tidy reported errors" >&2
    status=1
fi
if grep -q 'Found compiler error' "$log"; then
    echo "clang-tidy hit compiler errors; see $log" >&2
    status=1
fi
if [ "$status" -ne 0 ]; then
    exit 1
fi
echo "clang-tidy clean (third_party excluded)"

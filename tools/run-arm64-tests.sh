#!/usr/bin/env bash
# The arm64 checks of the port, run on an x86-64 Linux host under qemu-user
# (what CI does; on an arm64 Linux host they run natively). Needs clang, lld,
# ninja, cmake, python3, the aarch64-linux-gnu sysroot (Debian/Ubuntu:
# gcc-aarch64-linux-gnu, libstdc++-dev-arm64-cross) and qemu-user.
#
#   tools/run-arm64-tests.sh [build-dir]        (default build/arm64)
#
# 1. the runtime: boot smoke title, sync_stress, fiber_switch (own ucontext);
#    built with the Vulkan backend, which finds no driver under qemu, so the
#    boot must fall back to the null backend and still pass
# 2. the SPU NEON helpers against their scalar reference, bit for bit
# 3. the game target (tools/check-game-host.sh) built and booted on the smoke title
# 4. the app's launcher path: libps3smoke.so loaded with dlopen on a 64 MB stack
set -euo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
B="${1:-$REPO/build/arm64}"; mkdir -p "$B"; B="$(cd "$B" && pwd)"
TC="$REPO/cmake/aarch64-linux-gnu.cmake"
SYSROOT="${AARCH64_SYSROOT:-/usr/aarch64-linux-gnu}"
RUN=(qemu-aarch64 -L "$SYSROOT")
[ "$(uname -m)" = aarch64 ] && RUN=()
fail=0
check() { local n="$1"; shift; if "$@" >"$B/$n.log" 2>&1; then echo "PASS $n"; else echo "FAIL $n (log: $B/$n.log)"; tail -n 20 "$B/$n.log"; fail=1; fi; }

# The Vulkan headers are the same on every architecture: give the cross build
# just those (the toolchain searches only the arm64 sysroot).
VK=()
if [ -d /usr/include/vulkan ]; then
    mkdir -p "$B/vkinc"
    ln -sfn /usr/include/vulkan "$B/vkinc/vulkan"
    [ -d /usr/include/vk_video ] && ln -sfn /usr/include/vk_video "$B/vkinc/vk_video"
    # glslang built from source, as on Android (FETCHCONTENT_SOURCE_DIR_GLSLANG
    # = a local checkout of 15.1.0 skips the clone).
    VK=(-DPS3RECOMP_RSX_VULKAN=ON -DPS3RECOMP_VULKAN_INCLUDE_DIR="$B/vkinc" -DPS3RECOMP_FETCH_GLSLANG=ON)
    [ -n "${FETCHCONTENT_SOURCE_DIR_GLSLANG:-}" ] && VK+=(-DFETCHCONTENT_SOURCE_DIR_GLSLANG="$FETCHCONTENT_SOURCE_DIR_GLSLANG")
fi

# 1. runtime
cmake -S "$REPO/ps3kit" -B "$B/rt" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$TC" \
      -DPS3RECOMP_IO_HOST=ON -DPS3RECOMP_BUILD_TESTS=ON "${VK[@]}" >"$B/rt-configure.log"
cmake --build "$B/rt" --target ps3recomp_boot_smoke sync_stress fiber_switch test_gcm_reports >"$B/rt-build.log" 2>&1 || { tail -n 40 "$B/rt-build.log"; exit 1; }
python3 "$REPO/ps3kit/tools/make_smoke_elf.py" --out "$B/smoke.elf" >/dev/null
SMOKE="$(find "$B/rt" -maxdepth 3 -type f -name 'ps3recomp_boot_smoke' | head -n1)"
check boot_smoke "${RUN[@]}" "$SMOKE" "$B/smoke.elf"
if [ ${#VK[@]} -gt 0 ]; then
    check vulkan_fallback grep -q 'Vulkan backend unavailable -- null backend' "$B/boot_smoke.log"
fi
(cd "$B/rt" && check ctest_runtime ctest --output-on-failure -R '^(sync_stress|fiber_switch|gcm_reports)$')

# Windows "#pragma comment(lib, ...)" left in a POSIX build: GNU ld ignores
# them, lld (the NDK linker) fails on them. Look for the .deplibs section.
deplibs() {
    local bad=0
    while IFS= read -r a; do
        if llvm-readelf -p .deplibs "$a" 2>/dev/null | grep -q '\.lib'; then
            echo "Windows link pragma in $a:"; llvm-readelf -p .deplibs "$a" 2>/dev/null | grep '\.lib'; bad=1
        fi
    done < <(find "$B/rt" -name '*.a')
    return $bad
}
check no_windows_deplibs deplibs

# 2. SPU NEON helpers
T="$REPO/ps3kit/runtime/spu/tests"
for t in test_spu_float_neon test_spu_int_neon test_spu_helpers test_spu_shufb; do
    clang --target=aarch64-linux-gnu -march=armv8.2-a -O2 -std=gnu11 \
          -I"$REPO/ps3kit/runtime" -I"$REPO/ps3kit/include" "$T/$t.c" -o "$B/$t" -lm
    check "$t" "${RUN[@]}" "$B/$t"
done

# 3. game target on the smoke title
check game_host_build bash "$REPO/tools/check-game-host.sh" "$B/game-host" -DCMAKE_TOOLCHAIN_FILE="$TC" -DPS3RECOMP_IO_HOST=ON "${VK[@]}"
GAME="$(find "$B/game-host/game" -maxdepth 3 -type f -name 'AscensionRecomp' | head -n1)"
if [ -n "$GAME" ]; then check game_host_boot "${RUN[@]}" "$GAME" "$B/game-host/fake-lift/smoke.elf"; fi

# 4. launcher path (library mode + the app's dlopen launcher)
cmake -S "$REPO/ps3kit" -B "$B/lib" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$TC" \
      -DPS3RECOMP_IO_HOST=ON -DPS3RECOMP_BOOT_AS_LIBRARY=ON "${VK[@]}" >"$B/lib-configure.log"
cmake --build "$B/lib" --target ps3recomp_boot_smoke >"$B/lib-build.log" 2>&1 || { tail -n 40 "$B/lib-build.log"; exit 1; }
LIB="$(find "$B/lib" -maxdepth 3 -name 'libps3smoke.so' | head -n1)"
clang++ --target=aarch64-linux-gnu -O2 -std=c++17 \
        -I"$REPO/android/app/src/main/cpp" "$REPO/tools/gowa_launch_test.cpp" \
        "$REPO/android/app/src/main/cpp/gowa_launch.cpp" -o "$B/gowa_launch_test" -ldl -lpthread
check launcher "${RUN[@]}" "$B/gowa_launch_test" "$LIB" - "$B/smoke.elf"

[ "$fail" = 0 ] && echo "all arm64 checks passed" || { echo "some arm64 checks failed"; exit 1; }
